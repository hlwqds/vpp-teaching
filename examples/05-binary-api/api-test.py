#!/usr/bin/env python3
"""
api-test.py — VPP Binary API 最小测试
调用标准 show_version + 自定义 packet_counter_dump

用法：
  export PYTHONPATH=.../site-packages
  export VPP_API_DIR=.../share/vpp/api
  python3 api-test.py
"""
import sys
from vpp_papi import VPPApiClient

# server_address 在构造函数里指定，不是 connect()
c = VPPApiClient(server_address="/tmp/api.sock")
rv = c.connect("test")
print("connect rv:", rv)
if rv != 0:
    sys.exit(1)

v = c.api.show_version()
print("version:", v.version)

try:
    r = c.api.packet_counter_dump()
    for msg in r:
        print("  proto=%d packets=%d" % (msg.proto, msg.packets))
except Exception as e:
    print("dump error:", type(e).__name__, e)

c.disconnect()
print("done")
