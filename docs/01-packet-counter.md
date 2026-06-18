# 模块 1：Packet Counter（第一个 VPP 插件）

## 目标

亲手写一个 VPP plugin：注册一个 graph node，插到 `ethernet-input` 之前，统计经过的 IPv4 / IPv6 / ARP / 其他包数。

为什么从"计数"开始：
- **只读不改**——最安全的第一步，不会搞坏任何数据包。
- 直击 VPP 三个核心概念：**plugin 注册**、**node 注册**、**矢量处理函数**。
- 立即用 CLI 看到统计输出，反馈迅速。

> 前置：先读 [模块 0：VPP 矢量处理原理](./00-vpp-overview.md)，建立 vector / graph node / feature arc 的心智模型。

---

## 一、设计总览

### 1.1 工作位置

```mermaid
graph LR
    A["网卡收包"] --> B["device-input<br/>(arc 起点)"]
    B --> C["packet-counter<br/>(我们的 node)<br/>只读分类+计数"]
    C --> D["ethernet-input<br/按 ethertype 分流"]
    D --> E["ip4-input / ip6-input / arp-input"]
```
```
网卡收包
   │
   ▼
┌──────────────┐     ┌─────────────────┐     ┌────────────────┐
│ device-input │ ──▶ │ packet-counter  │ ──▶ │ ethernet-input │ ──▶ ...
│ (arc 起点)   │     │ (我们的 node)   │     │ (按 ethertype   │
└──────────────┘     │ 只读分类+计数   │     │  分流到 ip4/6)  │
                     └─────────────────┘     └────────────────┘
```

我们挂在 **device-input feature arc**，且 `runs_before = ethernet-input`。
- **为什么是这个位置**：ethernet-input 会按 ethertype 把帧分发到 ip4-input / ip6-input / arp-input。如果我们挂在 ethernet-input **之后**，ARP 等帧已被消费/分流，无法在一处统一统计。
- 在 ethernet-input 之前，能拿到完整原始以太帧，从帧头的 ethertype（offset 12-13）区分协议。

### 1.2 计数方案：为什么不用 node error counter

VPP 的 node error counter（`node->errors[]` + `show errors`）语义是"**异常/错误包**"。本插件统计的是**所有正常通过**的包，塞进 error counter 会让语义混乱——后续模块做 rewrite/NAT 时，真正的 drop 又往哪里放？

所以采用**独立的 per-thread 计数数组**：
- 每个 worker thread 只写自己的槽（`thread_index` 索引），**无锁无竞争**。
- CLI 在读侧遍历所有槽求和。
- error counter 本阶段完全不用。

### 1.3 文件结构

```
examples/01-packet-counter/
├── packet_counter.h       # 数据结构与声明（enum、main struct、extern）
├── packet_counter.c       # 插件 main：全局实例 + VLIB_PLUGIN_REGISTER + init
├── node.c                 # 数据面 node：矢量处理函数 + node 注册 + feature arc
├── cli.c                  # CLI：show packet-counter / packet-counter enable|disable
├── Makefile               # out-of-tree 编译成 .so
├── startup.conf           # VPP 启动配置
└── run.sh                 # 编译 + 启动 VPP + 加载插件
```

---

## 二、代码导读

### 2.1 数据结构（packet_counter.h）

```c
typedef enum {
  PACKET_COUNTER_PROTO_IPV4 = 0,
  PACKET_COUNTER_PROTO_IPV6,
  PACKET_COUNTER_PROTO_ARP,
  PACKET_COUNTER_PROTO_OTHER,
  PACKET_COUNTER_N_PROTO,
} packet_counter_proto_t;
```

协议分类枚举，顺序即 CLI 输出顺序。

```c
typedef struct {
  u64 packets[PACKET_COUNTER_N_PROTO];
} packet_counter_per_thread_t;

typedef struct {
  packet_counter_per_thread_t *counters;  // 按 thread_index 索引
} packet_counter_main_t;
```

- `counters` 是个 **vec**（VPP 的动态数组，`vec_` 系列 API），下标是 `thread_index`。
- u64 计数，单核百万 PPS 下 ~58 万年才溢出，教学场景无需回绕处理。

