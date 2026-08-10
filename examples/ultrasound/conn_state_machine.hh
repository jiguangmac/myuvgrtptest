#pragma once

#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

/// Three-state connection model for RTP streaming
enum class ConnState {
    CONNECTED,       // normal operation, data flowing
    DISCONNECTED,    // timeout detected, needs reconnect
    RECONNECTING     // actively rebuilding session/stream
};

/// Returns human-readable name for a connection state
inline const char* conn_state_name(ConnState s) {
    switch (s) {
        case ConnState::CONNECTED:    return "CONNECTED";
        case ConnState::DISCONNECTED: return "DISCONNECTED";
        case ConnState::RECONNECTING: return "RECONNECTING";
    }
    return "UNKNOWN";
}

/// Application-layer connection state machine.
///
/// Tracks time since last heartbeat. When heartbeat gap exceeds timeout,
/// transitions CONNECTED → DISCONNECTED.  Caller drives RECONNECTING
/// and reports success/failure via on_reconnect_start()/on_reconnect_done().
///
/// Thread-safe: all public methods acquire an internal mutex.
class ConnectionStateMachine {
public:
    using StateCallback = std::function<void(ConnState from, ConnState to)>;

    /// @param timeout  Maximum silence before declaring disconnection (default 5 s)
    explicit ConnectionStateMachine(
        std::chrono::milliseconds timeout = std::chrono::milliseconds(5000))
        : m_state(ConnState::CONNECTED)
        , m_timeout(timeout)
        , m_last_heartbeat(std::chrono::steady_clock::now())
    {}

    /// Current connection state
    ConnState current() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_state;
    }

    /// True if state is CONNECTED
    bool is_connected() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_state == ConnState::CONNECTED;
    }

    /// Record a successful data reception, resetting the silence timer.
    /// Only has effect in CONNECTED state.
    void heartbeat() {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state == ConnState::CONNECTED) {
            m_last_heartbeat = std::chrono::steady_clock::now();
        }
    }

    /// Check whether the heartbeat gap has exceeded the timeout threshold.
    /// If so, transitions CONNECTED → DISCONNECTED.
    /// @return true if a timeout was just detected (state changed to DISCONNECTED)
    bool check_timeout() {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state != ConnState::CONNECTED) return false;

        auto now = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - m_last_heartbeat);
        if (elapsed >= m_timeout) {
            transition_locked(ConnState::DISCONNECTED,
                "no data for " + std::to_string(elapsed.count()) + "ms");
            return true;
        }
        return false;
    }

    /// Signal that reconnection attempts have begun.
    /// Transitions ANY state → RECONNECTING.
    void on_reconnect_start() {
        std::lock_guard<std::mutex> lock(m_mutex);
        transition_locked(ConnState::RECONNECTING, "reconnection started");
    }

    /// Signal that reconnection succeeded.
    /// Transitions RECONNECTING → CONNECTED, resets heartbeat timer.
    void on_reconnect_done() {
        std::lock_guard<std::mutex> lock(m_mutex);
        transition_locked(ConnState::CONNECTED, "reconnection succeeded");
        m_last_heartbeat = std::chrono::steady_clock::now();
    }

    /// Register a callback invoked on every state transition.
    void on_state_change(StateCallback cb) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_callbacks.push_back(std::move(cb));
    }

private:
    void transition_locked(ConnState to, [[maybe_unused]] const std::string& reason) {
        ConnState from = m_state;
        if (from == to) return;
        m_state = to;
        for (auto& cb : m_callbacks) {
            if (cb) cb(from, to);
        }
    }

    ConnState                             m_state;
    std::chrono::milliseconds             m_timeout;
    std::chrono::steady_clock::time_point m_last_heartbeat;
    std::vector<StateCallback>            m_callbacks;
    mutable std::mutex                    m_mutex;
};
