# 模块 7：多核并行（Worker Thread 模型）

## 目标

理解 VPP 的**多核并行**模型——为什么 VPP 能做到千万级 PPS。

前面所有模块都用单线程（`main-core 0`）运行。本模块开启多 worker thread，观察：
1. 包如何被**多核并行处理**（每核一个 worker thread）
2. per-thread 计数如何保持**独立性**（无锁无竞争）
3. VPP 的**RSS（Receive Side Scaling）**如何把包分发到不同核

> 前置：完成模块 01-03（理解 per-thread 计数 + node 处理）。

---

## 一、VPP 的线程模型

### 1.1 单线程 vs 多线程

```mermaid
graph TB
    subgraph 单线程
        NIC1["网卡"] --> M["main thread<br/>(core 0)<br/>所有包串行处理"]
    end
    subgraph 多线程
        NIC2["网卡"] -->|"RSS 分发"| W0["worker 0 (core 1)"]
        NIC2 --> W1["worker 1 (core 2)"]
        NIC2 --> W2["worker 2 (core 3)"]
    end
```

| | 单线程 | 多线程 |
|---|---|---|
| 处理能力 | 1 核的 PPS | N 核 × PPS |
| 计数竞争 | 无 | **per-thread 独立（无锁）** |
| 配置 | `main-core 0` | `main-core 0` + `corelist-workers 1-3` |
| 复杂度 | 简单 | 需理解 RSS + per-thread 数据隔离 |

### 1.2 为什么 per-thread 计数无锁

每个 worker thread 有自己的 `vlib_main_t` 实例。我们的计数结构用 `vm->thread_index` 索引：

```c
// node.c 里的计数自增
u32 thread_index = vm->thread_index;
pcm->counters[thread_index].packets[proto]++;
```

worker 0 只写 `counters[1]`，worker 1 只写 `counters[2]`。**不同核写不同内存地址，CPU cache line 不冲突，无需原子操作或自旋锁**。

这是 VPP 高性能的核心设计之一——**避免共享可写数据**。

---

## 二、实验：开启多核

### 2.1 startup.conf 配置

```
cpu {
  main-core 0          # 主线程（管理 + CLI）
  corelist-workers 1   # 1 个 worker（core 1）
}
```

> 容器里只有 1 个 CPU 核可用（`--cpus=1`），多核实验需要至少 2 核。测试时用 `docker run --cpus=2` 或在物理机上跑。

### 2.2 验证线程

```
vpp# show threads
0                  0        main thread  vpp_main  0
1                  1      vpp_wk_0      vpp_wk_0  1
```

### 2.3 实测验证（e2e 通过 ✅）

用 netns + veth 拓扑，容器分配 2 核（`--cpus=2`），开启 1 worker：

**线程列表**（`show threads`）：
```
ID     Name          Type        lcore  Core
0      vpp_main                  0      0
1      vpp_wk_0      workers     1      4
```

**发包后计数**（5 个 ping 经 VPP worker thread）：
```
Packet Counter Statistics:
  IPv4     5
  IPv6     2
  ARP      2
  Other    0
  Total    9
```

**Node 处理统计**（`show run`）：
```
packet-counter    active    9 vectors    4.91e3 clocks
```

关键结论：2 个线程在不同 core 上运行，包由 worker 处理，计数通过 `vm->thread_index` 索引无锁写。
在多核下，可以修改 CLI 显示 per-thread 明细（练习题），看到包分布在不同线程。

---

## 三、多核并行的性能原理

### 3.1 RSS（Receive Side Scaling）

网卡硬件根据包头的哈希（src_ip + dst_ip + src_port + dst_port）决定把包发给哪个 CPU 核。同一条流的包总到同一核（保序），不同流并行分布到多核。

```
流A（src=10.0.1.2:80 → dst=10.0.2.2:443）→ hash=0x3F → core 1
流B（src=10.0.1.3:80 → dst=10.0.2.2:443）→ hash=0x7A → core 2
```

### 3.2 矢量处理 + 多核叠加

| 优化 | 效果 |
|------|------|
| 矢量处理（模块 00） | I-cache 热点，单核 PPS 提升 |
| per-thread 无锁计数 | 多核并行，线性扩展 |
| RSS 流分发 | 同一流保序，不同流并行 |
| cache line 隔离 | 核间无 cache 争用（false sharing） |

三者叠加 = VPP 的千万级 PPS 能力。

### 3.3 false sharing 反例

如果计数结构设计为：
```c
// ❌ 错误设计：所有线程写同一结构
typedef struct {
  u64 ipv4;  // worker 0 写
  u64 ipv6;  // worker 1 写
} bad_counter_t;
```

`ipv4` 和 `ipv6` 在同一 cache line（64字节），两个核写同一 cache line 导致 **cache line ping-pong**——性能急剧下降。

VPP 的设计用 per-thread vec 避免了这个问题：
```c
// ✅ 正确设计：per-thread 独立 cache line
pcm->counters[thread_index].packets[proto]++;
```

---

## 四、实验步骤

### 4.1 容器内多核测试

```bash
# 启动容器时分配 2 核
docker run --rm --privileged --cpus=2 ...

# startup.conf
cat > /tmp/s.conf <<EOF
unix { cli-listen /tmp/cli.sock nodaemon }
cpu { main-core 0 corelist-workers 1 }
plugins { plugin dpdk_plugin.so { disable } }
EOF
```

### 4.2 验证

```
vpp# show threads           # 应看到 main + 1 worker
vpp# packet-counter enable <ifc>
# 发包
vpp# show packet-counter    # 计数增长（来自 worker thread）
```

### 4.3 对比单核 vs 多核

```bash
# 单核基线（模块 05 已测）
iperf3 -u -b 1000M -t 3   # ~972 Mbps

# 双核
iperf3 -u -b 2000M -t 3   # 吞吐应接近翻倍
```

---

## 五、练习

1. **基础**：开启 1 worker，`show threads` 确认多核运行，发包后看计数。

2. **per-thread 明细**：修改 `show packet-counter` CLI，增加 `detail` 选项显示每个 thread 的独立计数。

3. **多流测试**：用 `iperf3 -P 4`（4 并行流）打流量，观察包是否分布在多核。

4. **false sharing 实验**：故意把计数结构改成共享 cache line，对比吞吐下降幅度。

5. **思考**：RSS 保证"同一流到同一核"。如果 NAT 改变了 src_port，回包的 RSS hash 会变吗？NAT + 多核如何保证会话一致性？（提示：bihash 无锁读 + per-session 无状态性）

---

## 六、与内核网络栈/F-Stack 的对比

| | 内核网络栈 | F-Stack | VPP 多核 |
|---|---|---|---|
| 并行模型 | softirq 多核 | 每 worker 独立进程 | **worker thread 共享进程** |
| 锁 | RCU + 自旋锁 | 无（进程隔离） | **无锁（per-thread 数据）** |
| 流分发 | RPS/RFS | 每个 worker 绑核 | **RSS 硬件分发** |
| 数据隔离 | 内核命名空间 | 进程地址空间 | **thread_index 索引** |

VPP 的优势：多核并行但共享同一进程地址空间——bihash 等数据结构可被所有 worker 直接读（无锁），写用 per-thread 隔离。

---

## 七、总结

VPP 的性能来自三层叠加：

```
矢量处理（I-cache 热点）
    × per-thread 无锁（多核线性扩展）
        × RSS 硬件流分发（保序 + 并行）
            = 千万级 PPS
```

理解了这三个层面，你就理解了 VPP 为什么快——不是某一个优化，而是**从硬件到软件全栈优化**的协同设计。
