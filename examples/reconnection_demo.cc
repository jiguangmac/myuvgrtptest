#include <uvgrtp/lib.hh>

#include <atomic>
#include <chrono>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <thread>

/* ============================================================================
 * uvgRTP 断线重连 Demo
 *
 * 核心思想:
 *   uvgRTP 作为 RTP 协议库，不内置"断线重连"机制。
 *   正确的做法是在应用层通过管理 session/media_stream 的生命周期来实现重连:
 *
 *     1. 检测: pull_frame(timeout) 返回 nullptr，连续 N 次判定断线
 *     2. 恢复: destroy_stream() → create_stream() 重建流
 *     3. 退避: 指数退避 + 最大重试次数
 *
 * 模拟流程 (单进程 both 模式):
 *   ├─ 启动 Receiver (绑定本地端口)
 *   ├─ 启动 Sender   (连接远端端口)
 *   ├─ 正常传输 10 秒
 *   ├─ Sender 模拟"断线" (销毁 media_stream)
 *   ├─ Receiver 检测断线 (pull_frame 持续超时)
 *   ├─ Sender 尝试重连 (指数退避重建 stream)
 *   ├─ Receiver 恢复接收
 *   └─ 输出统计, 退出
 *
 * 运行:
 *   ./reconnection_demo both          (单进程, 默认)
 *   ./reconnection_demo sender        (仅发送端)
 *   ./reconnection_demo receiver      (仅接收端)
 * ============================================================================ */

/* ============================================================================
 * 配置参数 — 可按需修改
 * ============================================================================ */

constexpr char REMOTE_ADDRESS[] = "127.0.0.1";
constexpr uint16_t REMOTE_PORT = 9300;

// 帧率
constexpr uint32_t FPS = 30;

// 模拟断线时间 (程序启动后多久触发)
constexpr auto DISCONNECT_AT = std::chrono::seconds(10);

// 重连参数
constexpr int    MAX_RECONNECT_ATTEMPTS = 5;
constexpr auto   RECONNECT_BASE_DELAY = std::chrono::milliseconds(500);

// 接收超时 (单次 pull_frame)
constexpr auto   RECV_TIMEOUT = std::chrono::milliseconds(300);

// 断线判定: 连续超时次数 * RECV_TIMEOUT = 判定时间窗口
// 10 * 300ms = 3 秒无数据 → 认为断线
constexpr int    DISCONNECT_THRESHOLD = 10;

// 总运行时长
constexpr auto   TOTAL_RUN_TIME = std::chrono::seconds(35);

/* ============================================================================
 * 共享状态 (线程安全)
 * ============================================================================ */

struct Stats {
    std::atomic<uint64_t> frames_sent{0};
    std::atomic<uint64_t> frames_received{0};
    std::atomic<uint64_t> bytes_sent{0};
    std::atomic<uint64_t> bytes_received{0};
    std::atomic<uint32_t> reconnections{0};
    std::atomic<bool>     running{true};
    std::atomic<bool>     sender_disconnected{false};
    std::atomic<bool>     receiver_detected_loss{false};
};

/* ============================================================================
 * 辅助: 生成可变大小的模拟帧
 * ============================================================================ */

// 模拟不同大小的帧 (非真实编码，仅用于传输测试)
std::unique_ptr<uint8_t[]> make_frame(size_t& out_size, uint64_t seq) {
    // 随机帧大小 (256B ~ 32KB), 用 RTP_FORMAT_GENERIC + RCE_FRAGMENT_GENERIC 自动分包
    out_size = 256 + (seq * 9973 + seq * seq * 37) % 32000;
    auto data = std::make_unique<uint8_t[]>(out_size);
    // 填充可辨识的内容
    for (size_t i = 0; i < out_size; ++i) {
        data[i] = static_cast<uint8_t>((seq + i) & 0xFF);
    }
    return data;
}

/* ============================================================================
 * 发送线程
 * ============================================================================ */

