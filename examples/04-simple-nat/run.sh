#!/usr/bin/env bash
#
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 VPP Teaching Project
#
# run.sh —— 启动 VPP 并加载 Simple NAT44 SNAT 学习版
#
# 用法：
#   ./run.sh            # 前台交互式
#   ./run.sh --bg       # 后台
#
# ⚠️ NAT 需要双接口拓扑（inside + outside），不能用单 tap。
#    生产测试用 veth pair + netns 隔离（见 docs/04）。

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PLUGIN_SO="${SCRIPT_DIR}/simple_nat_plugin.so"
STARTUP_CONF="${SCRIPT_DIR}/startup.conf"
VPP_BIN="${VPP_BIN:-vpp}"
VPPCTL_BIN="${VPPCTL_BIN:-vppctl}"

echo "[1/4] 检查环境..."
command -v "${VPP_BIN}" >/dev/null 2>&1 || { echo "ERROR: 未找到 vpp"; exit 1; }
[[ $EUID -eq 0 ]] || { echo "ERROR: 需要 root"; exit 1; }

echo "[2/4] 编译..."
[[ -f "${PLUGIN_SO}" ]] || make -C "${SCRIPT_DIR}"

echo "[3/4] 配置..."
rm -f /run/vpp/cli.sock 2>/dev/null || true
TMP_CONF=$(mktemp)
trap 'rm -f "${TMP_CONF}"' EXIT
# 禁用内置 nat_plugin 避免 CLI 冲突
sed "s|# PLUGINS_INJECT_MARKER|plugin ${PLUGIN_SO}\n  plugin nat_plugin.so { disable }|" "${STARTUP_CONF}" > "${TMP_CONF}"

echo "[4/4] 启动（${1:-interactive}）..."
echo "=========================================="
echo " VPP CLI。配置 SNAT 需要双接口拓扑："
echo ""
echo "   # 创建 veth + netns"
echo "   ip netns add inside"
echo "   ip link add vin type veth peer name vin_vpp"
echo "   ip link set vin netns inside; ip link set vin_vpp up"
echo "   ip netns exec inside ip link set vin up"
echo "   ip netns exec inside ip addr add 10.0.1.2/24 dev vin"
echo "   ip netns exec inside ip route add default via 10.0.1.1"
echo "   ip link add vout type veth peer name vout_vpp"
echo "   ip link set vout up; ip link set vout_vpp up"
echo "   ip addr add 10.0.2.2/24 dev vout"
echo "   ip route add 10.0.1.0/24 via 10.0.2.1"
echo ""
echo "   # VPP 内配置 NAT"
echo "   create host-interface name vin_vpp"
echo "   create host-interface name vout_vpp"
echo "   set interface ip address host-vin_vpp 10.0.1.1/24"
echo "   set interface ip address host-vout_vpp 10.0.2.1/24"
echo "   set interface state host-vin_vpp up"
echo "   set interface state host-vout_vpp up"
echo "   nat44 outside-ip 10.0.2.1"
echo "   nat44 in2out enable host-vin_vpp"
echo "   nat44 out2in enable host-vout_vpp"
echo ""
echo "   # 测试"
echo "   ip netns exec inside curl http://10.0.2.2:8080/"
echo "   show nat44 sessions"
echo "=========================================="
exec "${VPP_BIN}" -c "${TMP_CONF}"
