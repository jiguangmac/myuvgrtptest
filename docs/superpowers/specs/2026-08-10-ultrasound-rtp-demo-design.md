# Ultrasound RTP Demo — Design Spec

> Date: 2026-08-10
> Status: approved
> Topic: 最小可编译运行的 C++ Demo，模拟超声设备图像流收发流程

---

## 1. 概述

### 1.1 目标

实现两个独立的 C++ 命令行程序（`ultrasound_sender`、`ultrasound_receiver`），模拟超声设备通过 RTP 传输 QOI 编码图像的完整流程。

### 1.2 关键决策汇总

| 维度 | 决策 |
|------|------|
| QOI 库 | phoboslab/qoi.h (MIT, 单头文件) |
| 测试图像 | 模拟超声扇形扫描 (灰度渐变 + 高回声区域 + 斑点噪声) |
| 配置方式 | 命令行参数 |
| 代码组织 | 模块化 .hh/.cc，可独立迁移到 VolusonReceiver |
| 连接状态 | CONNECTED / DISCONNECTED / RECONNECTING |
| 超时阈值 | 5 秒 |
| 测试场景 | 100 帧 → 暂停 10s → 恢复发送 |
| 构建系统 | CMake，追加到 examples/CMakeLists.txt |

### 1.3 非目标

- 不实现真实的超声数据采集
- 不实现 GUI 显示
- 不依赖 Crypto++ (默认禁用加密)
- 不支持多路流同步

---

## 2. 目录结构

```
examples/ultrasound/
  qoi.h                       # phoboslab/qoi 单头文件
  qoi_codec.hh                # QOI 编解码封装
  qoi_codec.cc
  image_generator.hh          # 模拟超声图像生成
  image_generator.cc
  conn_state_machine.hh       # 连接状态机 (header-only)
  rtp_transmitter.hh          # RTP 发送器
  rtp_transmitter.cc
  rtp_receiver.hh             # RTP 接收器 + 状态机驱动
  rtp_receiver.cc
  ultrasound_sender.cc        # Sender 主程序入口
  ultrasound_receiver.cc      # Receiver 主程序入口
```

每个模块职责单一，可独立拷贝到 VolusonReceiver 工程。

---

## 3. 模块设计

### 3.1 `qoi_codec` — QOI 编解码

封装 `qoi.h` 原始 C API，提供 C++ 风格静态方法。

```
QoiCodec::encode(pixels, w, h, channels) → QoiEncodeResult { data, width, height, channels }
QoiCodec::decode(data, size)             → QoiDecodeResult { pixels, width, height, channels }
```

- 纯静态方法，无状态，线程安全
- 编码输入/解码输出为原始像素 (RGB 或 RGBA)
- 解码失败返回空 result，调用方检查

### 3.2 `image_generator` — 超声图像生成

生成模拟 B 超扇形扫描图像。

```
ImageGenerator::Config { width=640, height=480, noise_level=0.05, background=16 }
ImageGenerator::generate(frame_number) → UltrasoundImage { pixels, width, height, frame_number }
```

图像内容：
- 深色背景、扇形扫描区域 (灰度渐变: 近场亮 → 远场暗)
- 若干随机椭圆高回声区域 (位置基于 frame_number 的哈希，确定性随机)
- 叠加散斑噪声 (高斯噪声，强度由 noise_level 控制)
- 每帧产生约 900KB 原始 RGB 数据

### 3.3 `conn_state_machine` — 连接状态机

Header-only，管理三种连接状态，基于时间的超时判定。

```
ConnectionStateMachine(timeout=5000ms)
  ├─ heartbeat()          重置计时器
  ├─ check_timeout()     超时 → DISCONNECTED
  ├─ on_reconnect_start() → RECONNECTING
  ├─ on_reconnect_done()  → CONNECTED
  ├─ current()            查询当前状态
  └─ on_state_change(cb)  注册状态切换回调
```

状态切换:
```
CONNECTED ──(5s 无 heartbeat)──→ DISCONNECTED ──(开始重连)──→ RECONNECTING
    ▲                                                              │
    └──────────────────────(重连成功)──────────────────────────────┘
```

