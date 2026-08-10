# Ultrasound RTP Demo Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build two independent CLI programs (`ultrasound_sender`, `ultrasound_receiver`) that simulate ultrasound device image streaming over RTP with QOI encoding, including connection state machine with auto-reconnection.

**Architecture:** Modular C++ classes (`QoiCodec`, `ImageGenerator`, `ConnectionStateMachine`, `RtpTransmitter`, `RtpReceiver`) in `examples/ultrasound/`, each with clear single responsibility. Two thin main programs compose these modules. Builds via CMake, linking only `uvgrtp`.

**Tech Stack:** C++17, uvgRTP library, phoboslab/qoi.h (MIT, single-header C library), CMake + Ninja

## Global Constraints

- Platform: Windows (MinGW-w64) and Linux (GCC ≥ 8.0), C++17
- Build: CMake ≥ 3.5, target `examples/CMakeLists.txt`
- No external dependencies beyond uvgRTP and qoi.h
- Crypto++ not required (encryption disabled)
- All modules reusable — copy-paste into VolusonReceiver

---

## File Structure Map

```
examples/ultrasound/
  qoi.h                       # [DOWNLOAD] phoboslab/qoi single-header C library
  qoi_codec.hh                # [CREATE] C++ wrapper: QoiEncodeResult, QoiDecodeResult, QoiCodec
  qoi_codec.cc                # [CREATE] Implementation: encode/decode via qoi.h C API
  image_generator.hh          # [CREATE] UltrasoundImage struct, ImageGenerator class
  image_generator.cc          # [CREATE] Implementation: fan-shape scan, lesions, speckle noise
  conn_state_machine.hh       # [CREATE] Header-only: ConnState enum, ConnectionStateMachine
  rtp_transmitter.hh          # [CREATE] RtpTransmitter wrapping uvgRTP sender
  rtp_transmitter.cc          # [CREATE] Implementation: start/stop/restart/send
  rtp_receiver.hh             # [CREATE] RtpReceiver with built-in ConnectionStateMachine
  rtp_receiver.cc             # [CREATE] Implementation: run_once with auto-reconnect logic
  ultrasound_sender.cc        # [CREATE] Sender main: 100 frames → pause 10s → 100 frames
  ultrasound_receiver.cc      # [CREATE] Receiver main: pull loop + QOI decode + print stats
```

Files to modify:
- `examples/CMakeLists.txt` — add two new targets

---

### Task 1: Project Setup — Directory and qoi.h

**Files:**
- Create: `examples/ultrasound/` (directory)
- Download: `examples/ultrasound/qoi.h`

**Interfaces:**
- Produces: `qoi.h` — C API with `qoi_encode()`, `qoi_decode()`, `qoi_desc` struct (consumed by Task 2)

- [ ] **Step 1: Create the ultrasound demo directory**

Run: `mkdir -p examples/ultrasound`

- [ ] **Step 2: Download qoi.h from phoboslab/qoi**

Run:
```bash
curl -L -o examples/ultrasound/qoi.h https://raw.githubusercontent.com/phoboslab/qoi/master/qoi.h
```

Verify: `wc -l examples/ultrasound/qoi.h` should show ~700 lines.

- [ ] **Step 3: Verify qoi.h compiles as C**

Run:
```bash
cd build && ninja uvgrtp
echo '#include "qoi.h"' | gcc -c -xc - -o /dev/null -I../examples/ultrasound
```

Expected: no errors.

- [ ] **Step 4: Commit**

```bash
git add examples/ultrasound/qoi.h
git commit -m "feat: add qoi.h single-header library"
```

---

### Task 2: QOI Codec Wrapper

**Files:**
- Create: `examples/ultrasound/qoi_codec.hh`
- Create: `examples/ultrasound/qoi_codec.cc`

