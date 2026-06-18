/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * nat.h —— Simple NAT44 (SNAT 学习版) 插件核心数据结构
 *
 * 第四阶段教学重点："综合应用"——前三阶段所有概念合一。
 *
 * 本插件实现双向 SNAT：
 *   in2out（出方向）：inside → outside，改源 IP + 源端口
 *   out2in（回方向）：outside → inside，改目的 IP + 目的端口（反向映射）
 *
 * 两个方向分别用独立的 feature node，挂在各自的接口上：
 *   in2out 挂 inside 接口的 ip4-unicast arc
 *   out2in 挂 outside 接口的 ip4-unicast arc
 *
 * 会话表用两个 bihash：
 *   forward_table:  key = inside(src_ip+port+proto) → value = translated_port
 *   reverse_table:  key = (translated_port+proto)   → value = inside(src_ip+port)
 *
 * 详解见 docs/04-simple-nat.md。
 */

#ifndef included_simple_nat_h
#define included_simple_nat_h

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vppinfra/error.h>
#include <vppinfra/bihash_8_8.h>
#include <vnet/ip/ip4_packet.h>

/*
 * 正向会话 key：inside 源五元组。
 * src_ip(4) + src_port(2) + proto(1) + pad(1) = 8 字节。
 */
typedef struct
{
  union
  {
    struct
    {
      u32 src_ip;
      u16 src_port;
      u8 proto;
      u8 __pad;
    };
    u64 as_u64;
  };
} nat_forward_key_t;

/*
 * 反向会话 key：translated_port + proto。
 * translated_port(2) + proto(1) + pad(5) = 8 字节。
 * 反向查询时只需端口+协议（outside_ip 全局已知）。
 */
typedef struct
{
  union
  {
    struct
    {
      u16 translated_port;
      u8 proto;
      u8 __pad[5];
    };
    u64 as_u64;
  };
} nat_reverse_key_t;

/*
 * 反向 value：打包原始 src_ip(4) + src_port(2) + pad(2) = 8 字节。
 */
typedef struct
{
  union
  {
    struct
    {
      u32 orig_src_ip;
      u16 orig_src_port;
      u16 __pad;
    };
    u64 as_u64;
  };
} nat_reverse_value_t;

typedef struct
{
  clib_bihash_8_8_t forward_table;  /* 正向：inside源 → translated_port */
  clib_bihash_8_8_t reverse_table;  /* 反向：translated_port → inside源 */
  u16 next_port;
  ip4_address_t outside_ip;
  u64 nat_sessions;
  u32 buckets;
  u64 memory_size;
  /* 会话超时回收 */
  f64 timeout;                       /* 超时秒数 */
  f64 *session_last_seen;            /* 按 translated_port-NAT_PORT_START 索引的最后活动时间 */
} nat_main_t;

extern nat_main_t nat_main;
extern vlib_node_registration_t nat44_in2out_node;
extern vlib_node_registration_t nat44_out2in_node;
extern vlib_node_registration_t nat_cleanup_node;

typedef enum
{
  NAT_NEXT_DROP,
  NAT_N_NEXT,
} nat_next_t;

#define NAT_PORT_START 1024
#define NAT_PORT_END 65535
#define NAT_NUM_BUCKETS 1024
#define NAT_MEMORY_SIZE (1 << 20)
#define NAT_DEFAULT_TIMEOUT 60.0    /* 默认超时 60 秒 */

#endif /* included_simple_nat_h */
