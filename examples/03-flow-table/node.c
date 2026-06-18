/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * node.c —— Flow Table 的数据面 graph node
 *
 * 本文件是第三阶段的核心：第一次"有状态处理"。
 * 对照前两阶段：
 *   第一阶段：只读统计（无状态）
 *   第二阶段：改 TTL（无状态）
 *   第三阶段：**查表 + 学习**（有状态——记住每条流）
 *
 * 核心逻辑（每个包）：
 *   1. 提取五元组 → 构造 bihash key
 *   2. bihash 查表
 *      - hit（命中）：更新 packet_count + last_seen 时间戳
 *      - miss（未命中）：自动学习——创建 flow record + 插入 bihash
 *   3. vnet_feature_next 透传（不改包）
 *
 * 详解见 docs/03-flow-table.md。
 */

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vppinfra/error.h>
#include <vnet/ip/ip4_packet.h>
#include <vnet/ip/ip4.h>
#include <vnet/ip/format.h>
#include <vnet/udp/udp_packet.h>
#include <vnet/tcp/tcp_packet.h>
#include <vnet/feature/feature.h>
#include <vppinfra/bihash_16_8.h>

#include "flow_table.h"

/* ---- trace 支持 ---- */

typedef struct
{
  u32 sw_if_index;
  u8 proto;
  u32 src_ip;
  u32 dst_ip;
  u16 src_port;
  u16 dst_port;
  u8 is_new;
} flow_table_trace_t;

static u8 *
format_flow_table_trace (u8 *s, va_list *args)
{
  CLIB_UNUSED (vlib_main_t *vm) = va_arg (*args, vlib_main_t *);
  CLIB_UNUSED (vlib_node_t *node) = va_arg (*args, vlib_node_t *);
  flow_table_trace_t *t = va_arg (*args, flow_table_trace_t *);

  s = format (s, "FLOW_TABLE: %U:%d -> %U:%d proto %u %s sw_if %u",
	      format_ip4_address, &t->src_ip, clib_net_to_host_u16 (t->src_port),
	      format_ip4_address, &t->dst_ip,
	      clib_net_to_host_u16 (t->dst_port), t->proto,
	      t->is_new ? "NEW" : "hit", t->sw_if_index);
  return s;
}

/*
 * 从 IPv4 包提取五元组，构造 bihash key。
 *
 * current_data 已指向 IP 头（ip4-unicast arc）。
 * 五元组：src_ip, dst_ip, src_port, dst_port, proto。
 *   proto = 6(TCP)/17(UDP)：端口在 IP 头之后 4 字节偏移。
 *   proto = 1(ICMP)：没有端口，用 ICMP type+code 代替（教学简化）。
 *   其他协议：端口设 0。
 */
always_inline void
flow_table_extract_key (vlib_buffer_t *b0, flow_entry_key_t *key)
{
  ip4_header_t *ip4 = (ip4_header_t *) vlib_buffer_get_current (b0);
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
  /* ICMP 等无端口的协议：port 留 0，key 仍唯一（ip+proto） */
}

/*
 * 查找或学习一条流。
 * 返回 flow record index（存入 bihash value）。
 *
 * 读路径用 bihash_search（无锁，并发安全）。
 * miss 时用 bihash_add_del 插入（bucket 级锁，短暂）。
 */