**Interfaces:**
- Consumes: `qoi.h` (Task 1) — `qoi_encode()`, `qoi_decode()`, `qoi_desc`
- Produces:
  - `QoiEncodeResult { std::vector<uint8_t> data; uint32_t width, height, channels; }`
  - `QoiDecodeResult { std::vector<uint8_t> pixels; uint32_t width, height, channels; }`
  - `QoiCodec::encode(pixels, width, height, channels) → QoiEncodeResult`
  - `QoiCodec::decode(data, size) → QoiDecodeResult`

- [ ] **Step 1: Write `qoi_codec.hh`**

```cpp
#pragma once

#include <vector>
#include <cstdint>
#include <cstddef>

/// Result of QOI encoding: compressed data + image metadata
struct QoiEncodeResult {
    std::vector<uint8_t> data;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t channels = 0;
};

/// Result of QOI decoding: raw pixel data + image metadata
struct QoiDecodeResult {
    std::vector<uint8_t> pixels;   // raw interleaved pixels (RGB or RGBA)
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t channels = 0;
};

/// Stateless QOI encode/decode wrapper around qoi.h C API
class QoiCodec {
public:
    /// Encode raw pixel data to QOI format.
    /// @param pixels  Interleaved RGB/RGBA pixel data (width * height * channels bytes).
    /// @param width   Image width in pixels.
    /// @param height  Image height in pixels.
    /// @param channels 3 for RGB, 4 for RGBA.
    /// @return Encoded result; result.data.empty() on failure.
    static QoiEncodeResult encode(
        const uint8_t* pixels,
        uint32_t width,
        uint32_t height,
        uint32_t channels = 3);

    /// Decode QOI data to raw pixels.
    /// @param data  Pointer to QOI-encoded bytes.
    /// @param size  Number of bytes in data.
    /// @return Decoded result; result.pixels.empty() on failure.
    static QoiDecodeResult decode(const uint8_t* data, size_t size);

    QoiCodec() = delete;  // stateless, instantiation not allowed
};
```

- [ ] **Step 2: Write `qoi_codec.cc`**

```cpp
#include "qoi_codec.hh"

#define QOI_IMPLEMENTATION
#include "qoi.h"

QoiEncodeResult QoiCodec::encode(
    const uint8_t* pixels,
    uint32_t width,
    uint32_t height,
    uint32_t channels)
{
    QoiEncodeResult result;
    if (!pixels || width == 0 || height == 0 || (channels != 3 && channels != 4)) {
        return result;  // empty = failure
    }

    qoi_desc desc;
    desc.width      = static_cast<unsigned int>(width);
    desc.height     = static_cast<unsigned int>(height);
    desc.channels   = static_cast<unsigned char>(channels);
    desc.colorspace = QOI_SRGB;

    int encoded_size = 0;
    void* encoded = qoi_encode(pixels, &desc, &encoded_size);
    if (!encoded || encoded_size <= 0) {
        return result;
    }

    result.data.assign(
        static_cast<const uint8_t*>(encoded),
        static_cast<const uint8_t*>(encoded) + encoded_size);
    result.width    = width;
    result.height   = height;
    result.channels = channels;

    free(encoded);
    return result;
}

QoiDecodeResult QoiCodec::decode(const uint8_t* data, size_t size)
{
    QoiDecodeResult result;
    if (!data || size == 0) {
        return result;
    }

    qoi_desc desc;
    void* pixels = qoi_decode(data, static_cast<int>(size), &desc, 3);  // force RGB output
    if (!pixels) {
        return result;
    }

    size_t pixel_bytes = static_cast<size_t>(desc.width) *
                         static_cast<size_t>(desc.height) *
                         static_cast<size_t>(desc.channels);

    result.pixels.assign(
        static_cast<const uint8_t*>(pixels),
        static_cast<const uint8_t*>(pixels) + pixel_bytes);
    result.width    = static_cast<uint32_t>(desc.width);
    result.height   = static_cast<uint32_t>(desc.height);
    result.channels = static_cast<uint32_t>(desc.channels);

    free(pixels);
    return result;
}
```

- [ ] **Step 3: Commit**

