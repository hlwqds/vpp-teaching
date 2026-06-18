/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * cleanup.c —— NAT 会话超时回收 process node
 *
 * 复用模块 3 Flow Table 的 process node 模式：
 *   1. 每 5 秒醒来
 *   2. 扫描 session_last_seen vec，收集过期端口
 *   3. 遍历结束后统一删除 forward + reverse 表条目
 *   4. 回收端口（标记可复用）
 */

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vppinfra/error.h>
#include <vppinfra/bihash_8_8.h>

#include "nat.h"

static uword
nat_cleanup_process (vlib_main_t *vm, vlib_node_runtime_t *node,
		     vlib_frame_t *frame)
{
  nat_main_t *nm = &nat_main;
  u16 *to_reclaim = 0; /* 收集过期的 translated_port */

  while (1)
    {
      vlib_process_wait_for_event_or_clock (vm, 5.0);

      uword event_type;
      uword *event_data = 0;
      event_type = vlib_process_get_events (vm, &event_data);
      vec_reset_length (event_data);
      if (event_type != (uword) ~0)
	continue;

      /* 扫描 last_seen，收集过期端口 */
      f64 now = vlib_time_now (vm);
      vec_reset_length (to_reclaim);

      u32 port;
      for (port = NAT_PORT_START; port <= NAT_PORT_END; port++)
	{
	  u32 idx = port - NAT_PORT_START;
	  if (idx >= vec_len (nm->session_last_seen))
	    continue;
	  f64 last = nm->session_last_seen[idx];
	  if (last > 0.0 && (now - last) > nm->timeout)
	    vec_add1 (to_reclaim, (u16) port);
	}

      if (vec_len (to_reclaim) == 0)
	continue;

      /* 统一删除：需要查 forward 表找到原始 key 来删 reverse */
      /* 遍历 forward 表，找到 value == expired_port 的条目 */
      u16 *pp;
      vec_foreach (pp, to_reclaim)
	{
	  u16 tport = *pp;
	  /* 用 reverse 表查原始 inside 源（tport+proto 未知，逐 proto 试）*/
	  int proto;
	  for (proto = 1; proto <= 17; proto++)
	    {
	      if (proto > 1 && proto < 6)
		continue; /* 跳过不常用协议 */
	      if (proto > 6 && proto < 17)
		continue;

	      nat_reverse_key_t rkey;
	      rkey.translated_port = tport;
	      rkey.proto = proto;
	      clib_memset (rkey.__pad, 0, sizeof (rkey.__pad));

	      clib_bihash_kv_8_8_t rkv;
	      rkv.key = rkey.as_u64;
	      if (clib_bihash_search_8_8 (&nm->reverse_table, &rkv, &rkv) == 0)
		{
		  /* 删 reverse */
		  clib_bihash_add_del_8_8 (&nm->reverse_table, &rkv, 0);

		  /* 用 reverse value 构造 forward key 来删 forward */
		  nat_reverse_value_t rval;
		  rval.as_u64 = rkv.value;
		  nat_forward_key_t fkey;
		  fkey.src_ip = rval.orig_src_ip;
		  fkey.src_port = rval.orig_src_port;
		  fkey.proto = proto;
		  fkey.__pad = 0;

		  clib_bihash_kv_8_8_t fkv;
		  fkv.key = fkey.as_u64;
		  fkv.value = tport;
		  clib_bihash_add_del_8_8 (&nm->forward_table, &fkv, 0);

		  nm->session_last_seen[tport - NAT_PORT_START] = 0.0;
		  if (nm->nat_sessions > 0)
		    nm->nat_sessions--;
		  break; /* 该端口只可能有一个 proto */
		}
	    }
	}

      vec_free (to_reclaim);
    }

  return frame->n_vectors;
}

VLIB_REGISTER_NODE (nat_cleanup_node) =
{
  .name = "nat-cleanup",
  .function = nat_cleanup_process,
  .type = VLIB_NODE_TYPE_PROCESS,
  .vector_size = sizeof (u32),
};
