#!/usr/bin/env bash
#
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 VPP Teaching Project
#
# run.sh —— 启动 VPP 并加载 Packet TTL 插件
#
# 两种模式：
#   ./run.sh            # 前台交互式（教学推荐）
#   ./run.sh --bg       # 后台：自动建 tap、enable feature
#
# 教学流程（详见 docs/02-packet-ttl.md）：
#   $ sudo ./run.sh
#   vpp> create tap id 0
#   vpp> set interface ip address tap0 10.0.0.1/24
#   vpp> set interface state tap0 up
#   vpp> packet-ttl enable tap0          # 在 ip4-unicast arc 启用 TTL 递减
#   vpp> show packet-ttl
#   （另一终端 ping 10.0.0.1）
#   vpp> show packet-ttl                  # processed 计数应增长

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PLUGIN_SO="${SCRIPT_DIR}/packet_ttl_plugin.so"
STARTUP_CONF="${SCRIPT_DIR}/startup.conf"
VPP_BIN="${VPP_BIN:-vpp}"
VPPCTL_BIN="${VPPCTL_BIN:-vppctl}"

MODE="interactive"
[[ "${1:-}" == "--bg" ]] && MODE="bg"

TAP_IP="10.0.0.1"
TAP_ID=0

echo "[1/4] 检查环境..."
if ! command -v "${VPP_BIN}" >/dev/null 2>&1; then
    echo "ERROR: 未找到 vpp。见 docs/00-vpp-overview.md 安装章节。"
    exit 1
fi
if [[ $EUID -ne 0 ]]; then
    echo "ERROR: 需要 root。sudo $0"
    exit 1
fi
if [[ "${MODE}" == "bg" ]] && ! command -v "${VPPCTL_BIN}" >/dev/null 2>&1; then
    echo "ERROR: --bg 模式需要 ${VPPCTL_BIN}。"
    exit 1
fi

echo "[2/4] 编译插件..."
if [[ ! -f "${PLUGIN_SO}" ]]; then
    make -C "${SCRIPT_DIR}"
else
    echo "  ${PLUGIN_SO} 已存在，跳过（make clean 可重建）"
fi
[[ -f "${PLUGIN_SO}" ]] || { echo "ERROR: 编译失败"; exit 1; }

echo "[3/4] 准备配置..."
rm -f /run/vpp/cli.sock 2>/dev/null || true
TMP_CONF=$(mktemp)
trap 'rm -f "${TMP_CONF}"' EXIT
sed "s|# PLUGINS_INJECT_MARKER|plugin ${PLUGIN_SO}|" "${STARTUP_CONF}" > "${TMP_CONF}"
echo "  插件: ${PLUGIN_SO}"

wait_for_cli () {
    local tries=0
    while [[ ! -S /run/vpp/cli.sock ]] && [[ ${tries} -lt 50 ]]; do
        sleep 0.2; tries=$((tries + 1))
    done
    [[ -S /run/vpp/cli.sock ]]
}
run_cli () { "${VPPCTL_BIN}" -s /run/vpp/cli.sock "$@"; }

echo "[4/4] 启动 VPP（模式: ${MODE}）..."
if [[ "${MODE}" == "interactive" ]]; then
    echo ""
    echo "=========================================="
    echo " VPP 已在前台启动，进入交互式 CLI"
    echo " 启动后依次执行："
    echo "   create tap id ${TAP_ID}"
    echo "   set interface ip address tap${TAP_ID} ${TAP_IP}/24"
    echo "   set interface state tap${TAP_ID} up"
    echo "   packet-ttl enable tap${TAP_ID}"
    echo "   show packet-ttl"
    echo "=========================================="
    exec "${VPP_BIN}" -c "${TMP_CONF}"

elif [[ "${MODE}" == "bg" ]]; then
    "${VPP_BIN}" -c "${TMP_CONF}" >/tmp/vpp.log 2>&1 &
    VPP_PID=$!
    echo "  VPP PID: ${VPP_PID}"

    cleanup_vpp () {
        kill "${VPP_PID}" 2>/dev/null || true
        local tries=0
        while kill -0 "${VPP_PID}" 2>/dev/null && [[ $tries -lt 50 ]]; do
            sleep 0.1; tries=$((tries + 1))
        done
        rm -f /run/vpp/cli.sock 2>/dev/null || true
    }
    trap cleanup_vpp EXIT INT TERM

    wait_for_cli || { echo "ERROR: CLI socket 未就绪"; exit 1; }

    echo "  创建 tap + enable packet-ttl..."
    run_cli create tap id "${TAP_ID}"
    run_cli set interface ip address "tap${TAP_ID}" "${TAP_IP}/24"
    run_cli set interface state "tap${TAP_ID}" up
    run_cli packet-ttl enable "tap${TAP_ID}"

    trap - EXIT INT TERM
    echo ""
    echo " VPP 后台运行（PID ${VPP_PID}），packet-ttl 已在 tap${TAP_ID} 启用"
    echo " 停止：kill ${VPP_PID}"
fi
