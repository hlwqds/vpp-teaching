/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * cli.c —— CLI 命令
 *
 * 提供两个命令（结构与第一阶段 packet_counter 一致）：
 *   1. show packet-ttl [clear]
 *      展示 processed / expired 聚合计数；可选 clear 清零。
 *
 *   2. packet-ttl enable|disable <interface>
 *      在指定接口上启用/关闭 ip4-unicast feature arc 的 packet-ttl node。
 *
 * 统计口径（与 node.c 字段严格对齐）：
 *   processed = 成功递减 TTL 并转发的 IPv4 包数（TTL > 1 的包）
 *   expired   = TTL 即将归零被丢弃的包数（TTL <= 1 的包）
 *   两者互斥：一个包要么 processed，要么 expired，不会重复计。
 */

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vppinfra/error.h>
#include <vnet/feature/feature.h>

#include "packet_ttl.h"

/* ---- show packet-ttl [clear] ---- */

static clib_error_t *
show_packet_ttl_command (vlib_main_t *vm,
			 unformat_input_t *input, vlib_cli_command_t *cmd)
{
  packet_ttl_main_t *ptm = &packet_ttl_main;
  int do_clear = 0;
  u64 total_processed = 0;
  u64 total_expired = 0;

  if (unformat (input, "clear"))
    do_clear = 1;

  /* 聚合 per-thread 计数 */
  packet_ttl_per_thread_t *pt;
  vec_foreach (pt, ptm->counters)
    {
      total_processed += pt->processed;
      total_expired += pt->expired;
    }

  vlib_cli_output (vm, "Packet TTL Statistics:");
  vlib_cli_output (vm, "  %-20s %llu", "processed (TTL--)", total_processed);
  vlib_cli_output (vm, "  %-20s %llu", "expired (dropped)", total_expired);
  vlib_cli_output (vm, "  -----------------------------");
  vlib_cli_output (vm, "  %-20s %llu", "Total", total_processed + total_expired);

  if (do_clear)
    {
      vec_foreach (pt, ptm->counters)
	{
	  pt->processed = 0;
	  pt->expired = 0;
	}
      vlib_cli_output (vm, "(counters cleared)");
    }

  return 0;
}

VLIB_CLI_COMMAND (show_packet_ttl_cmd, static) =
{
  .path = "show packet-ttl",
  .short_help = "Show packet TTL statistics [clear]",
  .function = show_packet_ttl_command,
};

/* ---- packet-ttl enable|disable <interface> ---- */

static clib_error_t *
packet_ttl_enable_disable_command (vlib_main_t *vm,
				   unformat_input_t *input,
				   vlib_cli_command_t *cmd)
{
  vnet_main_t *vnm = vnet_get_main ();
  u32 sw_if_index = ~0;
  int enable_disable = 1;
  int got_ifc = 0;

  while (unformat_check_input (input) != UNFORMAT_END_OF_INPUT)
    {
      if (unformat (input, "enable"))
	enable_disable = 1;
      else if (unformat (input, "disable"))
	enable_disable = 0;
      else if (unformat (input, "%U", unformat_vnet_sw_interface, vnm,
			 &sw_if_index))
	got_ifc = 1;
      else
	break;
    }

  if (got_ifc == 0)
    {
      vlib_cli_output (vm, "Usage: packet-ttl enable|disable <interface>");
      vlib_cli_output (vm, "  用 show interface 查接口名（如 tap0）");
      return 0;
    }

  int rv = vnet_feature_enable_disable (
      "ip4-unicast", "packet-ttl", sw_if_index, enable_disable, NULL, 0);
  if (rv)
    {
      vlib_cli_output (vm, "vnet_feature_enable_disable returned %d", rv);
      return clib_error_return (0, "feature enable/disable failed");
    }

  vlib_cli_output (vm, "packet-ttl %s on interface %U",
		   enable_disable ? "enabled" : "disabled",
		   format_vnet_sw_if_index_name, vnm, sw_if_index);
  return 0;
}

VLIB_CLI_COMMAND (packet_ttl_enable_cmd, static) =
{
  .path = "packet-ttl",
  .short_help = "packet-ttl enable|disable <interface>",
  .function = packet_ttl_enable_disable_command,
};
