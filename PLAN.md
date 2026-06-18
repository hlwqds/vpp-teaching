# VPP 教学项目——实施计划

> **最后更新**：2026-06-18 · 八个模块（00-07）全部交付，01-04 e2e 10/10 · 下一步见第六章

> **项目位置**：`/home/huanglin/code/vpp-teaching/`
> **前置条件**：熟悉 C 语言、Linux 网络；读过 `dpdk-fstack-http` 教学项目更佳
> **验证环境**：Ubuntu 22.04 容器 + VPP 25.02 源码编译（详见各阶段文档）

---

## 一、项目定位

| | F-Stack 项目（已完成） | VPP 项目（本计划） |
|---|---|---|
| 学什么 | 用户态**协议栈**（写应用） | 用户态**数据面**（写网络功能） |
| API 模式 | `ff_socket/ff_read/ff_write`（仿 POSIX） | `vlib_node_register`（Graph node） |
| 核心概念 | kernel bypass、epoll | **矢量处理**、graph node、plugin |
| 典型产出 | HTTP server | Counter → TTL → Flow → NAT |

两个项目互补，合起来覆盖"用户态高性能网络"的两条主线。

---

## 二、设计原则

1. **每个阶段只加一个新概念**——不跳跃
2. **先只读后改包后状态**——风险递增
3. **e2e 实测驱动**——每个阶段编译 + 运行 + 发包验证，不靠"代码看起来对"
4. **文档与代码同步**——代码改了文档必须跟着改

---

## 三、已完成阶段（✅ 全部交付，e2e 10/10 通过）

### 第一阶段：Packet Counter ✅

**核心概念**：node 注册、feature arc、per-thread 无锁计数

**交付物**：
- `docs/00-vpp-overview.md` — 矢量处理原理
- `docs/01-packet-counter.md` — 教学文档
- `examples/01-packet-counter/` — 插件代码（device-input arc，ethertype 分类）

**e2e 验证**：ICMP + TCP + UDP 包计数增长 ✅

**e2e 揪出的 bug（已修复）**：
- CLI 函数签名 `vlib_cli_output_t` 不存在 → `vlib_cli_command_t`
- 类型名 `perthread` 与 `per_thread` 不一致
- 缺 `VLIB_PLUGIN_REGISTER` / `VPP_BUILD_VER` 的 include

### 第二阶段：Packet TTL ✅

**核心概念**：改包头、checksum 增量更新（RFC1624）、`vnet_feature_next`、error counter

**交付物**：
- `docs/02-packet-ttl.md`
- `examples/02-packet-ttl/` — ip4-unicast arc，TTL 递减 + checksum 重算

**e2e 验证**：ICMP + TCP + UDP 包 TTL processed 计数增长 ✅

**e2e 揪出的 bug（已修复）**：
- VPP SIGSEGV — 正常包用 `next0 = ~0`（非法 next index）→ 改用 `vnet_feature_next`
- u64 计数下溢 — `stats[0] - 1` 当值为 0 时下溢

### 第三阶段：Flow Table ✅

**核心概念**：bihash 并发哈希表（无锁读 + bucket 级写锁）、自动学习、process node 超时清理

**交付物**：
- `docs/03-flow-table.md`
- `examples/03-flow-table/` — bihash_16_8 五元组会话表 + process node

**e2e 验证**：ICMP 流学习 + TCP 流识别（五元组含端口）✅

**e2e 揪出的 bug（已修复）**：
- SIGSEGV in `flow_table_expire_callback` — bihash foreach 回调里直接删条目 → 先收集后删除
- `vlib_process_get_events` 类型不匹配（`void **` vs `uword **`）
- `clib_bihash_reset_16_8` 不存在 → 用 `free + init` 替代

### 第四阶段：Simple NAT44 SNAT 学习版 ✅

**核心概念**：综合应用——双 bihash（正向+反向会话表）、双 node（in2out + out2in）、IP+L4 双层 checksum

**交付物**：
- `docs/04-simple-nat.md`
- `examples/04-simple-nat/` — 双向 SNAT，netns 隔离拓扑

**e2e 验证**：
- TCP：session 创建 + in2out + out2in 双向 node 命中 ✅
- UDP：完整 echo 往返 + session ✅
- 服务端看到的源 IP 是公网 IP（SNAT 转换正确）✅

