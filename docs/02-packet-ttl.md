# 模块 2：Packet TTL（第一次改包头）

## 目标

写一个 VPP plugin，挂在 ip4-unicast feature arc 上，对每个 IPv4 单播包做：

1. **TTL 递减**（模拟路由器转发，`ip4->ttl--`）
2. **IP 头校验和增量重算**（TTL 改了，checksum 必须跟着改）
3. **TTL 即将归零则丢弃** + 计数

为什么这是第二阶段：
- 第一阶段（Packet Counter）是"只读"——不改包，最安全。
- 本阶段引入**"改包头"**——VPP 数据面包处理的第二个核心能力。
- 同时引入 **error counter**（过期丢弃）和 **feature arc 透传**（`vnet_feature_next`）两个新概念。
- 每个阶段只加一个新概念，这里聚焦"改包"，不混入查表/转发。

> 前置：先读 [模块 0](./00-vpp-overview.md)（矢量处理原理）和 [模块 1](./01-packet-counter.md)（node 注册、feature arc 基础）。

---

## 一、设计总览

### 1.1 与第一阶段的关键差异

| | 第一阶段 Packet Counter | 第二阶段 Packet TTL |
|---|---|---|
| 处理性质 | **只读**（计数） | **改包**（TTL + checksum） |
| feature arc | `device-input`（ethernet-input 之前） | `ip4-unicast`（IP 头解析之后） |
| 正常包 next | 固定 `ethernet-input` | `vnet_feature_next`（arc 透传） |
| error counter | 不用（正常包不该算 error） | **用了**（过期包是真正的异常） |
| 丢弃路径 | 无 | 有（TTL≤1 → error-drop） |

### 1.2 工作位置

```mermaid
graph TD
    A["IPv4 单播包"] --> B["packet-ttl node<br/>TTL-- + checksum 更新"]
    B -->|"TTL > 1 (正常)"| C["vnet_feature_next<br/>→ ip4-unicast arc 透传"]
    C --> D["ip4-lookup → 转发"]
    B -->|"TTL ≤ 1 (过期)"| E["error-drop<br/>(expired 计数)"]
```
```
IPv4 单播包
   │
   ▼
┌──────────────────┐
│ ip4-unicast arc  │ ──▶ [其他 feature...] ──▶ ip4-lookup ──▶ 转发
└──────────────────┘            ▲
        │                       │ 正常包透传
        ▼                  vnet_feature_next
┌──────────────────┐
│ packet-ttl node  │
│ TTL-- + checksum │
│                  │
│ TTL≤1? ──────────┼──▶ error-drop (expired 计数)
└──────────────────┘
```

为什么从 `device-input` 换到 `ip4-unicast` arc：
- `device-input` arc 的包还是原始以太帧（ethernet-input 之前），`current_data` 指向以太网帧头。
- TTL 是 **IPv4 头字段**，必须等 IP 头解析出来后才能读写。
- `ip4-unicast` arc 的包 `current_data` 已指向 IP 头，可以直接当 `ip4_header_t` 读。

### 1.3 文件结构

```
examples/02-packet-ttl/
├── packet_ttl.h       # 数据结构与声明
├── packet_ttl.c       # 插件 main：全局实例 + VLIB_PLUGIN_REGISTER + init
├── node.c             # 数据面 node：TTL 递减 + checksum + feature arc
├── cli.c              # CLI：show packet-ttl / packet-ttl enable|disable
├── CMakeLists.txt     # in-tree 编译
├── Makefile           # out-of-tree 编译（需完整 VPP 源码头文件）
├── startup.conf       # VPP 启动配置
└── run.sh             # 启动脚本
```

---

## 二、核心概念详解

### 2.1 TTL 递减的正确顺序

```c
always_inline int
packet_ttl_process_one (ip4_header_t *ip4)
{
  u8 old_ttl = ip4->ttl;
  if (PREDICT_FALSE (old_ttl <= 1))
    return 1;  /* expired：不递减，直接丢弃 */

  u8 new_ttl = old_ttl - 1;
  /* ... checksum 更新 ... */
  ip4->ttl = new_ttl;
  return 0;
}
```

**关键：先检查再递减。**

| 错误写法 | 正确写法 |
|---------|---------|
| `ip4->ttl--; if (ttl == 0) drop;` | `if (ttl <= 1) drop; else ttl--;` |
| TTL=0 递减后变成 255（u8 回绕） | TTL=1 直接丢弃，永远不会出现回绕 |

RFC 规定路由器收到 TTL=1 的包且要转发时，不递减，直接丢弃 + 发 ICMP Time Exceeded。我们的 `old_ttl <= 1` 对应这个语义。

### 2.2 IP 头校验和增量更新（RFC 1624）

TTL 改了，IP 头校验和必须更新。不需要重算整个校验和——用**增量公式**只改受影响的部分：

```
HC' = HC - ~m + m'    （m = 旧 TTL 值, m' = 新 TTL 值）
```