void sender_run(Stats& st) {
    std::cout << "[SENDER] Starting..." << std::endl;

    uvgrtp::context ctx;
    uvgrtp::session* sess = ctx.create_session(REMOTE_ADDRESS);
    if (!sess) {
        std::cerr << "[SENDER] Failed to create session!" << std::endl;
        st.running = false;
        return;
    }

    // 单向发送: RCE_SEND_ONLY + RCE_FRAGMENT_GENERIC (自动分包大帧)
    int flags = RCE_SEND_ONLY | RCE_FRAGMENT_GENERIC;
    uvgrtp::media_stream* stream = sess->create_stream(REMOTE_PORT, RTP_FORMAT_GENERIC, flags);

    if (!stream) {
        std::cerr << "[SENDER] Failed to create stream!" << std::endl;
        ctx.destroy_session(sess);
        st.running = false;
        return;
    }

    std::cout << "[SENDER] Stream created. Transmitting..." << std::endl;

    uint64_t seq = 0;
    auto tick = std::chrono::milliseconds(1000 / FPS);
    auto start = std::chrono::steady_clock::now();

    bool disconnect_triggered = false;  // 确保断线只触发一次

    while (st.running) {
        auto elapsed = std::chrono::steady_clock::now() - start;

        // ----- 模拟断线 (t=DISCONNECT_AT, 只触发一次) -----
        if (!disconnect_triggered && elapsed >= DISCONNECT_AT) {
            disconnect_triggered = true;
            std::cout << "\n[SENDER] *** NETWORK FAILURE! Destroying stream... ***\n"
                      << std::endl;
            sess->destroy_stream(stream);
            stream = nullptr;
            st.sender_disconnected = true;
        }

        // ----- 重连逻辑 -----
        if (disconnect_triggered && !stream) {
            bool reconnected = false;
            for (int attempt = 1; attempt <= MAX_RECONNECT_ATTEMPTS; ++attempt) {
                auto delay = RECONNECT_BASE_DELAY * attempt;
                std::cout << "[SENDER] Reconnect attempt " << attempt << "/"
                          << MAX_RECONNECT_ATTEMPTS << " (wait " << delay.count()
                          << "ms)..." << std::endl;
                std::this_thread::sleep_for(delay);

                stream = sess->create_stream(REMOTE_PORT, RTP_FORMAT_GENERIC, flags);
                if (stream) {
                    std::cout << "[SENDER] ✓ Reconnected!" << std::endl;
                    st.reconnections++;
                    st.sender_disconnected = false;
                    reconnected = true;
                    break;
                }
            }
            if (!reconnected) {
                std::cerr << "[SENDER] ✗ All reconnect attempts failed!" << std::endl;
                st.running = false;
                break;
            }
        }

        // ----- 发送帧 -----
        if (stream) {
            size_t frame_size;
            auto data = make_frame(frame_size, seq);

            rtp_error_t ret = stream->push_frame(data.get(), frame_size, RTP_NO_FLAGS);
            if (ret == RTP_OK) {
                st.frames_sent++;
                st.bytes_sent += frame_size;
            } else {
                std::cerr << "[SENDER] push_frame error: " << ret << std::endl;
            }

            // 每秒日志
            if (seq % FPS == 0) {
                auto sec = std::chrono::duration_cast<std::chrono::seconds>(elapsed).count();
                std::cout << "[SENDER] t=" << sec << "s  sent=" << st.frames_sent
                          << "  (" << (st.bytes_sent / 1024) << " KB)" << std::endl;
            }
            seq++;
        }

        std::this_thread::sleep_for(tick);
    }

    if (stream) sess->destroy_stream(stream);
    ctx.destroy_session(sess);
    std::cout << "[SENDER] Exited." << std::endl;
}

/* ============================================================================
 * 接收线程
 * ============================================================================ */

void receiver_run(Stats& st) {
    std::cout << "[RECEIVER] Starting..." << std::endl;

    uvgrtp::context ctx;
    uvgrtp::session* sess = ctx.create_session(REMOTE_ADDRESS);
    if (!sess) {
        std::cerr << "[RECEIVER] Failed to create session!" << std::endl;
        st.running = false;
        return;
    }

    int flags = RCE_RECEIVE_ONLY | RCE_FRAGMENT_GENERIC;
    uvgrtp::media_stream* stream = sess->create_stream(REMOTE_PORT, RTP_FORMAT_GENERIC, flags);
    if (!stream) {
        std::cerr << "[RECEIVER] Failed to create stream!" << std::endl;
        ctx.destroy_session(sess);
        st.running = false;
        return;
    }

    std::cout << "[RECEIVER] Stream created. Listening on port "
              << REMOTE_PORT << "..." << std::endl;

    int timeouts = 0;
    bool was_in_outage = false;
    auto start = std::chrono::steady_clock::now();

    while (st.running) {
        auto elapsed = std::chrono::steady_clock::now() - start;

        // 使用带超时的 pull_frame
        uvgrtp::frame::rtp_frame* frame = stream->pull_frame(
            static_cast<size_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(RECV_TIMEOUT).count()
            )
        );

        if (frame) {
            // ----- 收到帧 -----
            st.frames_received++;
            st.bytes_received += frame->payload_len;
            timeouts = 0;  // 重置超时计数

            // 从"断线"中恢复
            if (was_in_outage) {
                was_in_outage = false;
                std::cout << "\n[RECEIVER] ✓ Connection RESTORED! Receiving again.\n"
                          << std::endl;
            }

            uvgrtp::frame::dealloc_frame(frame);

            // 每秒日志
            if (st.frames_received % FPS == 0) {
                auto sec = std::chrono::duration_cast<std::chrono::seconds>(elapsed).count();
                std::cout << "[RECEIVER] t=" << sec << "s  recv=" << st.frames_received
                          << "  (" << (st.bytes_received / 1024) << " KB)" << std::endl;
            }
        } else {
            // ----- pull_frame 超时 (没有收到帧) -----
            timeouts++;

            if (timeouts >= DISCONNECT_THRESHOLD && !was_in_outage) {
                // 连续超时超过阈值 → 判定为断线
                was_in_outage = true;
                st.receiver_detected_loss = true;
                auto sec = std::chrono::duration_cast<std::chrono::seconds>(elapsed).count();

                std::cout << "\n┌─────────────────────────────────────────────┐" << std::endl;
                std::cout <<   "│ [RECEIVER] CONNECTION LOST! (t=" << sec << "s)"
                          << std::endl;
                std::cout <<   "│ No data for "
                          << (timeouts * RECV_TIMEOUT.count() / 1000.0) << "s"
                          << std::endl;
                std::cout <<   "│ Lost ~" << (st.frames_sent - st.frames_received)
                          << " frames" << std::endl;
                std::cout <<   "│ Waiting for sender to reconnect..."
                          << std::endl;
                std::cout <<   "└─────────────────────────────────────────────┘\n"
                          << std::endl;
            }
        }

        // 总运行时间到 → 退出
        if (elapsed >= TOTAL_RUN_TIME) {
            std::cout << "\n[RECEIVER] Run time reached. Stopping." << std::endl;
            st.running = false;
        }
    }

    sess->destroy_stream(stream);
    ctx.destroy_session(sess);
    std::cout << "[RECEIVER] Exited." << std::endl;
}