**e2e 揪出的 bug（已修复）**：
- VPP 启动 abort — 内置 `nat_plugin.so` CLI 冲突 → startup.conf 禁用
- `tcp_csum_calc_t` 不存在 → `ip_csum_t`
- **拓扑假阳性** — 双 tap/veth 同一 netns 被内核本地路由绕过 VPP → 改用 **netns 隔离**

---

## 四、四阶段技术覆盖矩阵

| 能力 | 阶段 | 关键 API |
|------|------|---------|
| node 注册 + feature arc | 01 | `VLIB_REGISTER_NODE`, `VNET_FEATURE_INIT` |
| per-thread 无锁计数 | 01 | `vm->thread_index` 索引 vec |
| 改包头 + checksum 增量 | 02 | `ip_csum_update`, `ip_csum_fold` |
| feature arc 透传 | 02 | `vnet_feature_next` |
| error counter + 丢弃路径 | 02 | `node->errors[]`, `error-drop` |
| bihash 并发哈希表 | 03/04 | `clib_bihash_search_8_8`, `clib_bihash_add_del` |
| 有状态处理（自动学习） | 03/04 | miss → add + hit → update |
| process node（时间驱动） | 03 | `vlib_process_wait_for_event_or_clock` |
| bihash 安全遍历删除 | 03 | 先收集到 vec，遍历后统一删 |
| 双向 NAT（in2out + out2in） | 04 | 双 bihash + 双 node |
| IP + L4 双层 checksum | 04 | TCP 强制更新, UDP=0 跳过 |
| netns 隔离测试拓扑 | 04 | inside netns + veth + host-interface |

---

## 五、e2e 测试

**可复现脚本**：`e2e-test.sh` + 3 个辅助 Python 文件

```bash
docker run --rm --privileged \
  -v /path/to/vpp:/vpp:z \
  -v e2e-test.sh:/e2e.sh:z \
  -v e2e-tcp-server.py:/e2e-tcp-server.py:z \
  -v e2e-udp-server.py:/e2e-udp-server.py:z \
  -v e2e-udp-client.py:/e2e-udp-client.py:z \
  vpp-runtime:latest bash -c '
    apt-get update -qq && apt-get install -y -qq iproute2 curl python3 iputils-ping
    bash /e2e.sh
  '
```

**测试矩阵（10 项全通过）**：

| 阶段 | ICMP | TCP | UDP |
|------|------|-----|-----|
| 01 Counter | ✅ 计数增长 | ✅ | ✅ |
| 02 TTL | ✅ processed | ✅ | ✅ |
| 03 Flow | ✅ learned | ✅ TCP 流 | ✅ |
| 04 NAT | — | ✅ 双向命中 | ✅ 往返 |

---

## 六、下一步规划

### 6.1 方向 A：NAT 实用性补全 ✅ 已完成

第四阶段 SNAT 现支持 **ICMP + TCP + UDP** 三协议经 NAT 双向往返 + 会话超时回收（e2e 10/10）。

| 任务 | 状态 | 说明 |
|------|------|------|
| **ICMP identifier 映射** | ✅ 完成 | VIP 独立子网拓扑 + rkey.translated_port 赋值修复。ping 经 NAT 0% loss |
| **会话超时回收** | ✅ 完成 | cleanup.c process node 扫描 last_seen，统一删除 forward+reverse 表 |
| **端口冲突检测** | 未做 | 不同 inside 主机相同源端口可能覆盖，生产 NAT 需补充 |

> e2e 关键修复：(1) VIP 必须用独立子网；(2) rkey.translated_port 赋值不能遗漏；(3) cleanup 端口遍历用 u32 避免 65535 回绕 crash。

### 6.2 方向 B：性能验证 ✅ 已完成

`docs/05-perf.md` 已交付。实测结果：三个 feature 同时开启，UDP 吞吐仅降 1.7%，每个 node 约 2.78 clocks/pkt。

