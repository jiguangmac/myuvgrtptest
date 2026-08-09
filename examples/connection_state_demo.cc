#include <uvgrtp/lib.hh>

#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

/* ============================================================================
 * uvgRTP 连接状态机 Demo
 *
 * 设计目标:
 *   由于 uvgRTP 本身不维护"连接状态"，本项目在应用层实现完整的状态机，
 *   将连接生命周期中的所有状态切换显式化、可追溯、可回调。
 *
 * 状态:
 *   IDLE            初始状态，尚未建立连接
 *   CONNECTING      正在创建 session + stream
 *   CONNECTED       正常收发中
 *   CONNECTION_LOST 检测到断线，尚未开始重连
 *   RECONNECTING    正在执行重连（指数退避中）
 *   RECOVERED       重连成功，恢复正常收发
 *   FAILED          重连耗尽，放弃
 *   CLOSED          主动关闭
 *
 * 状态切换:
 *
 *     start()
 *      │
 *   IDLE ──→ CONNECTING ──→ CONNECTED ──→ CONNECTION_LOST ──→ RECONNECTING
 *              │   ▲           │    ▲            │                 │    │
 *              ▼   │           │    │            │                 │    │
 *           FAILED─┘           │    │            │                 │    │
 *                              │    │            │  (对方恢复)      │    │
 *                              │    └────────────┘                 │    │
 *                              │                                   │    │
 *                              │  RECOVERED ◄──────────────────────┘    │
 *                              │    │                                   │
 *                              └────┘                                   │
 *                                                                       │
 *                          任意状态 ──→ FAILED (重连耗尽)               │
 *                          任意状态 ──→ CLOSED (shutdown)               │
 *
 * 运行:
 *   ./connection_state_demo
 *
 * 模拟时间线:
 *   t=0s     IDLE → CONNECTING → CONNECTED
 *   t=0~10s  正常收发 (CONNECTED)
 *   t=10s    发送端模拟断线
 *   t=10~13s 接收端超时累积 → CONNECTION_LOST
 *   t=13~16s RECONNECTING (指数退避)
 *   t=16s    RECOVERED → 恢复收发
 *   t=30s    CLOSED → 输出状态切换日志 → 退出
 * ============================================================================ */

/* ============================================================================
 * 配置参数
 * ============================================================================ */

constexpr char    REMOTE_ADDR[]        = "127.0.0.1";
constexpr uint16_t REMOTE_PORT         = 9400;
constexpr uint32_t FPS                 = 30;
constexpr auto     PULL_TIMEOUT_MS     = 300;   // 单次拉帧超时
constexpr int      LOSS_THRESHOLD      = 6;     // 连续超时 N 次 → 判定断线 (1.8s)
constexpr int      EARLY_WARN_THRESHOLD = 3;     // 连续超时 N 次 → 提前预警 (0.9s)
constexpr int      MAX_RETRIES         = 5;
constexpr auto     RETRY_BASE_MS       = std::chrono::milliseconds(500);
constexpr auto     SIM_DISCONNECT_AT   = std::chrono::seconds(10);
constexpr auto     TOTAL_RUN_TIME      = std::chrono::seconds(30);

/* ============================================================================
 * 连接状态枚举 + 辅助函数
 * ============================================================================ */

enum class ConnState {
    IDLE,             // 未启动
    CONNECTING,       // 正在建立连接
    CONNECTED,        // 正常连接
    CONNECTION_LOST,  // 检测到断线
    RECONNECTING,     // 重连中
    RECOVERED,        // 恢复成功
    FAILED,           // 重连失败
    CLOSED            // 已关闭
};

const char* state_name(ConnState s) {
    switch (s) {
        case ConnState::IDLE:             return "IDLE";
        case ConnState::CONNECTING:       return "CONNECTING";
        case ConnState::CONNECTED:        return "CONNECTED";
        case ConnState::CONNECTION_LOST:  return "CONNECTION_LOST";
        case ConnState::RECONNECTING:     return "RECONNECTING";
        case ConnState::RECOVERED:        return "RECOVERED";
        case ConnState::FAILED:           return "FAILED";
        case ConnState::CLOSED:           return "CLOSED";
    }
    return "UNKNOWN";
}

/* ============================================================================
 * 状态切换事件 — 每一条切换都被完整记录
 * ============================================================================ */

