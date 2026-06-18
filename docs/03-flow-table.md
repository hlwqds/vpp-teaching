# 模块 3：Flow Table（有状态会话表）

## 目标

写一个 VPP plugin，用 **bihash**（高性能并发哈希表）记录经过的每个 IPv4 流（五元组），实现：

1. **自动学习**：新流自动创建记录（miss → add）
2. **命中更新**：已有流更新计数和时间戳（hit → update）
3. **超时回收**：process node 周期扫描，清理过期流

这是第三阶段——第一次**有状态处理**。前两阶段是无状态的（统计、改 TTL），本阶段引入 VPP 数据面的核心组件：**bihash**。

> 前置：先读 [模块 0](./00-vpp-overview.md)、[模块 1](./01-packet-counter.md)、[模块 2](./02-packet-ttl.md)。

---

## 一、核心新概念：bihash

### 1.1 什么是 bihash

**bihash**（bucket-indexed hash）是 VPP 自研的高性能并发哈希表。设计目标：

| 特性 | 实现方式 |
|------|---------|
| **读路径无锁** | 原子操作 + RCU-like 原子快照，多 worker thread 并发查表不阻塞 |
| **写路径低锁** | bucket 级自旋锁（只锁冲突的桶，不影响其他桶） |
| **固定 KV 布局** | 模板生成（`bihash_16_8` = 16字节key + 8字节value），避免指针间接 |
| **可变长** | 预分配内存不够时自动扩展 |

### 1.2 模板选择

VPP 预定义了一系列 bihash 模板（按 key/value 字节数命名）：

```
bihash_8_8    # key=8字节,  value=8字节
bihash_16_8   # key=16字节, value=8字节  ← 本模块用这个
bihash_24_8   # key=24字节, value=8字节
bihash_48_8   # key=48字节, value=8字节
```

五元组（src_ip 4 + dst_ip 4 + src_port 2 + dst_port 2 + proto 1 = 13 字节）padding 到 16 字节，用 `bihash_16_8`。

### 1.3 核心 API

```c
clib_bihash_16_8_t flow_table;

/* 初始化：表名 + 桶数 + 预分配内存 */
clib_bihash_init_16_8 (&flow_table, "flow table", 1024, 1<<20);

/* 查找：读路径无锁 */
clib_bihash_kv_16_8_t kv = {.key = ...};
clib_bihash_search_16_8 (&flow_table, &kv, &kv);  /* 0=hit, -1=miss */

/* 插入/删除：写路径 bucket 级锁 */
clib_bihash_add_del_16_8 (&flow_table, &kv, 1 /* is_add */);
clib_bihash_add_del_16_8 (&flow_table, &kv, 0 /* is_del */);

/* 遍历 */
clib_bihash_foreach_key_value_pair_16_8 (&flow_table, callback, ctx);
```

> ⚠️ **value 只有 8 字节**。放不下完整流记录（计数+时间戳）。所以 value 存的是 flow record 的 vector index，实际记录存在 `ftm->flows` 向量里。

---

## 二、设计总览

### 2.1 与前两阶段的对比

| | Counter (只读) | TTL (改包) | **Flow Table (有状态)** |
|---|---|---|---|
| 数据结构 | per-thread vec | 无 | **bihash + flow record vec** |
| 处理性质 | 只读 | 改头字段 | **查表 + 自动学习** |
| 状态 | 无状态 | 无状态 | **有状态（记住每条流）** |
| node 类型 | INTERNAL | INTERNAL | INTERNAL + **PROCESS** |
| 清理机制 | clear CLI | 无 | **process node 周期扫描** |

### 2.2 数据结构关系

```mermaid
graph LR
    subgraph "bihash_16_8"
        K["key: 五元组 16B<br/>src_ip|dst_ip|sport|dport|proto"] -->|"value: u64 index"| V
    end
    V["flow index"] --> R0["flows[0]<br/>key + count + last_seen"]
    V --> R1["flows[1]"]
    V --> R2["flows[2] (free)"]
```
```
bihash (16_8)
┌──────────────────────────────┐
│ key: 五元组 (16B)            │   value: u64 (flow record index)
│ [src_ip|dst_ip|sport|dport|  │ ──────┐
│  proto|pad]                   │       │
└──────────────────────────────┘       ▼
                                  flows[] vector
                                  ┌──────────────────┐
                                  │ [0] flow_record_t │ ← key + packet_count + last_seen
                                  │ [1] flow_record_t │
                                  │ [2] (free)        │ ← free_indices 管理
                                  └──────────────────┘
```

### 2.3 处理流程（每个包）

