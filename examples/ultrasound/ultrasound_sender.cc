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

    if (fps == 0) {
        std::cerr << "[SENDER] Error: --fps must be greater than 0 (got 0)." << std::endl;
        return 1;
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