- 从 CONNECTED 以外状态调用 heartbeat() 不更新计时器
- check_timeout() 仅在 CONNECTED 状态检查，返回 true 时状态已切换为 DISCONNECTED

### 3.4 `rtp_transmitter` — RTP 发送器

封装 uvgRTP 发送端，管理 session/stream 生命周期。

```
RtpTransmitter::Config { remote_addr, remote_port, mtu=1500, use_frag=true }
  ├─ start()    创建 session + stream
  ├─ stop()     销毁 stream + session
  ├─ restart()  stop() + start() (用于断线测试)
  ├─ send(data, size) → bool
  └─ (查询) is_active(), frames_sent(), bytes_sent()
```

- 内部持有 `uvgrtp::context` + `uvgrtp::session*` + `uvgrtp::media_stream*`
- `create_stream` 使用 `RCE_SEND_ONLY | RCE_FRAGMENT_GENERIC` flags
- `restart()` 不修改 Config，重建后保持相同参数

### 3.5 `rtp_receiver` — RTP 接收器 + 状态机驱动

封装 uvgRTP 接收端，内置 `ConnectionStateMachine` 驱动自动重连。

```
RtpReceiver::Config { local_port, mtu=1500, use_frag=true, timeout_ms=5000, pull_timeout=300, max_retries=10 }
  ├─ start()         创建初始 session + stream
  ├─ stop()          停止并清理
  ├─ run_once()      单次拉帧 + 状态检测, 返回是否继续
  ├─ run_loop()      循环 run_once() 直到退出
  ├─ on_frame(cb)    注册帧回调 (解码在此)
  ├─ on_state_change(cb) 注册状态切换回调
  └─ (查询) state(), frames_received(), bytes_received()
```

`run_once()` 核心流程:
```
pull_frame(300ms)
├─ 收到帧 → heartbeat() → invoke frame callback → return true
└─ nullptr
     ├─ 未超时 → return true
     └─ 超时 → DISCONNECTED → 销毁旧 session+stream
              → RECONNECTING → 循环重建 (最多 max_retries 次)
              ├─ 成功 → CONNECTED → return true
              └─ 失败 → return false (退出主循环)
```

- 状态切换时自动销毁并重建 RTP 资源
- 重连使用线性退避 (500ms × attempt_number)
- 回调在 pull 线程中同步调用，用户不应长时间阻塞

---

## 4. 程序设计

### 4.1 Sender (`ultrasound_sender.cc`)

```
用法: ultrasound_sender <remote_ip> <remote_port> [--fps 30] [--width 640] [--height 480]
```

主循环:
```
while (running):
    image = generator.generate(frame_seq)
    encoded = QoiCodec::encode(image.pixels, image.width, image.height, 3)
    transmitter.send(encoded.data, encoded.size())

    frame_seq++
    if frame_seq == 100:
        进入暂停
        等待 10 秒 (模拟网络中断)
        transmitter.restart()   # 重建 session + stream
    sleep(1/fps)
```

输出:
- 每 30 帧打印: 帧号、编码前后大小、压缩比
- 暂停/恢复时打印提示
- 结束时输出总统计

### 4.2 Receiver (`ultrasound_receiver.cc`)

```
用法: ultrasound_receiver <local_port> [--timeout 5000]
```

主循环 (`RtpReceiver::run_loop()`):
```
while (true):
    frame_data = receive → pull_frame
    if 收到:
        decoded = QoiCodec::decode(frame_data, size)
        打印: 帧号、分辨率、原始/压缩尺寸、压缩比、当前连接状态
    (状态机自动处理超时和重连)
```

输出:
- 每 30 帧打印: 帧号、分辨率、原始/压缩尺寸、压缩比、当前连接状态
- 状态切换时打印: `[CONNECTED → DISCONNECTED] reason: ...`
- 重连时打印尝试次数

---

## 5. 测试场景时间线