```mermaid
flowchart TD
    A["IPv4 包进入"] --> B["提取五元组<br/>构造 bihash key"]
    B --> C{"bihash 查表"}
    C -->|"hit（命中）"| D["更新 packet_count + last_seen"]
    C -->|"miss（未命中）"| E["创建 flow record<br/>插入 bihash"]
    D --> F["vnet_feature_next 透传"]
    E --> F
    G["process node<br/>每 5 秒唤醒"] -.->|"扫描 last_seen"| H{"超时?"}
    H -->|"是"| I["删除 flow record<br/>回收 slot"]
    H -->|"否"| J["保留"]
```
```
IPv4 包进入
    │
    ▼
[提取五元组] ──▶ 构造 bihash key
    │
    ▼
[bihash 查表] ──┬── hit（命中）──▶ 更新 packet_count + last_seen
                └── miss（未命中）──▶ 创建 flow record + 插入 bihash
    │
    ▼
[vnet_feature_next] ──▶ 透传给下一个 feature（不改包）
```

### 2.4 超时清理（process node）

```
process node（每 5 秒醒来）
    │
    ▼
[遍历 bihash] ──▶ 回调检查每条流的 last_seen
    │
    ▼
[收集过期条目] ──▶ vec_add1(to_delete, kv)
    │（遍历结束后）
    ▼
[统一删除] ──▶ clib_bihash_add_del(.., 0) 逐条删除
```

> ⚠️ **不能在 bihash foreach 回调里直接删除**——遍历时修改容器会导致崩溃。必须先收集到临时 vector，遍历结束后统一删除。

---

## 三、核心代码导读

### 3.1 五元组提取 + bihash 查找/学习（node.c）

```c
/* 提取五元组 */
always_inline void
flow_table_extract_key (vlib_buffer_t *b0, flow_entry_key_t *key)
{
  ip4_header_t *ip4 = vlib_buffer_get_current (b0);
  void *l4 = (void *) ip4 + ip4_header_bytes (ip4);
  clib_memset (key, 0, sizeof (*key));
  key->src_ip = ip4->src_address;
  key->dst_ip = ip4->dst_address;
  key->proto = ip4->protocol;
  if (ip4->protocol == IP_PROTOCOL_TCP || ip4->protocol == IP_PROTOCOL_UDP)
    {
      udp_header_t *udp = (udp_header_t *) l4;
      key->src_port = udp->src_port;
      key->dst_port = udp->dst_port;
    }
}

/* 查找或学习 */
always_inline u32
flow_table_lookup_or_learn (ftm, key, now, &is_new)
{
  /* 无锁查表 */
  if (clib_bihash_search_16_8 (&ftm->flow_table, &kv, &kv) == 0)
    {
      fr->packet_count++;          /* hit：更新 */
      fr->last_seen = now;
      return kv.value;
    }
  /* miss：自动学习（分配 record + 插入 bihash） */
  ...
  clib_bihash_add_del_16_8 (&ftm->flow_table, &kv, 1);
}
```

### 3.2 Process node 超时清理（cleanup.c）

```c
static uword
flow_table_cleanup_process (vlib_main_t *vm, ...)
{
  while (1)
    {
      vlib_process_wait_for_event_or_clock (vm, 5.0);  /* 阻塞 5 秒 */

      /* 扫描 bihash，收集过期条目（不在回调里删！） */
      cleanup_ctx_t ctx = { .now = vlib_time_now(vm), .to_delete = 0 };
      clib_bihash_foreach_key_value_pair_16_8 (
        &ftm->flow_table, flow_table_expire_callback, &ctx);

      /* 遍历结束后统一删除 */
      vec_foreach (kv, ctx.to_delete)
        clib_bihash_add_del_16_8 (&ftm->flow_table, kv, 0 /* del */);
    }
}
```

**process node vs 数据面 node 的区别**：

| | 数据面 node | process node |
|---|---|---|
| 驱动方式 | 被包驱动（有包才执行） | **时间/事件驱动** |
| 类型 | `VLIB_NODE_TYPE_INTERNAL` | **`VLIB_NODE_TYPE_PROCESS`** |
| 阻塞 | 不能阻塞 | **可以 wait_for_clock** |
| 用途 | 处理数据包 | 周期性维护任务（超时清理、心跳） |

### 3.3 CLI（cli.c）

```
show flow-table              # 显示所有活跃流
flow-table enable <ifc>      # 在接口上启用
clear flow-table             # 清空所有流（free+init bihash）
flow-table timeout <seconds> # 设置超时秒数
```

---

## 四、实验：从零跑通

### 4.1 编译并启动

```bash
cd examples/03-flow-table
sudo ./run.sh
```

### 4.2 创建接口 + enable

```
vpp# create tap id 0
vpp# set interface ip address tap0 10.0.0.1/24
vpp# set interface state tap0 up
vpp# flow-table enable tap0
```

