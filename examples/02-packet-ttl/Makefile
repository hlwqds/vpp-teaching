#
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 VPP Teaching Project
#
# Makefile —— out-of-tree 编译（需 vpp-dev 头文件 + 内部头）
# 注意：VLIB_PLUGIN_REGISTER 需要 vlib/unix/plugin.h，vpp-dev 不含此头。
#   若用 deb 安装的 VPP，需切到 in-tree 编译（见 docs/02）。
#   本 Makefile 适用于有完整 VPP 源码的环境。

CC      ?= gcc
CFLAGS  ?= -O2 -g -fPIC -Wall -Wno-unused-function
CPPFLAGS += -I/usr/include/vpp
LDFLAGS ?= -shared
LDLIBS  ?= -lvppinfra -lvlib -lvnet -lsvlc

PLUGIN_NAME := packet_ttl_plugin
SOURCES     := packet_ttl.c node.c cli.c
OBJECTS     := $(SOURCES:.c=.o)

.PHONY: all clean run

all: $(PLUGIN_NAME).so

%.o: %.c packet_ttl.h
	$(CC) $(CFLAGS) $(CPPFLAGS) -c $< -o $@

$(PLUGIN_NAME).so: $(OBJECTS)
	$(CC) $(LDFLAGS) -o $@ $(OBJECTS) $(LDLIBS)

run: all
	./run.sh

clean:
	rm -f $(OBJECTS) $(PLUGIN_NAME).so
