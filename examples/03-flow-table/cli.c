/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * cli.c —— CLI 命令
 *
 * 命令：
 *   1. show flow-table [detail]
 *      展示当前所有活跃流（五元组 + 计数 + 最后活动时间）
 *   2. flow-table enable|disable <interface>
 *      在接口上启用/关闭 flow-table feature
 *   3. clear flow-table
 *      清空所有流记录
 *   4. flow-table timeout <seconds>
 *      设置超时秒数
 */

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vppinfra/error.h>
#include <vnet/feature/feature.h>
#include <vnet/ip/format.h>
#include <vppinfra/bihash_16_8.h>

#include "flow_table.h"

/* ---- show flow-table ---- */

static clib_error_t *
show_flow_table_command (vlib_main_t *vm, unformat_input_t *input,
			 vlib_cli_command_t *cmd)
{
  flow_table_main_t *ftm = &flow_table_main;
  f64 now = vlib_time_now (vm);

  vlib_cli_output (vm, "Flow Table Statistics:");
  vlib_cli_output (vm, "  active flows:   %llu", ftm->active_flows);
  vlib_cli_output (vm, "  total created:  %llu", ftm->total_flows);
  vlib_cli_output (vm, "  timeout:        %.1f seconds", ftm->timeout);
  vlib_cli_output (vm, "");

  if (ftm->active_flows == 0)
    {
      vlib_cli_output (vm, "  (no active flows)");
      return 0;
    }

  vlib_cli_output (vm, "%-18s %-18s %-6s %-6s %-6s %-8s %s",
		   "SrcIP", "DstIP", "Proto", "SPort", "DPort", "Pkts",
		   "Age(s)");

  /* 遍历 flow record vector 展示活跃流 */
  flow_record_t *fr;
  vec_foreach (fr, ftm->flows)
    {
      if (!fr->in_use)
	continue;
      u8 proto = fr->key.proto;
      const char *pname = (proto == 6) ? "TCP" :
			  (proto == 17) ? "UDP" :
			  (proto == 1) ? "ICMP" : "?";
      vlib_cli_output (vm, "%-18U %-18U %-6s %-6d %-6d %-8llu %.1f",
		       format_ip4_address, &fr->key.src_ip,
		       format_ip4_address, &fr->key.dst_ip,
		       pname,
		       clib_net_to_host_u16 (fr->key.src_port),
		       clib_net_to_host_u16 (fr->key.dst_port),
		       fr->packet_count, now - fr->last_seen);
    }

  return 0;
}

VLIB_CLI_COMMAND (show_flow_table_cmd, static) =
{
  .path = "show flow-table",
  .short_help = "Show flow table entries",
  .function = show_flow_table_command,
};

/* ---- flow-table enable|disable <interface> ---- */

static clib_error_t *
flow_table_enable_disable_command (vlib_main_t *vm, unformat_input_t *input,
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
      vlib_cli_output (vm, "Usage: flow-table enable|disable <interface>");
      return 0;
    }

  int rv = vnet_feature_enable_disable ("ip4-unicast", "flow-table",
					sw_if_index, enable_disable, NULL, 0);
  if (rv)
    return clib_error_return (0, "feature enable/disable failed (rv=%d)", rv);

  vlib_cli_output (vm, "flow-table %s on interface %U",
		   enable_disable ? "enabled" : "disabled",
		   format_vnet_sw_if_index_name, vnm, sw_if_index);
  return 0;
}

VLIB_CLI_COMMAND (flow_table_enable_cmd, static) =
{
  .path = "flow-table enable",
  .short_help = "flow-table enable|disable <interface>",
  .function = flow_table_enable_disable_command,
};

/* ---- clear flow-table ---- */

static clib_error_t *
clear_flow_table_command (vlib_main_t *vm, unformat_input_t *input,
			  vlib_cli_command_t *cmd)
{
  flow_table_main_t *ftm = &flow_table_main;

  /* 清空 bihash：free + init（reset 宏未实例化，用 free+init 替代） */
  clib_bihash_free_16_8 (&ftm->flow_table);
  clib_bihash_init_16_8 (&ftm->flow_table, "flow table", ftm->buckets,
			 ftm->memory_size);

  /* 重置所有 flow record + 计数 */
  flow_record_t *fr;
  vec_foreach (fr, ftm->flows)
    fr->in_use = 0;
  vec_reset_length (ftm->free_indices);
  ftm->active_flows = 0;

  vlib_cli_output (vm, "Flow table cleared");
  return 0;
}

VLIB_CLI_COMMAND (clear_flow_table_cmd, static) =
{
  .path = "clear flow-table",
  .short_help = "Clear all flow table entries",
  .function = clear_flow_table_command,
};

/* ---- flow-table timeout <seconds> ---- */

static clib_error_t *
flow_table_timeout_command (vlib_main_t *vm, unformat_input_t *input,
			    vlib_cli_command_t *cmd)
{
  flow_table_main_t *ftm = &flow_table_main;
  f64 timeout;

  if (!unformat (input, "%f", &timeout))
    {
      vlib_cli_output (vm, "Current timeout: %.1f seconds", ftm->timeout);
      vlib_cli_output (vm, "Usage: flow-table timeout <seconds>");
      return 0;
    }

  if (timeout < 1.0)
    {
      vlib_cli_output (vm, "Timeout must be >= 1 second");
      return clib_error_return (0, "invalid timeout");
    }

  ftm->timeout = timeout;
  vlib_cli_output (vm, "Timeout set to %.1f seconds", ftm->timeout);
  return 0;
}

VLIB_CLI_COMMAND (flow_table_timeout_cmd, static) =
{
  .path = "flow-table timeout",
  .short_help = "Set flow timeout in seconds",
  .function = flow_table_timeout_command,
};