VPP 提供了 `ip_csum_update` 宏自动处理补码运算：

```c
ip_csum_t sum = ip4->checksum;
sum = ip_csum_update (sum, old_ttl, new_ttl, ip4_header_t, ttl);
ip4->checksum = ip_csum_fold (sum);
ip4->ttl = new_ttl;
```

这和 VPP 内核修改 ECN/DSCP 字段时的写法完全一致（见 `ip4_header_set_ecn_w_chksum`）。

> **为什么用增量而不是重算？** 增量只涉及改动的字段（1 字节），重算要遍历整个 20 字节 IP 头。在百万 PPS 下，这个差别累积起来很可观。

### 2.3 Feature Arc 透传：vnet_feature_next

这是第二阶段最重要的新概念。

第一阶段的 node 只有一个 next（ethernet-input），所有包走同一条路。但 feature arc 上的 node 不能这样——它需要把"正常包"传给 **arc 上的下一个 feature**，而不是自己硬连到某个固定 node。

```c
if (expired)
  next0 = PACKET_TTL_NEXT_DROP;     /* 过期：走丢弃 node */
else
  vnet_feature_next (&next0, b0);   /* 正常：让 arc 选下一个 feature */
```

`vnet_feature_next` 读取 buffer 里记录的 feature arc 状态，返回当前应该去的下一个 feature node。这样你的 node 就"透明地"嵌在 arc 中——改完包后，后续处理（路由查表、ACL、NAT……）不受影响。

> ⚠️ **常见 crash 原因**：如果不调用 `vnet_feature_next` 而是自己设 `next0 = ~0`，会导致 next frame 数组越界 → SIGSEGV。这是本阶段 e2e 实测中发现的第一个真实 bug。

### 2.4 Error Counter（本阶段开始使用）

```c
VLIB_REGISTER_NODE (packet_ttl_node) = {
  ...
  .n_errors = PACKET_TTL_N_ERROR,
  .error_strings = packet_ttl_error_strings,
};
```

```c
b0->error = node->errors[PACKET_TTL_ERROR_EXPIRED];
```

第一阶段刻意不用 error counter（正常通过的包不算 error）。本阶段的"过期丢弃"是真正的异常，error counter 语义正确。同时 `show errors` 命令也能看到我们的计数。

---

## 三、代码导读

### 3.1 node 处理函数（node.c 核心）

```c
static uword
packet_ttl_node_fn (vlib_main_t *vm, vlib_node_runtime_t *node,
                    vlib_frame_t *frame)
{
  ...
  while (n_left_from > 0) {
    vlib_get_next_frame (vm, node, next_index, to_next, n_left_to_next);
    while (n_left_from > 0 && n_left_to_next > 0) {
      ...
      ip4 = (ip4_header_t *) vlib_buffer_get_current (b0);

      /* 纯函数：检查 TTL + 递减 + checksum */
      int expired = packet_ttl_process_one (ip4);

      /* 决定去向 */
      if (expired) {
        next0 = PACKET_TTL_NEXT_DROP;
        b0->error = node->errors[PACKET_TTL_ERROR_EXPIRED];
      } else {
        vnet_feature_next (&next0, b0);  /* arc 透传 */
      }

      vlib_validate_buffer_enqueue_x1 (..., next0);
    }
    vlib_put_next_frame (vm, node, next_index, n_left_to_next);
  }
  ...
}
```

与第一阶段的对比：

| 代码 | 第一阶段 | 第二阶段 |
|------|---------|---------|
| `vlib_buffer_get_current` | 读以太网帧头 | 读 IP 头（arc 位置不同） |
| `next0` 来源 | 固定值 | `vnet_feature_next`（per-packet） |
| 包修改 | 无 | `ip4->ttl--` + checksum |
| error counter | 无 | `b0->error = node->errors[...]` |

### 3.2 feature arc 注册

```c
VNET_FEATURE_INIT (packet_ttl, static) = {
  .arc_name = "ip4-unicast",                     /* 换了 arc */
  .node_name = "packet-ttl",
  .runs_before = VNET_FEATURES ("ip4-lookup"),   /* 在路由查表之前 */
};
```

---

## 四、实验：从零跑通

### 4.1 编译并启动 VPP

```bash
cd examples/02-packet-ttl
sudo ./run.sh              # 前台交互模式
```

启动后应看到插件被加载（与第一阶段共存）：

```
packet_ttl_plugin.so   Packet TTL decrement (VPP teaching project - stage 2)
```

### 4.2 创建接口 + enable

```
vpp# create tap id 0
vpp# set interface ip address tap0 10.0.0.1/24
vpp# set interface state tap0 up
vpp# packet-ttl enable tap0          # 在 ip4-unicast arc 启用 TTL 递减
```

### 4.3 初始计数

```
vpp# show packet-ttl
Packet TTL Statistics:
  processed (TTL--)    0
  expired (dropped)    0
  -----------------------------
  Total                0
```

