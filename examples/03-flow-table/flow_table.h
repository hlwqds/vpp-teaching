/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * flow_table.h —— Flow Table 插件的核心数据结构与声明
 *
 * 第三阶段教学重点："有状态处理"。
 * 前两阶段是无状态的（统计、改 TTL），本阶段引入：
 *   1. bihash —— VPP 的高性能并发哈希表（多读单写，无锁读路径）
 *   2. 五元组 flow 记录 —— 每个 TCP/UDP 流一条记录，存计数 + 时间戳
 *   3. 自动学习（miss 时自动创建）+ 超时回收（process node 周期清理）
 *
 * 本头文件只放声明，实现分布在：
 *   node.c        —— 数据面 node（查表 + 学习 + 计数）
 *   flow_table.c  —— 插件 main + bihash 初始化
 *   cli.c         —— CLI 展示 / enable / clear
 *   cleanup.c     —— process node（周期性超时清理）
 *
 * 详解见 docs/03-flow-table.md。
 */

#ifndef included_flow_table_h
#define included_flow_table_h

#include <vppinfra/bihash_16_8.h>
#include <vppinfra/hash.h>
#include <vnet/ip/ip4_packet.h>

/*
 * Flow key：五元组。
 *
 * 用于 bihash 的 key。bihash_16_8 要求 key = 16 字节，value = 8 字节。
 * 五元组实际 13 字节：
 *   src_ip(4) + dst_ip(4) + src_port(2) + dst_port(2) + proto(1)
 * padding 到 16 字节（__pad 占 3 字节）。
 *
 * 注意字节序：所有字段按网络字节序存（直接从包头拷贝，不做转换），
 * 这样 bihash 的 key_compare 是逐字节比较，保证一致。
 */
typedef struct
{
  union
  {
    struct
    {
      ip4_address_t src_ip;
      ip4_address_t dst_ip;
      u16 src_port;
      u16 dst_port;
      u8 proto;
      u8 __pad[3]; /* 填充到 16 字节对齐 */
    };
    clib_bihash_kv_16_8_t kv __attribute__((aligned(16)));
  };
} flow_entry_key_t;

/*
 * Flow value：bihash 的 8 字节 value。
 *
 * 受 bihash_16_8 的 value 只有 8 字节限制，
 * 我们把流记录（计数+时间戳）存在一个独立的 vector 里，
 * bihash 的 value 存该流记录在 vector 中的 index（u64）。
 *
 * 这样设计的原因：bihash value 太小（8字节）放不下完整流记录。
 * 索引方式也方便遍历做超时清理。
 */
/* bihash value = flow record 的 vector index */

/*
 * Flow record：单条流的统计信息。
 * 存在 main 结构的 flows vector 中，index 存入 bihash value。
 */
typedef struct
{
  flow_entry_key_t key;  /* 五元组（用于 CLI 展示） */
  u64 packet_count;      /* 该流的包数 */
  f64 last_seen;         /* 最后见到的时间（vlib_time_now） */
  u32 in_use;            /* 是否在用（1=有效，0=可复用槽位） */
} flow_record_t;

/*
 * 插件 main 结构。
 *
 * flow_table: bihash 实例（key=五元组, value=flow_record index）
 * flows: flow record 向量（index 对应 bihash value）
 * free_indices: 已回收的 flow record 槽位，供新流复用
 * timeout: 流的超时秒数（超过未活动则回收）
 * total_flows: 累计创建的流数（CLI 统计用）
 * active_flows: 当前活跃流数
 */
typedef struct
{
  clib_bihash_16_8_t flow_table;
  flow_record_t *flows;
  u32 *free_indices;
  f64 timeout;
  u64 total_flows;
  u64 active_flows;
  u32 buckets;
  u64 memory_size;
} flow_table_main_t;

extern flow_table_main_t flow_table_main;
extern vlib_node_registration_t flow_table_node;

/* cleanup.c 的 process node 声明 */
extern vlib_node_registration_t flow_table_cleanup_node;

/* node 的 next 枚举 */
typedef enum
{
  FLOW_TABLE_NEXT_DROP,
  FLOW_TABLE_N_NEXT,
} flow_table_next_t;

/*
 * 超时默认值（秒）。流在这么长时间没有活动包就被回收。
 */
#define FLOW_TABLE_DEFAULT_TIMEOUT 30.0

/*
 * bihash 配置：桶数 + 内存大小。
 * 教学用小规模即可。
 */
#define FLOW_TABLE_NUM_BUCKETS 1024
#define FLOW_TABLE_MEMORY_SIZE (1 << 20) /* 1MB */

#endif /* included_flow_table_h */
