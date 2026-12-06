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
TEST(LocalTradingOptions, ExplicitRoutesAndDefaults) {
    const auto options = parse({"exchange", "--aeron-dir", "/tmp/test"});
    EXPECT_EQ(options.a.command_stream, 2001);
    EXPECT_EQ(options.b.command_stream, 2003);
    EXPECT_EQ(options.a.event_stream, 2002);
    EXPECT_EQ(options.b.event_stream, 2004);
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
} // namespace