```bash
git add examples/ultrasound/qoi_codec.hh examples/ultrasound/qoi_codec.cc
git commit -m "feat: add QOI codec C++ wrapper"
```

---

### Task 3: Ultrasound Image Generator

**Files:**
- Create: `examples/ultrasound/image_generator.hh`
- Create: `examples/ultrasound/image_generator.cc`

**Interfaces:**
- Consumes: (none — standalone, depends only on C++ stdlib)
- Produces:
  - `UltrasoundImage { std::vector<uint8_t> pixels; uint32_t width, height; uint64_t frame_number; }`
  - `ImageGenerator::Config { uint32_t width=640; uint32_t height=480; double noise_level=0.05; uint8_t background=16; }`
  - `ImageGenerator(cfg)`, `generate(frame_number) → UltrasoundImage`

- [ ] **Step 1: Write `image_generator.hh`**

```cpp
#pragma once

#include <vector>
#include <cstdint>

/// A single generated ultrasound-like image frame
struct UltrasoundImage {
    std::vector<uint8_t> pixels;   // raw RGB pixels, row-major
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t frame_number = 0;
};

/// Generates simulated B-mode ultrasound images for testing
class ImageGenerator {
public:
    struct Config {
        uint32_t width       = 640;   // image width
        uint32_t height      = 480;   // image height
        double   noise_level = 0.05;  // speckle noise intensity (0.0–1.0)
        uint8_t  background  = 16;    // background gray level (0–255)
    };

    explicit ImageGenerator(const Config& cfg = {});
    ~ImageGenerator() = default;

    /// Generate one simulated ultrasound frame.
    /// Frame number seeds the deterministic pseudo-random content.
    UltrasoundImage generate(uint64_t frame_number);

private:
    Config m_cfg;
};
```

- [ ] **Step 2: Write `image_generator.cc`**

