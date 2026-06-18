# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 VPP Teaching Project
add_vpp_plugin(simple_nat
  SOURCES
  nat.c
  node.c
  cli.c
  cleanup.c

  MULTIARCH_SOURCES
  node.c
)
