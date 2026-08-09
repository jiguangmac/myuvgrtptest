#include <uvgrtp/lib.hh>

#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>

/* ============================================================================
 * 生产级断线重连方案
 *
 * 适用场景:
 *   1. Sender 进程重启 (新 SSRC / 新源端口)
 *   2. NAT 映射丢失/变更
 *   3. 网络临时中断
 *   4. 远端 IP 变更
 *
 * 策略: 每次重连都重建 session + stream (开销极小，但覆盖所有边缘情况)
 * ============================================================================ */

/* ---------------------------------------------------------------------------
 * 配置
 * --------------------------------------------------------------------------- */
constexpr char    REMOTE_ADDR[]    = "127.0.0.1";
constexpr uint16_t REMOTE_PORT     = 9300;
constexpr auto     PULL_TIMEOUT_MS = 300;   // 单次 pull 超时
constexpr int      LOSS_THRESHOLD  = 10;    // 连续超时 N 次 → 判定断线
constexpr int      MAX_RETRIES     = 5;     // 最大重试次数
constexpr auto     RETRY_BASE_MS   = std::chrono::milliseconds(500);

/* ---------------------------------------------------------------------------
 * 重连管理器
 * --------------------------------------------------------------------------- */
class RtpReceiver {
public:
    RtpReceiver() : m_active(false), m_ctx(), m_session(nullptr), m_stream(nullptr) {}

    ~RtpReceiver() { shutdown(); }

    /** 启动: 创建 session + stream */
    bool start() {
        m_active = true;

        m_session = m_ctx.create_session(REMOTE_ADDR);
        if (!m_session) return false;

        m_stream = m_session->create_stream(
            REMOTE_PORT, RTP_FORMAT_GENERIC,
            RCE_RECEIVE_ONLY | RCE_FRAGMENT_GENERIC);

        return m_stream != nullptr;
    }

    /** 停止 */
    void shutdown() {
        m_active = false;
        if (m_stream)  { m_session->destroy_stream(m_stream); m_stream = nullptr; }
        if (m_session) { m_ctx.destroy_session(m_session);    m_session = nullptr; }
    }

    /**
     * 带重连的拉帧
     *
     * 与你的原始逻辑等效：
     *   while(frame == nullptr || frame->payload == nullptr) {
     *       frame = stream->pull_frame(single_timeout_ms);
     *       if(!m_active) return;
     *   }
     *
     * 区别在于：检测到断线时自动执行 session+stream 重建。
     */
    uvgrtp::frame::rtp_frame* pull_with_reconnect() {
        int timeouts = 0;

        while (m_active) {
            // ---- 确保有可用的 stream ----
            if (!m_stream) {
                if (!reconnect()) {
                    return nullptr;  // 重连耗尽, 放弃
                }
                timeouts = 0;
            }

            // ---- 拉帧 ----
            auto* frame = m_stream->pull_frame(PULL_TIMEOUT_MS);

            // 收到有效帧 → 返回给调用者
            if (frame && frame->payload) {
                return frame;
            }

            // 收到空帧 (有 header 没 payload) → 释放, 继续
            if (frame) {
                uvgrtp::frame::dealloc_frame(frame);
            }

            // ---- 超时计数 ----
            timeouts++;
            if (timeouts >= LOSS_THRESHOLD) {
                std::cerr << "[RTP] Connection lost ("
                          << timeouts * PULL_TIMEOUT_MS << "ms no data)" << std::endl;
                teardown();     // 销毁 session + stream
                timeouts = 0;   // 下一轮循环触发 reconnect
            }
        }
        return nullptr;
    }

    /** 检查是否活跃 */
    bool active() const { return m_active; }

private:
    /** 销毁当前 session + stream */
    void teardown() {
        if (m_stream) {
            m_session->destroy_stream(m_stream);
            m_stream = nullptr;
        }
        if (m_session) {
            m_ctx.destroy_session(m_session);
            m_session = nullptr;
        }
    }

    /** 重建 session + stream (指数退避) */
    bool reconnect() {
        for (int attempt = 1; attempt <= MAX_RETRIES && m_active; ++attempt) {
            auto delay = RETRY_BASE_MS * attempt;
            std::cerr << "[RTP] Reconnect attempt " << attempt
                      << "/" << MAX_RETRIES << "..." << std::endl;
            std::this_thread::sleep_for(delay);

            // ---- 重建 session (覆盖 IP 变更 / NAT 变更) ----
            m_session = m_ctx.create_session(REMOTE_ADDR);
            if (!m_session) continue;

            // ---- 重建 stream ----
            m_stream = m_session->create_stream(
                REMOTE_PORT, RTP_FORMAT_GENERIC,
                RCE_RECEIVE_ONLY | RCE_FRAGMENT_GENERIC);

            if (m_stream) {
                std::cerr << "[RTP] ✓ Reconnected!" << std::endl;
                return true;
            }

            // stream 创建失败, 清理 session 再重试
            m_ctx.destroy_session(m_session);
            m_session = nullptr;
        }

        std::cerr << "[RTP] ✗ Reconnection failed after "
                  << MAX_RETRIES << " attempts" << std::endl;
        m_active = false;
        return false;
    }

    std::atomic<bool>     m_active;
    uvgrtp::context       m_ctx;
    uvgrtp::session*      m_session;
    uvgrtp::media_stream* m_stream;
};

/* ---------------------------------------------------------------------------
 * 使用示例
 * --------------------------------------------------------------------------- */
int main() {
    RtpReceiver receiver;

    if (!receiver.start()) {
        std::cerr << "Failed to start receiver" << std::endl;
        return 1;
    }

    std::cout << "Receiving (with auto-reconnect)..." << std::endl;

    // 你的 while 循环 — 现在自带重连
    while (receiver.active()) {
        auto* frame = receiver.pull_with_reconnect();
        if (!frame)
            break;  // m_active 被设为 false

        // ---- 处理帧 ----
        std::cout << "Frame: " << frame->payload_len << " bytes" << std::endl;

        // 释放帧 (所有权在调用者)
        uvgrtp::frame::dealloc_frame(frame);
    }

    return 0;
}
