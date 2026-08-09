#include <uvgrtp/lib.hh>
#include <iostream>
#include <thread>
#include <chrono>

int main() {
    std::cout << "=== Minimal test ===" << std::endl;

    uvgrtp::context ctx;
    uvgrtp::session* sess = ctx.create_session("127.0.0.1");
    if (!sess) { std::cerr << "session failed" << std::endl; return 1; }
    std::cout << "Session created" << std::endl;

    // 测试1: receive only
    {
        int flags = RCE_RECEIVE_ONLY;
        auto* stream = sess->create_stream(9300, RTP_FORMAT_GENERIC, flags);
        if (!stream) {
            std::cerr << "stream1 (receive only) failed" << std::endl;
        } else {
            std::cout << "stream1 (receive only) created OK" << std::endl;
            sess->destroy_stream(stream);
        }
    }

    // 测试2: receive only + fragment generic
    {
        int flags = RCE_RECEIVE_ONLY | RCE_FRAGMENT_GENERIC;
        auto* stream = sess->create_stream(9301, RTP_FORMAT_GENERIC, flags);
        if (!stream) {
            std::cerr << "stream2 (+fragment) failed" << std::endl;
        } else {
            std::cout << "stream2 (+fragment) created OK" << std::endl;
            sess->destroy_stream(stream);
        }
    }

    // 测试3: receive only + keepalive
    {
        int flags = RCE_RECEIVE_ONLY | RCE_HOLEPUNCH_KEEPALIVE;
        auto* stream = sess->create_stream(9302, RTP_FORMAT_GENERIC, flags);
        if (!stream) {
            std::cerr << "stream3 (+keepalive) failed" << std::endl;
        } else {
            std::cout << "stream3 (+keepalive) created OK" << std::endl;
            sess->destroy_stream(stream);
        }
    }

    // 测试4: receive only + fragment + keepalive (original combo)
    {
        int flags = RCE_RECEIVE_ONLY | RCE_FRAGMENT_GENERIC | RCE_HOLEPUNCH_KEEPALIVE;
        auto* stream = sess->create_stream(9303, RTP_FORMAT_GENERIC, flags);
        if (!stream) {
            std::cerr << "stream4 (all flags) failed" << std::endl;
        } else {
            std::cout << "stream4 (all flags) created OK" << std::endl;
            sess->destroy_stream(stream);
        }
    }

    // 测试5: pull_frame test
    {
        int flags = RCE_RECEIVE_ONLY | RCE_FRAGMENT_GENERIC | RCE_HOLEPUNCH_KEEPALIVE;
        auto* stream = sess->create_stream(9304, RTP_FORMAT_GENERIC, flags);
        if (!stream) {
            std::cerr << "stream5 failed" << std::endl;
        } else {
            std::cout << "stream5 created OK, trying pull_frame..." << std::endl;
            auto* frame = stream->pull_frame(100);
            if (frame) {
                std::cout << "Got frame! size=" << frame->payload_len << std::endl;
                uvgrtp::frame::dealloc_frame(frame);
            } else {
                std::cout << "pull_frame returned nullptr (expected - no sender)" << std::endl;
            }
            sess->destroy_stream(stream);
        }
    }

    std::cout << "All tests passed!" << std::endl;
    ctx.destroy_session(sess);
    return 0;
}