struct StateEvent {
    std::chrono::steady_clock::time_point timestamp;
    ConnState  from;
    ConnState  to;
    std::string reason;         // 触发原因
    int         detail;         // 附加数值 (如超时次数、重试次数)

    std::string to_string() const {
        auto t = std::chrono::steady_clock::now();
        auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            timestamp.time_since_epoch()).count();

        std::stringstream ss;
        ss << "[" << std::setw(8) << elapsed_ms << "ms]  "
           << std::setw(17) << state_name(from) << "  →  "
           << std::setw(17) << state_name(to)
           << "  |  " << reason;
        if (detail >= 0) ss << " (" << detail << ")";
        return ss.str();
    }
};

/* ============================================================================
 * 连接状态机 — 核心类
 *
 * 职责:
 *   1. 管理当前连接状态
 *   2. 每个状态切换都附带原因、时间戳和数值
 *   3. 支持外部注册回调 (UI 更新、告警等)
 *   4. 线程安全
 * ============================================================================ */

class ConnectionStateMachine {
public:
    using StateCallback = std::function<void(const StateEvent&)>;

    ConnectionStateMachine()
        : m_state(ConnState::IDLE)
        , m_state_counter(0)
    {}

    // ---- 注册回调 (状态切换时触发) ----
    void on_state_change(StateCallback cb) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_callbacks.push_back(std::move(cb));
    }

    // ---- 查询当前状态 ----
    ConnState current() const {
        return m_state.load();
    }

    bool is_connected() const {
        auto s = m_state.load();
        return s == ConnState::CONNECTED || s == ConnState::RECOVERED;
    }

    // ---- 状态切换入口 (外部调用) ----
    void transition(ConnState to, std::string reason, int detail = -1) {
        ConnState from = m_state.load();
        if (from == to) return;           // 不重复触发相同状态
        if (from == ConnState::CLOSED || from == ConnState::FAILED) return; // 终态不可恢复

        m_state.store(to);

        StateEvent ev{
            std::chrono::steady_clock::now(),
            from, to,
            std::move(reason),
            detail
        };

        // 记录到历史
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_history.push_back(ev);
        }

        // 控制台输出
        std::cout << "  🟢 " << ev.to_string() << std::endl;

        // 触发所有回调
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (auto& cb : m_callbacks) {
                if (cb) cb(ev);
            }
        }
    }

    // ---- 获取全部历史 ----
    std::vector<StateEvent> history() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_history;
    }

private:
    std::atomic<ConnState> m_state;
    int m_state_counter;

    mutable std::mutex m_mutex;
    std::vector<StateCallback> m_callbacks;
    std::vector<StateEvent> m_history;
};

/* ============================================================================
 * 带状态机的 RTP 接收器
 *
 * 封装原有的 pull → 检测 → 重连逻辑，并在每个关键节点驱动状态机。
 * ============================================================================ */

class StatefulRtpReceiver {
public:
    StatefulRtpReceiver() : m_active(false), m_sess(nullptr), m_stream(nullptr) {}

    ~StatefulRtpReceiver() {
        if (m_active) shutdown();
    }

    // ---- 获取状态机 (只读) ----
    ConnectionStateMachine& state_machine() { return m_sm; }

    // ---- 启动 ----
    bool start() {
        m_active = true;

        m_sm.transition(ConnState::CONNECTING, "start() called");

        m_sess = m_ctx.create_session(REMOTE_ADDR);
        if (!m_sess) {
            m_sm.transition(ConnState::FAILED, "create_session() returned null");
            m_active = false;
            return false;
        }

        m_stream = m_sess->create_stream(
            REMOTE_PORT, RTP_FORMAT_GENERIC,
            RCE_RECEIVE_ONLY | RCE_FRAGMENT_GENERIC);
        if (!m_stream) {
            m_sm.transition(ConnState::FAILED, "create_stream() returned null");
            m_active = false;
            return false;
        }

        m_sm.transition(ConnState::CONNECTED, "session + stream created successfully");
        return true;
    }

    // ---- 关闭 ----
    void shutdown() {
        m_active = false;
        if (m_stream)  { m_sess->destroy_stream(m_stream); m_stream = nullptr; }
        if (m_sess)    { m_ctx.destroy_session(m_sess);    m_sess = nullptr; }
        m_sm.transition(ConnState::CLOSED, "shutdown() called");
    }

