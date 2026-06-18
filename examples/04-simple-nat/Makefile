#
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 VPP Teaching Project
#
# Makefile —— out-of-tree 编译（需完整 VPP 源码头文件）

CC      ?= gcc
CFLAGS  ?= -O2 -g -fPIC -Wall -Wno-unused-function
CPPFLAGS += -I/usr/include/vpp
LDFLAGS ?= -shared
LDLIBS  ?= -lvppinfra -lvlib -lvnet -lsvlc

PLUGIN_NAME := simple_nat_plugin
SOURCES     := nat.c node.c cli.c
OBJECTS     := $(SOURCES:.c=.o)

.PHONY: all clean run

all: $(PLUGIN_NAME).so

%.o: %.c nat.h
	$(CC) $(CFLAGS) $(CPPFLAGS) -c $< -o $@

$(PLUGIN_NAME).so: $(OBJECTS)
	$(CC) $(LDFLAGS) -o $@ $(OBJECTS) $(LDLIBS)

run: all
	./run.sh

clean:
	rm -f $(OBJECTS) $(PLUGIN_NAME).so