### 4.4 发包观察

```bash
# 另一终端
ip addr add 10.0.0.2/24 dev tap0
ip link set tap0 up
ping -c 5 10.0.0.1
```

ping 的 TTL=64，递减后 = 63，仍 > 0，所以正常转发：

```
vpp# show packet-ttl
Packet TTL Statistics:
  processed (TTL--)    5      ← 5 个 ICMP 包，TTL 各减 1
  expired (dropped)    0      ← 没有 TTL 过期的包
  -----------------------------
  Total                5
```

### 4.5 观察过期丢弃

ping 的 TTL 远大于 1，不会触发过期。要观察 expired，需要发 TTL=1 的包：

```bash
# 另一终端：发 TTL=1 的包
ping -c 3 -t 1 10.0.0.1        # -t 1 设置 TTL=1
```

这些包的 TTL=1（<=1），会被丢弃：

```
vpp# show packet-ttl
Packet TTL Statistics:
  processed (TTL--)    5
  expired (dropped)    3      ← 3 个 TTL=1 的包被丢弃
  -----------------------------
  Total                8
```

同时 `show errors` 也会显示：

```
vpp# show errors
...
packet-ttl             TTL expired              3
```

---

## 五、对比表

| 概念 | 第一阶段 Counter | 第二阶段 TTL | 后续阶段（NAT） |
|------|-----------------|-------------|----------------|
| 处理性质 | 只读 | 改头字段 | 改地址 + 端口 |
| feature arc | device-input | **ip4-unicast** | ip4-output / ip4-unicast |
| 包透传方式 | 固定 next | **vnet_feature_next** | vnet_feature_next |
| checksum | 不涉及 | **增量更新** | 增量更新（IP + L4） |
| error counter | 不用 | **过期丢弃** | 多种异常 |
| 状态表 | 无 | 无（无状态） | **bihash 会话表** |

---

## 六、排错

| 现象 | 原因与排查 |
|------|-----------|
| **VPP crash（SIGSEGV in vlib_next_frame）** | 正常包路径没调 `vnet_feature_next`，用了非法 next index（如 `~0`）。确保正常路径调用 `vnet_feature_next(&next0, b0)` |
| **`show packet-ttl` 全是 0** | ① 忘了 `packet-ttl enable <ifc>`；② 发的不是 IPv4 单播包（ip4-unicast arc 只处理单播 IPv4） |
| **processed 不增长但 expired 增长** | 发的包 TTL 太低（=1），全被丢弃了。用正常 ping（TTL=64）观察 processed |
| **ping 不通** | 如果 enable 后 ping 不通，检查是否所有包都被判 expired（TTL 判断逻辑 bug）。正常 TTL=64 的包不应过期 |
| TTL 递减后变成 255 | 经典回绕 bug：先递减后检查。必须先检查 `old_ttl <= 1` 再递减 |

---

## 七、练习

1. **基础**：在 trace 输出里额外显示源/目的 IP 地址（`format_ip4_address`）。

2. **TTL 阈值**：增加一个 CLI 命令 `packet-ttl set-threshold <N>`，只有 TTL ≤ N 的包才被处理（默认 N=255 处理所有包）。思考：这个配置存在哪里？（提示：main 结构加字段）

3. **ICMP Time Exceeded**：TTL 过期时，不只是丢弃，而是构造一个 ICMP Time Exceeded 包发回源地址。这需要：构造新 buffer + 填 ICMP 头 + 发到 interface-output。（这是第三阶段的工作量）

4. **优化**：把内层循环改成 4x 展开（quad loop），对下一个包做 `vlib_prefetch_buffer_header` 预取。

5. **思考**：为什么 feature arc 上的正常包必须用 `vnet_feature_next` 而不能固定连到 `ip4-lookup`？（提示：arc 上可能还有其他 feature，如 ACL、NAT，跳过它们会破坏处理链）

---

## 八、e2e 实测发现的真实 Bug

本阶段开发中通过 e2e 实测发现并修复了以下问题（已写入代码）：

| Bug | 根因 | 修复 |
|-----|------|------|
| VPP SIGSEGV crash | 正常包路径用 `next0 = ~0`（非法 next index），导致 next frame 数组越界 | 改用 `vnet_feature_next(&next0, b0)` 让 feature arc 选下一个 feature |
| 死函数编译警告 | 重构计数逻辑后 `packet_ttl_bump` 未被调用 | 删除死函数 |
| 计数 u64 下溢 | `stats[0] - 1` 当 stats[0]=0 时下溢成巨数 | 改为直接 `+= stats[0]` |

---

## 九、下一步

完成本模块后，你已掌握：
- 改包头（TTL + checksum）
- feature arc 透传（`vnet_feature_next`）
- error counter + 丢弃路径

下一阶段（Flow Table）将引入**有状态处理**——用 VPP 的 **bihash**（高性能哈希表）记录五元组会话，做超时清理。这是 NAT/负载均衡的基础。
