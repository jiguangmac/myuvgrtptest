# uvgRTP 断线重连 (Reconnection) 详解

> 配套代码：`reconnection_demo.cc`（演示级）、`robust_reconnect.cc`（生产级）
>
> 本文档面向使用 uvgRTP 进行实时流媒体开发，需要在网络波动/对端重启时自动恢复连接的场景。

---

## 目录

1. [背景：为什么需要"重连"](#1-背景为什么需要重连)
2. [uvgRTP 架构速览](#2-uvgrtp-架构速览)
3. [重连的两种策略](#3-重连的两种策略)
4. [检测机制：如何判断"断线了"](#4-检测机制如何判断断线了)
5. [恢复策略：指数退避重连](#5-恢复策略指数退避重连)
6. [代码详解：`reconnection_demo.cc`](#6-代码详解reconnection_democ)
7. [代码详解：`robust_reconnect.cc`（生产级封装）](#7-代码详解robust_reconnectcc生产级封装)
8. [关键设计决策](#8-关键设计决策)
9. [陷阱与限制](#9-陷阱与限制)
10. [集成到你的代码](#10-集成到你的代码)

---

## 1. 背景：为什么需要"重连"

RTP 协议本身是无状态的传输协议，运行在 UDP 之上。uvgRTP 作为库，提供了 RTP 流的创建/发送/接收能力，但**不内置连接管理**——网络断开、对端重启、NAT 映射丢失等情况都不在库的职责范围内。

典型的断线场景：

| 场景 | 表现 | 影响 |
|------|------|------|
| **对端进程重启** | SSRC 改变，可能换源端口 | 接收端 SSRC 过滤丢弃新包 |
| **NAT 映射过期** | 公网端口/地址变化 | 接收端向旧映射发包，对端收不到 |
| **网络临时中断** | 丢包率骤升 | pull_frame 持续返回 nullptr |
| **对端 IP 变更** | 连接彻底断开 | 需要重新解析/绑定目标地址 |

所有这些场景的恢复路径是一致的：**检测 → 销毁旧资源 → 创建新资源 → 恢复传输**。

---

## 2. uvgRTP 架构速览

理解重连的第一步，是区分 uvgRTP 中两个核心对象：

```
┌─────────────────────────────────────────┐
│  uvgrtp::context                         │
│  (工厂对象，管理全局状态)                       │
│                                          │
│  ctx.create_session(address)             │
│        │                                 │
│        ▼                                 │
│  ┌──────────────────────────────────────┐│
│  │ uvgrtp::session                     ││
│  │ (轻量容器)                           ││
│  │                                     ││
│  │  ┌─ remote_addresses_  (vector)     ││
│  │  ├─ cname_             (string)     ││
│  │  ├─ socketfactory_     (shared_ptr) ││
│  │  ├─ zrtp_              (shared_ptr) ││
│  │  ├─ streams_           (map)        ││
│  │  │                                   ││
│  │  │  create_stream(port, fmt, flags)  ││
│  │  │        │                          ││
│  │  │        ▼                          ││
│  │  │  ┌──────────────────────────────┐ ││
│  │  │  │ uvgrtp::media_stream         │ ││
│  │  │  │ (实际 RTP 流)                 │ ││
│  │  │  │                             │ ││
│  │  │  │  ├─ UDP socket (收发)        │ ││
│  │  │  │  ├─ 接收线程 (内部)           │ ││
│  │  │  │  ├─ 抖动缓冲                 │ ││
│  │  │  │  ├─ RTCP 实例                │ ││
│  │  │  │  ├─ SSRC 过滤               │ ││
│  │  │  │  ├─ 分片/重组               │ ││
│  │  │  │  └─ 帧队列                  │ ││
│  │  │  └──────────────────────────────┘ ││
│  │  └──────────────────────────────────┘│
│  └──────────────────────────────────────┘
└─────────────────────────────────────────┘
```

关键区别：

| | `session` | `media_stream` |
|---|---|---|
| **成本** | 极轻量 — 只有地址、CNAME、ZRTP state | 重量级 — 创建 UDP socket、启动接收线程 |
| **数量** | 1 个 session 可有 N 个 stream | 每个 stream 是独立的 RTP 流实例 |
| **职责** | 容器、工厂、多流共享状态 | 收发、缓冲、过滤 |
| **是否绑定远程地址** | 只存地址信息 | 实际 socket 绑定 |

**重连的核心认知**：`media_stream` 被销毁后，其 socket 关闭，接收线程退出。重连时，必须通过 `session->create_stream()` 重新创建，新 stream 会分配全新的 socket 和线程。

---

## 3. 重连的两种策略

### 策略 A：仅重建 Stream（轻量）

```
destroy_stream(stream) → create_stream(port, fmt, flags)
```

**适用**：对端 IP/端口不变，SSRC 不变，仅 stream 内部状态需要重置。

**不适用**：对端重启（新 SSRC）、NAT 变化（新源端口）、对端 IP 变更。

### 策略 B：重建 Session + Stream（推荐）

```
destroy_stream(stream) → destroy_session(session)
→ create_session(addr) → create_stream(port, fmt, flags)
```

**适用**：所有场景，包括对端重启、NAT 变更、IP 变更。

**开销**：`session` 本身是轻量对象（没有 socket），销毁重建的开销可以忽略不计。额外的代价仅是 CNAME 和 ZRTP 状态的丢失，但在纯 RTP 场景中这不是问题。

**推荐 B** 作为默认策略 — 代码量相同，但覆盖的边缘情况多得多。

---

## 4. 检测机制：如何判断"断线了"

### 4.1 基本原理

uvgRTP 的 `pull_frame(timeout_ms)` 在以下情况返回 `nullptr`：
- 超时时间内没有收到完整帧
- 收到数据但不完整（分片未齐）
- 对端停止发送

检测策略：**连续超时累加 → 达到阈值 → 判定断线**。

```
单次超时 ≠ 断线（可能只是瞬时丢包）
连续 N 次超时 = 断线（对端确认不再发送）
```

### 4.2 配置参数

```cpp
// 单次 pull 的超时时间
constexpr auto RECV_TIMEOUT = std::chrono::milliseconds(300);

// 连续超时次数阈值
// 10 × 300ms = 3 秒无数据 → 认为断线
constexpr int DISCONNECT_THRESHOLD = 10;
```

### 4.3 实现

```cpp
int timeouts = 0;
bool was_in_outage = false;

while (running) {
    auto* frame = stream->pull_frame(RECV_TIMEOUT_MS);

    if (frame && frame->payload) {
        // ✅ 收到有效帧 → 重置计数器
        timeouts = 0;
        process(frame);
    } else if (frame) {
        // ⚠️ 收到空帧 (有 header 没 payload) → 释放，不算超时
        dealloc_frame(frame);
    } else {
        // ❌ 超时 → 累加计数
        timeouts++;
    }

    if (timeouts >= DISCONNECT_THRESHOLD) {
        // 🚨 判定断线 → 触发重连
    }
}
```

### 4.4 为什么是 10 次 × 300ms = 3 秒？

这是可调参数，选择标准：
- **太短**（如 300ms）：正常网络抖动会被误判为断线 → 频繁重建 → 资源浪费
- **太长**（如 30s）：网络恢复后迟迟不触发重连 → 画面长时间黑屏
- **3 秒**：实践中较为合理的折中，比 30fps 下丢掉 90 帧的阈值更保守

生产环境建议：
- 实时视频：3~5 秒阈值
- 关键数据：1~2 秒阈值
- 音频（敏感延迟）：1~2 秒阈值

---

## 5. 恢复策略：指数退避重连

### 5.1 为什么需要退避

直接重试会导致问题：
- **对端尚未就绪**：瞬时失败，反复重试浪费 CPU
- **网络拥塞**：短时间内大量 UDP 包可能加剧问题
- **资源泄漏风险**：快速创建/销毁 socket 可能触发操作系统限制

### 5.2 线性退避实现

```cpp
// 参数
constexpr int  MAX_RECONNECT_ATTEMPTS = 5;
constexpr auto RETRY_BASE_DELAY = std::chrono::milliseconds(500);

// 退避序列: 500ms, 1000ms, 1500ms, 2000ms, 2500ms
for (int attempt = 1; attempt <= MAX_RECONNECT_ATTEMPTS; ++attempt) {
    auto delay = RETRY_BASE_DELAY * attempt;  // 线性增长
    std::this_thread::sleep_for(delay);

    stream = session->create_stream(port, format, flags);
    if (stream) {
        // ✅ 重连成功
        break;
    }
}
```

### 5.3 退避策略选择

| 策略 | 公式 | 序列示例 | 适用场景 |
|------|------|---------|---------|
| **线性** | base × n | 0.5s, 1s, 1.5s, 2s, 2.5s | 演示/一般用途 |
| **指数** | base × 2^n | 0.5s, 1s, 2s, 4s, 8s | 对端启动时间不确定 |
| **倍数** | prev × 2 | 0.5s, 1s, 2s, 4s, 8s | 网络长时间中断 |

**推荐线性退避**（代码中使用）：简单可预测，最多 5 次共等待 7.5 秒，适合大多数场景。

---

## 6. 代码详解：`reconnection_demo.cc`

### 6.1 整体架构

```
main()
  ├─ run_both()           ← 默认模式，单进程同时跑收发
  │    ├─ thread: receiver_run()
  │    └─ thread: sender_run()
  ├─ run_sender_only()    ← 分进程模式
  └─ run_receiver_only()
```

### 6.2 模拟时间线

```
t=0s   ──●──  接收端启动，发送端启动
           │
0~10s     │  正常收发（30fps，每帧自动分片）
           │
t=10s  ──●──  发送端 destroy_stream() → sender_disconnected = true
           │
10~13s    │  接收端 pull_frame 持续超时
           │  累积到 10 次 → 判定断线 → 等待
           │
10~12.5s  │  发送端重连（0.5s + 1s + 1.5s ...）
           │  create_stream() 成功 → 恢复发送
           │
12.5~35s  │  正常收发（恢复后的帧被接收端接收）
           │
t=35s  ──●──  退出，打印最终统计
```

### 6.3 发送端（`sender_run`）

```cpp
void sender_run(Stats& st) {
    // 1. 创建 session + stream（单向发送）
    uvgrtp::context ctx;
    uvgrtp::session* sess = ctx.create_session(REMOTE_ADDRESS);       // 指定远端地址
    int flags = RCE_SEND_ONLY | RCE_FRAGMENT_GENERIC;                 // 只发 + 自动分包
    uvgrtp::media_stream* stream = sess->create_stream(
        REMOTE_PORT, RTP_FORMAT_GENERIC, flags);

    // 2. 主循环：每 1/FPS 秒一帧
    bool disconnect_triggered = false;  // 🔑 关键：确保断线只触发一次
    while (st.running) {
        // 2a. 模拟断线（t=10s，只触发一次）
        if (!disconnect_triggered && elapsed >= DISCONNECT_AT) {
            disconnect_triggered = true;
            sess->destroy_stream(stream);   // 销毁旧 stream
            stream = nullptr;
            st.sender_disconnected = true;
        }

        // 2b. 重连逻辑
        if (disconnect_triggered && !stream) {
            for (int attempt = 1; attempt <= MAX_RECONNECT_ATTEMPTS; ++attempt) {
                auto delay = RETRY_BASE_DELAY * attempt;   // 线性退避
                std::this_thread::sleep_for(delay);

                stream = sess->create_stream(REMOTE_PORT,
                    RTP_FORMAT_GENERIC, flags);
                if (stream) {
                    st.reconnections++;
                    st.sender_disconnected = false;
                    break;
                }
            }
        }

        // 2c. 发送帧
        auto data = make_frame(frame_size, seq);
        stream->push_frame(data.get(), frame_size, RTP_NO_FLAGS);
        ++seq;
    }
}
```

**注意**：发送端只重建 `stream`，不重建 `session`。因为在 `reconnection_demo.cc` 中，发送端是先断线后重连的一方——IP/端口不变，只有 stream 被销毁。

### 6.4 接收端（`receiver_run`）

```cpp
void receiver_run(Stats& st) {
    uvgrtp::context ctx;
    uvgrtp::session* sess = ctx.create_session(REMOTE_ADDRESS);
    int flags = RCE_RECEIVE_ONLY | RCE_FRAGMENT_GENERIC;  // 只收 + 自动重组
    uvgrtp::media_stream* stream = sess->create_stream(
        REMOTE_PORT, RTP_FORMAT_GENERIC, flags);

    int timeouts = 0;           // 连续超时计数
    bool was_in_outage = false; // 当前是否处于"判定断线"状态

    while (st.running) {
        auto* frame = stream->pull_frame(RECV_TIMEOUT_MS);  // 带超时的阻塞拉帧

        if (frame) {
            process(frame);        // 正常处理
            timeouts = 0;           // ✅ 收到帧 → 清零计数器

            if (was_in_outage) {    // 从断线状态恢复到正常
                was_in_outage = false;
                // 打印恢复信息
            }
        } else {
            timeouts++;             // ❌ 超时 → 累加

            if (timeouts >= DISCONNECT_THRESHOLD && !was_in_outage) {
                was_in_outage = true;   // 标记断线状态
                st.receiver_detected_loss = true;
                // 打印断线信息
            }
        }
    }

    // 停止：stream 注销，session 释放
    sess->destroy_stream(stream);
    ctx.destroy_session(sess);
}
```

**关键点**：
- 接收端**不重建任何对象**——它只是被动等待发送端重连并恢复发送
- `was_in_outage` 标志确保断线报告只打印一次
- 超时计数器在收到帧时立即清零，避免短暂丢包触发误判

### 6.5 为什么用 `disconnect_triggered` 而不是只用 `elapsed >= DISCONNECT_AT`

```cpp
// ❌ 错误写法——会导致无限重连循环
if (elapsed >= DISCONNECT_AT && !stream) {
    // 第一次重连成功后，elapsed 依然 >= 10s
    // → 又进入这个分支 → 再次 destroy → 无限循环
}

// ✅ 正确写法——一次性的触发标记
bool disconnect_triggered = false;
if (!disconnect_triggered && elapsed >= DISCONNECT_AT) {
    disconnect_triggered = true;  // 只触发一次
    sess->destroy_stream(stream);
}
```

这是一个容易踩的坑：时间条件在重连后依然为真，导致刚重建的 stream 又被销毁。

---

## 7. 代码详解：`robust_reconnect.cc`（生产级封装）

### 7.1 为什么需要 `robust_reconnect.cc`

`reconnection_demo.cc` 演示了"怎么做"，但它的发送端和接收端耦合在同一个流程里。真实项目中，你的代码通常是：

```cpp
// 你现有的代码模式
while (running) {
    auto* frame = stream->pull_frame(timeout_ms);
    if (!frame) continue;
    process(frame);
    dealloc_frame(frame);
}
```

`robust_reconnect.cc` 提供 `RtpReceiver` 类，用 `pull_with_reconnect()` 方法**完全替换这个 while 循环**，加入自动重连而无需重写你的代码结构。

### 7.2 类设计

```cpp
class RtpReceiver {
public:
    bool start();        // 创建 session + stream
    void shutdown();     // 销毁 session + stream
    uvgrtp::frame::rtp_frame* pull_with_reconnect();  // 拉帧 + 自动重连

private:
    void teardown();     // 销毁旧对象
    bool reconnect();    // 重建（指数退避）
};
```

### 7.3 核心方法：`pull_with_reconnect()`

```cpp
uvgrtp::frame::rtp_frame* pull_with_reconnect() {
    int timeouts = 0;

    while (m_active) {
        // Step 1: 确保 stream 存在
        if (!m_stream) {
            if (!reconnect()) {
                return nullptr;  // 重连耗尽 → 放弃
            }
            timeouts = 0;
        }

        // Step 2: 拉帧
        auto* frame = m_stream->pull_frame(PULL_TIMEOUT_MS);

        // Step 3: 收到有效帧 → 立即返回
        if (frame && frame->payload) {
            return frame;
        }

        // Step 4: 空帧 → 释放，不算超时
        if (frame) {
            uvgrtp::frame::dealloc_frame(frame);
        }

        // Step 5: 超时累加 → 触发 teardown
        timeouts++;
        if (timeouts >= LOSS_THRESHOLD) {
            teardown();     // 销毁 session + stream
            timeouts = 0;   // 下轮循环触发 reconnect()
        }
    }
    return nullptr;
}
```

### 7.4 为什么重建 session？

`reconnect()` 方法**同时重建 session 和 stream**：

```cpp
bool reconnect() {
    for (int attempt = 1; attempt <= MAX_RETRIES && m_active; ++attempt) {
        std::this_thread::sleep_for(delay);

        m_session = m_ctx.create_session(REMOTE_ADDR);   // ← 新建 session
        if (!m_session) continue;

        m_stream = m_session->create_stream(...);         // ← 新建 stream
        if (m_stream) return true;

        // stream 创建失败 → 也销毁 session 再重试
        m_ctx.destroy_session(m_session);
        m_session = nullptr;
    }
    return false;
}
```

这是"宁可重做全部"的策略——完整重建覆盖以下边缘情况：

| 场景 | 只重建 stream | 重建 session + stream |
|------|:---:|:---:|
| 网络临时中断 | ✅ | ✅ |
| 对端重启（新 SSRC） | ❌ | ✅ |
| NAT 映射丢失 | ❌ 部分 | ✅ |
| 对端 IP 变更 | ❌ | ✅ |
| ZRTP 状态恢复 | ❌ | ✅ |

session 是**轻量对象**（只有地址信息、CNAME 字符串、共享指针），销毁重建的额外开销可以忽略不计，因此"全重建"是零成本的保险。

### 7.5 调用方式

```cpp
RtpReceiver receiver;
if (!receiver.start()) {
    // 初始连接失败
    return 1;
}

// 你的主循环 — 每行代码不变，但自带重连
while (receiver.active()) {
    auto* frame = receiver.pull_with_reconnect();
    if (!frame) break;  // 重连耗尽，m_active 被置 false

    // ---- 你的帧处理代码 ----
    process_video_frame(frame->payload, frame->payload_len);

    uvgrtp::frame::dealloc_frame(frame);
}
```

`pull_with_reconnect()` 的设计使它与标准 `pull_frame` 的接口几乎相同——只返回有效帧，把"何时重连、如何重连"封装在内部。

---

## 8. 关键设计决策

### 8.1 SSRC 过滤：为什么对端重启后需要重建

uvgRTP 的 SSRC 过滤逻辑（`media_stream_internal.cc:803-819`）：

```cpp
// pull_frame 内部：
if (remote_ssrc_set_ && frame->header.ssrc != remote_ssrc_) {
    // SSRC 不匹配 → 丢弃此帧
    continue;
}
// 如果 remote_ssrc_set_ == false（默认）→ 接受任何 SSRC
```

- **默认行为**（`remote_ssrc_set_ = false`）：不启用 SSRC 过滤，接受任何 SSRC 的包
- **启用后**（通过 `RCC_REMOTE_SSRC` 配置）：只接受特定 SSRC

**含义**：默认情况下，接收端不需要关心 SSRC 是否变化。但如果你的代码显式设置了 `RCC_REMOTE_SSRC`，对端重启后 SSRC 改变会导致所有新包被丢弃 → 必须重建 stream 来重置 SSRC 期望。

### 8.2 Socket 模型：为什么接收端不需要"重连"

uvgRTP 使用 **未连接的 UDP socket**：

```cpp
// socket.cc (发送端)
sendto(sock, data, len, 0, (sockaddr*)&remote_addr, sizeof(remote_addr));

// socket.cc (接收端)
recvfrom(sock, buf, bufsize, 0, (sockaddr*)&src_addr, &addr_len);
```

关键区别：

| | `connect()` + `send()` | `sendto()` / `recvfrom()` |
|---|---|---|
| 绑定对端 | socket 锁定在特定 IP:port | 每包指定目标，无绑定 |
| 源地址过滤 | 内核自动过滤 | 从任何源地址收包 |
| 对端重启影响 | socket 可能变为无效（ECONNREFUSED） | **无影响**，正常接收新包 |

因为 uvgRTP 使用 `recvfrom()`，接收端的 socket 是**无连接**的——它不关心数据包从哪个源端口来。因此：
- 对端换端口 → 接收端继续接收（只要源 IP 不变）
- 对端短暂的网络断开 → 接收端继续等待（不报错）

这就是为什么在 `reconnection_demo.cc` 中，**接收端不需要做任何重连操作**——socket 始终在那里监听，只等发送端恢复。

### 8.3 `RCE_FRAGMENT_GENERIC` 的作用

```cpp
int flags = RCE_SEND_ONLY | RCE_FRAGMENT_GENERIC;
```

`RCE_FRAGMENT_GENERIC` 告诉 uvgRTP：
1. **发送端**：自动将大于 MTU 的帧切分成多个 RTP 包，每个包带有分片标记
2. **接收端**：自动将收到的分片重组为完整的帧

没有这个标记：
- `push_frame(frame, 32KB)` → 可能失败或发送不完整
- 接收端收到大帧的分片后无法正确重组

**重连时这个 flag 必须保持一致**——发送端和接收端的 flags 必须匹配，否则分片无法重组。

---

## 9. 陷阱与限制

### 9.1 ❌ `RCE_HOLEPUNCH_KEEPALIVE` + `RCE_RECEIVE_ONLY` → Segfault

```cpp
// ❌ 错误组合（会导致段错误）
int flags = RCE_RECEIVE_ONLY | RCE_HOLEPUNCH_KEEPALIVE | RCE_FRAGMENT_GENERIC;
```

**原因**：`RCE_HOLEPUNCH_KEEPALIVE` 需要周期性发送保活包，但 `RCE_RECEIVE_ONLY` 不会创建发送 socket。keepalive 线程尝试 `sendto()` 到一个不存在的 socket → 崩溃。

**修复**：接收端去掉 `RCE_HOLEPUNCH_KEEPALIVE`。

```cpp
// ✅ 正确
int sender_flags   = RCE_SEND_ONLY | RCE_FRAGMENT_GENERIC;           // (+keepalive 可选)
int receiver_flags = RCE_RECEIVE_ONLY | RCE_FRAGMENT_GENERIC;        // 绝不能 +keepalive
```

### 9.2 端口冲突

重连时，新的 `create_stream()` 会绑定新的 UDP socket。如果旧 socket 还未完全释放，可能遇到端口占用（`bind()` 失败）。

**解决方案**：
- 确保在 `create_stream` 之前调用了 `destroy_stream`
- 对发送端，可以在 create 时使用端口 0（系统自动分配临时端口）

### 9.3 时间条件陷阱

在模拟断线的逻辑中，**永远不要只用时间条件**：

```cpp
// ❌ 有问题的模式
while (running) {
    if (elapsed > disconnect_time && !stream) {
        reconnect();  // 重连成功 → stream 非空 → 但 elapsed 依然 > disconnect_time
    }
    // 下次循环：stream 非空（刚重建），elapsed > disconnect_time 为真
    // → 但 !stream 为假，所以不进入
    // 这其实能工作，但逻辑不清晰，且容易改成其他条件时出错
}
```

最佳实践：用一次性标志：

```cpp
bool triggered = false;
if (!triggered && condition) {
    triggered = true;
    do_once();
}
```

### 9.4 线程安全

`Stats` 结构体中的字段使用 `std::atomic`，因为它们在两个线程中被同时读写。不涉及重连的复杂同步。

如果生产代码中的重连逻辑需要跨线程协调（如重连期间暂停帧处理），推荐使用 `std::mutex` 保护 `m_stream` 和 `m_session` 指针。

---

## 10. 集成到你的代码

### 10.1 最简单的集成（推荐起点）

如果你的代码结构是：

```cpp
while (running) {
    auto* frame = stream->pull_frame(timeout_ms);
    if (!frame) continue;
    process(frame);
    dealloc_frame(frame);
}
```

直接用 `robust_reconnect.cc` 中的 `RtpReceiver` 替换：

```cpp
RtpReceiver receiver;
if (!receiver.start()) { /* error */ return; }

while (receiver.active()) {
    auto* frame = receiver.pull_with_reconnect();
    if (!frame) break;
    process(frame);
    dealloc_frame(frame);
}
```

### 10.2 需要自定义的集成

如果需要在检测到断线时执行额外操作（如通知 UI 层），可以在 `pull_with_reconnect` 中插入回调：

```cpp
class RtpReceiver {
public:
    using DisconnectCallback = std::function<void()>;
    void set_on_disconnect(DisconnectCallback cb) { m_on_disconnect = cb; }

private:
    DisconnectCallback m_on_disconnect;

    uvgrtp::frame::rtp_frame* pull_with_reconnect() {
        // ...
        if (timeouts >= LOSS_THRESHOLD) {
            if (m_on_disconnect) m_on_disconnect();  // 通知上层
            teardown();
        }
        // ...
    }
};
```

### 10.3 多流场景

uvgRTP 支持一个 session 创建多个 stream（如视频+音频）。重连时需要全部重建：

```cpp
for (auto& [id, stream] : streams) {
    session->destroy_stream(stream);
}
ctx.destroy_session(session);

session = ctx.create_session(addr);
for (auto& cfg : stream_configs) {
    auto* s = session->create_stream(cfg.port, cfg.format, cfg.flags);
    streams[cfg.id] = s;
}
```

### 10.4 构建

```bash
cd build && cmake .. -G Ninja && ninja reconnection_demo
```

或者在 CMakeLists.txt 中添加（已完成）：

```cmake
add_executable(reconnection_demo)
target_sources(reconnection_demo PRIVATE reconnection_demo.cc)
target_link_libraries(reconnection_demo PRIVATE uvgrtp ${CRYPTOPP_LIB_NAME})
```

### 10.5 运行

```bash
# 单进程模式（默认）
./reconnection_demo          # 或 ./reconnection_demo both

# 分进程模式
./reconnection_demo sender    # 终端 1：发送端
./reconnection_demo receiver  # 终端 2：接收端
```

---

## 附录：参数速查表

| 参数 | 默认值 | 含义 | 建议范围 |
|------|--------|------|---------|
| `RECV_TIMEOUT` | 300ms | 单次 pull_frame 超时 | 100~500ms |
| `DISCONNECT_THRESHOLD` | 10 | 连续超时判定断线的次数 | 5~30 |
| `MAX_RECONNECT_ATTEMPTS` | 5 | 最大重试次数 | 3~10 |
| `RETRY_BASE_DELAY` | 500ms | 重试间隔基数 | 200~1000ms |
| `TOTAL_RUN_TIME` | 35s | 总运行时长（仅 demo） | — |
| `DISCONNECT_AT` | 10s | 触发模拟断线的时间（仅 demo） | — |
| `FPS` | 30 | 模拟帧率 | — |

**判定窗口 = `RECV_TIMEOUT × DISCONNECT_THRESHOLD`**，默认 300ms × 10 = 3 秒。调整这两个参数来改变检测灵敏度。

---

## 相关文件

| 文件 | 说明 |
|------|------|
| `reconnection_demo.cc` | 完整演示：单进程收发 + 模拟断线 + 重连 |
| `robust_reconnect.cc` | 生产级封装：`RtpReceiver` 类，替代标准 while 循环 |
| `../src/session.cc` | session 实现（`create_stream`/`destroy_stream`） |
| `../src/socket.cc` | socket 实现（`sendto`/`recvfrom`） |
| `../src/media_stream_internal.cc` | stream 内部实现（SSRC 过滤逻辑在 `pull_frame`） |
