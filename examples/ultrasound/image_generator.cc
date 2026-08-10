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

ImageGenerator::ImageGenerator() = default;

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
