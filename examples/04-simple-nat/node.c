/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * node.c —— SNAT 双向数据面（in2out + out2in）
 *
 * 两个独立 feature node，CLI 显式绑定到各自接口：
 *   in2out: 挂 inside 接口，改 src_ip + src_port，插入正向+反向映射
 *   out2in: 挂 outside 接口，查反向映射，改 dst_ip + dst_port
 *
 * 双向配合才能让流量完整往返：
 *   内核 tap1(inside) → VPP in2out → 内核 tap2(outside) → 回包 → VPP out2in → tap1
 *
 * 详解见 docs/04-simple-nat.md。
 */

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vppinfra/error.h>
#include <vnet/ip/ip4_packet.h>
#include <vnet/ip/ip4.h>
#include <vnet/ip/format.h>
#include <vnet/udp/udp_packet.h>
#include <vnet/tcp/tcp_packet.h>
#include <vnet/ip/icmp46_packet.h>
#include <vnet/feature/feature.h>
#include <vppinfra/bihash_8_8.h>

#include "nat.h"

/* ============ in2out（出方向）============ */

always_inline void
nat44_in2out_translate (vlib_buffer_t *b0, nat_main_t *nm, f64 now)
{
  ip4_header_t *ip4 = (ip4_header_t *) vlib_buffer_get_current (b0);
  void *l4 = (void *) ip4 + ip4_header_bytes (ip4);
  udp_header_t *udp = (udp_header_t *) l4;
  tcp_header_t *tcp = (tcp_header_t *) l4;

  /* 正向 key */
  nat_forward_key_t fkey;
  fkey.src_ip = ip4->src_address.as_u32;
  fkey.proto = ip4->protocol;
  fkey.__pad = 0;

  u16 orig_port = 0;
  if (ip4->protocol == IP_PROTOCOL_TCP)
    orig_port = tcp->src_port;
  else if (ip4->protocol == IP_PROTOCOL_UDP)
    orig_port = udp->src_port;
  else if (ip4->protocol == IP_PROTOCOL_ICMP)
    {
      /* ICMP echo: identifier 在 icmp46_header_t 之后 2 字节 */
      icmp46_header_t *icmp = (icmp46_header_t *) l4;
      /* 只处理 echo request(8)/reply(0) */
      if (icmp->type == ICMP4_echo_request || icmp->type == ICMP4_echo_reply)
	orig_port = *((u16 *) (icmp + 1)); /* identifier */
    }
  fkey.src_port = orig_port;

  /* 查正向表 */
  clib_bihash_kv_8_8_t kv;
  kv.key = fkey.as_u64;
  u16 translated_port;

  if (clib_bihash_search_8_8 (&nm->forward_table, &kv, &kv) == 0)
    {
      translated_port = (u16) kv.value;
    }
  else
    {
      /* miss：分配端口 + 插正向表 + 插反向表 */
      translated_port = nm->next_port++;
      if (nm->next_port > NAT_PORT_END)
	nm->next_port = NAT_PORT_START;

      /* 正向：inside源 → translated_port */
      kv.key = fkey.as_u64;
      kv.value = translated_port;
      clib_bihash_add_del_8_8 (&nm->forward_table, &kv, 1);

      /* 反向：translated_port+proto → inside源 */
      nat_reverse_key_t rkey;
      rkey.translated_port = translated_port;
      rkey.proto = ip4->protocol;
      clib_memset (rkey.__pad, 0, sizeof (rkey.__pad));

      nat_reverse_value_t rval;
      rval.orig_src_ip = ip4->src_address.as_u32;
      rval.orig_src_port = orig_port;
      rval.__pad = 0;

      clib_bihash_kv_8_8_t rkv;
      rkv.key = rkey.as_u64;
      rkv.value = rval.as_u64;
      clib_bihash_add_del_8_8 (&nm->reverse_table, &rkv, 1);

      nm->nat_sessions++;
    }
  /* 更新 last_seen（用 translated_port 做 vec 下标） */
  if (translated_port >= NAT_PORT_START && translated_port <= NAT_PORT_END)
    nm->session_last_seen[translated_port - NAT_PORT_START] = now;

  /* 改 src_ip + IP checksum */
  u32 old_ip = ip4->src_address.as_u32;
  ip_csum_t ip_sum = ip4->checksum;
  ip_sum = ip_csum_update (ip_sum, old_ip, nm->outside_ip.as_u32,
			   ip4_header_t, src_address);
  ip4->src_address = nm->outside_ip;
  ip4->checksum = ip_csum_fold (ip_sum);

  /* 改 src_port + L4 checksum */
  if (ip4->protocol == IP_PROTOCOL_TCP)
    {
      ip_csum_t sum = tcp->checksum;
      sum = ip_csum_update (sum, old_ip, nm->outside_ip.as_u32,
			    ip4_header_t, src_address);
      sum = ip_csum_update (sum, orig_port, translated_port,
			    tcp_header_t, src_port);
      tcp->checksum = ip_csum_fold (sum);
      tcp->src_port = translated_port;
    }
  else if (ip4->protocol == IP_PROTOCOL_UDP)
    {
      if (udp->checksum != 0)
	{
	  ip_csum_t sum = udp->checksum;
	  sum = ip_csum_update (sum, old_ip, nm->outside_ip.as_u32,
				ip4_header_t, src_address);
	  sum = ip_csum_update (sum, orig_port, translated_port,
				udp_header_t, src_port);
	  udp->checksum = ip_csum_fold (sum);
	}
      udp->src_port = translated_port;
    }
  else if (ip4->protocol == IP_PROTOCOL_ICMP)
    {
      icmp46_header_t *icmp = (icmp46_header_t *) l4;
      if (icmp->type == ICMP4_echo_request || icmp->type == ICMP4_echo_reply)
	{
	  u16 *p_id = (u16 *) (icmp + 1);
	  /* ICMP checksum 增量更新 identifier 变化 */
	  ip_csum_t sum = icmp->checksum;
	  sum = ip_csum_update (sum, orig_port, translated_port,
				icmp46_header_t, checksum);
	  icmp->checksum = ip_csum_fold (sum);
	  *p_id = translated_port;
	}
    }
}