### 4.3 初始状态

```
vpp# show flow-table
Flow Table Statistics:
  active flows:   0
  total created:  0
  timeout:        30.0 seconds
  (no active flows)
```

### 4.4 发包观察流学习

```bash
# 另一终端
ip addr add 10.0.0.2/24 dev tap0; ip link set tap0 up
ping -c 5 10.0.0.1
```

```
vpp# show flow-table
Flow Table Statistics:
  active flows:   1         ← 自动学习了一条流
  total created:  1
  timeout:        30.0 seconds
SrcIP              DstIP              Proto  SPort  DPort  Pkts     Age(s)
10.0.0.2           10.0.0.1           ICMP   0      0      5        0.0
```

### 4.5 命中累加

```bash
ping -c 3 10.0.0.1     # 再发 3 包
```

```
vpp# show flow-table
  ...
  10.0.0.2           10.0.0.1           ICMP   0      0      8        0.0
                                                            ↑ 同一条流，累加到 8
```

### 4.6 超时回收测试

```bash
# 设置短超时（便于测试）
vpp# flow-table timeout 5

# 发包后等待 10 秒（超过 timeout）
ping -c 2 10.0.0.1
sleep 10
```

```
vpp# show flow-table
Flow Table Statistics:
  active flows:   0         ← 过期流被 process node 回收
  total created:  1
  timeout:        5.0 seconds
  (no active flows)
```

---

## 五、e2e 实测发现的真实 Bug

| Bug | 根因 | 修复 |
|-----|------|------|
| SIGSEGV in `flow_table_expire_callback` | bihash foreach 回调里直接删除条目，遍历时修改容器 | 先收集到临时 vector，遍历结束后统一删除 |
| `void **` vs `uword **` 类型不匹配 | `vlib_process_get_events` 的参数类型 | 改为 `uword *event_data = 0` |
| `clib_bihash_reset_16_8` 不存在 | 该宏未被模板实例化 | 用 `clib_bihash_free_16_8` + `init` 替代 |
| `'vnet/ip/udp_packet.h' not found` | UDP 头文件路径不同 | 改为 `vnet/udp/udp_packet.h` |
| `format_ip4_address` 未声明 | 缺 format 头 | 补 `vnet/ip/format.h` |

---

## 六、排错

| 现象 | 原因与排查 |
|------|-----------|
| **VPP crash（SIGSEGV in expire_callback）** | bihash foreach 回调里直接删条目。必须先收集、后删除 |
| **`show flow-table` 一直 0** | ① 忘了 `flow-table enable`；② 发的不是 IPv4 单播包 |
| **流不超时** | process node 每 5 秒扫描一次，需等至少 5 秒 + timeout 秒。检查 `flow-table timeout` 设置 |
| **bihash API 编译报错** | 检查 include：`bihash_16_8.h`、`udp/udp_packet.h`、`tcp/tcp_packet.h`、`ip/format.h` |

---

## 七、练习

1. **字节序验证**：用不同方向的 ping（10.0.0.1→10.0.0.2 和反向）观察是否生成不同流。确认 key 的方向性。

2. **双向流**：当前每条流是单向的（src→dst）。修改逻辑让双向流合并为一条（正向和反向都更新同一条记录）。提示：查表时尝试两个方向的 key。

3. **bihash 性能**：用 `iperf3` 打高流量，观察 `show flow-table` 的更新延迟和 VPP 的 PPS。思考：bihash 的无锁读如何保证高性能？

4. **TCP 流**：发起 TCP 连接（curl），观察是否正确识别 TCP 五元组（含端口）。

5. **思考**：为什么 bihash 的 value 只有 8 字节？如果流记录需要存更多信息（如字节数、窗口大小），有哪些设计方案？（提示：index 间接、自定义 bihash 模板）

---

## 八、对比表

| 概念 | 内核 conntrack | F-Stack | VPP Flow Table |
|------|---------------|---------|----------------|
| 数据结构 | 链表+哈希 | 应用层自定义 | **bihash（无锁读）** |
| 并发 | 锁 | 应用层锁 | **bucket 级锁 + 无锁读** |
| 超时清理 | 定时器 | 应用定时器 | **process node** |
| 查表性能 | ~Mpps | 取决于应用 | **~10Mpps（无锁）** |

---

## 九、下一步

完成本模块后，你已掌握：
- bihash 高性能并发哈希表
- 有状态处理（自动学习 + 命中更新）
- process node（时间驱动的周期性任务）
- 安全的容器遍历+删除模式

下一阶段（Simple NAT44）将综合前三阶段的所有概念：**bihash 查会话 + 改包头（IP+L4）+ 状态管理**，做一个真实的网络功能。