    // ---- 带状态机的拉帧 ----
    uvgrtp::frame::rtp_frame* pull_with_state() {
        if (!m_active) return nullptr;

        int timeouts = 0;
        int total_timeouts = 0;
        bool has_warned = false;

        while (m_active) {
            // ----- 确保 stream 存在 -----
            if (!m_stream) {
                if (!do_reconnect()) {
                    // 重连耗尽 → 状态机已经是 FAILED
                    return nullptr;
                }
                timeouts = 0;
                total_timeouts = 0;
                has_warned = false;
            }

            // ----- 拉帧 -----
            auto* frame = m_stream->pull_frame(PULL_TIMEOUT_MS);

            if (frame && frame->payload) {
                // 收到有效帧
                if (timeouts > 0) {
                    // 从超时中恢复 (可能是短暂丢包，状态不变)
                    timeouts = 0;
                    has_warned = false;
                }

                // 如果之前在 RECOVERED / CONNECTION_LOST 状态，恢复到 CONNECTED
                auto s = m_sm.current();
                if (s == ConnState::RECOVERED || s == ConnState::CONNECTION_LOST) {
                    m_sm.transition(ConnState::CONNECTED,
                        "frame received, connection restored", -1);
                }

                return frame;
            }

            if (frame) {
                // 空帧 (有 header 没 payload)
                uvgrtp::frame::dealloc_frame(frame);
            }

            // ----- 超时 -----
            timeouts++;
            total_timeouts++;

            // 提前预警 (还未判定断线，但丢包已开始)
            if (timeouts == EARLY_WARN_THRESHOLD && !has_warned && m_sm.current() == ConnState::CONNECTED) {
                has_warned = true;
                // 不切换状态，但打印预警
                auto elapsed = timeouts * PULL_TIMEOUT_MS;
                std::cout << "  🟡 [WARNING] " << elapsed
                          << "ms no data, possible packet loss (timeouts="
                          << timeouts << ")" << std::endl;
            }

            // 判定断线
            if (timeouts >= LOSS_THRESHOLD) {
                int elapsed_ms = timeouts * PULL_TIMEOUT_MS;
                m_sm.transition(ConnState::CONNECTION_LOST,
                    "no data for " + std::to_string(elapsed_ms) + "ms",
                    timeouts);

                // 销毁旧资源
                teardown();
                timeouts = 0;
                has_warned = false;

                // 下一轮循环触发 do_reconnect()
            }
        }

        return nullptr;
    }

    bool active() const { return m_active; }

private:
    void teardown() {
        if (m_stream) {
            m_sess->destroy_stream(m_stream);
            m_stream = nullptr;
        }
        if (m_sess) {
            m_ctx.destroy_session(m_sess);
            m_sess = nullptr;
        }
    }

    bool do_reconnect() {
        m_sm.transition(ConnState::RECONNECTING, "starting reconnection attempts", MAX_RETRIES);

        for (int attempt = 1; attempt <= MAX_RETRIES && m_active; ++attempt) {
            auto delay = RETRY_BASE_MS * attempt;

            // 重连中 → 记录每次尝试
            std::cout << "         ↳ attempt " << attempt << "/" << MAX_RETRIES
                      << "  waiting " << (delay.count()) << "ms..." << std::endl;
            std::this_thread::sleep_for(delay);

            m_sess = m_ctx.create_session(REMOTE_ADDR);
            if (!m_sess) {
                std::cout << "         ↳ create_session failed" << std::endl;
                continue;
            }

            m_stream = m_sess->create_stream(
                REMOTE_PORT, RTP_FORMAT_GENERIC,
                RCE_RECEIVE_ONLY | RCE_FRAGMENT_GENERIC);
            if (m_stream) {
                m_sm.transition(ConnState::RECOVERED,
                    "reconnect succeeded at attempt " + std::to_string(attempt), attempt);
                return true;
            }

            std::cout << "         ↳ create_stream failed" << std::endl;
            m_ctx.destroy_session(m_sess);
            m_sess = nullptr;
        }

        // 全部失败
        m_sm.transition(ConnState::FAILED,
            "all " + std::to_string(MAX_RETRIES) + " attempts exhausted", MAX_RETRIES);
        m_active = false;
        return false;
    }

    ConnectionStateMachine     m_sm;
    std::atomic<bool>          m_active;
    uvgrtp::context            m_ctx;
    uvgrtp::session*           m_sess;
    uvgrtp::media_stream*      m_stream;
};