static uword
nat44_in2out_node_fn (vlib_main_t *vm, vlib_node_runtime_t *node,
		      vlib_frame_t *frame)
{
  nat_main_t *nm = &nat_main;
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
	  u32 bi0 = from[0];
	  to_next[0] = bi0;
	  from += 1; to_next += 1;
	  n_left_from -= 1; n_left_to_next -= 1;
	  vlib_buffer_t *b0 = vlib_get_buffer (vm, bi0);
	  nat44_in2out_translate (b0, nm, now);

	  u32 next0;
	  vnet_feature_next (&next0, b0);
	  vlib_validate_buffer_enqueue_x1 (vm, node, next_index, to_next,
					   n_left_to_next, bi0, next0);
	}
      vlib_put_next_frame (vm, node, next_index, n_left_to_next);
    }
  return frame->n_vectors;
}

VLIB_REGISTER_NODE (nat44_in2out_node) =
{
  .name = "nat44-in2out",
  .function = nat44_in2out_node_fn,
  .vector_size = sizeof (u32),
  .type = VLIB_NODE_TYPE_INTERNAL,
  .n_next_nodes = NAT_N_NEXT,
  .next_nodes = { [NAT_NEXT_DROP] = "error-drop" },
};

VNET_FEATURE_INIT (nat44_in2out, static) =
{
  .arc_name = "ip4-unicast",
  .node_name = "nat44-in2out",
  .runs_before = VNET_FEATURES ("ip4-lookup"),
};