```cpp
#include "image_generator.hh"

#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <random>

namespace {

/// Simple deterministic hash for seeding based on frame number
uint64_t frame_hash(uint64_t frame, uint64_t salt) {
    uint64_t h = frame * 0x9E3779B97F4A7C15ULL + salt;
    h ^= h >> 33;
    h *= 0xFF51AFD7ED558CCDULL;
    h ^= h >> 33;
    return h;
}

/// Fast clamped random in [0, 1) from a hash
double hash_to_double(uint64_t h) {
    return static_cast<double>(h & 0xFFFFFFFFFFFFULL) / 281474976710656.0;  // 2^48
}

}  // anonymous namespace

ImageGenerator::ImageGenerator(const Config& cfg)
    : m_cfg(cfg)
{
}

UltrasoundImage ImageGenerator::generate(uint64_t frame_number)
{
    UltrasoundImage img;
    img.width        = m_cfg.width;
    img.height       = m_cfg.height;
    img.frame_number = frame_number;
    img.pixels.resize(m_cfg.width * m_cfg.height * 3);

    const uint32_t w = m_cfg.width;
    const uint32_t h = m_cfg.height;
    const double cx = w * 0.5;          // fan origin X (top-center)
    const double cy = 0.0;              // fan origin Y (top edge)
    const double max_radius = std::sqrt(cx * cx + h * h);
    const double fan_angle = 60.0 * 3.1415926535 / 180.0;  // 60 degrees in radians

    // Lesion positions (deterministic from frame number, slow drift)
    struct Lesion {
        double x, y, r, brightness;
    };
    std::vector<Lesion> lesions;
    uint64_t seed_base = frame_number / 30;  // change slowly (once per second at 30fps)
    for (int i = 0; i < 5; ++i) {
        uint64_t h1 = frame_hash(seed_base, i * 3);
        uint64_t h2 = frame_hash(seed_base, i * 3 + 1);
        uint64_t h3 = frame_hash(seed_base, i * 3 + 2);
        double angle = (hash_to_double(h1) - 0.5) * fan_angle;
        double r_frac = 0.3 + hash_to_double(h2) * 0.6;  // 30%–90% of max radius
        double radius = max_radius * r_frac;
        lesions.push_back({
            cx + std::sin(angle) * radius,
            cy + std::cos(angle) * radius,
            8.0 + hash_to_double(h3) * 40.0,     // radius 8–48 px
            80.0 + hash_to_double(h1 ^ h2) * 140.0  // brightness 80–220
        });
    }

    // Render each pixel
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            double dx = static_cast<double>(x) - cx;
            double dy = static_cast<double>(y) - cy;
            double dist = std::sqrt(dx * dx + dy * dy);
            double angle = std::atan2(dx, dy);  // angle from vertical

            uint8_t val;

            // Check if inside fan sector
            if (std::abs(angle) < fan_angle * 0.5 && dist < max_radius) {
                // Distance-based attenuation (near field bright, far field dark)
                double depth_factor = 1.0 - (dist / max_radius);
                double attenuation = 0.1 + 0.9 * depth_factor;
                val = static_cast<uint8_t>(
                    m_cfg.background + (200.0 - m_cfg.background) * attenuation);

                // Layered band pattern (tissue interfaces)
                double band = std::sin(dist * 0.05 + frame_number * 0.02) * 0.5 + 0.5;
                val = static_cast<uint8_t>(val * (0.8 + 0.2 * band));

                // Lesions (hyperechoic regions)
                for (const auto& l : lesions) {
                    double ldx = static_cast<double>(x) - l.x;
                    double ldy = static_cast<double>(y) - l.y;
                    double ldist = std::sqrt(ldx * ldx + ldy * ldy);
                    if (ldist < l.r) {
                        double edge = ldist / l.r;
                        double blend = (1.0 - edge) * (1.0 - edge);  // falloff
                        val = static_cast<uint8_t>(
                            val * (1.0 - blend * 0.5) + l.brightness * blend * 0.5);
                    }
                }

                // Speckle noise
                uint64_t noise_seed = frame_hash(frame_number, y * w + x);
                double noise = (hash_to_double(noise_seed) - 0.5) * 2.0 * m_cfg.noise_level * 255.0;
                int noisy = static_cast<int>(val) + static_cast<int>(noise);
                val = static_cast<uint8_t>(std::max(0, std::min(255, noisy)));
            } else {
                // Outside fan — dark background
                val = m_cfg.background;
            }

            size_t idx = (static_cast<size_t>(y) * w + x) * 3;
            img.pixels[idx]     = val;  // R
            img.pixels[idx + 1] = val;  // G
            img.pixels[idx + 2] = val;  // B
        }
    }

    return img;
}
```

- [ ] **Step 3: Commit**

```bash
git add examples/ultrasound/image_generator.hh examples/ultrasound/image_generator.cc
git commit -m "feat: add ultrasound image generator"
```

---

### Task 4: Connection State Machine

**Files:**
- Create: `examples/ultrasound/conn_state_machine.hh`

**Interfaces:**
- Consumes: (none — standalone)
- Produces:
  - `enum class ConnState { CONNECTED, DISCONNECTED, RECONNECTING }`
  - `ConnectionStateMachine(timeout)` — constructor
  - `current() → ConnState`, `is_connected() → bool`
  - `heartbeat()`, `check_timeout() → bool`
  - `on_reconnect_start()`, `on_reconnect_done()`
  - `on_state_change(cb)`

- [ ] **Step 1: Write `conn_state_machine.hh`**

```cpp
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
    void transition_locked(ConnState to, const std::string& reason) {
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
```

- [ ] **Step 2: Commit**

```bash
git add examples/ultrasound/conn_state_machine.hh
git commit -m "feat: add connection state machine (header-only)"
```

---

### Task 5: RTP Transmitter

**Files:**
- Create: `examples/ultrasound/rtp_transmitter.hh`
- Create: `examples/ultrasound/rtp_transmitter.cc`

