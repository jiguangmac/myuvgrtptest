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
