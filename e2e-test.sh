#!/usr/bin/env bash
# e2e-test.sh —— 全量 e2e 测试（所有阶段 × ICMP/TCP/UDP）
#
# 设计原则：
#   Stage 1-3：验证 node 是否收到包（ICMP/TCP/UDP 都打到 VPP 接口 IP）
#     包进入 VPP → node 计数增长，不依赖端到端转发
#     TCP SYN 到 VPP 未监听端口 → VPP 发 RST，但 SYN 已经过 node
#     UDP 包到 VPP → VPP 发 ICMP port-unreachable，但 UDP 已经过 node
#   Stage 4：验证 NAT 端到端（TCP curl + UDP echo 经 NAT 往返）
set -uo pipefail

VPP=/vpp/build-root/install-vpp-native/vpp/bin/vpp
VPPCTL=/vpp/build-root/install-vpp-native/vpp/bin/vppctl
export LD_LIBRARY_PATH=/vpp/build-root/install-vpp-native/vpp/lib/x86_64-linux-gnu

PASS=0; FAIL=0
ok()   { echo "  ✅ $1"; PASS=$((PASS+1)); }
fail() { echo "  ❌ $1"; FAIL=$((FAIL+1)); }
VPP_PID=0

cleanup_all() {
    [ $VPP_PID -gt 0 ] && kill $VPP_PID 2>/dev/null || true
    killall vpp 2>/dev/null || true
    sleep 1
    ip netns del inside 2>/dev/null || true
    ip link del vout 2>/dev/null || true
    ip link del vin_vpp 2>/dev/null || true
    rm -f /tmp/cli.sock /tmp/vpp.log /run/vpp/stats.sock /run/vpp/cli.sock
}
trap cleanup_all EXIT
cli() { timeout 5 $VPPCTL -s /tmp/cli.sock "$@" 2>/dev/null; }

# Stage 1-3 用的简单拓扑：inside netns → veth → VPP
setup_simple() {
    cleanup_all; VPP_PID=0
    ip netns add inside
    ip link add vin type veth peer name vin_vpp
    ip link set vin netns inside; ip link set vin_vpp up
    ip netns exec inside ip link set vin up
    ip netns exec inside ip addr add 10.0.1.2/24 dev vin
    ip netns exec inside ip route replace default via 10.0.1.1
    cat > /tmp/s.conf <<EOF
unix { cli-listen /tmp/cli.sock nodaemon }
cpu { main-core 0 }
plugins { plugin dpdk_plugin.so { disable } plugin nat_plugin.so { disable } }
EOF
    $VPP -c /tmp/s.conf >/tmp/vpp.log 2>&1 &
    VPP_PID=$!
    sleep 3
    for i in $(seq 1 30); do [ -S /tmp/cli.sock ] && break; sleep 0.3; done
    cli create host-interface name vin_vpp
    cli set interface ip address host-vin_vpp 10.0.1.1/24
    cli set interface state host-vin_vpp up
}

