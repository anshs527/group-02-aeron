#include "../cpp/tools/local_trading/options.hpp"
#include <gtest/gtest.h>
#include <vector>
namespace {
hft::local::Options parse(std::vector<std::string> arguments, bool trader = false) {
    std::vector<char*> argv;
    for (auto& value : arguments)
        argv.push_back(value.data());
    return hft::local::options(static_cast<int>(argv.size()), argv.data(), trader);
}
TEST(LocalTradingOptions, WorkloadTuning) {
    auto workload = [](std::vector<std::string> flags) {
        std::vector<std::string> args{"trader", "--aeron-dir", "/tmp/test", "--workload", "spec"};
        args.insert(args.end(), flags.begin(), flags.end());
        return parse(args, true);
    };
    EXPECT_TRUE(workload({}).yield_when_idle);
    EXPECT_EQ(workload({}).drain_cap, 64U);
    EXPECT_FALSE(workload({"--idle-strategy", "spin"}).yield_when_idle);
    EXPECT_TRUE(workload({"--idle-strategy", "yield"}).yield_when_idle);
    EXPECT_EQ(workload({"--drain-cap", "1"}).drain_cap, 1U);
    EXPECT_EQ(workload({"--drain-cap", "64"}).drain_cap, 64U);
    for (auto bad : {"0", "-1", "65", "1x", "1.2", "99999999999999999999999"})
        EXPECT_THROW(workload({"--drain-cap", bad}), std::invalid_argument);
    EXPECT_THROW(workload({"--idle-strategy", "wait"}), std::invalid_argument);
    for (bool trader : {false, true})
        EXPECT_THROW(
            parse({"tool", "--aeron-dir", "/tmp/test", "--fixture", "demo", "--drain-cap", "1"},
                  trader),
            std::invalid_argument);
}
TEST(LocalTradingOptions, ExplicitRoutesAndDefaults) {
    const auto options = parse({"exchange", "--aeron-dir", "/tmp/test"});
    EXPECT_EQ(options.a.command_stream, 2001);
    EXPECT_EQ(options.b.command_stream, 2003);
    EXPECT_EQ(options.a.event_stream, 2002);
    EXPECT_EQ(options.b.event_stream, 2004);
    EXPECT_EQ(options.a.command_channel, "aeron:ipc");
    EXPECT_EQ(options.a.event_channel, "aeron:ipc");
    EXPECT_EQ(options.b.command_channel, "aeron:ipc");
    EXPECT_EQ(options.b.event_channel, "aeron:ipc");
    const auto trader =
        parse({"trader", "--aeron-dir", "/tmp/test", "--fixture", "scenario.txt", "--a-command",
               "3001", "--a-event", "3002", "--b-command", "3003", "--b-event", "3004",
               "--timeout-ms", "123", "--startup-timeout-ms", "456"},
              true);
    EXPECT_EQ(trader.a.command_stream, 3001);
    EXPECT_EQ(trader.b.event_stream, 3004);
    EXPECT_EQ(trader.timeout.count(), 123);
    EXPECT_EQ(trader.a.startup_timeout.count(), 456);
    EXPECT_EQ(trader.b.startup_timeout.count(), 456);
    EXPECT_EQ(trader.stop_after_step, 0U);
    EXPECT_TRUE(options.fixture.empty());
    const auto checked = parse({"exchange", "--aeron-dir", "/tmp/test", "--fixture", "book.txt"});
    EXPECT_EQ(checked.fixture, "book.txt");
    EXPECT_EQ(parse({"trader", "--aeron-dir", "/tmp/test", "--fixture", "scenario.txt",
                     "--stop-after-step", "1"},
                    true)
                  .stop_after_step,
              1U);
}
TEST(LocalTradingOptions, ExplicitUdpRoutes) {
    std::vector<std::string> args{"exchange",
                                  "--aeron-dir",
                                  "/tmp/test",
                                  "--a-command-channel",
                                  "aeron:udp?endpoint=127.0.0.1:18001|interface=127.0.0.1",
                                  "--a-event-channel",
                                  "aeron:udp?endpoint=[::1]:18002",
                                  "--b-command-channel",
                                  "aeron:udp?endpoint=127.0.0.1:18003",
                                  "--b-event-channel",
                                  "aeron:udp?interface=127.0.0.1|endpoint=127.0.0.1:18004"};
    const auto options = parse(args);
    EXPECT_EQ(options.a.command_channel, args[4]);
    EXPECT_EQ(options.a.event_channel, args[6]);
    EXPECT_EQ(options.b.command_channel, args[8]);
    EXPECT_EQ(options.b.event_channel, args[10]);
    args.resize(9);
    EXPECT_THROW(parse(args), std::invalid_argument);
}
TEST(LocalTradingOptions, RejectsInvalidUdpChannels) {
    for (const auto* uri : {"aeron:udp?interface=127.0.0.1", "aeron:udp?endpoint=127.0.0.1",
                            "aeron:udp?endpoint=127.0.0.1:0", "aeron:udp?endpoint=127.0.0.1:65536",
                            "aeron:udp?endpoint=127.0.0.1:100|", "aeron:udp?endpoint=0.0.0.0:100",
                            "aeron:udp?endpoint=239.0.0.1:100", "aeron:udp?endpoint=[ff02::1]:100",
                            "aeron:udp?endpoint=127.0.0.1:100|control-mode=manual"}) {
        EXPECT_FALSE(hft::local::valid_udp_channel(uri)) << uri;
    }
}
TEST(LocalTradingOptions, ValidatesMappedIpv6AsIpv4) {
    EXPECT_TRUE(hft::local::valid_udp_channel("aeron:udp?endpoint=[::ffff:127.0.0.1]:100"));
    for (const auto* uri :
         {"aeron:udp?endpoint=[::ffff:0.0.0.0]:100", "aeron:udp?endpoint=[::ffff:239.0.0.1]:100",
          "aeron:udp?endpoint=[::ffff:255.255.255.255]:100",
          "aeron:udp?endpoint=[::ffff:ef00:1]:100"}) {
        EXPECT_FALSE(hft::local::valid_udp_channel(uri)) << uri;
    }
}
TEST(LocalTradingOptions, RejectsInvalidConfigurationBeforeConnecting) {
    EXPECT_THROW(parse({"tool"}), std::invalid_argument);
    EXPECT_THROW(parse({"tool", "--aeron-dir", "relative"}), std::invalid_argument);
    EXPECT_THROW(parse({"tool", "--aeron-dir", "/tmp/test"}, true), std::invalid_argument);
    EXPECT_THROW(parse({"tool", "--aeron-dir", "/tmp/test", "--a-command"}), std::invalid_argument);
    for (const auto* option :
         {"--unknown", "--timeout-ms", "--startup-timeout-ms", "--a-command"}) {
        for (const auto* value : {"0", "-1", "abc", "1.5", "2147483648"})
            EXPECT_THROW(parse({"tool", "--aeron-dir", "/tmp/test", option, value}),
                         std::invalid_argument);
    }
    EXPECT_THROW(parse({"tool", "--aeron-dir", "/tmp/test", "--timeout-ms", "60001"}),
                 std::invalid_argument);
    EXPECT_THROW(parse({"tool", "--aeron-dir", "/tmp/test", "--b-command", "2002"}),
                 std::invalid_argument);
    EXPECT_THROW(parse({"tool", "--aeron-dir", "/tmp/test", "--aeron-dir", "/tmp/other"}),
                 std::invalid_argument);
    EXPECT_THROW(parse({"exchange", "--aeron-dir", "/tmp/test", "--stop-after-step", "1"}),
                 std::invalid_argument);
    EXPECT_THROW(parse({"trader", "--aeron-dir", "/tmp/test", "--fixture", "scenario.txt",
                        "--stop-after-step", "0"},
                       true),
                 std::invalid_argument);
}
// Issue #22: the workload trader takes --workload instead of --fixture.
TEST(LocalTradingOptions, WorkloadTraderOptions) {
    const auto workload = parse({"trader", "--aeron-dir", "/tmp/test", "--workload", "steady.txt",
                                 "--metadata-out", "/tmp/meta.txt", "--commit", "abc123"},
                                true);
    EXPECT_EQ(workload.workload, "steady.txt");
    EXPECT_EQ(workload.metadata_out, "/tmp/meta.txt");
    EXPECT_EQ(workload.commit, "abc123");
    EXPECT_TRUE(workload.fixture.empty());
    // Exactly one of --fixture and --workload.
    EXPECT_THROW(
        parse({"trader", "--aeron-dir", "/tmp/test", "--workload", "w.txt", "--fixture", "f.txt"},
              true),
        std::invalid_argument);
    EXPECT_THROW(parse({"trader", "--aeron-dir", "/tmp/test", "--workload", "w.txt",
                        "--stop-after-step", "1"},
                       true),
                 std::invalid_argument);
    EXPECT_THROW(parse({"trader", "--aeron-dir", "/tmp/test", "--fixture", "f.txt",
                        "--metadata-out", "/tmp/meta.txt"},
                       true),
                 std::invalid_argument);
    // Issue #23: results directory and diff identity, workload only, absolute.
    const auto results = parse({"trader", "--aeron-dir", "/tmp/test", "--workload", "w.txt",
                                "--results-dir", "/tmp/results", "--commit-diff", "clean"},
                               true);
    EXPECT_EQ(results.results_dir, "/tmp/results");
    EXPECT_EQ(results.commit_diff, "clean");
    EXPECT_THROW(parse({"trader", "--aeron-dir", "/tmp/test", "--workload", "w.txt",
                        "--results-dir", "relative/dir"},
                       true),
                 std::invalid_argument);
    EXPECT_THROW(parse({"trader", "--aeron-dir", "/tmp/test", "--fixture", "f.txt", "--results-dir",
                        "/tmp/results"},
                       true),
                 std::invalid_argument);
    for (const auto* option :
         {"--workload", "--metadata-out", "--commit", "--results-dir", "--commit-diff"})
        EXPECT_THROW(parse({"exchange", "--aeron-dir", "/tmp/test", option, "x"}),
                     std::invalid_argument)
            << option;
}
TEST(LocalTradingOptions, MarketDataRequiresStateAndDistinctStreams) {
    const auto opts =
        parse({"exchange", "--aeron-dir", "/tmp/driver", "--md-session-state", "/tmp/state",
               "--md-incremental-stream", "5001", "--md-snapshot-stream", "5002",
               "--md-snapshot-interval-ms", "25", "--md-max-orders", "12", "--md-max-levels", "8",
               "--md-max-updates", "16"});
    EXPECT_EQ(opts.md_incremental_stream, 5001);
    EXPECT_EQ(opts.md_snapshot_stream, 5002);
    EXPECT_EQ(opts.md_snapshot_interval.count(), 25);
    EXPECT_EQ(opts.md_limits.orders, 12U);
    EXPECT_EQ(opts.md_limits.levels, 8U);
    EXPECT_EQ(opts.md_limits.updates, 16U);
    EXPECT_THROW(parse({"exchange", "--aeron-dir", "/tmp/driver", "--md-max-orders", "12"}),
                 std::invalid_argument);
    EXPECT_THROW(
        parse({"exchange", "--aeron-dir", "/tmp/driver", "--md-session-state", "relative"}),
        std::invalid_argument);
    for (const auto* value : {"2001", "2002", "2003", "2004", "3002"})
        EXPECT_THROW(parse({"exchange", "--aeron-dir", "/tmp/driver", "--md-session-state",
                            "/tmp/state", "--md-incremental-stream", value}),
                     std::invalid_argument);
    for (const auto* key :
         {"--md-max-orders", "--md-max-levels", "--md-max-updates", "--md-snapshot-interval-ms",
          "--md-incremental-stream", "--md-snapshot-stream"})
        EXPECT_THROW(parse({"exchange", "--aeron-dir", "/tmp/driver", "--md-session-state",
                            "/tmp/state", key, "0"}),
                     std::invalid_argument);
    EXPECT_THROW(parse({"trader", "--aeron-dir", "/tmp/driver", "--fixture", "scenario",
                        "--md-session-state", "/tmp/state"},
                       true),
                 std::invalid_argument);
}
} // namespace
// Issue #72: the event tap is exchange-only, off by default, absolute, and
// bounded; a capacity without a tap is an error rather than silently ignored.
TEST(LocalTradingOptions, EventTapIsOptInAndExchangeOnly) {
    const auto off = parse({"exchange", "--aeron-dir", "/tmp/test"});
    EXPECT_TRUE(off.event_tap.empty());
    EXPECT_EQ(off.event_tap_capacity, 65536U);
    const auto on = parse({"exchange", "--aeron-dir", "/tmp/test", "--event-tap", "/dev/shm/tap",
                           "--event-tap-capacity", "1024"});
    EXPECT_EQ(on.event_tap, "/dev/shm/tap");
    EXPECT_EQ(on.event_tap_capacity, 1024U);
    for (auto capacity : {"16", "1048576"})
        EXPECT_NO_THROW(parse({"exchange", "--aeron-dir", "/tmp/test", "--event-tap",
                               "/dev/shm/tap", "--event-tap-capacity", capacity}));
    for (auto capacity : {"15", "1048577", "0", "x"})
        EXPECT_THROW(parse({"exchange", "--aeron-dir", "/tmp/test", "--event-tap", "/dev/shm/tap",
                            "--event-tap-capacity", capacity}),
                     std::invalid_argument);
    EXPECT_THROW(parse({"exchange", "--aeron-dir", "/tmp/test", "--event-tap-capacity", "1024"}),
                 std::invalid_argument);
    EXPECT_THROW(parse({"exchange", "--aeron-dir", "/tmp/test", "--event-tap", "relative"}),
                 std::invalid_argument);
    EXPECT_THROW(parse({"trader", "--aeron-dir", "/tmp/test", "--fixture", "demo", "--event-tap",
                        "/dev/shm/tap"},
                       true),
                 std::invalid_argument);
}