always_inline u32
flow_table_lookup_or_learn (flow_table_main_t *ftm, flow_entry_key_t *key,
			    f64 now, int *is_new)
{
  clib_bihash_kv_16_8_t kv;
  clib_memcpy (&kv.key, key, sizeof (u64) * 2); /* 16 字节 key */
  kv.value = ~0;

  /* 查表：hit 则返回现有 flow index */
  if (clib_bihash_search_16_8 (&ftm->flow_table, &kv, &kv) == 0)
    {
      flow_record_t *fr = vec_elt_at_index (ftm->flows, kv.value);
      fr->packet_count++;
      fr->last_seen = now;
      *is_new = 0;
      return kv.value;
    }

  /* miss：自动学习（创建新 flow record） */
  u32 index;
  flow_record_t *fr;

  if (vec_len (ftm->free_indices) > 0)
    {
      index = vec_pop (ftm->free_indices);
      fr = vec_elt_at_index (ftm->flows, index);
    }
  else
    {
      index = vec_len (ftm->flows);
      vec_validate (ftm->flows, index);
      fr = vec_elt_at_index (ftm->flows, index);
    }

  fr->key = *key;
  fr->packet_count = 1;
  fr->last_seen = now;
  fr->in_use = 1;

  /* 插入 bihash：value = flow record index */
  kv.value = index;
  clib_bihash_add_del_16_8 (&ftm->flow_table, &kv, 1 /* is_add */);

  ftm->total_flows++;
  ftm->active_flows++;
  *is_new = 1;
  return index;
}

/* ---- node 处理函数 ---- */

static uword
flow_table_node_fn (vlib_main_t *vm, vlib_node_runtime_t *node,
		    vlib_frame_t *frame)
{
  flow_table_main_t *ftm = &flow_table_main;
  u32 n_left_from, *from, *to_next;
  u32 next_index;
  f64 now = vlib_time_now (vm);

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
	  u32 next0;
	  flow_entry_key_t key;
	  int is_new;

	  bi0 = from[0];
	  to_next[0] = bi0;
	  from += 1;
	  to_next += 1;
	  n_left_from -= 1;
	  n_left_to_next -= 1;

	  b0 = vlib_get_buffer (vm, bi0);

	  /* 提取五元组 + 查找/学习 */
	  flow_table_extract_key (b0, &key);
	  flow_table_lookup_or_learn (ftm, &key, now, &is_new);

	  /* 本阶段不改包：透传给下一个 feature */
	  vnet_feature_next (&next0, b0);

	  /* trace */
	  if (PREDICT_FALSE (node->flags & VLIB_NODE_FLAG_TRACE) &&
	      (b0->flags & VLIB_BUFFER_IS_TRACED))
	    {
	      flow_table_trace_t *t =
		vlib_add_trace (vm, node, b0, sizeof (*t));
	      ip4_header_t *ip4 = vlib_buffer_get_current (b0);
	      t->sw_if_index = vnet_buffer (b0)->sw_if_index[VLIB_RX];
	      t->src_ip = ip4->src_address.as_u32;
	      t->dst_ip = ip4->dst_address.as_u32;
	      t->proto = ip4->protocol;
	      t->is_new = is_new;
	      void *l4 = (void *) ip4 + ip4_header_bytes (ip4);
	      if (ip4->protocol == IP_PROTOCOL_TCP ||
		  ip4->protocol == IP_PROTOCOL_UDP)
		{
		  udp_header_t *udp = (udp_header_t *) l4;
		  t->src_port = udp->src_port;
		  t->dst_port = udp->dst_port;
		}
	      else
		{
		  t->src_port = 0;
		  t->dst_port = 0;
		}
	    }

	  vlib_validate_buffer_enqueue_x1 (vm, node, next_index, to_next,
					   n_left_to_next, bi0, next0);
	}

      vlib_put_next_frame (vm, node, next_index, n_left_to_next);
    }

  return frame->n_vectors;
}

/* ---- node 注册 ---- */

VLIB_REGISTER_NODE (flow_table_node) =
{
  .name = "flow-table",
  .function = flow_table_node_fn,
  .vector_size = sizeof (u32),
  .format_trace = format_flow_table_trace,
  .type = VLIB_NODE_TYPE_INTERNAL,
  .n_next_nodes = FLOW_TABLE_N_NEXT,
  .next_nodes = {
    [FLOW_TABLE_NEXT_DROP] = "error-drop",
  },
};

VNET_FEATURE_INIT (flow_table, static) =
{
  .arc_name = "ip4-unicast",
  .node_name = "flow-table",
  .runs_before = VNET_FEATURES ("ip4-lookup"),
};