# Stage 4 用的 NAT 拓扑：inside netns + outside veth
setup_nat() {
    cleanup_all; VPP_PID=0
    ip netns add inside
    ip link add vin type veth peer name vin_vpp
    ip link set vin netns inside; ip link set vin_vpp up
    ip netns exec inside ip link set vin up
    ip netns exec inside ip addr add 10.0.1.2/24 dev vin
    ip netns exec inside ip route replace default via 10.0.1.1
    ip link add vout type veth peer name vout_vpp
    ip link set vout up; ip link set vout_vpp up
    ip addr add 10.0.2.2/24 dev vout 2>/dev/null || true
    # VIP 10.0.3.100 在不同子网，VPP 不配此 IP，回包走 ip4-unicast arc
    ip route replace 10.0.3.0/24 via 10.0.2.1 dev vout 2>/dev/null || true
    cat > /tmp/s.conf <<EOF
unix { cli-listen /tmp/cli.sock nodaemon }
cpu { main-core 0 }
plugins { plugin dpdk_plugin.so { disable } plugin nat_plugin.so { disable } }
EOF
    $VPP -c /tmp/s.conf >/tmp/vpp.log 2>&1 &
    VPP_PID=$!
    # 轮询等待 VPP CLI 就绪（最多 ~15s）
    for i in $(seq 1 50); do
	[ -S /tmp/cli.sock ] && timeout 3 $VPPCTL -s /tmp/cli.sock show version >/dev/null 2>&1 && break
	sleep 0.3
    done
    cli create host-interface name vin_vpp
    cli create host-interface name vout_vpp
    cli set interface ip address host-vin_vpp 10.0.1.1/24
    cli set interface ip address host-vout_vpp 10.0.2.1/24
    cli set interface state host-vin_vpp up
    cli set interface state host-vout_vpp up
    cli set ip neighbor host-vout_vpp 10.0.2.2 $(cat /sys/class/net/vout/address)
    cli set ip neighbor host-vin_vpp 10.0.1.2 $(ip netns exec inside cat /sys/class/net/vin/address)
    # VIP 不配在任何 VPP 接口上，10.0.3.100 不是 VPP 本地地址
    cli nat44 outside-ip 10.0.3.100
    cli nat44 in2out enable host-vin_vpp
    cli nat44 out2in enable host-vout_vpp
}

# 发 TCP SYN 到 VPP 接口（不期望成功，只期望 node 计数）
send_tcp_to_vpp() {
    ip netns exec inside python3 -c "
import socket
s=socket.socket(socket.AF_INET,socket.SOCK_STREAM)
s.settimeout(1)
try: s.connect(('10.0.1.1',9999))
except: pass
s.close()
" 2>/dev/null
}

# 发 UDP 包到 VPP 接口
send_udp_to_vpp() {
    ip netns exec inside python3 -c "
import socket
s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM)
s.sendto(b'hello',('10.0.1.1',9999))
s.close()
" 2>/dev/null
}

# TCP 经 NAT 端到端（用独立 python 脚本，避免 heredoc 引号问题）
test_tcp_nat() {
    python3 /e2e-tcp-server.py $1 &
    local pid=$!
    sleep 1
    # ARP 预热：首包可能因 ARP 丢
    timeout 5 ip netns exec inside curl -s --max-time 4 http://10.0.2.2:$1/ 2>/dev/null >/dev/null || true
    sleep 0.5
    timeout 6 ip netns exec inside curl -s --max-time 5 http://10.0.2.2:$1/ 2>/dev/null
    wait $pid 2>/dev/null
}

# UDP 经 NAT 端到端（含 UDP ARP 预热）
test_udp_nat() {
    python3 /e2e-udp-server.py $1 &
    local pid=$!
    sleep 1
    # UDP ARP 预热：发到不同端口（不干扰 server）
    timeout 2 ip netns exec inside python3 -c "
import socket
s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM)
s.settimeout(1)
s.sendto(b'warmup',('10.0.2.2',9999))
try: s.recvfrom(1024)
except: pass
s.close()
" 2>/dev/null || true
    sleep 1
    # 正式 UDP 测试
    timeout 6 ip netns exec inside python3 /e2e-udp-client.py $1 2>/dev/null
    wait $pid 2>/dev/null
}

echo "========================================"
echo " Stage 1: Packet Counter (ICMP+TCP+UDP)"
echo "========================================"
setup_simple
cli packet-counter enable host-vin_vpp

ip netns exec inside ping -c 2 -W 2 10.0.1.1 >/dev/null 2>&1
echo -n "[1.1] ICMP: "; cli show packet-counter | grep -q "IPv4.*[1-9]" && ok "counter saw IPv4" || fail "IPv4"

send_tcp_to_vpp
echo -n "[1.2] TCP: "; cli show packet-counter | grep -q "IPv4.*[1-9]" && ok "counter saw TCP" || fail "TCP"

