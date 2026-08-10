#include "rtp_receiver.hh"

#include <uvgrtp/lib.hh>

#include <chrono>
#include <iostream>
#include <thread>

RtpReceiver::RtpReceiver(const Config& cfg)
    : m_config(cfg)
    , m_sm(std::chrono::milliseconds(cfg.timeout_ms))
{
}

RtpReceiver::~RtpReceiver()
{
    stop();
}

bool RtpReceiver::start()
{
    if (m_active) return true;

    m_ctx = new uvgrtp::context();
    m_sess = m_ctx->create_session("127.0.0.1");
    if (!m_sess) {
        std::cerr << "[RtpReceiver] create_session failed" << std::endl;
        delete m_ctx;
        m_ctx = nullptr;
        return false;
    }

    int flags = RCE_RECEIVE_ONLY;
    if (m_config.use_frag) {
        flags |= RCE_FRAGMENT_GENERIC;
    }

    m_stream = m_sess->create_stream(
        m_config.local_port, RTP_FORMAT_GENERIC, flags);
    if (!m_stream) {
        std::cerr << "[RtpReceiver] create_stream failed on port "
                  << m_config.local_port << std::endl;
        m_ctx->destroy_session(m_sess);
        delete m_ctx;
        m_sess = nullptr;
        m_ctx = nullptr;
        return false;
    }

    if (m_config.mtu != 1500) {
        m_stream->configure_ctx(RCC_MTU_SIZE, m_config.mtu);
    }

    m_active = true;
    m_sm.on_reconnect_done();  // set initial CONNECTED state
    std::cout << "[RtpReceiver] Listening on port " << m_config.local_port
              << " (timeout=" << m_config.timeout_ms << "ms)" << std::endl;
    return true;
}

void RtpReceiver::stop()
{
    m_active = false;
    teardown();
}

void RtpReceiver::teardown()
{
    if (m_stream) {
        m_sess->destroy_stream(m_stream);
        m_stream = nullptr;
    }
    if (m_sess) {
        m_ctx->destroy_session(m_sess);
        m_sess = nullptr;
    }
    if (m_ctx) {
        delete m_ctx;
        m_ctx = nullptr;
    }
}

bool RtpReceiver::do_reconnect()
{
    m_sm.on_reconnect_start();

    for (uint32_t attempt = 1; attempt <= m_config.max_retries && m_active; ++attempt) {
        auto delay = std::chrono::milliseconds(500 * attempt);
        std::cout << "  [RECONNECT] attempt " << attempt
                  << "/" << m_config.max_retries
                  << " waiting " << delay.count() << "ms..." << std::endl;
        std::this_thread::sleep_for(delay);

        m_ctx = new uvgrtp::context();
        m_sess = m_ctx->create_session("127.0.0.1");
        if (!m_sess) {
            std::cerr << "  [RECONNECT] create_session failed" << std::endl;
            delete m_ctx;
            m_ctx = nullptr;
            continue;
        }

        int flags = RCE_RECEIVE_ONLY;
        if (m_config.use_frag) {
            flags |= RCE_FRAGMENT_GENERIC;
        }

        m_stream = m_sess->create_stream(
            m_config.local_port, RTP_FORMAT_GENERIC, flags);
        if (m_stream) {
            if (m_config.mtu != 1500) {
                m_stream->configure_ctx(RCC_MTU_SIZE, m_config.mtu);
            }
            m_sm.on_reconnect_done();
            return true;
        }

        std::cerr << "  [RECONNECT] create_stream failed" << std::endl;
        m_ctx->destroy_session(m_sess);
        delete m_ctx;
        m_sess = nullptr;
        m_ctx = nullptr;
    }

    std::cerr << "[RtpReceiver] Reconnection exhausted after "
              << m_config.max_retries << " attempts" << std::endl;
    m_active = false;
    return false;
}

bool RtpReceiver::run_once()
{
    if (!m_active) return false;

    // Check if we need a stream (initial or after timeout-teardown)
    if (!m_stream) {
        if (!do_reconnect()) {
            return false;
        }
    }

    auto* frame = m_stream->pull_frame(m_config.pull_timeout);

    if (frame && frame->payload) {
        // Got valid frame
        m_sm.heartbeat();
        m_frames_received++;
        m_bytes_received += frame->payload_len;

        if (m_frame_cb) {
            m_frame_cb(frame->payload, frame->payload_len);
        }

        uvgrtp::frame::dealloc_frame(frame);
        return true;
    }

    // Clean up empty frame header
    if (frame) {
        uvgrtp::frame::dealloc_frame(frame);
    }

    // No data — check timeout
    if (m_sm.check_timeout()) {
        // State just transitioned to DISCONNECTED
        teardown();
        // Next iteration will trigger do_reconnect()
    }

    return true;
}

void RtpReceiver::run_loop()
{
    while (run_once()) {
        // continue
    }
    std::cout << "[RtpReceiver] Loop exited." << std::endl;
}
