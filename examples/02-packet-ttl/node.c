/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * node.c —— Packet TTL 的 graph node（数据面核心）
 *
 * 本文件是第二阶段的核心：第一次"修改数据包"。
 * 对照第一阶段（只读计数），这里引入三个新概念：
 *
 *   1. 改包头：TTL 递减（ip4->ttl--）
 *   2. 增量 checksum：TTL 改了，IP 头校验和必须用 RFC1624 增量公式更新
 *   3. 条件丢弃：TTL 即将归零的包走 error-drop（error counter 语义正确）
 *
 * 详解见 docs/02-packet-ttl.md，这是第二阶段最该逐行读懂的文件。
 */

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vppinfra/error.h>
#include <vnet/ip/ip4_packet.h>
#include <vnet/ip/ip4.h>
#include <vnet/feature/feature.h>   /* vnet_feature_next */

#include "packet_ttl.h"

/* ---- trace 支持（CLI `trace` 调试用）---- */

typedef struct
{
  u32 sw_if_index;
  u8 old_ttl;
  u8 new_ttl;
  u32 next_index;
} packet_ttl_trace_t;

static u8 *
format_packet_ttl_trace (u8 *s, va_list *args)
{
  CLIB_UNUSED (vlib_main_t *vm) = va_arg (*args, vlib_main_t *);
  CLIB_UNUSED (vlib_node_t *node) = va_arg (*args, vlib_node_t *);
  packet_ttl_trace_t *t = va_arg (*args, packet_ttl_trace_t *);

  if (t->next_index == PACKET_TTL_NEXT_DROP)
    s = format (s, "PACKET_TTL: TTL %u expired, DROP", t->old_ttl);
  else
    s = format (s, "PACKET_TTL: TTL %u -> %u, next %u, sw_if_index %u",
		t->old_ttl, t->new_ttl, t->next_index, t->sw_if_index);
  return s;
}

/*
 * 纯函数：检查 TTL + 递减 + checksum 增量更新。
 * 不碰 next_index（由 node fn 用 vnet_feature_next 决定正常路径）。
 *
 * 关键顺序（advisory 确认）：
 *   先检查再递减，避免 TTL=0 回绕成 255。
 *
 * 返回值：1 = TTL 即将归零（应丢弃），0 = 已正常递减（应转发）
 */
always_inline int
packet_ttl_process_one (ip4_header_t *ip4)
{
  u8 old_ttl = ip4->ttl;

  if (PREDICT_FALSE (old_ttl <= 1))
    return 1; /* expired，不递减（避免回绕） */

  /* TTL 递减 + checksum 增量更新（RFC1624，ip_csum_update 宏） */
  u8 new_ttl = old_ttl - 1;
  ip_csum_t sum = ip4->checksum;
  sum = ip_csum_update (sum, old_ttl, new_ttl, ip4_header_t, ttl);
  ip4->checksum = ip_csum_fold (sum);
  ip4->ttl = new_ttl;
  return 0;
}

/* ---- node 处理函数（矢量处理核心）---- */

/*
 * 矢量处理，与第一阶段同结构，但引入"每包不同的 next"。
 *
 * 第一阶段：所有包去同一个 next（ethernet-input）。
 * 第二阶段：正常包走 vnet_feature_next（feature arc 透传），
 *   过期包走 DROP。所以需要 per-packet next_index。
 */