> **VPP 概念：vec**。`vec`（向量）是 VPP 自带的动态数组，类似 `std::vector`。`vec_validate(v, i)` 保证下标 `0..i` 可用（不够则扩容并清零）。本插件靠它分配 per-thread 槽位。

### 2.2 插件 main 与注册（packet_counter.c）

```c
packet_counter_main_t packet_counter_main;   // 全局单例

VLIB_PLUGIN_REGISTER() = {
  .version = VPP_BUILD_VER,
  .description = "Packet Counter (VPP teaching project)",
};
```

- `VLIB_PLUGIN_REGISTER`：VPP 加载 `.so` 时用 `dlsym` 找这个符号。**没有它，插件不会被加载**。
- init 函数预分配 per-thread 计数槽，避免数据面 hot path 里频繁扩容：

```c
static clib_error_t *
packet_counter_init (vlib_main_t *vm) {
  packet_counter_main_t *pcm = &packet_counter_main;
  vec_validate(pcm->counters, vlib_get_n_threads());
  return 0;
}
VLIB_INIT_FUNCTION(packet_counter_init);
```

### 2.3 矢量处理函数（node.c）—— 本项目最核心的代码

这是 VPP 矢量处理的直接体现，逐段拆解：

**分类函数**（读 ethertype，不改包）：

```c
always_inline packet_counter_proto_t
packet_counter_classify (vlib_buffer_t *b0) {
  ethernet_header_t *e0 = (ethernet_header_t *) vlib_buffer_get_current(b0);
  u16 type = clib_net_to_host_u16(e0->type);
  switch (type) {
    case ETHERNET_TYPE_IP4: return PACKET_COUNTER_PROTO_IPV4;
    case ETHERNET_TYPE_IP6: return PACKET_COUNTER_PROTO_IPV6;
    case ETHERNET_TYPE_ARP: return PACKET_COUNTER_PROTO_ARP;
    default:                return PACKET_COUNTER_PROTO_OTHER;
  }
}
```

> ⚠️ **只读不改**：这里只调用 `vlib_buffer_get_current` 读包头，**绝不调用 `vlib_buffer_advance`**。`current_data` 指针不动，包原样交给 ethernet-input。这是"只读 node"的正确实现。

**矢量处理主函数**：

```c
VLIB_NODE_FN(packet_counter_node)
(vlib_main_t *vm, vlib_node_runtime_t *node, vlib_frame_t *frame) {
  u32 n_left_from, *from, *to_next;
  packet_counter_next_t next_index;
  u32 thread_index = vm->thread_index;

  from = vlib_frame_vector_args(frame);      // frame 里是一批 buffer index
  n_left_from = frame->n_vectors;            // 本批包的数量
  next_index = node->cached_next_index;

  while (n_left_from > 0) {
    u32 n_left_to_next;
    vlib_get_next_frame(vm, node, next_index, to_next, n_left_to_next);

    while (n_left_from > 0 && n_left_to_next > 0) {
      u32 bi0 = from[0];
      to_next[0] = bi0;                       // 推测性入队
      from += 1; to_next += 1;
      n_left_from -= 1; n_left_to_next -= 1;

      vlib_buffer_t *b0 = vlib_get_buffer(vm, bi0);
      packet_counter_proto_t proto0 = packet_counter_classify(b0);
      packet_counter_bump(thread_index, proto0);   // per-thread 无锁计数

      vlib_validate_buffer_enqueue_x1(vm, node, next_index, to_next,
                                      n_left_to_next, bi0, next_index);
    }
    vlib_put_next_frame(vm, node, next_index, n_left_to_next);
  }
  return frame->n_vectors;
}
```

关键点对照模块 0 的概念：

| 代码 | 对应概念 |
|------|---------|
| `frame->n_vectors`（一批包） | **矢量**：一次处理一整批，不是逐包 |
| `vlib_get_next_frame` / `vlib_put_next_frame` | 批量获取/归还 next-node 的帧 |
| `to_next[0] = bi0`（先入队） | **推测性入队**（speculative enqueue）：先假设 next0，最后校验 |
| `thread_index` 索引自己的计数槽 | **per-thread 无锁**：每个 worker 只写自己的槽 |
| 内层 while 连续处理整批 | **I-cache 热点**：同一段代码连续执行几百次 |

