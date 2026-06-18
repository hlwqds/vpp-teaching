/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * nat.c —— 插件 main + 双 bihash 初始化
 */

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vppinfra/error.h>
#include <vnet/plugin/plugin.h>
#include <vpp/app/version.h>
#include <vppinfra/bihash_8_8.h>

#include "nat.h"

nat_main_t nat_main;

VLIB_PLUGIN_REGISTER () =
{
  .version = VPP_BUILD_VER,
  .description = "Simple NAT44 SNAT 学习版 (VPP teaching project - stage 4)",
};

static clib_error_t *
nat_init (vlib_main_t *vm)
{
  nat_main_t *nm = &nat_main;

  nm->next_port = NAT_PORT_START;
  nm->buckets = NAT_NUM_BUCKETS;
  nm->memory_size = NAT_MEMORY_SIZE;
  nm->timeout = NAT_DEFAULT_TIMEOUT;

  /* 预分配 last_seen vec（覆盖所有可能端口） */
  u32 max_ports = NAT_PORT_END - NAT_PORT_START + 1;
  vec_validate_init_empty (nm->session_last_seen, max_ports - 1, 0.0);

  clib_bihash_init_8_8 (&nm->forward_table, "nat forward", nm->buckets,
			nm->memory_size);
  clib_bihash_init_8_8 (&nm->reverse_table, "nat reverse", nm->buckets,
			nm->memory_size);
  return 0;
}

VLIB_INIT_FUNCTION (nat_init);
