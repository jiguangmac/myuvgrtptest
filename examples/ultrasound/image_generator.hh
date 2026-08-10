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

    /// Default constructor: uses the default configuration.
    ImageGenerator();
    explicit ImageGenerator(const Config& cfg);
    ~ImageGenerator() = default;

    /// Generate one simulated ultrasound frame.
    /// Frame number seeds the deterministic pseudo-random content.
    UltrasoundImage generate(uint64_t frame_number);

private:
    Config m_cfg;
};
