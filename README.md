# VPP 教学项目

用 FD.io VPP（Vector Packet Processor）从零学习用户态数据面包处理框架。

> **状态**：八个模块（00-07）全部交付。01-04 e2e 10/10，05 性能验证，06 Binary API，07 多核并行
> **关联项目**：`/home/huanglin/code/dpdk-fstack-http/`（F-Stack 用户态协议栈教学项目）
> **完整计划**：[PLAN.md](./PLAN.md)

## 学习路线（循序渐进）

| 模块 | 核心概念 | e2e 验证 |
|------|---------|----------|
| 00 | 矢量处理原理 | — |
| 01 Counter | 只读统计（node + feature arc） | ✅ IPv4/ARP 计数增长 |
| 02 TTL | 改包头（checksum + arc 透传） | ✅ TTL 递减计数 |
| 03 Flow Table | 有状态（bihash + process node） | ✅ 流学习+命中累加 |
| 04 NAT44 SNAT | 综合双向应用（双 bihash + 双 node + 超时回收） | ✅ ICMP/TCP/UDP 双向往返，e2e 10/10 |
| 05 Perf | 性能验证（iperf3 + show run） | ✅ Feature 开销 < 2% |
| 06 Binary API | 程序化接口（vpp_papi 替代 CLI） | ✅ 标准 API / ◇ 自定义消息进阶练习 |
| 07 Multicore | 多核并行（worker thread + per-thread 无锁） | ✅ 2 线程 e2e 验证 |

每个阶段只加一个新概念，不跳跃。

> ⚠️ **第四阶段注意**：
> - NAT 测试必须用 **netns 隔离 + VIP 独立子网**拓扑（VIP 不能等于 VPP 接口 IP，否则回包走 ip4-local arc 绕过 out2in）
> - 详见 [docs/04](./docs/04-simple-nat.md)

## 最短上手路径

```
1. 读概念   →  docs/00-vpp-overview.md
2. 读实战   →  docs/01 ~ 04（循序渐进）
3. 跑起来   →  cd examples/01-packet-counter && sudo ./run.sh
```

## 目录结构

```
docs/                        # 教学文档（先读 00）
examples/
├── 01-packet-counter/       # 阶段 1：只读统计
├── 02-packet-ttl/           # 阶段 2：改包头
├── 03-flow-table/           # 阶段 3：有状态会话表
└── 04-simple-nat/           # 阶段 4：综合应用 SNAT 学习版
PLAN.md                      # 实施计划
```
