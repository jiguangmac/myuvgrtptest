#pragma once

#include <cstdint>
#include <cstddef>
#include <string>

// Forward declarations (uvgRTP)
namespace uvgrtp {
    class context;
    class session;
    class media_stream;
}

/// Manages the uvgRTP sender lifecycle: context → session → stream.
///
/// Usage:
///   RtpTransmitter tx({"127.0.0.1", 9400});
///   tx.start();
///   tx.send(frame_data, frame_size);
///   tx.stop();
class RtpTransmitter {
public:
    struct Config {
        std::string remote_addr = "127.0.0.1";
        uint16_t    remote_port = 9400;
        uint32_t    mtu         = 1500;
        bool        use_frag    = true;
    };

    explicit RtpTransmitter(const Config& cfg);
    ~RtpTransmitter();

    // Non-copyable, non-movable (owns uvgRTP resources)
    RtpTransmitter(const RtpTransmitter&) = delete;
    RtpTransmitter& operator=(const RtpTransmitter&) = delete;

    /// Create session and media_stream. Returns true on success.
    bool start();

    /// Destroy media_stream and session. Safe to call multiple times.
    void stop();

    /// Destroy and recreate session + stream. Used after a pause/disconnect.
    /// Returns true if the new session+stream were created successfully.
    bool restart();

    /// Push a frame via RTP. Non-blocking.
    /// @return true if push_frame returned RTP_OK
    bool send(const uint8_t* data, size_t size, uint32_t flags = 0 /* RTP_NO_FLAGS */);

    /// Whether the transmitter has an active stream
    bool is_active() const;

    /// Total frames successfully sent
    uint64_t frames_sent() const { return m_frames_sent; }

    /// Total bytes successfully sent
    uint64_t bytes_sent() const { return m_bytes_sent; }

private:
    Config m_config;
    uvgrtp::context*       m_ctx    = nullptr;
    uvgrtp::session*       m_sess   = nullptr;
    uvgrtp::media_stream*  m_stream = nullptr;
    uint64_t               m_frames_sent = 0;
    uint64_t               m_bytes_sent  = 0;
};
