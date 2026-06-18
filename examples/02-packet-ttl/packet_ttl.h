/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * packet_ttl.h —— Packet TTL 插件的核心数据结构与声明
 *
 * 第二阶段教学重点："改包头"。
 * 与第一阶段（只读统计）不同，本插件会修改 IPv4 包头：
 *   1. TTL 递减（模拟路由器转发）
 *   2. IP 头校验和增量重算（TTL 改了，checksum 必须跟着改）
 *   3. TTL 归零则丢弃 + 计数
 *
 * 本头文件只放声明，实现分布在：
 *   node.c        —— 矢量处理函数（TTL 递减 + checksum 更新）
 *   packet_ttl.c  —— 插件 main 结构实例 + init
 *   cli.c         —— CLI 展示
 *
 * 详解见 docs/02-packet-ttl.md。
 */

#ifndef included_packet_ttl_h
#define included_packet_ttl_h

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vppinfra/error.h>

/*
 * Node 的 next-node 枚举。
 * 本阶段引入"丢弃"路径：TTL 递减到 0 的包走 DROP（error-drop node）。
 * 正常包走默认 next（ip4-unicast arc 的下一个 feature / 终点）。
 */
typedef enum
{
  PACKET_TTL_NEXT_DROP,
  PACKET_TTL_N_NEXT,
} packet_ttl_next_t;

/*
 * Node error counter 索引。
 * 第二阶段开始用 error counter——这里语义正确：
 * TTL 过期的包确实是"异常包"，适合用 error counter 计数。
 * （对照第一阶段：正常通过包不该用 error counter。）
 *
 * 这里只用一个 error：TTL 过期丢弃计数。
 */
#define PACKET_TTL_N_ERROR 1

typedef enum
{
  PACKET_TTL_ERROR_EXPIRED,
} packet_ttl_error_t;

/*
 * 单个 worker thread 的计数快照。
 * - processed: 经过本 node 的 IPv4 包总数
 * - expired: TTL 归零被丢弃的包数（与 error counter 重复，但 CLI 聚合更方便）
 */
typedef struct
{
  u64 processed;
  u64 expired;
} packet_ttl_per_thread_t;

/*
 * 插件 main 结构。
 *
 * counters: 按 thread_index 索引的 per-thread 计数向量。
 *   每个 worker thread 只写自己的槽位，无锁无竞争。
 *   CLI 在读侧遍历所有槽位求和。
 */
typedef struct
{
  packet_ttl_per_thread_t *counters;
} packet_ttl_main_t;

/* 全局单例，定义在 packet_ttl.c */
extern packet_ttl_main_t packet_ttl_main;

/* node 注册对象，定义在 node.c */
extern vlib_node_registration_t packet_ttl_node;

#endif /* included_packet_ttl_h */
