#pragma once

#include "conn_state_machine.hh"

#include <cstdint>
#include <cstddef>
#include <functional>
#include <memory>

namespace uvgrtp {
    class context;
    class session;
    class media_stream;
}

/// RTP receiver with built-in connection state machine and auto-reconnection.
///
/// Internal loop (run_once):
///   1. pull_frame(300ms timeout)
///   2. on data  → heartbeat(), invoke frame callback
///   3. on null  → check_timeout()
///       a. not yet → return true (keep polling)
///       b. timed out → DISCONNECTED → teardown → RECONNECTING → rebuild
///          success → CONNECTED → return true
///          failure → return false (loop exits)
class RtpReceiver {
public:
    using FrameCallback = std::function<void(const uint8_t* data, size_t size)>;
    using StateCallback = std::function<void(ConnState from, ConnState to)>;

    struct Config {
        uint16_t local_port   = 9400;
        uint32_t mtu          = 1500;
        bool     use_frag     = true;
        uint32_t timeout_ms   = 5000;   // disconnect threshold
        uint32_t pull_timeout = 300;    // single pull_frame timeout (ms)
        uint32_t max_retries  = 10;     // reconnect attempts before giving up
    };

    explicit RtpReceiver(const Config& cfg);
    ~RtpReceiver();

    RtpReceiver(const RtpReceiver&) = delete;
    RtpReceiver& operator=(const RtpReceiver&) = delete;

    // ---- Lifecycle ----

    /// Create initial session + stream. Returns true on success.
    bool start();

    /// Stop receiver and clean up all resources.
    void stop();

    /// Single iteration: pull, check timeout, auto-reconnect.
    /// @return true to continue, false to stop (reconnect exhausted or stopped).
    bool run_once();

    /// Repeatedly calls run_once() until it returns false.
    void run_loop();

    // ---- Callbacks ----

    /// Called when a complete frame is received (after reassembly).
    /// Decode and process the frame inside this callback.
    void on_frame(FrameCallback cb) { m_frame_cb = std::move(cb); }

    /// Called on every connection state transition.
    void on_state_change(StateCallback cb) {
        m_sm.on_state_change(std::move(cb));
    }

    // ---- Queries ----

    ConnState state() const { return m_sm.current(); }
    uint64_t  frames_received() const { return m_frames_received; }
    uint64_t  bytes_received()  const { return m_bytes_received; }

private:
    /// Destroy current stream + session
    void teardown();

    /// Attempt to rebuild session + stream (with linear backoff up to max_retries).
    /// Updates state machine throughout.
    /// @return true if reconnection succeeded.
    bool do_reconnect();

    Config                   m_config;
    ConnectionStateMachine   m_sm;
    uvgrtp::context*         m_ctx       = nullptr;
    uvgrtp::session*         m_sess      = nullptr;
    uvgrtp::media_stream*    m_stream    = nullptr;
    FrameCallback            m_frame_cb;
    uint64_t                 m_frames_received = 0;
    uint64_t                 m_bytes_received  = 0;
    bool                     m_active    = false;
};
