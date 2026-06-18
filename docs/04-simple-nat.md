# 模块 4：Simple NAT44 SNAT 学习版（综合应用）

## 目标

写一个**双向 SNAT**插件，综合前三阶段所有概念，做一个能真正转换流量并往返的网络功能：

| 前三阶段概念 | 在 NAT 中的应用 |
|-------------|----------------|
| 模块 1：feature arc + node | 双 node（in2out + out2in）各自挂接口 |
| 模块 2：改包头 + checksum | **改 IP + 端口 + IP/L4 双层 checksum** |
| 模块 3：bihash + 有状态 | **正向 + 反向双向会话表** |

内网主机（inside）发往外网（outside）时：
- **in2out**：改源 IP → 公网 IP + 改源端口 → NAT 端口 + 插入双向映射
- **out2in**：回包查反向映射，改目的 IP → 内网 IP + 改目的端口 → 原始端口

> 本阶段支持 **ICMP + TCP + UDP** 三协议经 NAT 双向往返 + 会话超时回收（e2e 10/10 通过）。
>
> e2e 关键修复：(1) VIP 必须用独立子网（不能等于 VPP 接口 IP，否则回包走 ip4-local arc 绕过 out2in）；(2) out2in 反向查找的 `rkey.translated_port` 赋值不能遗漏；(3) cleanup 端口遍历用 u32 避免 65535 回绕 crash。
>
> 端口冲突检测未实现（不同 inside 主机相同源端口可能覆盖），生产 NAT 需补充。

---

## 一、网络拓扑

```mermaid
graph LR
    subgraph netns["netns: inside"]
        IN["vin 10.0.1.2"]
    end
    IN -->|"veth"| VPP_IN["host-vin_vpp 10.0.1.1<br/>in2out"]
    subgraph VPP["VPP"]
        VPP_IN -->|"NAT"| VPP_OUT["host-vout_vpp 10.0.2.1<br/>out2in"]
    end
    VPP_OUT -->|"veth"| OUT["vout 10.0.2.2<br/>outside server"]
```

> ⚠️ 必须用 netns 隔离。同一 netns 里本机 IP 走本地路由，不经过 VPP。详见第三章。

---

## 二、NAT 双向工作原理

```mermaid
sequenceDiagram
    participant IN as inside (10.0.1.2)
    participant I2O as in2out node
    participant OUT as outside (10.0.2.2)
    participant O2I as out2in node

    IN->>I2O: TCP SYN src=10.0.1.2:60248
    Note over I2O: miss → 分配 1024<br/>改 src→10.0.2.1:1024<br/>插正向+反向表
    I2O->>OUT: SYN src=10.0.2.1:1024
    Note over OUT: ACCEPTED from 10.0.2.1:1024
    OUT->>O2I: SYN-ACK dst=10.0.2.1:1024
    Note over O2I: 查反向表→10.0.1.2:60248<br/>改 dst
    O2I->>IN: SYN-ACK dst=10.0.1.2:60248
```

---

## 三、核心设计

### 3.1 双 bihash 会话表

| bihash | key | value | 用途 |
|--------|-----|-------|------|
| forward_table | inside 源(src_ip+port+proto) | translated_port | in2out 查正向映射 |
| reverse_table | translated_port+proto | inside 源(orig_ip+orig_port) | out2in 查反向映射 |

in2out 创建会话时**同时插入两个表**，out2in 只查 reverse_table。

### 3.2 双 node + 接口绑定

| node | 挂载接口 | feature arc | 功能 |
|------|---------|-------------|------|
| nat44-in2out | inside 接口 | ip4-unicast | 改源 IP/端口 |
| nat44-out2in | outside 接口 | ip4-unicast | 改目的 IP/端口 |

> ⚠️ **方向由接口绑定决定，不靠 IP 猜**。CLI 显式指定哪个接口是 inside/outside。

### 3.3 双层 checksum 更新

改 IP 地址时，**IP 头和 L4 头的 checksum 都要更新**（因为 L4 checksum 的伪首部包含 IP 地址）：

- TCP：必须更新（checksum 永远存在）
- UDP：checksum=0 时保持不改（RFC 768：0 = 不校验）

---

## 四、关键实验教训：为什么必须用 netns

### 4.1 失败的拓扑：双 tap / 双 veth（同一 netns）

```
内核 vin(10.0.1.2) ──veth── VPP ──veth── 内核 vout(10.0.2.2)
```

**问题**：`vout` 有 IP `10.0.2.2`，内核认为这是本机地址，`ip route get 10.0.2.2` 返回 `local dev lo`。到 10.0.2.2 的包**内核直接走本地协议栈，不经过 VPP**。

症状：curl 看似成功（`Connection refused`），但 NAT 会话表一直是 0——流量绕过了 VPP。

### 4.2 成功的拓扑：netns 隔离

```mermaid
graph LR
    subgraph ns["netns: inside"]
        VIN["vin 10.0.1.2"]
    end
    VIN -->|"default route<br/>via 10.0.1.1"| HVIN["VPP host-vin_vpp<br/>10.0.1.1"]
    HVIN -->|"NAT 转换"| HVOUT["VPP host-vout_vpp<br/>10.0.2.1"]
    HVOUT -->|"route<br/>10.0.1.0/24 via 10.0.2.1"| VOUT["vout 10.0.2.2"]
```

inside netns 的默认路由 `via 10.0.1.1`（VPP），**所有出网流量强制经过 VPP**。VPP NAT 转换后转到 outside，回包经 out2in 反向映射回到 inside。

