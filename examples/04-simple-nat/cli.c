/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * cli.c —— NAT44 SNAT 学习版 CLI 命令
 *
 * 命令：
 *   1. nat44 outside-ip <ip>                # 设置 NAT 公网 IP
 *   2. nat44 in2out enable|disable <ifc>     # 在 inside 接口启用出方向
 *   3. nat44 out2in enable|disable <ifc>     # 在 outside 接口启用回方向
 *   4. show nat44 sessions                   # 显示会话表
 *   5. clear nat44 sessions                  # 清空会话
 */

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vppinfra/error.h>
#include <vnet/feature/feature.h>
#include <vnet/ip/format.h>
#include <vppinfra/bihash_8_8.h>

#include "nat.h"

/* ---- show nat44 sessions ---- */

static int
nat_show_forward_callback (clib_bihash_kv_8_8_t *kv, void *arg)
{
  vlib_main_t *vm = (vlib_main_t *) arg;
  nat_forward_key_t fkey;
  fkey.as_u64 = kv->key;
  u16 tport = (u16) kv->value;
  const char *pname = (fkey.proto == 6) ? "TCP" :
		      (fkey.proto == 17) ? "UDP" :
		      (fkey.proto == 1) ? "ICMP" : "?";

  vlib_cli_output (vm, "  %U:%d (%s) -> :%d",
		  format_ip4_address, &fkey.src_ip,
		  clib_net_to_host_u16 (fkey.src_port), pname,
		  clib_net_to_host_u16 (tport));
  return 1;
}

static clib_error_t *
show_nat44_command (vlib_main_t *vm, unformat_input_t *input,
		   vlib_cli_command_t *cmd)
{
  nat_main_t *nm = &nat_main;

  vlib_cli_output (vm, "NAT44 SNAT 学习版:");
  vlib_cli_output (vm, "  outside IP: %U", format_ip4_address,
		  &nm->outside_ip);
  vlib_cli_output (vm, "  next port:  %d", nm->next_port);
  vlib_cli_output (vm, "  sessions:   %llu", nm->nat_sessions);
  vlib_cli_output (vm, "");

  if (nm->nat_sessions == 0)
    {
      vlib_cli_output (vm, "  (no sessions)");
      return 0;
    }

  vlib_cli_output (vm, "  Inside Source           Translated Port");
  clib_bihash_foreach_key_value_pair_8_8 (&nm->forward_table,
					  nat_show_forward_callback, vm);
  return 0;
}

VLIB_CLI_COMMAND (show_nat44_cmd, static) =
{
  .path = "show nat44 sessions",
  .short_help = "Show NAT44 sessions",
  .function = show_nat44_command,
};

/* ---- nat44 outside-ip <ip> ---- */

static clib_error_t *
nat44_outside_ip_command (vlib_main_t *vm, unformat_input_t *input,
			  vlib_cli_command_t *cmd)
{
  nat_main_t *nm = &nat_main;
  ip4_address_t addr;

  if (!unformat (input, "%U", unformat_ip4_address, &addr))
    {
      vlib_cli_output (vm, "Outside IP: %U", format_ip4_address,
		      &nm->outside_ip);
      vlib_cli_output (vm, "Usage: nat44 outside-ip <a.b.c.d>");
      return 0;
    }
  nm->outside_ip = addr;
  vlib_cli_output (vm, "Outside IP = %U", format_ip4_address,
		  &nm->outside_ip);
  return 0;
}

VLIB_CLI_COMMAND (nat44_outside_ip_cmd, static) =
{
  .path = "nat44 outside-ip",
  .short_help = "Set NAT44 outside IP",
  .function = nat44_outside_ip_command,
};

/* ---- nat44 in2out enable|disable <interface> ---- */

static clib_error_t *
nat44_in2out_enable_command (vlib_main_t *vm, unformat_input_t *input,
			     vlib_cli_command_t *cmd)
{
  vnet_main_t *vnm = vnet_get_main ();
  u32 sw_if_index = ~0;
  int enable = 1, got = 0;

  while (unformat_check_input (input) != UNFORMAT_END_OF_INPUT)
    {
      if (unformat (input, "enable")) enable = 1;
      else if (unformat (input, "disable")) enable = 0;
      else if (unformat (input, "%U", unformat_vnet_sw_interface, vnm,
			 &sw_if_index)) got = 1;
      else break;
    }

  if (!got)
    {
      vlib_cli_output (vm, "Usage: nat44 in2out enable|disable <inside-ifc>");
      return 0;
    }

  int rv = vnet_feature_enable_disable ("ip4-unicast", "nat44-in2out",
					sw_if_index, enable, NULL, 0);
  if (rv)
    return clib_error_return (0, "failed (rv=%d)", rv);

  vlib_cli_output (vm, "nat44-in2out %s on %U",
		   enable ? "enabled" : "disabled",
		   format_vnet_sw_if_index_name, vnm, sw_if_index);
  return 0;
}

VLIB_CLI_COMMAND (nat44_in2out_cmd, static) =
{
  .path = "nat44 in2out",
  .short_help = "nat44 in2out enable|disable <inside-interface>",
  .function = nat44_in2out_enable_command,
};

/* ---- nat44 out2in enable|disable <interface> ---- */

static clib_error_t *
nat44_out2in_enable_command (vlib_main_t *vm, unformat_input_t *input,
			     vlib_cli_command_t *cmd)
{
  vnet_main_t *vnm = vnet_get_main ();
  u32 sw_if_index = ~0;
  int enable = 1, got = 0;

  while (unformat_check_input (input) != UNFORMAT_END_OF_INPUT)
    {
      if (unformat (input, "enable")) enable = 1;
      else if (unformat (input, "disable")) enable = 0;
      else if (unformat (input, "%U", unformat_vnet_sw_interface, vnm,
			 &sw_if_index)) got = 1;
      else break;
    }

  if (!got)
    {
      vlib_cli_output (vm, "Usage: nat44 out2in enable|disable <outside-ifc>");
      return 0;
    }

  int rv = vnet_feature_enable_disable ("ip4-unicast", "nat44-out2in",
					sw_if_index, enable, NULL, 0);
  if (rv)
    return clib_error_return (0, "failed (rv=%d)", rv);

  vlib_cli_output (vm, "nat44-out2in %s on %U",
		   enable ? "enabled" : "disabled",
		   format_vnet_sw_if_index_name, vnm, sw_if_index);
  return 0;
}

VLIB_CLI_COMMAND (nat44_out2in_cmd, static) =
{
  .path = "nat44 out2in",
  .short_help = "nat44 out2in enable|disable <outside-interface>",
  .function = nat44_out2in_enable_command,
};

/* ---- clear nat44 sessions ---- */

static clib_error_t *
clear_nat44_command (vlib_main_t *vm, unformat_input_t *input,
		     vlib_cli_command_t *cmd)
{
  nat_main_t *nm = &nat_main;
  clib_bihash_free_8_8 (&nm->forward_table);
  clib_bihash_free_8_8 (&nm->reverse_table);
  clib_bihash_init_8_8 (&nm->forward_table, "nat forward", nm->buckets,
			nm->memory_size);
  clib_bihash_init_8_8 (&nm->reverse_table, "nat reverse", nm->buckets,
			nm->memory_size);
  nm->next_port = NAT_PORT_START;
  nm->nat_sessions = 0;
  vlib_cli_output (vm, "NAT44 sessions cleared");
  return 0;
}

VLIB_CLI_COMMAND (clear_nat44_cmd, static) =
{
  .path = "clear nat44 sessions",
  .short_help = "Clear all NAT44 sessions",
  .function = clear_nat44_command,
};
