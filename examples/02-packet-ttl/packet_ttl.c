/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * packet_ttl.c —— 插件的 "main.c"
 *
 * 职责（与第一阶段 packet_counter.c 结构一致）：
 *   1. 定义全局 main 单例
 *   2. VLIB_PLUGIN_REGISTER —— 告诉 VPP 这是个可加载的插件
 *   3. VLIB_INIT_FUNCTION —— 预分配 per-thread 计数槽
 */

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vppinfra/error.h>
#include <vnet/plugin/plugin.h>   /* VLIB_PLUGIN_REGISTER 宏 */
#include <vpp/app/version.h>      /* VPP_BUILD_VER 宏 */

#include "packet_ttl.h"

/* 全局 main 单例。 */
packet_ttl_main_t packet_ttl_main;

VLIB_PLUGIN_REGISTER () =
{
  .version = VPP_BUILD_VER,
  .description = "Packet TTL decrement (VPP teaching project - stage 2)",
};

static clib_error_t *
packet_ttl_init (vlib_main_t *vm)
{
  packet_ttl_main_t *ptm = &packet_ttl_main;
  u32 n_threads = vlib_get_n_threads ();
  vec_validate (ptm->counters, n_threads);
  return 0;
}

VLIB_INIT_FUNCTION (packet_ttl_init);
