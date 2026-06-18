/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * node.c —— Packet Counter 的 graph node（数据面核心）
 *
 * 本文件实现 VPP 矢量处理的精髓：一个 node 收到一批包（vector），
 * 用 dual-loop 结构批量处理，对每个包按 ethertype 分类计数，
 * 然后原样转给 ethernet-input。
 *
 * 代码结构对照 VPP 自带插件（如 mactime/node.c）的惯用法：
 *   1. trace 结构 + format 函数（调试用）
 *   2. node 处理函数（普通函数，在 VLIB_REGISTER_NODE 里显式 .function 绑定）
 *   3. VLIB_REGISTER_NODE —— 把 node 登记进 graph
 *   4. VNET_FEATURE_INIT  —— 把 node 挂到 device-input feature arc
 *
 * 这是整个教学项目最该逐行读懂的文件，详解见 docs/01-packet-counter.md。
 */

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vppinfra/error.h>
#include <vnet/ethernet/ethernet.h>

#include "packet_counter.h"

/* ---- trace 支持（CLI `trace` 调试用，不影响正常路径性能）---- */

typedef struct
{
  u32 sw_if_index;
  u32 next_index;
  packet_counter_proto_t proto;
} packet_counter_trace_t;

static u8 *
format_packet_counter_trace (u8 *s, va_list *args)
{
  CLIB_UNUSED (vlib_main_t *vm) = va_arg (*args, vlib_main_t *);
  CLIB_UNUSED (vlib_node_t *node) = va_arg (*args, vlib_node_t *);
  packet_counter_trace_t *t = va_arg (*args, packet_counter_trace_t *);

  static const char *proto_names[PACKET_COUNTER_N_PROTO] = {
    [PACKET_COUNTER_PROTO_IPV4] = "IPv4",
    [PACKET_COUNTER_PROTO_IPV6] = "IPv6",
    [PACKET_COUNTER_PROTO_ARP] = "ARP",
    [PACKET_COUNTER_PROTO_OTHER] = "Other",
  };

  s = format (s, "PACKET_COUNTER: sw_if_index %u, proto %s, next %u\n",
	      t->sw_if_index,
	      proto_names[t->proto] ? proto_names[t->proto] : "?",
	      t->next_index);
  return s;
}

/* ---- inline 计数（hot path，不放 header 避免污染命名空间）---- */

/*
 * 对当前 thread 的某协议计数 +1。
 * thread_index 来自 vm，保证每个 worker 只写自己的槽，无锁。
 * vec_validate 保证槽位存在（首次访问时按需扩容）。
 */
always_inline void
packet_counter_bump (u32 thread_index, packet_counter_proto_t proto)
{
  packet_counter_main_t *pcm = &packet_counter_main;
  vec_validate (pcm->counters, thread_index);
  pcm->counters[thread_index].packets[proto]++;
}

/*
 * 按以太网 ethertype 把包分类。
 *
 * 我们挂在 device-input arc 的 ethernet-input 之前，
 * 此时 current_data 指向以太网帧头。
 * 14 字节帧头里 offset 12-13 是 ethertype（网络字节序）。
 */
always_inline packet_counter_proto_t
packet_counter_classify (vlib_buffer_t *b0)
{
  ethernet_header_t *e0 = (ethernet_header_t *) vlib_buffer_get_current (b0);
  u16 type = clib_net_to_host_u16 (e0->type);

  switch (type)
    {
    case ETHERNET_TYPE_IP4:
      return PACKET_COUNTER_PROTO_IPV4;
    case ETHERNET_TYPE_IP6:
      return PACKET_COUNTER_PROTO_IPV6;
    case ETHERNET_TYPE_ARP:
      return PACKET_COUNTER_PROTO_ARP;
    default:
      return PACKET_COUNTER_PROTO_OTHER;
    }
}

/* ---- node 处理函数（矢量处理核心）---- */

/*
 * 这是 VPP 的核心：不是逐包调用，而是一次处理整个 vector。
 *
 * dual-loop 结构（对照 mactime/node.c）：
 *   外层 while: 不断从 frame 取出下一批，直到 n_left_from == 0
 *   内层 while: 处理当前 to_next 缓冲区里的包，逐个入队
 *
 * 性能关键点：
 *   - vlib_get_next_frame / vlib_put_next_frame: 批量获取/归还 next-node 的帧
 *   - 推测性入队 (speculative enqueue): 先假设 next0，最后再校验
 *   - vlib_buffer_advance 不调用: 我们不改包，current_data 不动
 */