/* ============ out2in（回方向）============ */
always_inline void
nat44_out2in_translate (vlib_buffer_t *b0, nat_main_t *nm, f64 now)
{
  ip4_header_t *ip4 = (ip4_header_t *) vlib_buffer_get_current (b0);

  /* 只有 dst == outside_ip 的包才做反向转换 */
  if (ip4->dst_address.as_u32 != nm->outside_ip.as_u32)
    return;

  void *l4 = (void *) ip4 + ip4_header_bytes (ip4);
  udp_header_t *udp = (udp_header_t *) l4;
  tcp_header_t *tcp = (tcp_header_t *) l4;

  /* 构造反向 key：translated_port + proto */
  nat_reverse_key_t rkey;
  rkey.proto = ip4->protocol;
  clib_memset (rkey.__pad, 0, sizeof (rkey.__pad));

  u16 dst_port = 0;
  if (ip4->protocol == IP_PROTOCOL_TCP)
    dst_port = tcp->dst_port;
  else if (ip4->protocol == IP_PROTOCOL_UDP)
    dst_port = udp->dst_port;
  else if (ip4->protocol == IP_PROTOCOL_ICMP)
    {
      icmp46_header_t *icmp = (icmp46_header_t *) l4;
      if (icmp->type == ICMP4_echo_request || icmp->type == ICMP4_echo_reply)
	dst_port = *((u16 *) (icmp + 1)); /* identifier */
    }
  rkey.translated_port = dst_port;

  /* 查反向表 */
  clib_bihash_kv_8_8_t kv;
  kv.key = rkey.as_u64;
  if (clib_bihash_search_8_8 (&nm->reverse_table, &kv, &kv) != 0)
    return; /* 没有反向映射，不是 NAT 流量 */

  /* 解析原始 inside 源 */
  nat_reverse_value_t rval;
  rval.as_u64 = kv.value;
  u32 orig_ip = rval.orig_src_ip;
  u16 orig_port = rval.orig_src_port;
  /* 命中后更新 last_seen（用 translated_port=dst_port 做 vec 下标） */
  if (dst_port >= NAT_PORT_START && dst_port <= NAT_PORT_END)
    nm->session_last_seen[dst_port - NAT_PORT_START] = now;

  /* 改 dst_ip + IP checksum */
  u32 old_ip = ip4->dst_address.as_u32;
  ip_csum_t ip_sum = ip4->checksum;
  ip_sum = ip_csum_update (ip_sum, old_ip, orig_ip,
			   ip4_header_t, dst_address);
  ip4->dst_address.as_u32 = orig_ip;
  ip4->checksum = ip_csum_fold (ip_sum);

  /* 改 dst_port + L4 checksum */
  if (ip4->protocol == IP_PROTOCOL_TCP)
    {
      ip_csum_t sum = tcp->checksum;
      sum = ip_csum_update (sum, old_ip, orig_ip,
			    ip4_header_t, dst_address);
      sum = ip_csum_update (sum, dst_port, orig_port,
			    tcp_header_t, dst_port);
      tcp->checksum = ip_csum_fold (sum);
      tcp->dst_port = orig_port;
    }
  else if (ip4->protocol == IP_PROTOCOL_UDP)
    {
      if (udp->checksum != 0)
	{
	  ip_csum_t sum = udp->checksum;
	  sum = ip_csum_update (sum, old_ip, orig_ip,
				ip4_header_t, dst_address);
	  sum = ip_csum_update (sum, dst_port, orig_port,
				udp_header_t, dst_port);
	  udp->checksum = ip_csum_fold (sum);
	}
      udp->dst_port = orig_port;
    }
  else if (ip4->protocol == IP_PROTOCOL_ICMP)
    {
      icmp46_header_t *icmp = (icmp46_header_t *) l4;
      if (icmp->type == ICMP4_echo_request || icmp->type == ICMP4_echo_reply)
	{
	  u16 *p_id = (u16 *) (icmp + 1);
	  ip_csum_t sum = icmp->checksum;
	  sum = ip_csum_update (sum, dst_port, orig_port,
				icmp46_header_t, checksum);
	  icmp->checksum = ip_csum_fold (sum);
	  *p_id = orig_port;
	}
    }
}

static uword
nat44_out2in_node_fn (vlib_main_t *vm, vlib_node_runtime_t *node,
		      vlib_frame_t *frame)
{
  nat_main_t *nm = &nat_main;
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
	  u32 bi0 = from[0];
	  to_next[0] = bi0;
	  from += 1; to_next += 1;
	  n_left_from -= 1; n_left_to_next -= 1;
	  vlib_buffer_t *b0 = vlib_get_buffer (vm, bi0);
	  nat44_out2in_translate (b0, nm, now);

	  u32 next0;
	  vnet_feature_next (&next0, b0);
	  vlib_validate_buffer_enqueue_x1 (vm, node, next_index, to_next,
					   n_left_to_next, bi0, next0);
	}
      vlib_put_next_frame (vm, node, next_index, n_left_to_next);
    }
  return frame->n_vectors;
}
VLIB_REGISTER_NODE (nat44_out2in_node) =
{
  .name = "nat44-out2in",
  .function = nat44_out2in_node_fn,
  .vector_size = sizeof (u32),
  .type = VLIB_NODE_TYPE_INTERNAL,
  .n_next_nodes = NAT_N_NEXT,
  .next_nodes = { [NAT_NEXT_DROP] = "error-drop" },
};

/* out2in 挂在 ip4-unicast arc。
   注意：dst=VPP outside_ip 的包走 ip4-local arc（本地投递），
   不经过 ip4-unicast。因此 out2in 只能拦截"经路由转发的回包"，
   不能拦截"VPP 本地收到的回包"。
   完整的 ICMP NAT 需要挂 ip4-local arc + 接口 arc 注册，
   见 docs/04 的练习题。 */
VNET_FEATURE_INIT (nat44_out2in, static) =
{
  .arc_name = "ip4-unicast",
  .node_name = "nat44-out2in",
  .runs_before = VNET_FEATURES ("ip4-lookup"),
};
