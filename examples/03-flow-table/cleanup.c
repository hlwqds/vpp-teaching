/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * cleanup.c —— 超时清理 process node
 *
 * 第三阶段新概念：process node（协程式 node）。
 * 数据面 node（node.c）是"被包驱动"的——有包才执行。
 * process node 是"时间驱动"的——周期性醒来，不依赖包。
 *
 * 用途：周期性扫描 flow table，回收超过 timeout 未活动的流。
 *
 * 详解见 docs/03-flow-table.md。
 */

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vppinfra/error.h>
#include <vppinfra/bihash_16_8.h>

#include "flow_table.h"

/*
 * 扫描回调的上下文。
 * - now：当前时间
 * - to_delete：收集过期条目的 key vector（遍历中不删 bihash，
 *   遍历结束后统一删除，避免在遍历时修改容器导致崩溃）
 */
typedef struct
{
  f64 now;
  clib_bihash_kv_16_8_t *to_delete;
} cleanup_ctx_t;

/*
 * bihash foreach 回调：检查每个条目是否过期。
 * 过期则把 key 收集到 to_delete vector，返回 1（保留条目，稍后统一删）。
 * 不过期则返回 1（保留）。
 */
static int
flow_table_expire_callback (clib_bihash_kv_16_8_t *kv, void *arg)
{
  cleanup_ctx_t *ctx = (cleanup_ctx_t *) arg;
  flow_table_main_t *ftm = &flow_table_main;

  u32 index = kv->value;
  if (index >= vec_len (ftm->flows))
    return 1; /* 越界保护 */

  flow_record_t *fr = vec_elt_at_index (ftm->flows, index);
  if (!fr->in_use)
    return 1; /* 已标记可复用，跳过 */

  if (ctx->now - fr->last_seen > ftm->timeout)
    vec_add1 (ctx->to_delete, *kv); /* 收集，不立即删 */

  return 1; /* 始终保留（统一删除在回调后做） */
}

/*
 * Process node 处理函数。
 * 每 5 秒醒来扫描 bihash，收集过期条目，然后统一删除。
 */
static uword
flow_table_cleanup_process (vlib_main_t *vm, vlib_node_runtime_t *node,
			    vlib_frame_t *frame)
{
  while (1)
    {
      vlib_process_wait_for_event_or_clock (vm, 5.0);

      /* 消费 pending events（本阶段不用事件，只靠周期超时） */
      uword event_type;
      uword *event_data = 0;
      event_type = vlib_process_get_events (vm, &event_data);
      vec_reset_length (event_data);

      if (event_type != ~0)
	continue;

      /* 扫描 bihash，收集过期条目 */
      flow_table_main_t *ftm = &flow_table_main;
      cleanup_ctx_t ctx;
      ctx.now = vlib_time_now (vm);
      ctx.to_delete = 0;

      clib_bihash_foreach_key_value_pair_16_8 (&ftm->flow_table,
					       flow_table_expire_callback,
					       &ctx);

      /* 统一删除过期条目（遍历已结束，安全修改 bihash） */
      clib_bihash_kv_16_8_t *kv;
      vec_foreach (kv, ctx.to_delete)
	{
	  u32 index = kv->value;
	  if (index < vec_len (ftm->flows))
	    {
	      vec_elt_at_index (ftm->flows, index)->in_use = 0;
	      vec_add1 (ftm->free_indices, index);
	      ftm->active_flows--;
	    }
	  clib_bihash_add_del_16_8 (&ftm->flow_table, kv, 0 /* is_del */);
	}
      vec_free (ctx.to_delete);
    }

  return frame->n_vectors;
}

VLIB_REGISTER_NODE (flow_table_cleanup_node) =
{
  .name = "flow-table-cleanup",
  .function = flow_table_cleanup_process,
  .type = VLIB_NODE_TYPE_PROCESS,
  .vector_size = sizeof (u32),
};
