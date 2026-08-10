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