| 测试项 | 结果 |
|--------|------|
| 基线 UDP 吞吐 | 972 Mbps |
| 三 feature 开启 UDP 吞吐 | 955 Mbps（-1.7%） |
| Node clocks/pkt | Counter/TTL/Flow 各 ~2.78 |
| 核心结论 | 矢量处理 + feature arc 使叠加成本极低 |

### 6.3 方向 C：高级 VPP 主题

| 模块 | 核心概念 | 状态 |
|------|---------|------|
| Binary API | VPP Python API，替代 CLI | ✅ 标准 demo 已通 / ◇ 自定义消息进阶练习 |
| 多核并行 | `corelist-workers`，per-thread 计数 | ✅ 已完成（show threads 双线程 + packet-counter 9 vectors） |
| SRv6 / 服务链 | feature arc 多 node 编排 | 未做 |
| 插件热加载 | 运行时加载/卸载 .so | 未做 |

### 6.4 后续可选方向

```
方向 A（ICMP + 超时回收）→ 方向 C（高级主题，按需选）
```

**现状**：方向 A（ICMP + 超时回收）✅ 已完成。方向 B（性能验证）✅ 已完成。方向 C 为扩展方向，按需选取。

---

## 七、环境说明

### 7.1 编译环境

**Fedora 上无官方 VPP 包**。本项目用 Ubuntu 22.04 容器 in-tree 编译：

```bash
git clone --depth 1 --branch stable/2502 https://github.com/FDio/vpp.git
# 浅克隆需打 annotated tag 让 git describe 工作
git tag -a v25.02-release -m "temp" HEAD
make install-dep && make build-release
```

**已知坑**（详见各阶段文档的排错表）：
- `vpp-dev` deb 包**不含内部头**（`plugin.h`），out-of-tree Makefile 不可独立编译
- 浅克隆 `git describe` 失败 → 需打 annotated tag
- 挂载目录需 `git config --global --add safe.directory "*"`

### 7.2 VPP 版本

| 组件 | 实际使用版本 |
|------|------------|
| VPP | 25.02-release（stable/2502 分支） |
| OS | Ubuntu 22.04 容器 |
| 编译器 | Clang 14（VPP 默认） |

### 7.3 NAT 测试拓扑

**必须用 netns 隔离**——同一 netns 里本机接口 IP 永远走本地路由，不经过 VPP。详见 `docs/04` 第三节。

---

## 八、验收标准（历史）

### 第一阶段（已完成 ✅）

- [x] VPP 能启动并加载自定义插件
- [x] Plugin node 成功注册到 packet processing graph
- [x] 通过 tap 发包能触发 node 处理（计数增长）
- [x] CLI `show packet-counter` 正确显示统计
- [x] IPv4/ARP 两种协议计数正确
- [x] 教学文档 `docs/00` + `docs/01` 完成

### 第二阶段（已完成 ✅）

- [x] TTL 递减 + checksum 增量更新
- [x] `vnet_feature_next` 正确透传
- [x] TTL=1 丢弃（先检查后递减，不回绕）
- [x] ICMP + TCP + UDP 三协议验证

### 第三阶段（已完成 ✅）

- [x] bihash 五元组会话表
- [x] 自动学习（miss → add）
- [x] 命中更新（hit → update count + timestamp）
- [x] process node 超时回收
- [x] TCP 流五元组（含端口）正确识别

### 第四阶段（已完成 ✅）

- [x] in2out：源 IP + 端口转换 + IP/L4 checksum
- [x] out2in：反向映射 + 目的 IP + 端口恢复
- [x] 双 bihash（forward + reverse）
- [x] TCP 双向 node 命中
- [x] UDP 完整 echo 往返
- [x] netns 隔离测试拓扑
- [x] UDP checksum=0 保持不改

---

## 九、注意事项

1. **每个阶段只加一个新概念**——不要跳过 Counter 直接做 NAT
2. **e2e 实测驱动**——编译通过 ≠ 功能正确，必须发包验证
3. **NAT 测试必须用 netns 隔离**——同一 netns 的本机 IP 走本地路由
4. **禁用内置 `nat_plugin.so`**——CLI 命令冲突会导致 VPP 启动 abort
5. **bihash 遍历不能直接删**——先收集到临时 vec，遍历后统一删
6. **feature arc 正常包必须用 `vnet_feature_next`**——不能用 `~0` 当 next index
