#pragma once
#include "hft/market_data.hpp"
#include "hft/transport.hpp"
#include <algorithm>
#include <arpa/inet.h>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstring>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

namespace hft::local {
inline volatile std::sig_atomic_t stopping = 0;
inline void stop(int) { stopping = 1; }
struct Options {
    TradingOptions a, b;
    bool yield_when_idle = true;
    std::size_t drain_cap = 64;
    std::string fixture;
    std::size_t stop_after_step = 0;
    // Open-loop workload trader (issue #22): spec file, metadata output, and a
    // free-form commit label copied into the metadata.
    std::string workload, metadata_out, commit;
    // Issue #23: directory for metadata.txt, histograms.txt and *.hgrm files, and
    // the SHA-256 of `git diff HEAD` (or "clean") copied into the metadata.
    std::string results_dir, commit_diff;
    std::string md_session_state;
    std::int32_t md_incremental_stream = 3001, md_snapshot_stream = 3002;
    std::chrono::milliseconds md_snapshot_interval{1000};
    md::PublisherLimits md_limits;
    std::chrono::milliseconds timeout{5000};
    // Issue #72: opt-in read-only event tap (docs/operations/live-replay.md). Exchange only;
    // empty means off, which is the default and the benchmark configuration.
    std::string event_tap;
    std::uint64_t event_tap_capacity = std::uint64_t{1} << 16;
};
inline bool valid_udp_channel(std::string_view uri) {
    constexpr std::string_view prefix = "aeron:udp?";
    if (!uri.starts_with(prefix))
        return false;
    uri.remove_prefix(prefix.size());
    std::string_view endpoint, interface;
    while (!uri.empty()) {
        const auto separator = uri.find('|');
        const auto parameter = uri.substr(0, separator);
        if (parameter.starts_with("endpoint=") && endpoint.empty() && parameter.size() > 9)
            endpoint = parameter.substr(9);
        else if (parameter.starts_with("interface=") && interface.empty() && parameter.size() > 10)
            interface = parameter.substr(10);
        else
            return false;
        if (separator == uri.npos)
            break;
        uri.remove_prefix(separator + 1);
        if (uri.empty())
            return false;
    }
    const auto colon = endpoint.rfind(':');
    if (colon == endpoint.npos)
        return false;
    const auto port = endpoint.substr(colon + 1);
    unsigned number{};
    const auto [end, error] = std::from_chars(port.data(), port.data() + port.size(), number);
    if (error != std::errc{} || end != port.data() + port.size() || number == 0 || number > 65535)
        return false;
    auto address = endpoint.substr(0, colon);
    in_addr ipv4{};
    if (address.starts_with('[') && address.ends_with(']')) {
        address.remove_prefix(1);
        address.remove_suffix(1);
        in6_addr ipv6{};
        if (inet_pton(AF_INET6, std::string(address).c_str(), &ipv6) != 1)
            return false;
        if (!IN6_IS_ADDR_V4MAPPED(&ipv6))
            return !IN6_IS_ADDR_UNSPECIFIED(&ipv6) && !IN6_IS_ADDR_MULTICAST(&ipv6);
        std::memcpy(&ipv4.s_addr, ipv6.s6_addr + 12, sizeof(ipv4.s_addr));
    } else if (inet_pton(AF_INET, std::string(address).c_str(), &ipv4) != 1) {
        return false;
    }
    return ipv4.s_addr != INADDR_ANY && ipv4.s_addr != INADDR_BROADCAST &&
           !IN_MULTICAST(ntohl(ipv4.s_addr));
}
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
        else if (key == "--md-session-state" && !trader)
            result.md_session_state = value;
        else if (key == "--fixture")
            result.fixture = value;
        else if (key == "--event-tap" && !trader)
            result.event_tap = value;
        else if (key == "--workload" && trader)
            result.workload = value;
        else if (key == "--idle-strategy" && trader) {
            if (value != "yield" && value != "spin")
                throw std::invalid_argument("--idle-strategy requires yield or spin");
            result.yield_when_idle = value == "yield";
        } else if (key == "--drain-cap" && trader) {
            const auto end = value.data() + value.size();
            const auto [ptr, error] = std::from_chars(value.data(), end, result.drain_cap);
            if (error != std::errc{} || ptr != end || result.drain_cap < 1 || result.drain_cap > 64)
                throw std::invalid_argument("--drain-cap requires an integer from 1 to 64");
        } else if (key == "--metadata-out" && trader)
            result.metadata_out = value;
        else if (key == "--commit" && trader)
            result.commit = value;
        else if (key == "--results-dir" && trader)
            result.results_dir = value;
        else if (key == "--commit-diff" && trader)
            result.commit_diff = value;
        else if (key == "--a-command-channel")
            result.a.command_channel = value;
        else if (key == "--a-event-channel")
            result.a.event_channel = value;
        else if (key == "--b-command-channel")
            result.b.command_channel = value;
        else if (key == "--b-event-channel")
            result.b.event_channel = value;
        else {
            std::int32_t n{};
            auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), n);
            if (error != std::errc{} || end != value.data() + value.size() || n <= 0)
                throw std::invalid_argument("invalid option value " + key);
            if (key == "--md-incremental-stream" && !trader)
                result.md_incremental_stream = n;
            else if (key == "--md-snapshot-stream" && !trader)
                result.md_snapshot_stream = n;
            else if (key == "--md-snapshot-interval-ms" && !trader && n <= 60000)
                result.md_snapshot_interval = std::chrono::milliseconds(n);
            else if (key == "--event-tap-capacity" && !trader && n >= 16 && n <= (1 << 20))
                result.event_tap_capacity = static_cast<std::uint64_t>(n);
            else if (key == "--md-max-orders" && !trader)
                result.md_limits.orders = static_cast<std::size_t>(n);
            else if (key == "--md-max-levels" && !trader)
                result.md_limits.levels = static_cast<std::size_t>(n);
            else if (key == "--md-max-updates" && !trader)
                result.md_limits.updates = static_cast<std::size_t>(n);
            else if (key == "--a-command")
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
        (trader && result.fixture.empty() == result.workload.empty()))
        throw std::invalid_argument(
            "absolute --aeron-dir and exactly one trader --fixture or --workload required");
    if (!result.workload.empty() && result.stop_after_step != 0)
        throw std::invalid_argument("--stop-after-step applies to --fixture only");
    if ((seen.contains("--idle-strategy") || seen.contains("--drain-cap")) &&
        result.workload.empty())
        throw std::invalid_argument("tuning options require --workload");
    if ((!result.metadata_out.empty() || !result.commit.empty() || !result.results_dir.empty() ||
         !result.commit_diff.empty()) &&
        result.workload.empty())
        throw std::invalid_argument(
            "--metadata-out, --results-dir, --commit and --commit-diff require --workload");
    if (seen.contains("--event-tap-capacity") && result.event_tap.empty())
        throw std::invalid_argument("--event-tap-capacity requires --event-tap");
    if (!result.event_tap.empty() && result.event_tap.front() != '/')
        throw std::invalid_argument("--event-tap must be absolute");
    if (!result.results_dir.empty() && result.results_dir.front() != '/')
        throw std::invalid_argument("--results-dir must be absolute");
    const auto channels = {result.a.command_channel, result.a.event_channel,
                           result.b.command_channel, result.b.event_channel};
    if (std::ranges::any_of(channels, [](const auto& channel) { return channel != "aeron:ipc"; }) &&
        !std::ranges::all_of(channels, valid_udp_channel))
        throw std::invalid_argument("UDP requires four unicast channels with explicit endpoints");
    if (std::set{result.a.command_stream, result.a.event_stream, result.b.command_stream,
                 result.b.event_stream}
            .size() != 4)
        throw std::invalid_argument("all four streams must differ");
    bool md_options = false;
    for (const auto& key : seen)
        md_options = md_options || key.starts_with("--md-");
    if (md_options && (result.md_session_state.empty() || result.md_session_state.front() != '/'))
        throw std::invalid_argument("market data requires absolute --md-session-state");
    if (!result.md_session_state.empty() &&
        std::set{result.a.command_stream, result.a.event_stream, result.b.command_stream,
                 result.b.event_stream, result.md_incremental_stream, result.md_snapshot_stream}
                .size() != 6)
        throw std::invalid_argument("market-data and trading streams must all differ");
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
    hft::metrics::timeout("startup timeout waiting for both client routes");
}
} // namespace hft::local
