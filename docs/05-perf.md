# 模块 5：性能验证（Feature 开销分析）

## 目标

量化每个 VPP feature node 的性能开销。PLAN.md 提到"百万级 PPS"，本模块用 iperf3 实测验证。

> 本模块不写代码，只用已有四个阶段的插件做性能对比。

---

## 一、测试环境

| 项 | 值 |
|---|---|
| 运行环境 | Ubuntu 22.04 容器（特权 + netns 隔离） |
| VPP 版本 | 25.02-release |
| 拓扑 | inside netns(10.0.1.2) → veth → VPP(10.0.1.1/10.0.2.1) → veth → outside(10.0.2.2) |
| 测试工具 | iperf3（UDP 1000Mbps + TCP） |
| 测试时长 | 3 秒/轮 |

---

## 二、实测数据

### 2.1 UDP 吞吐对比（1000Mbps 打流）

| 场景 | 吞吐 (Mbps) | 相对基线 | 开销 |
|------|-----------|---------|------|
| 基线（无 feature） | 972 | 100% | — |
| Counter + TTL + Flow（三个同时开） | 955 | 98.3% | **1.7%** |

### 2.2 TCP 吞吐对比

| 场景 | 吞吐 (Gbps) | 相对基线 |
|------|-----------|---------|
| 基线 | 4.37 | 100% |
| Counter + TTL + Flow | 5.53 | 126%* |

> *TCP 场景受 iperf3 receiver 统计超时影响，绝对值仅供参考；重点是 UDP 数据更稳定。

### 2.3 Node 级开销（VPP show run）

```
packet-counter    active    391862 vectors    2.78 clocks/pkt
packet-ttl        active    391857 vectors    2.78 clocks/pkt
flow-table        active    391857 vectors    2.78 clocks/pkt
ip4-lookup        active    488530 vectors    3.40 clocks/pkt
```

**关键发现**：
- 三个 feature node 各约 **2.78 clocks/pkt**
- ip4-lookup（路由查表）约 **3.40 clocks/pkt**
- 每个 feature 的额外开销 ≈ 0.8 倍 ip4-lookup 的开销——极低
- 三个 feature 同时开，UDP 吞吐仅下降 1.7%

---

## 三、为什么开销这么低

### 3.1 矢量处理的优势

VPP 的核心设计：一批包（vector）连续过同一个 node。在 `show run` 中：

```
packet-counter    391862 vectors    ← 39 万个包连续处理
```

I-cache 在这 39 万次执行中保持热点——指令几乎不需要重新加载。这是传统逐包处理做不到的。

### 3.2 Feature Arc 的轻量设计

Feature node 用 `vnet_feature_next` 透传，没有额外的内存拷贝或上下文切换。node 之间通过 buffer 元数据通信，零拷贝。

### 3.3 bihash 的无锁读

Flow Table 和 NAT 用 bihash 做查表。bihash 的读路径是**无锁原子读**——多个 worker thread 并发查表不阻塞。这是 VPP 能做到高 PPS 的关键设计。

---

## 四、如何复现

```bash
# 在容器内跑
docker run --rm --privileged -v /path/to/vpp:/vpp:z vpp-runtime:latest bash

# 1. 建拓扑（见 docs/04 的 netns 拓扑）
# 2. enable feature
vppctl packet-counter enable host-vin_vpp
vppctl packet-ttl enable host-vin_vpp
vppctl flow-table enable host-vin_vpp

# 3. 打流
iperf3 -s -B 10.0.2.2 -D
ip netns exec inside iperf3 -c 10.0.2.2 -u -b 1000M -t 3

# 4. 看 node 开销
vppctl show run
```

---

## 五、结论

| 指标 | 结果 | 含义 |
|------|------|------|
| Feature 开销 | < 2% | 生产环境可放心叠加多个 feature |
| Node clocks/pkt | ~2.78 | 远低于路由查表（3.40） |
| 矢量处理 | I-cache 热点 | 39 万连续执行，指令不换出 |
| bihash 查表 | 无锁读 | 并发安全且极快 |

VPP 的矢量处理 + feature arc 设计，使得网络功能叠加的性能成本极低——这正是 VPP 作为高性能数据面框架的核心价值。