> **`frame` 里装的是什么？** 不是包数据，而是 **buffer index**（`u32`）。`vlib_get_buffer(vm, bi)` 才取出真正的 `vlib_buffer_t`（包的封装）。这点初学最易搞混。

**node 注册 + feature arc 挂载**：

```c
VLIB_REGISTER_NODE(packet_counter_node) = {
  .name = "packet-counter",
  .vector_size = sizeof(u32),
  .format_trace = format_packet_counter_trace,
  .type = VLIB_NODE_TYPE_INTERNAL,
  .n_next_nodes = PACKET_COUNTER_N_NEXT,
  .next_nodes = {
    [PACKET_COUNTER_NEXT_ETHERNET_INPUT] = "ethernet-input",
    [PACKET_COUNTER_NEXT_DROP] = "error-drop",
  },
};

VNET_FEATURE_INIT(packet_counter, static) = {
  .arc_name = "device-input",                    // 挂到 device-input arc
  .node_name = "packet-counter",
  .runs_before = VNET_FEATURES("ethernet-input"), // 在它之前
};
```

> ⚠️ **最易卡点**：注册 feature 只是声明 node 在 arc 上的**位置**，**不等于开始收包**。必须先在接口上 **enable**，包才会流过。见下一节的命令序列。

### 2.4 CLI（cli.c）

两个命令：

| 命令 | 作用 |
|------|------|
| `show packet-counter [clear]` | 展示各协议聚合计数；`clear` 清零 |
| `packet-counter enable\|disable <interface>` | 在接口上启用/关闭计数 |

enable 命令内部调用：

```c
vnet_feature_enable_disable("device-input", "packet-counter",
                            sw_if_index, enable_disable, NULL, 0);
```

---

## 三、实验：从零跑通（可复制命令序列）

> 本节是**最易卡住的地方**。严格按顺序执行：先编译启动 → 创建接口 → **enable** → 发包 → show。

### 3.1 编译并启动 VPP

```bash
cd examples/01-packet-counter
sudo ./run.sh              # 前台交互模式，进入 VPP CLI
```

启动后应看到插件被加载：

```
load_one_plugin: ... Loaded plugin: packet_counter_plugin.so (Packet Counter ...)
```

进入 VPP CLI 提示符 `vpp#`（或 `DBGvpp#`）。

### 3.2 创建 tap 接口（模拟网卡）

在 VPP CLI 里：

```
vpp# create tap id 0
vpp# set interface ip address tap0 10.0.0.1/24
vpp# set interface state tap0 up
```

### 3.3 ⭐ enable packet-counter（关键一步）

```
vpp# packet-counter enable tap0
```

应输出：`packet-counter enabled on interface tap0`

> 如果忘了这一步，后面发包 `show packet-counter` 永远是 0——这是本实验**第一常见**的问题。

### 3.4 确认初始计数为 0

```
vpp# show packet-counter
```

```
Packet Counter Statistics:
  IPv4     0
  IPv6     0
  ARP      0
  Other    0
  -----------------------------
  Total    0
```

### 3.5 从另一终端发包

VPP 创建 tap 接口后，VPP 内部接口名是 `tap0`（VPP 25.x 格式，旧版是 `tap-0`；用 `show interface` 确认实际名字）。同时内核侧也会出现一个同名 `tap0` 网卡，VPP 给它配的 IP 是 `10.0.0.1/24`。从主机发流量给内核侧的 tap0：

```bash
# 另一个终端（需要 root 或对 tap0 有权限）
ping 10.0.0.1            # 产生 ICMP（属于 IPv4）+ ARP
```

### 3.6 回到 VPP CLI 查看计数增长

```
vpp# show packet-counter
```

```
Packet Counter Statistics:
  IPv4     4      ← ping 的 ICMP 包
  IPv6     0
  ARP      1      ← ping 触发的 ARP 解析
  Other    0
  -----------------------------
  Total    5
```