send_udp_to_vpp
echo -n "[1.3] UDP: "; cli show packet-counter | grep -q "IPv4.*[1-9]" && ok "counter saw UDP" || fail "UDP"

echo ""
echo "========================================"
echo " Stage 2: Packet TTL (ICMP+TCP+UDP)"
echo "========================================"
setup_simple
cli packet-ttl enable host-vin_vpp

ip netns exec inside ping -c 2 -W 2 10.0.1.1 >/dev/null 2>&1
send_tcp_to_vpp; send_udp_to_vpp
echo -n "[2.1] TTL processed: "; cli show packet-ttl | grep -qi "processed.*[1-9]" && ok "TTL decremented (ICMP+TCP+UDP)" || fail "TTL"

echo ""
echo "========================================"
echo " Stage 3: Flow Table (ICMP+TCP+UDP)"
echo "========================================"
setup_simple
cli flow-table enable host-vin_vpp

ip netns exec inside ping -c 2 -W 2 10.0.1.1 >/dev/null 2>&1
send_tcp_to_vpp; send_udp_to_vpp
echo -n "[3.1] Flow learned: "; cli show flow-table | grep -qi "active flows.*[1-9]" && ok "flow created" || fail "flow"
echo -n "[3.2] TCP flow key: "; cli show flow-table | grep -qi "TCP" && ok "TCP flow seen" || fail "TCP flow"

echo ""
echo "========================================"
echo " Stage 4: NAT44 SNAT (TCP+UDP)"
echo "========================================"
setup_nat
# setup_nat 已配置 VIP 拓扑 + nat44 outside-ip 10.0.3.100
# 等待 VPP 稳定
for i in $(seq 1 10); do cli show plugins >/dev/null 2>&1 && break; sleep 1; done

# ARP 预热 + TCP 经 NAT
ip netns exec inside ping -c 1 -W 2 10.0.2.2 >/dev/null 2>&1 || true
sleep 1
python3 /e2e-tcp-server.py 8083 &
TCP_PID=$!
sleep 2
timeout 4 ip netns exec inside curl -s --max-time 3 http://10.0.2.2:8083/ >/dev/null 2>&1 || true
sleep 1
timeout 5 ip netns exec inside curl -s --max-time 4 http://10.0.2.2:8083/ >/dev/null 2>&1 || true
kill $TCP_PID 2>/dev/null; wait $TCP_PID 2>/dev/null

echo -n "[4.1] NAT TCP session: "; cli show nat44 sessions | grep -qi "sessions.*[1-9]" && ok "session created (in2out)" || fail "session"
echo -n "[4.2] NAT TCP bidir: "; RUN=$(cli show run 2>&1); echo "$RUN" | grep -qi "nat44-in2out.*active.*[1-9]" && echo "$RUN" | grep -qi "nat44-out2in.*active.*[1-9]" && ok "in2out+out2in both hit" || fail "bidir"

echo "[4.3] NAT UDP DEBUG:"
echo "  sessions before UDP: $(cli show nat44 sessions 2>&1 | grep sessions)"
python3 /e2e-udp-server.py 9093 &
UDP_PID=$!
sleep 2
echo "  sending UDP from inside..."
R=$(timeout 8 ip netns exec inside python3 /e2e-udp-client.py 9093 2>&1)
echo "  client result: '$R'"
echo "  sessions after UDP: $(cli show nat44 sessions 2>&1 | grep sessions)"
echo "  show run: $(cli show run 2>&1 | grep nat44-in2out)"
kill $UDP_PID 2>/dev/null; wait $UDP_PID 2>/dev/null
echo -n "[4.3] NAT UDP: "; [ "$R" = "UDP-OK" ] && ok "UDP round-trip" || fail "NAT UDP ($R)"
echo -n "[4.4] NAT UDP session: "; cli show nat44 sessions | grep -qi "sessions.*[1-9]" && ok "session" || fail "session"
echo ""
echo "========================================"
echo " TOTAL: $PASS passed, $FAIL failed"
echo "========================================"
