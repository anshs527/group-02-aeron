#pragma once
#include "hft/transport.hpp"
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

namespace hft::local {
inline volatile std::sig_atomic_t stopping = 0;
inline void stop(int) { stopping = 1; }
struct Options {
    TradingOptions a, b;
    std::string fixture;             // required by the trader; optional exchange book check
    std::size_t stop_after_step = 0; // trader-only test hook; 0 disables it
    std::chrono::milliseconds timeout{5000};
};
inline Options options(int argc, char** argv, bool trader) {
    Options result;
    result.b.command_stream = 2003;
    result.b.event_stream = 2004;
    std::set<std::string> seen;
    for (int i = 1; i < argc; i += 2) {
        const std::string key = argv[i];
        if (i + 1 == argc || !seen.insert(key).second)
            throw std::invalid_argument("missing/duplicate option " + key);
        const std::string value = argv[i + 1];
        if (key == "--aeron-dir")
            result.a.aeron_dir = result.b.aeron_dir = value;
        else if (key == "--fixture")
            result.fixture = value;
        else {
            std::int32_t n{};
            auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), n);
            if (error != std::errc{} || end != value.data() + value.size() || n <= 0)
                throw std::invalid_argument("invalid option value " + key);
            if (key == "--a-command")
                result.a.command_stream = n;
            else if (key == "--a-event")
                result.a.event_stream = n;
            else if (key == "--b-command")
                result.b.command_stream = n;
            else if (key == "--b-event")
                result.b.event_stream = n;
            else if (key == "--stop-after-step" && trader)
                result.stop_after_step = static_cast<std::size_t>(n);
            else if (key == "--timeout-ms" && n <= 60000)
                result.timeout = std::chrono::milliseconds(n);
            else if (key == "--startup-timeout-ms" && n <= 60000)
                result.a.startup_timeout = result.b.startup_timeout = std::chrono::milliseconds(n);
            else
                throw std::invalid_argument("unknown/invalid option " + key);
        }
    }
    if (result.a.aeron_dir.empty() || result.a.aeron_dir.front() != '/' ||
        (trader && result.fixture.empty()))
        throw std::invalid_argument("absolute --aeron-dir and trader --fixture required");
    if (std::set{result.a.command_stream, result.a.event_stream, result.b.command_stream,
                 result.b.event_stream}
            .size() != 4)
        throw std::invalid_argument("all four streams must differ");
    return result;
}
inline void wait_ready(TradingEndpoint& a, TradingEndpoint& b, Deadline deadline) {
    while (!stopping && Clock::now() < deadline) {
        const bool a_ready = a.ready();
        const bool b_ready = b.ready();
        if (a_ready && b_ready)
            return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    throw std::runtime_error("startup timeout waiting for both client routes");
}
} // namespace hft::local