static uword
packet_counter_node_fn (vlib_main_t *vm, vlib_node_runtime_t *node,
			vlib_frame_t *frame)
{
  u32 n_left_from, *from, *to_next;
  /* next_index 是 VPP frame 机制的"当前 next frame"槽位索引，
     由 cached_next_index 初始化，给 get/put_next_frame 用。
     它表达"往哪个 frame 填包"，不是业务语义的下一跳。
     业务上每个包去哪由内层循环里的 next0 决定。 */
  u32 next_index;
  u32 thread_index = vm->thread_index;

  from = vlib_frame_vector_args (frame);
  n_left_from = frame->n_vectors;
  next_index = node->cached_next_index;
  while (n_left_from > 0)
    {
      u32 n_left_to_next;
      vlib_get_next_frame (vm, node, next_index, to_next, n_left_to_next);

      /*
       * 内层循环：逐包分类 + 计数 + 推测性转发到 ethernet-input。
       * 本教学阶段不做 4x 展开（quad loop），dual 单包循环已足够清晰。
       * VPP 的 I-cache 优势在这个结构里已经体现：所有包连续执行同一段代码。
       */
      while (n_left_from > 0 && n_left_to_next > 0)
	{
	  u32 bi0;
	  vlib_buffer_t *b0;
	  packet_counter_proto_t proto0;

	  /* 取 buffer index 并推测性入队 */
	  bi0 = from[0];
	  to_next[0] = bi0;
	  from += 1;
	  to_next += 1;
	  n_left_from -= 1;
	  n_left_to_next -= 1;

	  b0 = vlib_get_buffer (vm, bi0);

	  /* 分类计数 */
	  proto0 = packet_counter_classify (b0);
	  packet_counter_bump (thread_index, proto0);

	  /* 只读 node: 所有包都走同一条路 —— 显式送往 ethernet-input。
	     next0 固定为 ETHERNET_INPUT，不依赖 node->cached_next_index
	     的初值，避免包被送错 next frame。 */
	  u32 next0 = PACKET_COUNTER_NEXT_ETHERNET_INPUT;

	  /* trace 支持 */
	  if (PREDICT_FALSE (node->flags & VLIB_NODE_FLAG_TRACE) &&
	      (b0->flags & VLIB_BUFFER_IS_TRACED))
	    {
	      packet_counter_trace_t *t =
		vlib_add_trace (vm, node, b0, sizeof (*t));
	      t->sw_if_index = vnet_buffer (b0)->sw_if_index[VLIB_RX];
	      t->next_index = next0;
	      t->proto = proto0;
	    }

	  /* 校验推测性入队（next0 == next_index 时是 no-op） */
	  vlib_validate_buffer_enqueue_x1 (vm, node, next_index, to_next,
					   n_left_to_next, bi0, next0);
	}

      vlib_put_next_frame (vm, node, next_index, n_left_to_next);
    }

  return frame->n_vectors;
}

/* ---- node 注册 ---- */

/*
 * 把 packet_counter_node 登记进 VPP 的 graph node 表。
 *
 * 关键字段：
 *   .name          —— graph 里的节点名，feature arc 靠它引用
 *   .vector_size   —— 每个 vector 元素的字节（u32 buffer index）
 *   .format_trace  —— `show trace` 时用我们的 format 函数
 *   .next_nodes    —— next 枚举值到节点名的映射
 *
 * 注意没有 .n_errors / .error_strings: 本阶段不用 error counter，
 * 计数走独立 main 结构。后续 rewrite 阶段才需要 error counter。
 */
VLIB_REGISTER_NODE (packet_counter_node) =
{
  .function = packet_counter_node_fn,
  .name = "packet-counter",
  .vector_size = sizeof (u32),
  .format_trace = format_packet_counter_trace,
  .type = VLIB_NODE_TYPE_INTERNAL,
  .n_next_nodes = PACKET_COUNTER_N_NEXT,
  .next_nodes = {
    [PACKET_COUNTER_NEXT_ETHERNET_INPUT] = "ethernet-input",
    [PACKET_COUNTER_NEXT_DROP] = "error-drop",
  },
};

/*
 * 把 node 挂到 device-input feature arc，且在 ethernet-input 之前运行。
 *
 * 为什么是这个挂载点（advisory 确认的正确位置）：
 *   device-input arc 处理网卡收到的原始包，终点是 ethernet-input。
 *   ethernet-input 会按 ethertype 把包分发到 ip4-input / ip6-input /
 *   arp-input 等。如果我们挂在 ethernet-input 之后，ARP 等帧已经被
 *   消费/分流，无法在同一处统一统计。
 *
 *   runs_before = VNET_FEATURES("ethernet-input")
 *   保证了我们在 ethernet-input 之前拿到完整的原始以太帧。
 *
 * 注意：feature 只是"声明"了 node 在 arc 上的位置，
 * 还需要 enable 才会真正接收包（见 packet_counter.c 的 init 逻辑）。
 */
VNET_FEATURE_INIT (packet_counter, static) =
{
  .arc_name = "device-input",
  .node_name = "packet-counter",
  .runs_before = VNET_FEATURES ("ethernet-input"),
};