**Interfaces:**
- Consumes: `uvgrtp/lib.hh` (uvgRTP library)
- Produces:
  - `RtpTransmitter::Config { remote_addr, remote_port, mtu=1500, use_frag=true }`
  - `RtpTransmitter(cfg)` → `start()`, `stop()`, `restart()`, `send(data, size) → bool`
  - `is_active() → bool`, `frames_sent() → uint64_t`, `bytes_sent() → uint64_t`

- [ ] **Step 1: Write `rtp_transmitter.hh`**

```cpp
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
```

- [ ] **Step 2: Write `rtp_transmitter.cc`**

```cpp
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
```

- [ ] **Step 3: Commit**

```bash
git add examples/ultrasound/rtp_transmitter.hh examples/ultrasound/rtp_transmitter.cc
git commit -m "feat: add RTP transmitter module"
```

---

### Task 6: RTP Receiver

**Files:**
- Create: `examples/ultrasound/rtp_receiver.hh`
- Create: `examples/ultrasound/rtp_receiver.cc`

**Interfaces:**
- Consumes: `uvgrtp/lib.hh` (uvgRTP), `conn_state_machine.hh` (Task 4)
- Produces:
  - `RtpReceiver::Config { local_port, mtu=1500, use_frag=true, timeout_ms=5000, pull_timeout=300, max_retries=10 }`
  - `RtpReceiver(cfg)` → `start()`, `stop()`, `run_once() → bool`, `run_loop()`
  - `on_frame(cb)`, `on_state_change(cb)`
  - `state() → ConnState`, `frames_received()`, `bytes_received()`

- [ ] **Step 1: Write `rtp_receiver.hh`**

```cpp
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
```

- [ ] **Step 2: Write `rtp_receiver.cc`**

```cpp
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
```

- [ ] **Step 3: Commit**

```bash
git add examples/ultrasound/rtp_receiver.hh examples/ultrasound/rtp_receiver.cc
git commit -m "feat: add RTP receiver with auto-reconnect state machine"
```

---

### Task 7: Sender Main Program

**Files:**
- Create: `examples/ultrasound/ultrasound_sender.cc`

**Interfaces:**
- Consumes: `rtp_transmitter.hh` (Task 5), `image_generator.hh` (Task 3), `qoi_codec.hh` (Task 2)
- Produces: executable `ultrasound_sender`

- [ ] **Step 1: Write `ultrasound_sender.cc`**

