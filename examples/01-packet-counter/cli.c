/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * cli.c —— CLI 命令
 *
 * 提供两个命令：
 *   1. show packet-counter [clear]
 *      展示各协议 per-thread 聚合计数；可选 clear 清零。
 *
 *   2. packet-counter enable|disable <interface>
 *      在指定接口上启用/关闭 device-input feature arc 的 packet-counter node。
 *      这是"打开计数开关"的教学动作：注册了 node 不等于开始计数，
 *      还必须在接口上 enable feature。
 *
 * 设计说明：
 *   - 聚合在 CLI 读侧做（遍历 vec 求和），数据面 per-thread 无锁写。
 *   - 清零用 clib_memset，简单直接；教学场景无需 diff 清零。
 */

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vppinfra/error.h>
#include <vnet/feature/feature.h>

#include "packet_counter.h"

static const char *packet_counter_proto_names[PACKET_COUNTER_N_PROTO] = {
    [PACKET_COUNTER_PROTO_IPV4] = "IPv4",
    [PACKET_COUNTER_PROTO_IPV6] = "IPv6",
    [PACKET_COUNTER_PROTO_ARP] = "ARP",
    [PACKET_COUNTER_PROTO_OTHER] = "Other",
};

/* ---- show packet-counter [clear] ---- */

static clib_error_t *
show_packet_counter_command (vlib_main_t *vm,
			     unformat_input_t *input, vlib_cli_command_t *cmd)
{
  packet_counter_main_t *pcm = &packet_counter_main;
  int do_clear = 0;
  u64 totals[PACKET_COUNTER_N_PROTO] = {0};

  if (unformat (input, "clear"))
    do_clear = 1;

  /* 聚合 per-thread 计数 */
  packet_counter_per_thread_t *pt;
  vec_foreach (pt, pcm->counters)
    {
      for (int i = 0; i < PACKET_COUNTER_N_PROTO; i++)
	totals[i] += pt->packets[i];
    }

  vlib_cli_output (vm, "Packet Counter Statistics:");
  for (int i = 0; i < PACKET_COUNTER_N_PROTO; i++)
    {
      vlib_cli_output (vm, "  %-8s %llu",
		       packet_counter_proto_names[i], totals[i]);
    }

  u64 grand_total = 0;
  for (int i = 0; i < PACKET_COUNTER_N_PROTO; i++)
    grand_total += totals[i];
  vlib_cli_output (vm, "  -----------------------------");
  vlib_cli_output (vm, "  %-8s %llu", "Total", grand_total);

  if (do_clear)
    {
      vec_foreach (pt, pcm->counters)
	clib_memset (pt->packets, 0, sizeof (pt->packets));
      vlib_cli_output (vm, "(counters cleared)");
    }

  return 0;
}

/*
 * CLI 命令注册。
 * path = "show packet-counter" 让命令成为 `show packet-counter`。
 */
VLIB_CLI_COMMAND (show_packet_counter_cmd, static) =
{
  .path = "show packet-counter",
  .short_help = "Show packet counter statistics [clear]",
  .function = show_packet_counter_command,
};

/* ---- packet-counter enable|disable <interface> ---- */

/*
 * 在接口上 enable/disable device-input feature arc 的 packet-counter node。
 *
 * 这是 VPP feature 模型的核心操作：
 *   vnet_feature_enable_disable(arc_name, node_name, sw_if_index, enable, ...)
 *   arc_name  = "device-input"（node.c 里 VNET_FEATURE_INIT 注册的 arc）
 *   node_name = "packet-counter"
 *
 * 教学点：feature arc 只是声明 node 在 arc 上的"位置"，
 * 必须在接口上 enable 之后，经过该接口的包才会流过我们的 node。
 */
static clib_error_t *
packet_counter_enable_disable_command (vlib_main_t *vm,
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
      vlib_cli_output (vm, "Usage: packet-counter enable|disable <interface>");
      vlib_cli_output (vm, "  interface 用 show interface 查 sw_if_index，"
			   "  或用完整名如 GigabitEthernet0/0/0");
      return 0;
    }

  int rv = vnet_feature_enable_disable (
      "device-input", "packet-counter", sw_if_index, enable_disable,
      NULL /* opaque */, 0 /* opaque_length */);
  if (rv)
    {
      vlib_cli_output (vm, "vnet_feature_enable_disable returned %d", rv);
      return clib_error_return (0, "feature enable/disable failed");
    }

  vlib_cli_output (vm, "packet-counter %s on interface %U",
		   enable_disable ? "enabled" : "disabled",
		   format_vnet_sw_if_index_name, vnm, sw_if_index);
  return 0;
}

VLIB_CLI_COMMAND (packet_counter_enable_cmd, static) =
{
  .path = "packet-counter",
  .short_help = "packet-counter enable|disable <interface>",
  .function = packet_counter_enable_disable_command,
};
