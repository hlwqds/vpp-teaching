# 模块 0：VPP 矢量处理原理

## 目标

理解 VPP（Vector Packet Processor）的**矢量处理**（vector processing）模型，以及它为什么快。本模块不写代码，只建立心智模型——后面 Packet Counter 的每一段代码都要回到这些概念。

读完本模块你应能回答：
1. 矢量处理和传统逐包处理（scalar processing）有什么本质区别？
2. VPP 的 graph node（图节点）是什么？feature arc（特性弧）又是什么？
3. 为什么 VPP 单核能做到百万级 PPS？

---

## 一、VPP 是什么

VPP（FD.io Vector Packet Processor）是 Cisco 开源、FD.io 维护的**用户态数据面包处理框架**。

定位：在用户态（user-space）写**网络功能**——转发、NAT、负载均衡、防火墙……而不是写应用（那是 F-Stack 这类用户态协议栈的领域）。

| | F-Stack（已学） | VPP（本项目） |
|---|---|---|
| 学什么 | 用户态**协议栈** | 用户态**数据面** |
| API 模式 | `ff_read/ff_write`（仿 POSIX） | `vlib_node_register`（Graph node） |
| 核心概念 | kernel bypass、epoll | **矢量处理**、graph node、plugin |
| 典型产出 | HTTP server | Packet counter → L3 forwarder |

两个项目互补，合起来覆盖"用户态高性能网络"的两条主线。

---

## 二、核心创新：矢量处理

```mermaid
graph LR
    subgraph 逐包处理
        P1["包1"] --> C1["分类"] --> R1["路由"] --> F1["转发"]
        P2["包2"] --> C2["分类"] --> R2["路由"] --> F2["转发"]
        P3["包3"] --> C3["分类"] --> R3["路由"] --> F3["转发"]
    end
```

```mermaid
graph LR
    subgraph 矢量处理
        V["[包1,包2,包3]"] --> N1["分类 node"] --> N2["路由 node"] --> N3["转发 node"]
    end
```

> 矢量处理把一批包一起过同一个 node——I-cache 命中率远高于逐包跳转。
### 2.1 传统逐包处理（scalar / run-to-completion per packet）

传统网络栈处理一个包，要完整走完所有阶段才处理下一个：

```
包1 → [分类] → [路由] → [转发] → [统计]
包2 → [分类] → [路由] → [转发] → [统计]
包3 → [分类] → [路由] → [转发] → [统计]
```

问题：每个阶段切换时，CPU 的指令缓存（I-cache）都要重新加载该阶段的代码。包与包之间反复在"分类代码、路由代码、转发代码"间跳来跳去，I-cache 命中率低。

### 2.2 VPP 矢量处理（vector processing）

VPP 把**一批包**（一个 vector，通常 256 个）攒起来，一起过同一个 node，再一起进下一个 node：

```
[包1, 包2, 包3] → [分类node] → [包1', 包2', 包3'] → [路由node] → ... → [转发node]
```

一次过一批，带来三个性能优势：

| 优势 | 原理 |
|------|------|
| **I-cache 热点** | 同一个 node 的代码连续执行几百次，指令缓存命中率高 |
| **D-cache 预取** | 处理包 N 时，预取（prefetch）包 N+1 的包头数据，掩盖内存延迟 |
| **流水线天然交错** | 不同 node 的计算在时间轴上交错，类似 CPU 流水线 |

性能结果：VPP 单核可达 **百万级 PPS**（packets per second），物理网卡上甚至千万级。

> **类比**：逐包处理像一个人逐个办手续——办完一个人的所有流程再办下一个；矢量处理像流水线——先把一批人的第一道手续全办了，再全办第二道。流水线的总吞吐高得多。

---

## 三、Graph Node（图节点）

VPP 把数据面包处理组织成一张**有向图**（directed graph）。图的每个节点是一个 **node**，实现一段处理逻辑。

### 3.1 node 的基本形态

一个 node 接收一批 buffer（包的封装），处理它们，然后把每个包**交给下一个 node**：

```
        ┌─────────────┐
包 ───▶ │  node A     │ ──┼──▶ node B
        │ (分类计数)   │ ──┴──▶ node C   (一个包根据结果选一条路)
        └─────────────┘
```

关键：node 之间不共享上下文，靠把结果编码进 buffer 的元数据（如 `next_index`）来通信。

### 3.2 node 的 process 函数（矢量处理函数）

每个 node 的核心是一个 **process 函数**，签名固定（现代 VPP）：

```c
VLIB_NODE_FN(my_node)
(vlib_main_t *vm, vlib_node_runtime_t *node, vlib_frame_t *frame)
{
    u32 n_left_from, *from, *to_next;
    ...
    while (n_left_from > 0) {
        vlib_get_next_frame(vm, node, next_index, to_next, n_left_to_next);
        while (n_left_from > 0 && n_left_to_next > 0) {
            // 处理单个包，决定它去哪个 next node
            ...
        }
        vlib_put_next_frame(vm, node, next_index, n_left_to_next);
    }
    return frame->n_vectors;
}
```

这就是矢量处理的代码体现：`frame` 里是一**整批**包（`from` 数组），循环逐个处理。性能全靠这个结构——I-cache 热点就来自这段循环连续执行几百次。

> ⚠️ **注意**：`frame` 里的元素不是包数据本身，而是 **buffer index**（`u32`），通过 `vlib_get_buffer(vm, bi)` 拿到真正的包。

