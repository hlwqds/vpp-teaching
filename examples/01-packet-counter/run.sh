#!/usr/bin/env bash
#
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 VPP Teaching Project
#
# run.sh —— 启动 VPP 并加载 Packet Counter 插件
#
# 两种模式：
#   ./run.sh                 # 默认：前台交互式（教学推荐）
#                            #   VPP 启动后直接进入 CLI，手动敲命令学习
#   ./run.sh --bg            # 后台：脚本自动建 tap、enable feature
#                            #   适合自动化测试；完成后打印下一步提示
#
# 教学流程（详见 docs/01-packet-counter.md）：
#   $ sudo ./run.sh
#   vpp> show interface                       # 查看接口
#   vpp> create tap id 0                      # 创建 tap
#   vpp> set interface ip address tap0 10.0.0.1/24
#   vpp> set interface state tap0 up
#   vpp> packet-counter enable tap0          # 打开计数开关（VPP 接口名 tap0）
#   vpp> show packet-counter                  # 看计数
#   （另一终端 ping 10.0.0.1 产生 ICMP+ARP）
#   vpp> show packet-counter                  # 再看，计数增长
#

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PLUGIN_SO="${SCRIPT_DIR}/packet_counter_plugin.so"
STARTUP_CONF="${SCRIPT_DIR}/startup.conf"
VPP_BIN="${VPP_BIN:-vpp}"
VPPCTL_BIN="${VPPCTL_BIN:-vppctl}"

MODE="interactive"
[[ "${1:-}" == "--bg" ]] && MODE="bg"

TAP_IP="10.0.0.1"
TAP_ID=0

# ---- 1. 前置检查 ----

echo "[1/4] 检查环境..."
if ! command -v "${VPP_BIN}" >/dev/null 2>&1; then
    echo "ERROR: 未找到 vpp 可执行文件 (${VPP_BIN})"
    echo ""
    echo "VPP 在本机未安装。请先安装 VPP："
    echo "  Ubuntu/Debian: 见 docs/00-vpp-overview.md 的安装章节"
    echo "  Fedora:        VPP 官方无 RPM，需源码 make install（见同上文档）"
    echo ""
    echo "或指定路径： VPP_BIN=/path/to/vpp $0"
    exit 1
fi

# bg 模式用 vppctl 下发命令，必须检查；interactive 模式前台直连 CLI，不需要
if [[ "${MODE}" == "bg" ]] && ! command -v "${VPPCTL_BIN}" >/dev/null 2>&1; then
    echo "ERROR: --bg 模式需要 ${VPPCTL_BIN}（用于下发 CLI 命令），但未找到。"
    echo "  安装 VPP 时会附带 vppctl；或用 VPPCTL_BIN=/path/to/vppctl $0 --bg"
    echo "  或改用前台交互模式：$0"
    exit 1
fi

if [[ $EUID -ne 0 ]]; then
    echo "ERROR: VPP 需要 root。请用：sudo $0"
    exit 1
fi

# ---- 2. 编译插件 ----

echo "[2/4] 编译插件..."
if [[ ! -f "${PLUGIN_SO}" ]]; then
    make -C "${SCRIPT_DIR}"
else
    echo "  ${PLUGIN_SO} 已存在，跳过（make clean 可重建）"
fi
[[ -f "${PLUGIN_SO}" ]] || { echo "ERROR: 编译失败"; exit 1; }

# ---- 3. 生成注入了插件路径的临时配置 ----

echo "[3/4] 准备 VPP 配置..."
rm -f /run/vpp/cli.sock 2>/dev/null || true
TMP_CONF=$(mktemp)
trap 'rm -f "${TMP_CONF}"' EXIT
# 把插件路径注入到 marker 位置
sed "s|# PLUGINS_INJECT_MARKER|plugin ${PLUGIN_SO}|" \
    "${STARTUP_CONF}" > "${TMP_CONF}"
echo "  插件: ${PLUGIN_SO}"

# ---- 4. 启动 ----

echo "[4/4] 启动 VPP（模式: ${MODE}）..."

wait_for_cli () {
    # 轮询等待 VPP CLI socket 就绪，最长 ~10s
    local tries=0
    while [[ ! -S /run/vpp/cli.sock ]] && [[ ${tries} -lt 50 ]]; do
        sleep 0.2
        tries=$((tries + 1))
    done
    if [[ ! -S /run/vpp/cli.sock ]]; then
        echo "ERROR: VPP CLI socket 未就绪"
        return 1
    fi
}

run_cli () {
    "${VPPCTL_BIN}" -s /run/vpp/cli.sock "$@"
}

if [[ "${MODE}" == "interactive" ]]; then
    echo ""
    echo "=========================================="
    echo " VPP 已在前台启动，进入交互式 CLI"
    echo " 启动后建议依次执行："
    echo "   create tap id ${TAP_ID}"
    echo "   set interface ip address tap${TAP_ID} ${TAP_IP}/24"
    echo "   set interface state tap${TAP_ID} up"
    echo "   packet-counter enable tap${TAP_ID}"
    echo "   show packet-counter"
    echo "=========================================="
    echo ""
    # 前台运行，Ctrl-C 退出
    exec "${VPP_BIN}" -c "${TMP_CONF}"

elif [[ "${MODE}" == "bg" ]]; then
    # 后台启动
    "${VPP_BIN}" -c "${TMP_CONF}" >/tmp/vpp.log 2>&1 &
    VPP_PID=$!
    echo "  VPP PID: ${VPP_PID}, 日志: /tmp/vpp.log"

    # cleanup：杀进程 + 等待退出确认 + 清 socket。
    # 仅在 setup 失败（set -e 退出）时触发；
    # setup 成功后解除此 trap，让 VPP 继续后台运行。
    cleanup_vpp () {
        local p=${VPP_PID:-}
        [[ -z "$p" ]] && return 0
        kill "$p" 2>/dev/null || true
        # 等待进程真正退出，避免 socket 残留致下次启动卡住
        local tries=0
        while kill -0 "$p" 2>/dev/null && [[ $tries -lt 50 ]]; do
            sleep 0.1
            tries=$((tries + 1))
        done
        rm -f /run/vpp/cli.sock 2>/dev/null || true
    }
    trap cleanup_vpp EXIT INT TERM

    # 等待 CLI 就绪再下发命令，避免 socket 未建好就调用
    if ! wait_for_cli; then
        exit 1
    fi

    echo "  创建 tap 接口并 enable packet-counter..."
    run_cli create tap id "${TAP_ID}"
    run_cli set interface ip address "tap${TAP_ID}" "${TAP_IP}/24"
    run_cli set interface state "tap${TAP_ID}" up
    run_cli packet-counter enable "tap${TAP_ID}"

    # setup 成功：解除 cleanup trap，让 VPP 继续后台运行
    trap - EXIT INT TERM

    echo ""
    echo "=========================================="
    echo " VPP 后台运行中（PID ${VPP_PID}）"
    echo " tap${TAP_ID} 已创建，IP ${TAP_IP}/24"
    echo " packet-counter 已在 tap${TAP_ID} 上启用"
    echo ""
    echo " 下一步："
    echo "   ${VPPCTL_BIN} show packet-counter"
    echo "   ping ${TAP_IP}   # 在另一个终端"
    echo "   ${VPPCTL_BIN} show packet-counter   # 计数应增长"
    echo ""
    echo " 停止 VPP：kill ${VPP_PID}（tap 接口会随 VPP 退出自动销毁）"
    echo "=========================================="
fi