/* ============================================================================
 * 主函数 (both 模式: 单进程同时运行收发)
 * ============================================================================ */

void run_both() {
    std::cout << R"(
╔══════════════════════════════════════════════════════╗
║     uvgRTP — 断线重连 (Reconnection) Demo             ║
╠══════════════════════════════════════════════════════╣
║  模拟: Generic 格式 + 自动分包, 30fps, loopback       ║
║  断线: t=10s 发送端销毁 stream                         ║
║  检测: pull_frame() 超时累计 ≥3s 判定断线              ║
║  重连: 指数退避 (0.5s, 1.0s, 1.5s, ...), 最多5次      ║
║  接收: 恢复后继续接收, 不丢 session                    ║
╚══════════════════════════════════════════════════════╝
)" << std::endl;

    Stats st;

    // 先启动接收端
    std::thread recv_thr(receiver_run, std::ref(st));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    // 再启动发送端
    std::thread send_thr(sender_run, std::ref(st));

    // 主线程: 定期打印状态摘要
    auto start = std::chrono::steady_clock::now();
    while (st.running) {
        std::this_thread::sleep_for(std::chrono::seconds(3));

        auto sec = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - start).count();

        double loss_pct = st.frames_sent > 0
            ? (1.0 - (double)st.frames_received / st.frames_sent) * 100.0
            : 0.0;

        std::stringstream ss;
        ss << "\n═══ [t=" << sec << "s] STATUS ═══" << std::endl;
        ss << "  Sent: " << st.frames_sent
           << " | Recv: " << st.frames_received
           << " | Loss: " << std::fixed << std::setprecision(1) << loss_pct << "%"
           << " | Reconnects: " << st.reconnections << std::endl;
        ss << "══════════════════════════" << std::endl;
        std::cout << ss.str();
    }

    send_thr.join();
    recv_thr.join();

    // 最终报告
    double loss = st.frames_sent > 0
        ? (1.0 - (double)st.frames_received / st.frames_sent) * 100.0
        : 0.0;

    std::cout << R"(
╔══════════════════════════════════════════════════════╗
║               FINAL REPORT                           ║
╠══════════════════════════════════════════════════════╣
║  Frames sent:     )" << std::setw(6) << st.frames_sent << R"(                              ║
║  Frames received: )" << std::setw(6) << st.frames_received << R"(                              ║
║  Loss rate:       )" << std::setw(6) << std::fixed << std::setprecision(1) << loss << R"(%
║  Reconnections:   )" << std::setw(6) << st.reconnections << R"(                              ║
║  Bytes sent:      )" << std::setw(6) << (st.bytes_sent / 1024) << R"( KB
║  Bytes received:  )" << std::setw(6) << (st.bytes_received / 1024) << R"( KB
╚══════════════════════════════════════════════════════╝
)" << std::endl;

    std::cout << "Demo completed!" << std::endl;
}

void run_sender_only() {
    std::cout << "=== Sender Mode ===" << std::endl;
    Stats st;
    sender_run(st);
}

void run_receiver_only() {
    std::cout << "=== Receiver Mode ===" << std::endl;
    Stats st;
    receiver_run(st);
}

int main(int argc, char* argv[]) {
    std::string mode = (argc >= 2) ? argv[1] : "both";

    if (mode == "sender")        run_sender_only();
    else if (mode == "receiver") run_receiver_only();
    else if (mode == "-h" || mode == "--help") {
        std::cout << "Usage: " << argv[0] << " [sender|receiver|both]" << std::endl;
        std::cout << "  both     - Single process (default)" << std::endl;
        std::cout << "  sender   - Send only" << std::endl;
        std::cout << "  receiver - Receive only" << std::endl;
    } else {
        run_both();
    }

    return 0;
}