### 3.3 node 的四要素

注册一个 node 要定四样东西：

```c
VLIB_REGISTER_NODE(my_node) = {
    .name = "my-node",                    // 图里的节点名
    .vector_size = sizeof(u32),            // 每个元素的大小（buffer index）
    .next_nodes = {                        // 这个节点的"出口"
        [MY_NEXT_A] = "node-a",
        [MY_NEXT_B] = "node-b",
    },
};
```

---

## 四、Feature Arc（特性弧）

### 4.1 问题：node 怎么"插入"到现成的处理图里？

VPP 有大量内置 node（ethernet-input、ip4-input、interface-output……）。你的插件想"在某个位置插一脚"，但又不想硬连到固定 node 上（那样插件之间会互相打架）。

### 4.2 解法：feature arc

**Feature arc**（特性弧）是一条**逻辑处理链**，定义了一组 node 的执行顺序。你在 arc 上声明"我的 node 要在某个 node 之前/之后运行"，VPP 据此排好序：

```c
VNET_FEATURE_INIT(my_feature, static) = {
    .arc_name = "device-input",                   // 挂到哪条 arc
    .node_name = "my-node",                        // 我的 node
    .runs_before = VNET_FEATURES("ethernet-input"), // 排在它之前
};
```

- `arc_name = "device-input"`：device-input arc 处理网卡刚收到的包，终点是 ethernet-input（以太网层解析）。
- `runs_before = VNET_FEATURES("ethernet-input")`：保证我们在 ethernet-input 之前运行——这时还能看到原始以太帧的 ethertype。

> **关键认知**：注册 feature 只是声明"位置"，**不等于开始收包**。还必须在接口上 **enable** 该 feature，包才会流过你的 node。这是 Packet Counter 实验的核心动作之一。

---

## 五、Plugin（插件）

VPP 的网络功能以 **plugin**（插件，编译成 `.so`）形式组织。一个插件通常包含：

| 文件 | 职责 |
|------|------|
| `xxx.c` | 插件 main、init、二进制 API |
| `node.c` | 数据面 graph node（矢量处理函数） |
| `cli.c`（可选） | CLI 命令 |
| `xxx.h` | 数据结构与声明 |

插件靠两个宏被 VPP 发现和加载：

```c
// 告诉 VPP "我是个插件"（VPP 靠 dlsym 找这个符号）
VLIB_PLUGIN_REGISTER() = {
    .version = VPP_BUILD_VER,
    .description = "我的插件",
};

// 初始化函数，VPP 启动早期运行
VLIB_INIT_FUNCTION(my_init);
```

### 两种编译路线

| 路线 | 说明 | 适合 |
|------|------|------|
| **树内（in-tree）** | 把插件放进 VPP 源码 `src/plugins/`，随 VPP 一起用 `add_vpp_plugin` 编译 | 深入理解、生产 |
| **树外（out-of-tree）** | 独立目录，用 `vpp-dev` 提供的头文件编译成 `.so`，VPP 运行时加载 | 教学、快速迭代 |

本项目用 **out-of-tree**，让仓库自包含、不依赖整个 VPP 源码树。

---

## 六、VPP 安装

VPP 的安装方式因发行版而异。本机（Fedora）官方无 RPM 包，推荐两种途径：

### 方式 A：Ubuntu/Debian 官方 deb（最省事）

```bash
sudo apt update
sudo apt install -y curl
curl -s https://packagecloud.io/install/repositories/fdio/release/script.deb.sh | sudo bash
sudo apt install -y vpp vpp-dev vpp-plugin-core
```

- `vpp`：运行时
- `vpp-dev`：头文件（out-of-tree 编译必需，装在 `/usr/include/vpp`）
- `vpp-plugin-core`：核心插件

### 方式 B：源码编译（通用，Fedora 必经之路）

```bash
git clone https://github.com/FDio/vpp.git
cd vpp
make install-dep      # 安装依赖
make build-release    # 编译
# 可执行文件在 build-root/install-vpp-native/vpp/bin/vpp
# 头文件在 build-root/install-vpp-native/vpp/include/vpp
# out-of-tree 编译时把 -I 指向这个 include 目录
```

> Fedora 用户：`make install-dep` 会用 `dnf` 安装依赖，通常能成功。注意 VPP 默认带 DPDK，需要 OpenSSL 等开发库。

### 验证安装

```bash
vpp --version
# 应输出版本号，如 v25.06-rc0...

ls /usr/include/vpp/vlib/vlib.h   # out-of-tree 编译需要（方式 A）
# 或源码编译后在 build-root/.../include/vpp/vlib/vlib.h
```

---

## 七、与内核网络栈/F-Stack 的对照

| 概念 | 内核网络栈 | F-Stack | VPP |
|------|-----------|---------|-----|
| 处理模型 | 逐包（软中断） | 逐包（轮询 DPDK） | **矢量**（一批一批） |
| 抽象单位 | 协议栈层（socket） | ff_* API | **graph node** |
| 功能组织 | 内核模块 | 单一库 | **plugin**（.so） |
| 性能瓶颈 | 中断/拷贝/锁 | 协议栈开销 | I-cache（矢量优化目标） |

---

## 八、下一步

建立心智模型后，进入 [模块 1：Packet Counter](./01-packet-counter.md)，亲手写一个 graph node，统计经过的每种协议的包数。这是"只读不改"的最安全起点，直击 node 注册、矢量处理、feature enable 三个核心概念。
