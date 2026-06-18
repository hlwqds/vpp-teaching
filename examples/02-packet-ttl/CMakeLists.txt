# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 VPP Teaching Project
# in-tree 编译用的 CMakeLists（VPP 源码树内）
add_vpp_plugin(packet_ttl
  SOURCES
  packet_ttl.c
  node.c
  cli.c

  MULTIARCH_SOURCES
  node.c
)
