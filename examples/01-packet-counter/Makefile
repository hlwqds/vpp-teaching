#
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 VPP Teaching Project
#
# Makefile —— 把 Packet Counter 插件编译成 out-of-tree .so
#
# 前提：系统已安装 VPP 开发包（提供头文件 + 共享库）
#   Ubuntu/Debian: sudo apt install vpp vpp-dev vpp-plugin-core
#   Fedora:        VPP 官方无 RPM，需源码 make install（见 docs/00）
#
# 本 Makefile 不依赖 CMake，只用 gcc 直接编译，降低教学门槛。
# 核心逻辑：把所有 .c 编译成位置无关代码，链接 vppinfra/vlib/vnet，
# 产出 packet_counter_plugin.so，可直接用 VPP 的 plugins 机制加载。
#
# 用法：
#   make            # 编译
#   make run        # 启动 VPP 并加载本插件（见 run.sh）
#   make clean
#

CC      ?= gcc
CFLAGS  ?= -O2 -g -fPIC -Wall -Wno-unused-function
# VPP 头文件默认装在 /usr/include/vpp 下（vpp-dev 提供）
CPPFLAGS += -I/usr/include/vpp
# VPP 大量使用 GNU C 扩展，需要这些定义
CPPFLAGS += -DCLIB_DISABLE_DEFAULT_VEC128=1
LDFLAGS ?= -shared
LDLIBS  ?= -lvppinfra -lvlib -lvnet -lsvlc

PLUGIN_NAME := packet_counter_plugin
SOURCES     := packet_counter.c node.c cli.c
OBJECTS     := $(SOURCES:.c=.o)

.PHONY: all clean run install-deps-check

all: $(PLUGIN_NAME).so

# 通用编译规则
%.o: %.c packet_counter.h
	$(CC) $(CFLAGS) $(CPPFLAGS) -c $< -o $@

# 链接成插件 .so
$(PLUGIN_NAME).so: $(OBJECTS)
	$(CC) $(LDFLAGS) -o $@ $(OBJECTS) $(LDLIBS)

run: all
	./run.sh

# 检查构建前提是否满足
install-deps-check:
	@echo "Checking VPP headers..."
	@test -f /usr/include/vpp/vlib/vlib.h \
		|| (echo "MISSING: VPP headers not found at /usr/include/vpp"; \
		    echo "Install: sudo apt install vpp-dev (Ubuntu) or build VPP from source"; \
		    exit 1)
	@echo "OK: VPP headers present"

clean:
	rm -f $(OBJECTS) $(PLUGIN_NAME).so