/* ============================================================================
 * 辅助: 生成模拟帧
 * ============================================================================ */

std::unique_ptr<uint8_t[]> make_frame(size_t& out_size, uint64_t seq) {
    out_size = 256 + (seq * 9973 + seq * seq * 37) % 32000;
    auto data = std::make_unique<uint8_t[]>(out_size);
    for (size_t i = 0; i < out_size; ++i)
        data[i] = static_cast<uint8_t>((seq + i) & 0xFF);
    return data;
}

/* ============================================================================
 * 发送线程 (与 reconnection_demo 类似)
 * ============================================================================ */

struct SharedState {
    std::atomic<uint64_t> frames_sent{0};
    std::atomic<uint64_t> frames_received{0};
    std::atomic<uint64_t> bytes_sent{0};
    std::atomic<uint64_t> bytes_received{0};
    std::atomic<bool>     running{true};
};

void sender_thread(SharedState& sh) {
    std::cout << "[SENDER] Thread started." << std::endl;

    uvgrtp::context ctx;
    uvgrtp::session* sess = ctx.create_session(REMOTE_ADDR);
    int flags = RCE_SEND_ONLY | RCE_FRAGMENT_GENERIC;
    uvgrtp::media_stream* stream = sess->create_stream(REMOTE_PORT, RTP_FORMAT_GENERIC, flags);

    uint64_t seq = 0;
    auto tick = std::chrono::milliseconds(1000 / FPS);
    auto start = std::chrono::steady_clock::now();
    bool disconnected = false;

    while (sh.running) {
        auto elapsed = std::chrono::steady_clock::now() - start;

        // 模拟断线 (t=10s)
        if (!disconnected && elapsed >= SIM_DISCONNECT_AT) {
            disconnected = true;
            std::cout << "\n[SENDER] ⚠ Simulating NETWORK FAILURE...\n" << std::endl;
            sess->destroy_stream(stream);
            stream = nullptr;

            // 等待足够长时间让接收端检测到断线 (LOSS_THRESHOLD * PULL_TIMEOUT_MS = 1.8s)
            std::this_thread::sleep_for(std::chrono::seconds(4));

            // 重连
            std::cout << "[SENDER] ↻ Reconnecting sender stream..." << std::endl;
            for (int i = 1; i <= 3; ++i) {
                stream = sess->create_stream(REMOTE_PORT, RTP_FORMAT_GENERIC, flags);
                if (stream) {
                    std::cout << "[SENDER] ✓ Sender reconnected!\n" << std::endl;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
            if (!stream) {
                std::cerr << "[SENDER] ✗ Sender reconnect failed!" << std::endl;
                sh.running = false;
                break;
            }
        }

        if (stream) {
            size_t sz;
            auto data = make_frame(sz, seq);
            rtp_error_t ret = stream->push_frame(data.get(), sz, RTP_NO_FLAGS);
            if (ret == RTP_OK) {
                sh.frames_sent++;
                sh.bytes_sent += sz;
            }

            if (++seq % FPS == 0) {
                auto sec = std::chrono::duration_cast<std::chrono::seconds>(elapsed).count();
                std::cout << "[SENDER]   t=" << sec << "s  sent=" << sh.frames_sent << std::endl;
            }
        }

        std::this_thread::sleep_for(tick);
    }

    if (stream) sess->destroy_stream(stream);
    ctx.destroy_session(sess);
    std::cout << "[SENDER] Thread exited." << std::endl;
}

/* ============================================================================
 * 接收线程 — 使用带状态机的接收器
 * ============================================================================ */

void receiver_thread(SharedState& sh) {
    std::cout << "[RECEIVER] Thread started." << std::endl;

    StatefulRtpReceiver receiver;

    // 注册状态切换回调 (演示: 可接入 UI、告警系统等)
    receiver.state_machine().on_state_change([](const StateEvent& ev) {
        // 例如: 在 RECONNECTING 时触发告警
        if (ev.to == ConnState::CONNECTION_LOST) {
            std::cout << "         ⚡ [CALLBACK] Alert: Connection lost!" << std::endl;
        }
        if (ev.to == ConnState::RECOVERED) {
            std::cout << "         ⚡ [CALLBACK] Alert: Connection recovered!" << std::endl;
        }
    });

    if (!receiver.start()) {
        std::cerr << "[RECEIVER] Failed to start." << std::endl;
        sh.running = false;
        return;
    }

    auto start = std::chrono::steady_clock::now();

    while (receiver.active() && sh.running) {
        auto* frame = receiver.pull_with_state();
        if (!frame) {
            // 重连耗尽
            std::cerr << "[RECEIVER] Reconnection exhausted, stopping." << std::endl;
            sh.running = false;
            break;
        }

        // 处理帧
        sh.frames_received++;
        sh.bytes_received += frame->payload_len;
        uvgrtp::frame::dealloc_frame(frame);

        if (sh.frames_received % FPS == 0) {
            auto elapsed = std::chrono::steady_clock::now() - start;
            auto sec = std::chrono::duration_cast<std::chrono::seconds>(elapsed).count();
            std::cout << "[RECEIVER] t=" << sec << "s  recv=" << sh.frames_received
                      << "  state=" << state_name(receiver.state_machine().current())
                      << std::endl;
        }

        // 总运行时间
        auto elapsed = std::chrono::steady_clock::now() - start;
        if (elapsed >= TOTAL_RUN_TIME) {
            std::cout << "\n[RECEIVER] Run time reached." << std::endl;
            sh.running = false;
        }
    }

    receiver.shutdown();
    std::cout << "[RECEIVER] Thread exited." << std::endl;
}

/* ============================================================================
 * 主函数
 * ============================================================================ */

int main() {
    std::cout << R"(
╔══════════════════════════════════════════════════════════════╗
║     uvgRTP — 连接状态机 (Connection State Machine) Demo      ║
╠══════════════════════════════════════════════════════════════╣
║                                                            ║
║  状态设计:                                                   ║
║    IDLE → CONNECTING → CONNECTED                           ║
║                        ↓ (超时)                             ║
║                   CONNECTION_LOST → RECONNECTING           ║
║                                       ↓ (成功)              ║
║                                    RECOVERED → CONNECTED   ║
║                                       ↓ (失败)              ║
║                                     FAILED                 ║
║                                                            ║
║  特性:                                                       ║
║    · 每次状态切换都有: 时间戳 + 原因 + 附加数据               ║
║    · 可注册外部回调 (UI 更新 / 告警)                         ║
║    · 完整的状态切换历史记录                                   ║
║                                                            ║
╚══════════════════════════════════════════════════════════════╝
)" << std::endl;

    SharedState sh;

    // 先启动接收端
    std::thread recv_thr(receiver_thread, std::ref(sh));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    // 再启动发送端
    std::thread send_thr(sender_thread, std::ref(sh));

    // 主线程: 定期打印状态
    auto start = std::chrono::steady_clock::now();
    while (sh.running) {
        std::this_thread::sleep_for(std::chrono::seconds(5));
        auto sec = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - start).count();

        double loss = sh.frames_sent > 0
            ? (1.0 - (double)sh.frames_received / sh.frames_sent) * 100.0 : 0.0;

        std::cout << "\n═══ [t=" << sec << "s] STATUS ═══"
                  << "  Sent: " << sh.frames_sent
                  << "  Recv: " << sh.frames_received
                  << "  Loss: " << std::fixed << std::setprecision(1) << loss << "%"
                  << " ═══\n" << std::endl;
    }

    send_thr.join();
    recv_thr.join();

    // ---- 最终报告 ----
    std::cout << R"(
╔══════════════════════════════════════════════════════════════╗
║                   FINAL REPORT                               ║
╠══════════════════════════════════════════════════════════════╣
)" << std::endl;

    double loss = sh.frames_sent > 0
        ? (1.0 - (double)sh.frames_received / sh.frames_sent) * 100.0 : 0.0;
    std::cout << "  Frames sent:      " << sh.frames_sent << std::endl;
    std::cout << "  Frames received:  " << sh.frames_received << std::endl;
    std::cout << "  Loss rate:        " << std::fixed << std::setprecision(1) << loss << "%" << std::endl;
    std::cout << "  Bytes sent:       " << (sh.bytes_sent / 1024) << " KB" << std::endl;
    std::cout << "  Bytes received:   " << (sh.bytes_received / 1024) << " KB" << std::endl;

    std::cout << R"(
╚══════════════════════════════════════════════════════════════╝
)" << std::endl;

    std::cout << "Demo completed!\n" << std::endl;

    return 0;
}