IPv4 和 ARP 计数应明显增长。

### 3.7 自动化模式（可选）

不想手动敲 CLI，用后台模式一键建好环境：

```bash
sudo ./run.sh --bg        # 后台启动，自动建 tap0 + enable + 提示下一步
vppctl show packet-counter
ping 10.0.0.1
vppctl show packet-counter   # 计数增长
```

---

## 四、排错

| 现象 | 原因与排查 |
|------|-----------|
| **`show packet-counter` 全是 0** | ① 忘了 `packet-counter enable <ifc>`（最常见）；② 发的包没从被监听的接口进来（见下条） |
| **enable 了计数还是 0** | **确认包确实从 tap0 进入**。检查主机路由：`ip route get 10.0.0.1`，看下一跳是不是 tap0，而不是走了别的网卡或默认路由 |
| 插件没被加载 | 检查 `packet_counter_plugin.so` 路径是否正确注入 startup.conf；看 VPP 启动日志有无 `Loaded plugin` |
| 编译报错找不到头文件 | VPP 头文件未安装。Ubuntu 装 `vpp-dev`；其他发行版源码编译后用 `-I` 指向 include 目录 |
| `packet-counter enable` 报错 | 接口名写错。先用 `show interface` 确认名字（VPP 25.x 是 `tap0`，旧版 `tap-0`；也可能是 `GigabitEthernet0/0/0`） |
| 启动报 socket 占用 | 上次 VPP 没干净退出。`sudo rm -f /run/vpp/cli.sock` 或 `pkill vpp` |

---

## 五、对比表

| 概念 | 内核网络栈 | F-Stack | VPP（本插件） |
|------|-----------|---------|--------------|
| 处理单位 | 逐包（软中断） | 逐包（轮询） | **矢量**（一批一批） |
| 统计载体 | `/proc/net/snmp` 等 | 自定义 | **per-thread vec + CLI 聚合** |
| "插入"处理链 | netfilter/ebtables 钩子 | 无（单一栈） | **feature arc** |
| 启用方式 | `iptables -A` | 编译进二进制 | **feature enable per-interface** |
| 性能关注点 | 中断/锁 | 协议栈开销 | I-cache（矢量优势） |

---

## 六、练习（渐进式）

1. **基础**：增加 MPLS（`ETHERNET_TYPE_MPLS`）的分类与计数。重新编译，发包验证。

2. **多核**：把 startup.conf 的 cpu 段加上 `corelist-workers 1`，用两线程。用 `show packet-counter` 看聚合计数，思考：为什么 CLI 求和时遍历所有线程槽？（提示：per-thread 无锁写）

3. **优化**：把内层单包循环改成 **4x 展开（quad loop）**，加上对下一个包的 `vlib_prefetch_buffer_header` 预取。对照 VPP 自带插件（如 mactime/node.c）的 dual/quad 结构。思考：预取如何掩盖内存延迟？

4. **扩展**：让 `show packet-counter` 额外显示每个协议的**字节数**（不只是包数）。需要在计数结构里加 bytes 字段，并在 node 里累加 `vlib_buffer_length_in_chain`。

5. **思考**：为什么我们刻意不用 error counter 做正常流量统计？如果下一阶段要做"丢弃某些包"的功能，error counter 和我们的计数各应承担什么角色？

---

## 七、验收清单

对照 [PLAN.md](../PLAN.md) 第八章，本模块应满足：

- [ ] VPP 能启动并加载自定义插件
- [ ] Plugin node 成功注册到 packet processing graph
- [ ] 通过 tap 发包能触发 node 处理（计数增长）
- [ ] CLI `show packet-counter` 正确显示统计
- [ ] 至少 IPv4/ARP 两种协议计数正确
- [ ] 本教学文档 + 模块 0 文档完成

---

## 八、下一步

完成本模块后，你已掌握 VPP 插件开发的骨架：plugin 注册、node 注册、矢量处理、feature arc。

下一阶段（Packet Rewrite）将引入"**修改包头**"——做 TTL 递减 + checksum 重算，并接触 VPP 的 **bihash**（高性能哈希表）做查表转发。每次只加一个新概念。
