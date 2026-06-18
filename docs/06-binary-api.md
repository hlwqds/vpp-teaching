# 模块 6：Binary API（程序化接口）

## 目标

理解 VPP 的 **Binary API** 机制——程序化接口，替代 CLI 文本交互。

前面六个模块（00-05）全用 CLI（`vppctl`）操作 VPP。但 CLI 返回的是人类可读的文本，程序解析不便。Binary API 返回**结构化二进制消息**，适合自动化和监控集成。

> 前置：完成模块 00-04（理解 VPP 插件架构）。

---

## 一、CLI vs Binary API

| | CLI | Binary API |
|---|---|---|
| 接口 | unix socket 文本 | binary socket 消息 |
| 调用 | `vppctl show version` | `client.api.show_version()` |
| 返回 | 文本字符串（需解析） | **结构化 dict（直接取字段）** |
| 定义 | C 代码 `VLIB_CLI_COMMAND` | `.api` 文件 + `vppapigen` 代码生成 |
| 适合 | 人工调试 | **自动化 / 监控 / 编程控制** |

---

## 二、Binary API 架构

```mermaid
graph LR
    Client["Python / Go / C 客户端"] -->|"binary socket"| VPP["VPP 主进程"]
    VPP -->|"消息分发"| Handler["插件 API handler"]
    Handler -->|"返回结构化数据"| Client
```

### 2.1 消息定义（.api 文件）

VPP 的每个 binary API 消息定义在 `.api` 文件里。例如 `show_version`：

```
define show_version {
  u32 client_index;
  u32 context;
};
define show_version_reply {
  u32 context;
  i32 retval;
  string program[32];
  string version[32];
};
```

`define` = 请求消息，`define ..._reply` = 回复消息。

### 2.2 Python 客户端（vpp_papi）

```python
from vpp_papi import VPPApiClient

# ⚠️ socket 路径在构造函数里指定，不是 connect()！
client = VPPApiClient(server_address="/tmp/api.sock")
client.connect("my-app")      # 第二参是 chroot_prefix，不是 socket 路径
rv = client.api.show_version()
print(rv.version)              # 直接取字段，无需解析文本
client.disconnect()
```

> ⚠️ **最常见的坑**：`connect(name, chroot_prefix)` 的第二参不是 socket 路径。socket 路径在 `VPPApiClient(server_address=...)` 构造函数里指定。

---

## 三、连接配置

### 3.1 VPP startup.conf

```
socksvr {
  socket-name /tmp/api.sock
  default
}
```

### 3.2 环境变量

```bash
export PYTHONPATH=/path/to/vpp/lib/python3.10/site-packages
export VPP_API_DIR=/path/to/vpp/share/vpp/api   # API JSON 定义目录
```

---

## 四、标准 API 示例（已验证 ✅）

```bash
python3 examples/05-binary-api/api-test.py
```

**实测输出**：
```
connect rv: 0
version: 25.02.0-release~0-gaa19c52
```

标准 API（`show_version`、`sw_interface_dump`）可通过 Python `vpp_papi` 直接调用，返回结构化数据。

---

## 五、自定义 API 消息（进阶练习）

给教学插件（如 Packet Counter）添加自定义 Binary API 消息需要以下步骤：

### 5.1 定义 .api 文件

```
// examples/01-packet-counter/packet_counter.api
define packet_counter_dump { ... };
define packet_counter_details { ... };
```

### 5.2 C 端三件套

1. **CMakeLists** 加 `API_FILES packet_counter.api`
2. **Handler** 实现 `vl_api_packet_counter_dump_t_handler`
3. **Init** 调用 `setup_message_id_table()`（由 `.api.c` 生成）
4. **Include** 文件末尾 `#include <packet_counter/packet_counter.api.c>`

### 5.3 注册机制（对照 mactime.c）

关键步骤（VPP 25.02 实测）：
- `packet_counter.api.c` 由 `vppapigen` 自动生成，包含 `setup_message_id_table()`
- 在 `VLIB_INIT_FUNCTION` 里调用 `pcm->msg_id_base = setup_message_id_table()`
- 文件末尾 include `.api.c`（必须在 handler 定义之后）
- `vl_msg_api_config()` 向 VPP 消息 dispatcher 注册 handler

### 5.4 Python 调用

```python
stats = client.api.packet_counter_dump()
for s in stats:
    print(f"proto={s.proto} packets={s.packets}")
```

> ⚠️ **当前状态**：标准 API（show_version 等）已验证通过。自定义消息的完整注册（`setup_message_id_table` + `vl_msg_api_config` + 消息表同步）需要深入 VPP 的 API 版本/CRC 协调机制，作为进阶练习留给读者。参考 `plugins/mactime/mactime.c` 的完整实现。

---

## 六、Binary API vs CLI 适用场景

| 场景 | 推荐 | 原因 |
|------|------|------|
| 人工调试 | CLI | 快速、直观 |
| 自动化测试 | **Binary API** | 结构化返回 |
| 监控集成 | **Binary API** | 定期 poll 统计 |
| 配置管理 | **Binary API** | 批量下发 |
| 快速原型 | CLI | 省去 API 定义 |

---

## 七、练习

1. **基础**：用 `api-test.py` 连接 VPP，调用 `show_version` 和 `sw_interface_dump`。

2. **接口控制**：用 Binary API 创建 tap 接口、设置 IP（替代 CLI 命令序列）。

3. **自定义 API（进阶）**：给 Packet Counter 插件添加 `packet_counter_dump` 消息。参考 `plugins/mactime/mactime.c` + `mactime.api`。关键：`.api.c` include 顺序 + `setup_message_id_table()` 调用 + CRC 版本协调。

4. **监控集成**：写定时 poll 脚本，每秒获取接口统计。

---

## 八、踩坑记录

| 坑 | 根因 | 解决 |
|----|------|------|
| `connect()` 第二参不是 socket 路径 | 是 `chroot_prefix` | socket 路径在构造函数 `server_address=` |
| `api_dir cannot be located` | `VPP_API_DIR` 未设 | export 指向 `share/vpp/api` |
| 自定义消息不出现在方法表 | `setup_message_id_table()` 未调用 / CRC 不匹配 | 在 init 里调用 + 参照 mactime 完整注册 |
