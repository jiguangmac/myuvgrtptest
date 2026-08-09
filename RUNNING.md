# uvgRTP 运行指南

> 项目：uvgRTP — 自用分支 (基于 [ultravideo/uvgRTP](https://github.com/ultravideo/uvgRTP))
>
> 分支新增：断线重连 Demo、连接状态机 Demo 及配套文档
>
> 最后更新：2026-08-10

---

## 目录

1. [环境要求](#1-环境要求)
2. [构建项目](#2-构建项目)
3. [官方示例运行](#3-官方示例运行)
4. [重连 Demo 运行](#4-重连-demo-运行)
5. [状态机 Demo 运行](#5-状态机-demo-运行)
6. [运行结果汇总](#6-运行结果汇总)
7. [常见问题](#7-常见问题)

---

## 1. 环境要求

| 依赖 | 版本 | 说明 |
|------|------|------|
| CMake | ≥ 3.5 | 构建系统 |
| GCC / MinGW-w64 | ≥ 8.0 (支持 C++17) | 编译器 |
| Ninja (可选) | 任意 | 比 make 快的构建工具 |
| Crypto++ (可选) | ≥ 5.6 | SRTP/ZRTP 加密支持 |
| Windows | 10/11 | 或 Linux (本指南以 Windows + MinGW 为准) |

Windows 上推荐使用 [MSYS2](https://www.msys2.org/) 安装编译工具链：

```bash
pacman -S mingw-w64-x86_64-gcc mingw-w64-x86_64-cmake mingw-w64-x86_64-ninja
```

---

## 2. 构建项目

### 2.1 快速构建 (Debug)

```bash
# 克隆仓库
git clone <your-repo-url>
cd uvgRTP

# 创建构建目录
mkdir build && cd build

# 配置 (禁用加密以加速首次构建，如需 SRTP/ZRTP 则去掉 -DUVGRTP_DISABLE_CRYPTO=ON)
cmake .. -G Ninja -DCMAKE_BUILD_TYPE=Debug

# 构建库 + 全部示例
ninja
```

### 2.2 仅构建特定目标

```bash
ninja uvgrtp                         # 仅库
ninja receiving_poll                 # 仅某个官方示例
ninja reconnection_demo              # 断线重连 Demo
ninja connection_state_demo          # 状态机 Demo
```

### 2.3 Release 构建

```bash
cmake .. -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja
```

### 2.4 构建产物

```
build/
  libuvgrtp.a                            # 静态库
  examples/
    sending.exe                          # 官方：发送端
    receiving_poll.exe                   # 官方：轮询接收
    receiving_hook.exe                   # 官方：回调接收
    sending_generic.exe                  # 官方：Generic 格式发送
    configuration.exe                    # 官方：配置选项演示
    binding.exe                          # 官方：端口绑定
    custom_timestamps.exe                # 官方：自定义时间戳
    rtcp_hook.exe                        # 官方：RTCP 回调
    sync_sender.exe / sync_receiver.exe  # 官方：多流同步
    reconnection_demo.exe                # 新增：断线重连
    connection_state_demo.exe            # 新增：连接状态机
```

---

## 3. 官方示例运行

### 3.1 基本的发送与接收

**终端 1 — 接收端：**

```bash
cd build
./examples/receiving_poll.exe
```

**终端 2 — 发送端：**

```bash
cd build
./examples/sending.exe
```

输出：

```
Starting uvgRTP RTP sending example
Sending frame 1/100
Sending frame 10/100
...
Sending frame 100/100
Sending finished.
---
Starting uvgRTP RTP receive hook example
Received an RTP frame
Received an RTP frame
...（持续接收直到发送端停止）
```

### 3.2 使用 Hook 回调接收

```bash
# 终端 1
./examples/receiving_hook.exe
# 终端 2
./examples/sending.exe
```

`receiving_hook` 通过回调函数处理帧，适合事件驱动的场景。输出格式与 3.1 相同。

### 3.3 Generic 格式（自动分片）

```bash
./examples/sending_generic.exe
```

此示例使用 `RTP_FORMAT_GENERIC` + `RCE_FRAGMENT_GENERIC`，库自动将大帧分片为 RTP 包。适合非标准编码或任意二进制数据。

### 3.4 配置选项

```bash
./examples/configuration.exe
```

演示 uvgRTP 的配置项（MTU、时间戳增量、SSRC 过滤等）。

### 3.5 自定义时间戳

```bash
./examples/custom_timestamps.exe
```

展示如何不使用系统时钟，而是自定义 RTP 时间戳值（适合离线回放等场景）。

### 3.6 端口绑定

```bash
./examples/binding.exe
```

展示 `RCC_UDP_BIND_ADDRESS` 的用法 — 将 socket 绑定到指定网络接口。

### 3.7 RTCP 回调

```bash
# 终端 1
./examples/rtcp_hook.exe
# 终端 2（发送一会，RTCP SR/RR 包被接收端捕获）
./examples/sending.exe
```

RTCP 回调展示如何获取发送端报告（SR）和接收端报告（RR）。

### 3.8 多流同步

```bash
# 终端 1
./examples/sync_receiver.exe
# 终端 2
./examples/sync_sender.exe
```

展示一个 session 中同时发送视频+音频两个 stream，并通过 RTCP 同步。

---

## 4. 重连 Demo 运行

### 4.1 单进程模式（推荐首次运行）

```bash
./examples/reconnection_demo.exe
# 等价于
./examples/reconnection_demo.exe both
```

**时间线：**

| 时间 | 事件 |
|------|------|
| 0s | 接收端启动，发送端启动 |
| 0~10s | 正常 30fps 收发 |
| 10s | 发送端模拟断线 (destroy_stream) |
| 10~13s | 接收端检测断线 (10 次超时 × 300ms = 3s) |
| 10~12.5s | 发送端指数退避重连 (0.5s, 1s, 1.5s...) |
| 12.5~35s | 恢复收发 |
| 35s | 退出，打印统计 |

### 4.2 分进程模式

```bash
# 终端 1
./examples/reconnection_demo.exe receiver
# 终端 2
./examples/reconnection_demo.exe sender
```

### 4.3 预期结果

```
╔══════════════════════════════════════════════════════╗
║     uvgRTP — 断线重连 (Reconnection) Demo             ║
╠══════════════════════════════════════════════════════╣
║  模拟: Generic 格式 + 自动分包, 30fps, loopback       ║
║  断线: t=10s 发送端销毁 stream                        ║
║  检测: pull_frame() 超时累计 ≥3s 判定断线              ║
║  重连: 指数退避 (0.5s, 1.0s, 1.5s, ...), 最多5次      ║
╚══════════════════════════════════════════════════════╝

[SENDER] Starting...
[SENDER] Stream created. Transmitting...
[RECEIVER] Starting...
[RECEIVER] Stream created. Listening on port 9300...

[SENDER]   t=1s  sent=30  (xxx KB)
[RECEIVER] t=1s  recv=30  (xxx KB)
...
[SENDER] *** NETWORK FAILURE! Destroying stream... ***

┌─────────────────────────────────────────────┐
│ [RECEIVER] CONNECTION LOST! (t=13s)         │
│ No data for 3.0s                            │
│ Lost ~90 frames                             │
│ Waiting for sender to reconnect...          │
└─────────────────────────────────────────────┘

[SENDER] Reconnect attempt 1/5 (wait 500ms)...
[SENDER] ✓ Reconnected!

[RECEIVER] ✓ Connection RESTORED! Receiving again.
...

╔══════════════════════════════════════════════════════╗
║               FINAL REPORT                           ║
╠══════════════════════════════════════════════════════╣
║  Frames sent:      xxx                              ║
║  Frames received:  xxx                              ║
║  Loss rate:        xx.x%                            ║
║  Reconnections:    1                                ║
╚══════════════════════════════════════════════════════╝
```

重连成功时帧丢失率约 5~15%（取决于重连退避时间），这是预期的——断线期间的帧无法恢复，这是 RTP over UDP 的固有特性。

---

## 5. 状态机 Demo 运行

### 5.1 运行

```bash
./examples/connection_state_demo.exe
```

### 5.2 核心概念

此 Demo 将连接生命周期建模为 8 种状态，每个状态切换都自动记录**时间戳 + 原因 + 数值**，并支持**外部回调**。

状态流转图：

```
start()
  │
IDLE ──→ CONNECTING ──→ CONNECTED ──→ CONNECTION_LOST ──→ RECONNECTING
           │   ▲              │    ▲           │                │    │
           ▼   │              │    │           │                │    │
        FAILED─┘              │    │           │                │    │
                              │    └───────────┘  (对方恢复)    │    │
                              │                                  │    │
                              │  RECOVERED ◄─────────────────────┘    │
                              │    │                                  │
                              └────┘  (恢复后自动切回)                 │
                                                                      │
                        任意状态 ──→ FAILED (重连耗尽)                 │
                        任意状态 ──→ CLOSED (shutdown)                │
```

### 5.3 预期输出

```
╔══════════════════════════════════════════════════════════════╗
║     uvgRTP — 连接状态机 (Connection State Machine) Demo      ║
╚══════════════════════════════════════════════════════════════╝

  🟢 [57166567ms]               IDLE  →         CONNECTING  |  start() called
  🟢 [57166573ms]         CONNECTING  →          CONNECTED  |  session + stream created successfully

[SENDER]   t=1s  sent=30
[RECEIVER] t=1s  recv=30  state=CONNECTED
...
[SENDER] ⚠ Simulating NETWORK FAILURE...

  🟡 [WARNING] 900ms no data, possible packet loss (timeouts=3)

  🟢 [57178756ms]          CONNECTED  →    CONNECTION_LOST  |  no data for 1800ms (6)
         ⚡ [CALLBACK] Alert: Connection lost!

  🟢 [57178841ms]    CONNECTION_LOST  →       RECONNECTING  |  starting reconnection attempts (5)
         ↳ attempt 1/5  waiting 500ms...

  🟢 [57179352ms]       RECONNECTING  →          RECOVERED  |  reconnect succeeded at attempt 1 (1)
         ⚡ [CALLBACK] Alert: Connection recovered!

  🟢 [57181020ms]          RECOVERED  →          CONNECTED  |  frame received, connection restored

[SENDER] ✓ Sender reconnected!
[RECEIVER] t=15s  recv=240  state=CONNECTED
...

  🟢 [57196682ms]          CONNECTED  →             CLOSED  |  shutdown() called

╔══════════════════════════════════════════════════════════════╗
║                   FINAL REPORT                               ║
╠══════════════════════════════════════════════════════════════╣
  Frames sent:      545
  Frames received:  545
  Loss rate:        0.0%
╚══════════════════════════════════════════════════════════════╝
```

### 5.4 状态表

| 状态 | 含义 | 触发条件 |
|------|------|---------|
| `IDLE` | 未启动 | 初始状态 |
| `CONNECTING` | 建立连接中 | `start()` 调用后 |
| `CONNECTED` | 正常连接 | session+stream 创建成功 |
| `CONNECTION_LOST` | 检测到断线 | 连续 N 次 pull_frame 超时 |
| `RECONNECTING` | 重连中 | 销毁旧连接后开始退避重试 |
| `RECOVERED` | 重连成功 | create_stream 返回非空 |
| `FAILED` | 重连耗尽 | 所有重试次数用尽 |
| `CLOSED` | 已关闭 | `shutdown()` 调用 |

---

## 6. 运行结果汇总

### 6.1 官方示例

| 示例 | 功能 | 关键参数 | 输出特征 |
|------|------|---------|---------|
| `sending` + `receiving_poll` | 基础收发 | H265, 30fps | "Received an RTP frame" / "Sending frame N/100" |
| `sending` + `receiving_hook` | 回调接收 | H265, 30fps, hook | 同上，通过回调处理帧 |
| `sending_generic` | Generic 格式 + 自动分片 | RTP_FORMAT_GENERIC, FRAGMENT_GENERIC | 任意二进制大帧自动分包 |
| `configuration` | 配置选项展示 | MTU=1400, 时间戳=3000 | 输出各项配置值 |
| `binding` | 端口绑定 | RCC_UDP_BIND_ADDRESS | 绑定到指定接口 |
| `custom_timestamps` | 自定义时间戳 | 手动设置 ts | 不从系统时钟读取 |
| `rtcp_hook` | RTCP 回调 | 捕获 SR/RR | 输出 RTCP 包信息 |
| `sync_sender` + `sync_receiver` | 多流同步 | 视频+音频双 stream | 同步发送/接收 |

### 6.2 新增示例

| 示例 | 功能 | 核心设计 | 关键输出 |
|------|------|---------|---------|
| `reconnection_demo` | 断线重连演示 | stream 重建 + 线性退避 | 断线报告 + 重连日志 + 统计 |
| `connection_state_demo` | 连接状态机 | 8 状态 FSM + 回调 | 每条状态切换的时间戳 + 原因 |
| `robust_reconnect` | 生产级重连封装 | RtpReceiver 类 + session+stream 全重建 | 与标准 while 循环无缝兼容 |

### 6.3 性能参考

在本地 loopback (127.0.0.1) 环境下：

| 指标 | 值 |
|------|-----|
| 帧率 | 30 fps (稳定) |
| 单帧大小 | 256B ~ 32KB（随机） |
| 0% 丢包吞吐 | 受限于帧率，非带宽瓶颈 |
| 重连恢复时间 | 0.5 ~ 3.0 秒（取决于退避参数和检测阈值） |
| 重连丢帧 | ~90~180 帧（3~6 秒窗口内） |

---

## 7. 常见问题

### 7.1 端口被占用 (Error 10048)

```
bind: Address already in use
```

**原因**：上一轮运行的进程未完全退出，端口仍处于 TIME_WAIT 状态。

**解决**：
- 等待几秒后重试
- 或修改源码中的 `REMOTE_PORT` 常量
- Windows: `netstat -ano | findstr <端口号>` 查看占用进程

### 7.2 构建报 `std::find_if` 未定义

已在当前分支修复（`src/session.cc` 添加了 `#include <algorithm>`）。如果从上游 clone 遇到此问题，同样添加该头文件即可。

### 7.3 `RCE_HOLEPUNCH_KEEPALIVE` 导致崩溃

**不要**在 `RCE_RECEIVE_ONLY` 流上使用 `RCE_HOLEPUNCH_KEEPALIVE`。keepalive 需要发送 socket，但纯接收流不会创建发送 socket，导致空指针解引用。

```cpp
// ❌ 崩溃
int flags = RCE_RECEIVE_ONLY | RCE_HOLEPUNCH_KEEPALIVE;

// ✅ 正确
int flags = RCE_RECEIVE_ONLY | RCE_FRAGMENT_GENERIC;
```

详见 `reconnection_demo.md` 第 9.1 节。

### 7.4 cmake 找不到 Crypto++

**方案 A** — 安装 Crypto++：

```bash
pacman -S mingw-w64-x86_64-crypto++
```

**方案 B** — 禁用加密（不影响基础 RTP 功能）：

```bash
cmake .. -G Ninja -DUVGRTP_DISABLE_CRYPTO=ON
```

### 7.5 demo 之间如何通信

所有 demo 默认使用 `127.0.0.1`（loopback）通信。修改源码中的 `REMOTE_ADDRESS` 和 `REMOTE_PORT` 即可跨主机通信：

```cpp
constexpr char    REMOTE_ADDR[] = "192.168.1.100";  // 远端 IP
constexpr uint16_t REMOTE_PORT  = 9300;              // 端口
```

---

## 相关文档

| 文件 | 说明 |
|------|------|
| `examples/reconnection_demo.md` | 断线重连详解（架构、SSRC、socket 模型） |
| `README.md` | 上游项目说明 |
| `USAGE.md` | 上游 API 使用文档 |
| `BUILDING.md` | 上游构建说明 |
