#!/usr/bin/env python3
"""
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 VPP Teaching Project
 *
 * binary-api-demo.py —— VPP Binary API 最小示例
 *
 * 演示用 Python vpp_papi 替代 CLI：
 *   1. 连接 VPP binary API socket
 *   2. show_version —— 获取 VPP 版本（替代 vppctl show version）
 *   3. sw_interface_dump —— 列出所有接口（替代 vppctl show interface）
 *   4. interface_stats —— 获取接口收发包统计
 *
 * 对比 CLI：
 *   CLI:    vppctl -s /tmp/cli.sock show version
 *   API:    vpp.show_version()
 *
 * Binary API 的优势：
 *   - 结构化返回（JSON/dict），不用解析文本
 *   - 批量操作，减少往返
 *   - 可编程自动化
 *
 * 用法：
 *   export PYTHONPATH=/vpp/build-root/install-vpp-native/vpp/lib/python3.10/site-packages
 *   python3 binary-api-demo.py
 *   （VPP 需以 socksvr { socket-name /tmp/api.sock } 启动）
"""

import sys
import os

from vpp_papi import VPPApiClient


def main ():
    # 1. 连接 VPP binary API
    client = VPPApiClient ()
    # socket 路径和 startup.conf 里 socksvr.socket-name 一致
    rv = client.connect ("binary-api-demo", "/tmp/api.sock")
    if rv != 0:
    print (f"连接失败 (rv={rv})，确认 VPP 已启动且 socksvr 配置了 /tmp/api.sock")
    sys.exit (1)

    print ("=== 已连接 VPP Binary API ===\n")

    # 2. show_version（替代 vppctl show version）
    rv = client.api.show_version ()
    print (f"VPP 版本: {rv.program} {rv.version}\n")

    # 3. sw_interface_dump（替代 vppctl show interface）
    print ("=== 接口列表 ===")
    interfaces = client.api.sw_interface_dump ()
    for iface in interfaces:
    print (f"  {iface.interface_name.decode ():20s} "
           f"sw_if_index={iface.sw_if_index} "
           f"state={'up' if iface.flags & 1 else 'down'}")

    # 4. 获取第一个非 local0 接口的统计
    real_ifaces = [i for i in interfaces if i.sw_if_index != 0]
    if real_ifaces:
    iface = real_ifaces[0]
    name = iface.interface_name.decode ()
    stats = client.api.sw_interface_stats (sw_if_index=iface.sw_if_index)
    print (f"\n=== {name} 统计 ===")
    print (f"  RX packets: {stats.rx_pkts}")
    print (f"  TX packets: {stats.tx_pkts}")
    print (f"  RX bytes:   {stats.rx_bytes}")
    print (f"  TX bytes:   {stats.tx_bytes}")

    # 5. 断开
    client.disconnect ()
    print ("\n=== 已断开 ===")


if __name__ == "__main__":
    main ()