> **这是最关键的实验教训**：在同一内核命名空间里，本机接口 IP 永远走本地路由。要测试 NAT/路由器等"中间设备"功能，**必须用 netns 把客户端隔离到另一侧**。

---

## 五、实验：完整跑通

### 5.1 ⚠️ 禁用内置 NAT 插件

```
plugins {
  plugin dpdk_plugin.so { disable }
  plugin nat_plugin.so { disable }     # ← CLI 冲突
}
```

### 5.2 创建 netns + veth 拓扑

```bash
# inside netns
ip netns add inside
ip link add vin type veth peer name vin_vpp
ip link set vin netns inside; ip link set vin_vpp up
ip netns exec inside ip link set vin up
ip netns exec inside ip addr add 10.0.1.2/24 dev vin
ip netns exec inside ip route add default via 10.0.1.1

# outside（默认 ns）
ip link add vout type veth peer name vout_vpp
ip link set vout up; ip link set vout_vpp up
ip addr add 10.0.2.2/24 dev vout
ip route add 10.0.1.0/24 via 10.0.2.1
```

### 5.3 配置 VPP NAT

```
vpp# create host-interface name vin_vpp
vpp# create host-interface name vout_vpp
vpp# set interface ip address host-vin_vpp 10.0.1.1/24
vpp# set interface ip address host-vout_vpp 10.0.2.1/24
vpp# set interface state host-vin_vpp up
vpp# set interface state host-vout_vpp up
vpp# nat44 outside-ip 10.0.2.1
vpp# nat44 in2out enable host-vin_vpp       # inside 接口
vpp# nat44 out2in enable host-vout_vpp      # outside 接口
```

### 5.4 TCP 测试（curl 经 NAT）

```bash
# outside 侧开 HTTP 服务
python3 -m http.server 8080 --bind 10.0.2.2 &

# inside 侧 curl（经 VPP NAT 转换）
ip netns exec inside curl http://10.0.2.2:8080/
# 返回 NAT-WORKS!
```

**e2e 实测结果**：

```
TCP ACCEPTED from ('10.0.2.1', 1024)     ← 服务端看到的源是公网 IP！
curl result: NAT-WORKS!
```

### 5.5 查看会话表

```
vpp# show nat44 sessions
NAT44 SNAT 学习版:
  outside IP: 10.0.2.1
  next port:  1025              ← 分配了 1024，递增
  sessions:   1
  Inside Source           Translated Port
  10.0.1.2:60248 (TCP) -> :1024
```

### 5.6 验证双向 node

```
vpp# show run
nat44-in2out    active    2    2     ← 出方向 2 个包（SYN + 数据）
nat44-out2in    active    1    1     ← 回方向 1 个包（SYN-ACK）
```

---

## 六、e2e 实测发现的真实 Bug

| Bug | 根因 | 修复 |
|-----|------|------|
| VPP 启动 abort | 内置 `nat_plugin.so` CLI 冲突 | startup.conf 禁用 |
| `tcp_csum_calc_t` 不存在 | 编造的类型名 | `ip_csum_t` |
| NAT 会话一直是 0（假阳性） | 双 tap/veth 同一 netns，内核本地路由绕过 VPP | **改用 netns 隔离** |
| UDP checksum=0 被破坏 | 对零 checksum 包强行算校验和 | `if (udp->checksum != 0)` 跳过 |

---

## 七、排错

| 现象 | 原因与排查 |
|------|-----------|
| **VPP 启动失败** | 内置 nat_plugin.so CLI 冲突 → startup.conf 禁用 |
| **curl 成功但会话表 0** | ⚠️ 流量没经过 VPP！检查是否用了 netns 隔离 |
| **curl 超时** | VPP 不知道 outside 的 MAC → `set ip neighbor` 手动添加 |
| **TCP 连接 refused** | 正常！说明 NAT 转换成功，只是目标端口没服务 |
| **UDP 流量异常** | 检查 checksum=0 的 UDP 包是否被错误更新了 checksum |

---

## 八、练习

1. **ICMP identifier 映射**：ICMP 用 identifier（不是 port）做映射。添加 ICMP echo 的 NAT 支持，让 ping 经 NAT 也能通。

2. **会话超时回收**：加 process node（参照模块 3），清理空闲会话 + 回收端口。

3. **端口冲突检测**：当前简单递增分配，不同内网主机用相同源端口时会冲突。实现端口复用（基于 dst 区分会话）。

4. **性能测试**：用 `iperf3` 打 TCP/UDP 高流量，对比 NAT enable/disable 的吞吐差异。

5. **思考**：为什么 out2in 要挂在 outside 接口，不能也挂 inside？如果两个方向挂同一个接口会发生什么？

---

## 九、四阶段总结

| 模块 | 处理性质 | 核心技术 | e2e 验证 |
|------|---------|---------|----------|
| 01 Counter | 只读统计 | node + feature arc | IPv4/ARP 计数增长 |
| 02 TTL | 改包头 | checksum 增量 + arc 透传 | TTL 递减计数 |
| 03 Flow Table | 有状态查询 | bihash + process node | 流学习+命中累加 |
| **04 NAT44** | **改包 + 有状态 + 双向** | **双 bihash + 双 node + IP/L4 checksum** | **curl 经 NAT 返回，源 IP 被转换** |

四个阶段从"只读"到"改包"到"有状态"到"综合双向应用"，覆盖了 VPP 数据面包处理框架的所有核心技术基础。
