/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * flow_table.c —— 插件的 "main.c" + bihash 初始化
 *
 * 职责：
 *   1. 定义全局 main 单例
 *   2. VLIB_PLUGIN_REGISTER
 *   3. VLIB_INIT_FUNCTION —— 初始化 bihash + 默认参数
 */

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vppinfra/error.h>
#include <vnet/plugin/plugin.h>
#include <vpp/app/version.h>

#include "flow_table.h"

flow_table_main_t flow_table_main;

VLIB_PLUGIN_REGISTER () =
{
  .version = VPP_BUILD_VER,
  .description = "Flow Table (VPP teaching project - stage 3)",
};

static clib_error_t *
flow_table_init (vlib_main_t *vm)
{
  flow_table_main_t *ftm = &flow_table_main;

  ftm->timeout = FLOW_TABLE_DEFAULT_TIMEOUT;
  ftm->buckets = FLOW_TABLE_NUM_BUCKETS;
  ftm->memory_size = FLOW_TABLE_MEMORY_SIZE;

  /*
   * bihash 初始化。
   *
   * clib_bihash_init_16_8(table, name, num_buckets, memory_size)
   *   - name：调试用标识
   *   - num_buckets：桶数（建议 ≈ 预期条目数的 1/8）
   *   - memory_size：预分配内存（不够会自动扩展）
   *
   * bihash 的核心优势：读路径无锁（用 RCU-like 原子操作），
   * 多个 worker thread 可以并发查表不阻塞。写路径用 bucket 级自旋锁。
   */
  clib_bihash_init_16_8 (&ftm->flow_table, "flow table", ftm->buckets,
			 ftm->memory_size);

  return 0;
}

VLIB_INIT_FUNCTION (flow_table_init);
