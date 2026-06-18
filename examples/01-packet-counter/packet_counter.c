/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * packet_counter.c —— 插件的 "main.c"
 *
 * 职责（对照 VPP 插件惯用法，见官方 add_plugin 文档）：
 *   1. 定义全局 main 单例
 *   2. VLIB_PLUGIN_REGISTER —— 告诉 VPP 这是个可加载的 .so 插件
 *   3. VLIB_INIT_FUNCTION —— 插件初始化：预分配 per-thread 计数槽
 *
 * 注意：这里不做 feature enable。feature 的 enable 放在独立的 CLI 命令
 * （packet-counter enable/disable <interface>），让学习者明确地"打开开关"
 * 才会开始计数——这本身是个教学点（feature arc 默认不启用）。
 */

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vppinfra/error.h>
#include <vnet/plugin/plugin.h>
#include <vpp/app/version.h>
#include <vlibmemory/api.h>
#include <vlibapi/api.h>
#include <vlibapi/api_helper_macros.h>

#include "packet_counter.h"
#include <packet_counter/packet_counter.api_enum.h>
#include <packet_counter/packet_counter.api_types.h>
#include <packet_counter/packet_counter.api.h>

/* 全局 main 单例。所有计数都在这里。 */
packet_counter_main_t packet_counter_main;

/* ---- 插件注册：VPP 靠 dlsym 找到这个符号才会加载本 .so ---- */
VLIB_PLUGIN_REGISTER () =
{
  .version = VPP_BUILD_VER,
  .description = "Packet Counter (VPP teaching project)",
};

/* ---- 初始化函数 ---- */
/* 前向声明：setup_message_id_table 在文件末尾的 .api.c 里定义 */
static u16 setup_message_id_table (void);

/*
 * 在 VPP 启动早期运行。预分配 per-thread 计数槽 + 注册 Binary API 消息。
 */
static clib_error_t *
packet_counter_init (vlib_main_t *vm)
{
  packet_counter_main_t *pcm = &packet_counter_main;

  /* 预分配槽位。vec_validate 保证下标 0..n-1 可用且清零。 */
  u32 n_threads = vlib_get_n_threads ();
  vec_validate (pcm->counters, n_threads);

  /* 注册 Binary API 消息（对照 mactime 的 setup_message_id_table 调用） */
  pcm->msg_id_base = setup_message_id_table ();

  return 0; /* no error */
}

VLIB_INIT_FUNCTION (packet_counter_init);
/* ---- Binary API handler ---- */

/*
 * 处理 packet_counter_dump 请求：聚合计数，逐个协议发送 details。
 *
 * 对照 mactime_dump_t_handler 的 stream reply 模式：
 *   1. vl_api_client_index_to_registration 获取客户端
 *   2. 逐条 vl_msg_api_alloc + vl_api_send_msg 发 details
 */
static void
vl_api_packet_counter_dump_t_handler (vl_api_packet_counter_dump_t *mp)
{
  packet_counter_main_t *pcm = &packet_counter_main;
  vl_api_registration_t *rp;
  rp = vl_api_client_index_to_registration (mp->client_index);
  if (rp == 0)
    return;
  u64 totals[PACKET_COUNTER_N_PROTO] = {0};
  int i;

  /* 聚合 per-thread 计数 */
  packet_counter_per_thread_t *pt;
  vec_foreach (pt, pcm->counters)
    for (i = 0; i < PACKET_COUNTER_N_PROTO; i++)
      totals[i] += pt->packets[i];
  /* 逐个协议发送 details */
  for (i = 0; i < PACKET_COUNTER_N_PROTO; i++)
    {
      vl_api_packet_counter_details_t *ep;
      ep = vl_msg_api_alloc (sizeof (*ep));
      clib_memset (ep, 0, sizeof (*ep));
      ep->_vl_msg_id = clib_host_to_net_u16 (
	VL_API_PACKET_COUNTER_DETAILS);
      ep->context = mp->context;
      ep->retval = 0;
      ep->proto = (u8) i;
      ep->packets = clib_host_to_net_u64 (totals[i]);
      vl_api_send_msg (rp, (u8 *) ep);
    }
}
/* 生成的 API 注册代码必须在所有 handler 之后 include（对照 mactime.c） */
#include <packet_counter/packet_counter.api.c>