```cpp
#include "rtp_transmitter.hh"
#include "image_generator.hh"
#include "qoi_codec.hh"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <thread>

static void print_usage(const char* prog) {
    std::cerr << "Usage: " << prog
              << " <remote_ip> <remote_port> [--fps 30] [--width 640] [--height 480]\n";
}

int main(int argc, char* argv[]) {
    if (argc < 3) {
        print_usage(argv[0]);
        return 1;
    }

    // ---- Parse arguments ----
    RtpTransmitter::Config tx_cfg;
    tx_cfg.remote_addr = argv[1];
    tx_cfg.remote_port = static_cast<uint16_t>(std::stoi(argv[2]));

    uint32_t fps    = 30;
    uint32_t width  = 640;
    uint32_t height = 480;

    for (int i = 3; i < argc; ++i) {
        if (std::strcmp(argv[i], "--fps") == 0 && i + 1 < argc) {
            fps = static_cast<uint32_t>(std::stoi(argv[++i]));
        } else if (std::strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            width = static_cast<uint32_t>(std::stoi(argv[++i]));
        } else if (std::strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            height = static_cast<uint32_t>(std::stoi(argv[++i]));
        }
    }

    // ---- Initialize modules ----
    ImageGenerator::Config gen_cfg;
    gen_cfg.width  = width;
    gen_cfg.height = height;
    ImageGenerator generator(gen_cfg);

    RtpTransmitter transmitter(tx_cfg);
    if (!transmitter.start()) {
        std::cerr << "[SENDER] Failed to start transmitter." << std::endl;
        return 1;
    }

    std::cout << "[SENDER] Started. Target: " << tx_cfg.remote_addr
              << ":" << tx_cfg.remote_port
              << "  FPS: " << fps
              << "  Resolution: " << width << "x" << height << std::endl;

    // ---- Main loop ----
    auto tick       = std::chrono::milliseconds(1000 / fps);
    auto start_time = std::chrono::steady_clock::now();
    uint64_t seq    = 0;
    uint64_t total_sent = 0;
    bool     paused  = false;

    while (true) {
        // Generate frame
        auto image   = generator.generate(seq);
        auto encoded = QoiCodec::encode(image.pixels.data(),
                                         image.width, image.height, 3);

        if (!encoded.data.empty()) {
            bool ok = transmitter.send(encoded.data.data(), encoded.data.size());
            if (ok) {
                total_sent++;
            }
        }

        seq++;

        // ---- Progress print (every 30 frames) ----
        if (total_sent > 0 && total_sent % 30 == 0) {
            auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - start_time).count();
            double ratio = static_cast<double>(encoded.data.size())
                         / (image.width * image.height * 3) * 100.0;
            std::cout << "[SENDER] t=" << elapsed << "s"
                      << "  frame=" << total_sent
                      << "  raw=" << (image.width * image.height * 3) << "B"
                      << "  qoi=" << encoded.data.size() << "B"
                      << "  ratio=" << std::fixed << std::setprecision(1)
                      << ratio << "%" << std::endl;
        }

        // ---- Test scenario: pause after 100 frames ----
        if (seq == 100 && !paused) {
            paused = true;
            std::cout << "\n[SENDER] === Sent 100 frames — pausing 10 seconds ===\n"
                      << std::endl;
            std::this_thread::sleep_for(std::chrono::seconds(10));
            std::cout << "\n[SENDER] === 10s pause ended — restarting transmitter ===\n"
                      << std::endl;
            if (!transmitter.restart()) {
                std::cerr << "[SENDER] Failed to restart transmitter." << std::endl;
                break;
            }
        }

        // ---- Exit after 200 total frames ----
        if (seq >= 200) {
            std::cout << "\n[SENDER] === All 200 frames sent — exiting ===\n"
                      << std::endl;
            break;
        }

        std::this_thread::sleep_for(tick);
    }

    // ---- Final report ----
    transmitter.stop();
    auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now() - start_time).count();
    std::cout << "[SENDER] Final:  sent=" << total_sent
              << "  bytes=" << (transmitter.bytes_sent() / 1024) << "KB"
              << "  duration=" << elapsed << "s" << std::endl;

    return 0;
}
```

- [ ] **Step 2: Commit**

```bash
git add examples/ultrasound/ultrasound_sender.cc
git commit -m "feat: add ultrasound sender main program"
```

---

### Task 8: Receiver Main Program

**Files:**
- Create: `examples/ultrasound/ultrasound_receiver.cc`

**Interfaces:**
- Consumes: `rtp_receiver.hh` (Task 6), `qoi_codec.hh` (Task 2)
- Produces: executable `ultrasound_receiver`

- [ ] **Step 1: Write `ultrasound_receiver.cc`**

