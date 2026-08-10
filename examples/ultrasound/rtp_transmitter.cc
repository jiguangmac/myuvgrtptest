#include "rtp_transmitter.hh"

#include <uvgrtp/lib.hh>

#include <cstring>
#include <iostream>

RtpTransmitter::RtpTransmitter(const Config& cfg)
    : m_config(cfg)
{
}

RtpTransmitter::~RtpTransmitter()
{
    stop();
}

bool RtpTransmitter::start()
{
    if (m_stream) return true;  // already started

    m_ctx = new uvgrtp::context();
    m_sess = m_ctx->create_session(m_config.remote_addr);
    if (!m_sess) {
        std::cerr << "[RtpTransmitter] create_session failed" << std::endl;
        delete m_ctx;
        m_ctx = nullptr;
        return false;
    }

    int flags = RCE_SEND_ONLY;
    if (m_config.use_frag) {
        flags |= RCE_FRAGMENT_GENERIC;
    }

    m_stream = m_sess->create_stream(
        m_config.remote_port, RTP_FORMAT_GENERIC, flags);
    if (!m_stream) {
        std::cerr << "[RtpTransmitter] create_stream failed" << std::endl;
        m_ctx->destroy_session(m_sess);
        delete m_ctx;
        m_sess = nullptr;
        m_ctx = nullptr;
        return false;
    }

    if (m_config.mtu != 1500) {
        m_stream->configure_ctx(RCC_MTU_SIZE, m_config.mtu);
    }

    std::cout << "[RtpTransmitter] Started → " << m_config.remote_addr
              << ":" << m_config.remote_port << " (mtu=" << m_config.mtu << ")"
              << std::endl;
    return true;
}

void RtpTransmitter::stop()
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

bool RtpTransmitter::restart()
{
    std::cout << "[RtpTransmitter] Restarting..." << std::endl;
    stop();
    return start();
}

bool RtpTransmitter::send(const uint8_t* data, size_t size, uint32_t flags)
{
    if (!m_stream || !data || size == 0) return false;

    rtp_error_t ret = m_stream->push_frame(
        const_cast<uint8_t*>(data), size, flags);
    if (ret == RTP_OK) {
        m_frames_sent++;
        m_bytes_sent += size;
        return true;
    }
    return false;
}

bool RtpTransmitter::is_active() const
{
    return m_stream != nullptr;
}
