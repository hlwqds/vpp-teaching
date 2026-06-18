/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * packet_counter.h —— Packet Counter 插件的核心数据结构与声明
 *
 * 本头文件只放声明，实现逻辑分布在：
 *   node.c           —— 矢量处理函数（计数自增 inline 也在这里）
 *   packet_counter.c —— 插件 main 结构实例 + init
 *   cli.c            —— CLI 展示
 *
 * 设计要点（见 docs/01-packet-counter.md 详解）：
 *   - 计数不用 VPP 的 node error counter（语义是"异常包"），
 *     而用独立的 per-thread 数组，CLI 聚合求和。
 *   - node 挂在 device-input feature arc，runs_before ethernet-input，
 *     这样能看到原始以太帧的 ethertype，正确区分 ARP/IPv4/IPv6。
 */

#ifndef included_packet_counter_h
#define included_packet_counter_h

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vppinfra/error.h>

/*
 * 协议分类。
 * 教学阶段只区分这几种；Other 兜底。
 * 顺序即 CLI 输出顺序。
 */
typedef enum
{
  PACKET_COUNTER_PROTO_IPV4 = 0,
  PACKET_COUNTER_PROTO_IPV6,
  PACKET_COUNTER_PROTO_ARP,
  PACKET_COUNTER_PROTO_OTHER,
  PACKET_COUNTER_N_PROTO,
} packet_counter_proto_t;

/*
 * Node 的 next-node 枚举。
 * 本阶段是"只读统计"node：所有包都原样转发到 ethernet-input，不做丢弃。
 * 所以只有一个有意义的 next；DROP 槽位保留给后续教学阶段。
 */
typedef enum
{
  PACKET_COUNTER_NEXT_ETHERNET_INPUT,
  PACKET_COUNTER_NEXT_DROP,
  PACKET_COUNTER_N_NEXT,
} packet_counter_next_t;

/*
 * 单个 worker thread 的计数快照。
 * 用 u64，单核百万 PPS 下 ~58 万年才溢出，教学场景无需考虑回绕。
 */
typedef struct
{
  u64 packets[PACKET_COUNTER_N_PROTO];
} packet_counter_per_thread_t;

/*
 * 插件 main 结构。
 *
 * counters: 按 thread_index 索引的 per-thread 计数向量。
 *   每个 worker thread 只写自己的槽位，无锁、无竞争。
 *   CLI 在读侧遍历所有槽位求和。
 */
typedef struct
{
  packet_counter_per_thread_t *counters;
  u32 msg_id_base;  /* Binary API 消息 ID 基址 */
} packet_counter_main_t;

/* 全局单例，定义在 packet_counter.c */
extern packet_counter_main_t packet_counter_main;

/* node 注册对象，定义在 node.c */
extern vlib_node_registration_t packet_counter_node;

#endif /* included_packet_counter_h */