```cpp
#include "rtp_receiver.hh"
#include "qoi_codec.hh"

#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>

static void print_usage(const char* prog) {
    std::cerr << "Usage: " << prog
              << " <local_port> [--timeout 5000]\n";
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        print_usage(argv[0]);
        return 1;
    }

    // ---- Parse arguments ----
    RtpReceiver::Config cfg;
    cfg.local_port = static_cast<uint16_t>(std::stoi(argv[1]));

    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            cfg.timeout_ms = static_cast<uint32_t>(std::stoi(argv[++i]));
        }
    }

    // ---- Create receiver ----
    RtpReceiver receiver(cfg);

    // Frame callback: decode QOI and print stats
    receiver.on_frame([&receiver](const uint8_t* data, size_t size) {
        auto decoded = QoiCodec::decode(data, size);
        if (decoded.pixels.empty()) {
            std::cerr << "[RECEIVER] QOI decode failed — frame dropped ("
                      << size << " bytes)" << std::endl;
            return;
        }

        // Print every 30th frame
        if (receiver.frames_received() % 30 == 0) {
            size_t raw_size = decoded.width * decoded.height * decoded.channels;
            double ratio = static_cast<double>(size) / raw_size * 100.0;
            std::cout << "[RECEIVER] frame=" << receiver.frames_received()
                      << "  size=" << decoded.width << "x" << decoded.height
                      << "  qoi=" << size << "B"
                      << "  raw=" << raw_size << "B"
                      << "  ratio=" << std::fixed << std::setprecision(1)
                      << ratio << "%"
                      << "  state=" << conn_state_name(receiver.state())
                      << std::endl;
        }
    });

    // State change callback: log every transition
    receiver.on_state_change([](ConnState from, ConnState to) {
        std::cout << "[STATE] " << conn_state_name(from)
                  << " → " << conn_state_name(to) << std::endl;
    });

    // ---- Start ----
    if (!receiver.start()) {
        std::cerr << "[RECEIVER] Failed to start." << std::endl;
        return 1;
    }

    std::cout << "[RECEIVER] Listening on port " << cfg.local_port
              << "  timeout=" << cfg.timeout_ms << "ms"
              << "  max_retries=" << cfg.max_retries << std::endl;

    // ---- Run ----
    receiver.run_loop();

    // ---- Final report ----
    receiver.stop();
    std::cout << "[RECEIVER] Final:  received=" << receiver.frames_received()
              << "  bytes=" << (receiver.bytes_received() / 1024) << "KB"
              << std::endl;

    return 0;
}
```

- [ ] **Step 2: Commit**

```bash
git add examples/ultrasound/ultrasound_receiver.cc
git commit -m "feat: add ultrasound receiver main program"
```

---

### Task 9: CMake Integration

**Files:**
- Modify: `examples/CMakeLists.txt`

**Interfaces:**
- Consumes: all source files from Tasks 1–8
- Produces: buildable targets `ultrasound_sender`, `ultrasound_receiver`

- [ ] **Step 1: Add targets to `examples/CMakeLists.txt`**

Read `examples/CMakeLists.txt` first to confirm current state, then insert the following block after the last `add_executable` line (after `connection_state_demo`):

```cmake
add_executable(ultrasound_sender)
add_executable(ultrasound_receiver)
```

- [ ] **Step 2: Add source files for both targets**

Insert after the existing `target_sources` block for `connection_state_demo`:

```cmake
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
    ${ULTRASOUND_DIR}/rtp_receiver.cc
)
```

Note: `ultrasound_receiver` does NOT need `image_generator.cc` since only the sender generates images.

- [ ] **Step 3: Add include directories and link libraries**

Insert after the `target_include_directories` block for v3c:

```cmake
target_include_directories(ultrasound_sender PRIVATE ${ULTRASOUND_DIR})
target_include_directories(ultrasound_receiver PRIVATE ${ULTRASOUND_DIR})
target_link_libraries(ultrasound_sender PRIVATE uvgrtp ${CRYPTOPP_LIB_NAME})
target_link_libraries(ultrasound_receiver PRIVATE uvgrtp ${CRYPTOPP_LIB_NAME})
```

- [ ] **Step 4: Verify CMakeLists.txt is valid**

Run: `cd build && cmake .. -G Ninja -DCMAKE_BUILD_TYPE=Debug 2>&1 | tail -5`
Expected: no cmake errors, "Configuring done"

- [ ] **Step 5: Commit**

```bash
git add examples/CMakeLists.txt
git commit -m "build: add ultrasound_sender and ultrasound_receiver targets"
```

---

### Task 10: Build and Smoke Test

**Files:**
- (none — build verification only)

**Interfaces:**
- Consumes: all previous tasks

- [ ] **Step 1: Build both targets**

Run: `cd build && ninja ultrasound_sender ultrasound_receiver`
Expected: both compile and link without errors.