```
t=0.0s     启动 Receiver，绑定端口 9400
t=0.1s     启动 Sender，连接 127.0.0.1:9400
t=0.1~3.4s 正常发送: 30fps × 100 帧 ≈ 3.33 秒
            Receiver 每帧打印帧信息，状态=CONNECTED
t=3.4s     Sender 发送完第 100 帧，进入暂停
            打印 "[SENDER] Pausing 10s..."
t=3.4~8.4s Receiver pull_frame 持续超时
t=8.4s     连续 5 秒无数据 → DISCONNECTED
            打印 "[CONNECTED → DISCONNECTED] no data for 5000ms"
            自动销毁旧 session + stream
t=8.4~13.4s → RECONNECTING
            重试 create_session + create_stream
            Sender 尚未恢复，持续失败 (最多 10 次)
t=13.4s    Sender 10 秒暂停结束
           打印 "[SENDER] Resuming..."
           transmitter.restart() → 重建 session + stream
t=13.4s    Receiver 下次 retry: create_stream 成功
           打印 "[RECONNECTING → CONNECTED] reconnect OK"
t=13.4~16.7s 再发 100 帧，Receiver 正常接收
t=16.7s    退出，输出最终统计
```

---

## 6. 错误处理

| 场景 | 处理 |
|------|------|
| uvgRTP create_session 失败 | 返回 nullptr，重连循环重试 |
| uvgRTP create_stream 失败 | destroy_session，重试 |
| push_frame 返回非 RTP_OK | 打印警告，继续下一帧 |
| pull_frame 超时 (300ms) | 正常情况，累积判断 5s |
| QOI 解码失败 | 丢弃帧，打印错误，继续 |
| 重连耗尽 (10 次) | 打印错误，程序退出 |
| 命令行参数错误 | 打印用法，返回 1 |

---

## 7. 构建集成

在 `examples/CMakeLists.txt` 中添加:

```cmake
# 新增 targets
add_executable(ultrasound_sender)
add_executable(ultrasound_receiver)

# 源文件
set(ULTRASOUND_DIR ${CMAKE_CURRENT_SOURCE_DIR}/ultrasound)
target_sources(ultrasound_sender PRIVATE
    ${ULTRASOUND_DIR}/ultrasound_sender.cc
    ${ULTRASOUND_DIR}/qoi_codec.cc
    ${ULTRASOUND_DIR}/image_generator.cc
    ${ULTRASOUND_DIR}/rtp_transmitter.cc
)
target_sources(ultrasound_receiver PRIVATE
    ${ULTRASOUND_DIR}/ultrasound_receiver.cc
    ${ULTRASOUND_DIR}/qoi_codec.cc
    ${ULTRASOUND_DIR}/image_generator.cc
    ${ULTRASOUND_DIR}/rtp_receiver.cc
)
target_include_directories(ultrasound_sender PRIVATE ${ULTRASOUND_DIR})
target_include_directories(ultrasound_receiver PRIVATE ${ULTRASOUND_DIR})
target_link_libraries(ultrasound_sender PRIVATE uvgrtp)
target_link_libraries(ultrasound_receiver PRIVATE uvgrtp)
```

无需额外第三方依赖。

---

## 8. 迁移到 VolusonReceiver

VolusonReceiver 是一个负责帧传输的模块。可从本 Demo 中直接迁移以下模块：

| 模块 | 迁移方式 | 说明 |
|------|---------|------|
| `qoi_codec.hh/.cc` + `qoi.h` | 直接拷贝 | 无依赖，纯编解码 |
| `conn_state_machine.hh` | 直接拷贝 | Header-only，零依赖 |
| `rtp_receiver.hh/.cc` | 拷贝 + 适配 | 替换 `FrameCallback` 内容为 VolusonReceiver 的帧处理逻辑 |
| `rtp_transmitter.hh/.cc` | 按需拷贝 | 如果 VolusonReceiver 也需要发送功能 |

不需要迁移的部分:
- `image_generator.hh/.cc` — 仅测试用，实际超声设备有自己的图像源
- `ultrasound_sender.cc` / `ultrasound_receiver.cc` — Demo 入口，替换为 VolusonReceiver 主程序