static uword
packet_ttl_node_fn (vlib_main_t *vm, vlib_node_runtime_t *node,
		    vlib_frame_t *frame)
{
  u32 n_left_from, *from, *to_next;
  u32 next_index;
  u32 thread_index = vm->thread_index;
  u32 stats[2] = { 0, 0 }; /* [processed, expired] 本 vector 的局部累加 */

  from = vlib_frame_vector_args (frame);
  n_left_from = frame->n_vectors;
  next_index = node->cached_next_index;

  while (n_left_from > 0)
    {
      u32 n_left_to_next;
      vlib_get_next_frame (vm, node, next_index, to_next, n_left_to_next);

      while (n_left_from > 0 && n_left_to_next > 0)
	{
	  u32 bi0;
	  vlib_buffer_t *b0;
	  ip4_header_t *ip4;
	  u32 next0;

	  bi0 = from[0];
	  to_next[0] = bi0;
	  from += 1;
	  to_next += 1;
	  n_left_from -= 1;
	  n_left_to_next -= 1;

	  b0 = vlib_get_buffer (vm, bi0);
	  ip4 = (ip4_header_t *) vlib_buffer_get_current (b0);

	  /* 处理：递减 TTL + 更新 checksum，或判定过期 */
	  int expired = packet_ttl_process_one (ip4);

	  /* 决定 next0：
	     正常包：vnet_feature_next 让 feature arc 选下一个 feature（透传）
	     过期包：PACKET_TTL_NEXT_DROP（error-drop node） */
	  if (expired)
	    {
	      next0 = PACKET_TTL_NEXT_DROP;
	      stats[1]++;
	      b0->error = node->errors[PACKET_TTL_ERROR_EXPIRED];
	    }
	  else
	    {
	      vnet_feature_next (&next0, b0);
	      stats[0]++;
	    }

	  /* trace 支持 */
	  if (PREDICT_FALSE (node->flags & VLIB_NODE_FLAG_TRACE) &&
	      (b0->flags & VLIB_BUFFER_IS_TRACED))
	    {
	      packet_ttl_trace_t *t =
		vlib_add_trace (vm, node, b0, sizeof (*t));
	      t->sw_if_index = vnet_buffer (b0)->sw_if_index[VLIB_RX];
	      t->old_ttl = expired ? ip4->ttl : (u8) (ip4->ttl + 1);
	      t->new_ttl = expired ? 0 : ip4->ttl;
	      t->next_index = next0;
	    }

	  /* 校验推测性入队 */
	  vlib_validate_buffer_enqueue_x1 (vm, node, next_index, to_next,
					   n_left_to_next, bi0, next0);
	}

      vlib_put_next_frame (vm, node, next_index, n_left_to_next);
    }

  /* 批量更新 per-thread 计数：processed 与 expired 分开统计 */
  vec_validate (packet_ttl_main.counters, thread_index);
  packet_ttl_main.counters[thread_index].processed += stats[0];
  packet_ttl_main.counters[thread_index].expired += stats[1];

  return frame->n_vectors;
}

/* ---- node 注册 ---- */

static char *packet_ttl_error_strings[] = {
  "TTL expired",
};

VLIB_REGISTER_NODE (packet_ttl_node) =
{
  .name = "packet-ttl",
  .function = packet_ttl_node_fn,
  .vector_size = sizeof (u32),
  .format_trace = format_packet_ttl_trace,
  .type = VLIB_NODE_TYPE_INTERNAL,
  .n_errors = PACKET_TTL_N_ERROR,
  .error_strings = packet_ttl_error_strings,
  .n_next_nodes = PACKET_TTL_N_NEXT,
  .next_nodes = {
    [PACKET_TTL_NEXT_DROP] = "error-drop",
  },
};

/*
 * 挂到 ip4-unicast feature arc。
 *
 * 为什么是这个 arc（对照第一阶段 device-input）：
 *   device-input arc 处理"网卡刚收到的原始以太帧"（ethernet-input 之前）。
 *   ip4-unicast arc 处理"已解析出的单播 IPv4 包"——此时 current_data
 *   已指向 IP 头，可以直接当 ip4_header_t 读。
 *
 *   TTL 是 IPv4 头字段，必须等 IP 头解析出来后才能改。
 *   所以从 device-input 换到 ip4-unicast arc。
 *
 * runs_before 的选择：
 *   ip4-lookup 是 ip4-unicast arc 的路由查表 node。
 *   我们在查表之前做 TTL 递减——模拟"路由器收到包先减 TTL 再查路由"。
 *   （真实路由器其实是查表后转发时减 TTL，但教学上在 lookup 前更简单，
 *    且每个单播 IPv4 包都会经过，便于观察。）
 *
 * 正常包透传用 vnet_feature_next（feature arc 标准惯用法），
 * 过期包走 PACKET_TTL_NEXT_DROP。
 */
VNET_FEATURE_INIT (packet_ttl, static) =
{
  .arc_name = "ip4-unicast",
  .node_name = "packet-ttl",
  .runs_before = VNET_FEATURES ("ip4-lookup"),
};