- [ ] **Step 2: Verify executables exist**

Run:
```bash
ls -la build/ultrasound_sender* build/ultrasound_receiver*
```
Expected: both executables present.

- [ ] **Step 3: Smoke test — Receiver help text**

Run: `./build/ultrasound_receiver`
Expected: prints usage, returns non-zero exit code.

- [ ] **Step 4: Smoke test — Sender help text**

Run: `./build/ultrasound_sender`
Expected: prints usage, returns non-zero exit code.

- [ ] **Step 5: Commit (if any build fixes were made)**

```bash
git add -u && git commit -m "fix: build fixes for ultrasound demo" || echo "No fixes needed"
```

---

### Task 11: Integration Test (Full Scenario)

**Files:**
- (none — runtime verification only)

- [ ] **Step 1: Start Receiver in background**

Run: `./build/ultrasound_receiver 9400 &`
Save PID: `RECV_PID=$!`

- [ ] **Step 2: Wait 1 second, then start Sender**

Run:
```bash
sleep 1
./build/ultrasound_sender 127.0.0.1 9400
```

- [ ] **Step 3: Verify expected output**

Check that stdout contains:
- `[SENDER] Started. Target: 127.0.0.1:9400 ...`
- `[RECEIVER] Listening on port 9400 ...`
- `[RECEIVER] frame=30 ... state=CONNECTED`
- `[STATE] CONNECTED → DISCONNECTED` (during sender pause)
- `[STATE] DISCONNECTED → RECONNECTING`
- `[RECONNECT] attempt 1/10 ...`
- `[STATE] RECONNECTING → CONNECTED` (after sender resumes)
- `[SENDER] Final: sent=...`
- `[RECEIVER] Final: received=...`

- [ ] **Step 4: Verify no crashes or hangs**

Run: `wait $RECV_PID 2>/dev/null; echo "Receiver exited with code $?"`
Expected: receiver exited cleanly.

- [ ] **Step 5: Clean up and document result**

```bash
# Kill any lingering processes
pkill -f ultrasound_receiver 2>/dev/null || true
```

---

## Self-Review

### 1. Spec Coverage

| Spec Section | Covered By |
|---|---|
| QOI codec wrapper (3.1) | Task 2 (qoi_codec.hh/.cc) |
| Ultrasound image generator (3.2) | Task 3 (image_generator.hh/.cc) |
| Connection state machine (3.3) | Task 4 (conn_state_machine.hh) |
| RTP transmitter (3.4) | Task 5 (rtp_transmitter.hh/.cc) |
| RTP receiver + state machine (3.5) | Task 6 (rtp_receiver.hh/.cc) |
| Sender main (4.1) | Task 7 (ultrasound_sender.cc) |
| Receiver main (4.2) | Task 8 (ultrasound_receiver.cc) |
| Test scenario timeline (5) | Task 11 (integration test) |
| Error handling (6) | Tasks 2, 5, 6, 7, 8 (inline in code) |
| Build integration (7) | Task 9 (CMakeLists.txt) |
| VolusonReceiver migration (8) | Implicit — modular structure throughout Tasks 2–6 |

### 2. Placeholder Scan

No TBD, TODO, or vague instructions found. Every step has complete compilable code.

### 3. Type Consistency

- `QoiEncodeResult` / `QoiDecodeResult` defined in Task 2, consumed in Tasks 7, 8 ✓
- `ConnState` / `conn_state_name()` defined in Task 4, consumed in Tasks 6, 8 ✓
- `ConnectionStateMachine` defined in Task 4, consumed in Task 6 (as member `m_sm`) ✓
- `RtpTransmitter::Config` defined in Task 5, consumed in Task 7 ✓
- `RtpReceiver::Config` defined in Task 6, consumed in Task 8 ✓
- `ImageGenerator::Config` defined in Task 3, consumed in Task 7 ✓
- `UltrasoundImage` defined in Task 3, consumed in Task 7 ✓
