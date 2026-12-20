#include "hft/gateway.hpp"
#include "hft/order_book.hpp"
#include "hft/workload.hpp"

#include <gtest/gtest.h>

#include <array>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace std::chrono_literals;
using hft::workload::Nanos;
using hft::workload::Phase;
using hft::workload::Runner;

constexpr Nanos ms = 1'000'000;
const Runner::TimePoint t0 = Runner::TimePoint{} + 1h;
Runner::TimePoint at(Nanos offset) { return t0 + std::chrono::nanoseconds(offset); }

std::map<std::string, std::string> base_fields() {
    return {{"name", "unit"},
            {"seed", "7"},
            {"symbolId", "1"},
            {"clients", "2"},
            {"profile", "steady"},
            {"rate", "1000"},
            {"warmupMs", "0"},
            {"measureMs", "100"},
            {"drainMs", "50"},
            {"sendTimeoutMs", "5"},
            {"responseTimeoutMs", "10"},
            {"lateThresholdUs", "1000"},
            {"cancelPercent", "20"},
            {"unknownCancelPercent", "5"},
            {"priceMin", "95"},
            {"priceMax", "105"},
            {"quantityMin", "1"},
            {"quantityMax", "20"},
            {"maxCommands", "100000"}};
}
std::string text(const std::map<std::string, std::string>& fields) {
    std::string out = "# test spec\n\n";
    for (const auto& [key, value] : fields)
        out += key + "=" + value + "\n";
    return out;
}
hft::workload::Spec spec(std::map<std::string, std::string> changes = {}) {
    auto fields = base_fields();
    for (const auto& [key, value] : changes) {
        if (value.empty())
            fields.erase(key);
        else
            fields[key] = value;
    }
    std::istringstream input(text(fields));
    return hft::workload::parse_spec(input);
}
hft::workload::Spec file_spec(const std::string& name) {
    std::ifstream input(std::string(HFT_WORKLOAD_DIR) + "/" + name);
    if (!input)
        throw std::runtime_error("missing workload fixture " + name);
    return hft::workload::parse_spec(input);
}
std::vector<Nanos> times(const hft::workload::Plan& plan) {
    std::vector<Nanos> result;
    for (const auto& c : plan.commands)
        result.push_back(c.scheduled);
    return result;
}

TEST(WorkloadSpec, ParsesAndRoundTripsCanonicalText) {
    for (const auto* name : {"steady.txt", "burst.txt", "repeat.txt", "overload.txt"}) {
        SCOPED_TRACE(name);
        const auto s = file_spec(name);
        std::istringstream again(hft::workload::canonical(s));
        EXPECT_EQ(hft::workload::canonical(hft::workload::parse_spec(again)),
                  hft::workload::canonical(s));
    }
    const auto burst = file_spec("burst.txt");
    EXPECT_EQ(burst.profile, hft::workload::Profile::burst);
    EXPECT_EQ(burst.burst_rate, 5000U);
    EXPECT_EQ(file_spec("repeat.txt").clients, 1U);
}

TEST(WorkloadSpec, RejectsInvalidSpecs) {
    const std::vector<std::map<std::string, std::string>> bad{
        {{"seed", ""}},        // missing key
        {{"extra", "1"}},      // unknown key
        {{"burstRate", "10"}}, // burst key on a steady profile
        {{"profile", "Steady"}},
        {{"rate", "0"}},
        {{"rate", "01"}},
        {{"rate", "-1"}},
        {{"rate", "1.5"}},
        {{"rate", "1000001"}},
        {{"clients", "3"}},
        {{"symbolId", "0"}},
        {{"measureMs", "0"}},
        {{"cancelPercent", "96"}}, // with unknownCancelPercent 5
        {{"priceMin", "0"}},
        {{"priceMax", "94"}}, // below priceMin
        {{"quantityMax", "0"}},
        {{"name", "bad name"}},
        {{"name", "bad/name"}},
        {{"profile", "burst"}}, // burst keys missing
        {{"profile", "burst"},
         {"burstRate", "10"},
         {"burstPeriodMs", "10"},
         {"burstLengthMs", "10"}}, // length must be below the period
    };
    for (const auto& changes : bad) {
        std::string trace;
        for (const auto& [key, value] : changes)
            trace += key + "=" + value + " ";
        SCOPED_TRACE(trace);
        EXPECT_THROW(spec(changes), std::invalid_argument);
    }
    for (const auto* raw :
         {"name=a\nname=b\n", "rate 5\n", "rate=5 \n", "=5\n", "rate=\n", "rate=5\r\n"}) {
        std::istringstream input(text(base_fields()) + raw);
        EXPECT_THROW(hft::workload::parse_spec(input), std::invalid_argument) << raw;
    }
    EXPECT_NO_THROW(spec({{"profile", "burst"},
                          {"burstRate", "10"},
                          {"burstPeriodMs", "10"},
                          {"burstLengthMs", "9"}}));
}

TEST(WorkloadPlan, SameSeedSamePlanDifferentSeedDifferentPlan) {
    const auto s = file_spec("steady.txt");
    const auto first = hft::workload::generate(s);
    const auto second = hft::workload::generate(s);
    ASSERT_EQ(first.commands.size(), second.commands.size());
    EXPECT_EQ(first.digest, second.digest);
    for (std::size_t i = 0; i < first.commands.size(); ++i) {
        EXPECT_EQ(first.commands[i].scheduled, second.commands[i].scheduled);
        EXPECT_EQ(first.commands[i].sender, second.commands[i].sender);
        EXPECT_EQ(first.commands[i].command, second.commands[i].command);
    }
    auto other = s;
    other.seed += 1;
    EXPECT_NE(hft::workload::generate(other).digest, first.digest);
    EXPECT_EQ(times(hft::workload::generate(other)), times(first)); // schedule ignores the seed
    // Golden digests pin the generator across compilers and architectures. A
    // deliberate generator change must update them and docs/experiments/workload.md.
    EXPECT_EQ(first.digest, 9230920975045109064ULL) << first.digest;
}

TEST(WorkloadPlan, SteadyScheduleIsExactIntegerSpacing) {
    auto plan = hft::workload::generate(spec({{"rate", "3"}, {"measureMs", "1000"}}));
    EXPECT_EQ(times(plan), (std::vector<Nanos>{0, 333'333'333, 666'666'666}));
    plan = hft::workload::generate(spec({{"rate", "1000"}, {"measureMs", "1000"}}));
    ASSERT_EQ(plan.commands.size(), 1000U);
    for (std::size_t i = 0; i < plan.commands.size(); ++i)
        ASSERT_EQ(plan.commands[i].scheduled, i * ms);
}

TEST(WorkloadPlan, BurstScheduleAndPhasesFollowScheduledTime) {
    const auto plan = hft::workload::generate(spec({{"profile", "burst"},
                                                    {"rate", "10"},
                                                    {"burstRate", "100"},
                                                    {"burstPeriodMs", "100"},
                                                    {"burstLengthMs", "20"},
                                                    {"warmupMs", "100"},
                                                    {"measureMs", "100"}}));
    // Each period: burst at 0 and 10 ms (100/s for 20 ms), then base at 20 ms.
    EXPECT_EQ(times(plan), (std::vector<Nanos>{0, 10 * ms, 20 * ms, 100 * ms, 110 * ms, 120 * ms}));
    for (std::size_t i = 0; i < plan.commands.size(); ++i)
        EXPECT_EQ(plan.commands[i].phase, i < 3 ? Phase::warmup : Phase::measurement);
}

TEST(WorkloadPlan, CommandsAreValidAndMixAsConfigured) {
    const auto s = file_spec("steady.txt");
    const auto plan = hft::workload::generate(s);
    std::array<std::uint64_t, 3> next{1, 1, 1};
    std::size_t orders = 0, cancels = 0, unknown = 0;
    for (const auto& c : plan.commands) {
        ASSERT_TRUE(c.sender == 1 || c.sender == 2);
        const auto id = std::visit([](const auto& v) { return v.client_order_id; }, c.command);
        EXPECT_EQ(id, next[c.sender]++) << "client order IDs are contiguous per client";
        if (const auto* o = std::get_if<hft::NewOrder>(&c.command)) {
            ++orders;
            EXPECT_EQ(o->client_id, c.sender);
            EXPECT_GE(o->price_ticks, s.price_min);
            EXPECT_LE(o->price_ticks, s.price_max);
            EXPECT_GE(o->quantity, s.quantity_min);
            EXPECT_LE(o->quantity, s.quantity_max);
        } else {
            const auto& cancel = std::get<hft::CancelOrder>(c.command);
            EXPECT_EQ(cancel.client_id, c.sender);
            if (cancel.orig_client_order_id >= std::uint64_t{1} << 62)
                ++unknown;
            else
                ++cancels;
        }
    }
    EXPECT_EQ(orders + cancels + unknown, plan.commands.size());
    EXPECT_GT(orders, cancels);
    EXPECT_GT(cancels, unknown);
    EXPECT_GT(unknown, 0U);
}

TEST(WorkloadPlan, MaxCommandsBoundsTheSchedule) {
    EXPECT_THROW(hft::workload::generate(spec({{"maxCommands", "99"}})), std::invalid_argument);
    EXPECT_EQ(hft::workload::generate(spec({{"maxCommands", "100"}})).commands.size(), 100U);
}

// Transport-free end to end: every planned command goes through the real gateway
// and order book in plan order, and the responses go back to the runner.
struct BookSink final : hft::CommandSink {
    hft::OrderBook book{1};
    std::vector<hft::OrderEvent> events;
    void submit(const hft::NewOrder& o) override { book.submit(o, events); }
    void cancel(const hft::CancelOrder& c) override { book.cancel(c, events); }
    void replace(const hft::ReplaceOrder& r) override { book.replace(r, events); }
};
struct Loop {
    BookSink sink;
    std::array<std::uint32_t, 1> symbols{1};
    hft::GatewaySession first{1, symbols, sink}, second{2, symbols, sink};
    void deliver(Runner& runner, const hft::workload::PlannedCommand& c, Nanos when) {
        sink.events.clear();
        std::vector<char> frame;
        if (const auto* o = std::get_if<hft::NewOrder>(&c.command)) {
            const auto bytes = hft::encode_order(*o);
            frame.assign(bytes.begin(), bytes.end());
        } else {
            const auto bytes = hft::encode_cancel_order(std::get<hft::CancelOrder>(c.command));
            frame.assign(bytes.begin(), bytes.end());
        }
        const auto result = (c.sender == 1 ? first : second).on_frame(frame);
        ASSERT_EQ(result.action, hft::GatewayAction::forwarded) << "gateway rejected a command";
        // local_exchange routes each event by its clientId.
        for (const auto& event : sink.events)
            runner.on_event(std::visit([](const auto& e) { return e.client_id; }, event), event,
                            at(when));
    }
};

TEST(WorkloadRunner, FullPlanThroughGatewayAndBookReconcilesAndEndsEmpty) {
    const auto s = file_spec("steady.txt");
    Runner runner(s, hft::workload::generate(s));
    Loop loop;
    runner.start(t0);
    Nanos now = 0;
    for (std::size_t i = 0; i < runner.plan().commands.size(); ++i) {
        const auto& c = runner.plan().commands[i];
        now = c.scheduled;
        ASSERT_EQ(runner.due(at(now)), &c);
        runner.mark_sent(at(now));
        loop.deliver(runner, c, now);
        runner.tick(at(now));
    }
    EXPECT_TRUE(runner.settled(at(now))) << runner.diagnostic();
    EXPECT_FALSE(runner.failed()) << runner.diagnostic();
    const auto planned_digest = runner.response_digest();
    const auto planned_events = runner.events();
    const auto& m = runner.counters(Phase::measurement);
    EXPECT_EQ(m.scheduled, m.sent);
    EXPECT_GT(m.accepted, 0U);
    EXPECT_GT(m.cancelled, 0U);
    EXPECT_GT(m.rejected, 0U);
    EXPECT_GT(m.fills, 0U);
    EXPECT_EQ(m.timed_out + m.send_failed + m.unsent + m.late_sends, 0U);
    EXPECT_EQ(runner.counters(Phase::warmup).scheduled, 100U);
    EXPECT_EQ(m.scheduled, 500U);
    // Issue #23: one latency sample per on-time measurement answer, per outcome.
    const auto& l = runner.latencies();
    EXPECT_EQ(l.response[0].count(), m.accepted);
    EXPECT_EQ(l.response[1].count(), m.cancelled);
    EXPECT_EQ(l.response[2].count(), m.rejected);
    EXPECT_EQ(l.all_service().count(), m.responses);
    EXPECT_EQ(l.all_response().count(), m.scheduled) << "nothing timed out here";
    EXPECT_EQ(l.send_lag.count(), m.sent);
    runner.begin_cleanup(at(now));
    const auto cleanup_count = runner.counters(Phase::cleanup).scheduled;
    EXPECT_EQ(cleanup_count, loop.sink.book.live_order_count());
    while (const auto* c = runner.due(at(now))) {
        runner.mark_sent(at(now));
        loop.deliver(runner, *c, now);
    }
    EXPECT_TRUE(runner.cleanup_settled());
    EXPECT_EQ(runner.counters(Phase::cleanup).cancelled, cleanup_count);
    EXPECT_EQ(loop.sink.book.live_order_count(), 0U);
    EXPECT_EQ(runner.check_invariants(), "");
    EXPECT_FALSE(runner.failed()) << runner.diagnostic();
    // Same plan in the same order gives byte-identical responses.
    Runner again(s, hft::workload::generate(s));
    Loop other;
    again.start(t0);
    for (std::size_t i = 0; i < runner.counters(Phase::warmup).scheduled +
                                    runner.counters(Phase::measurement).scheduled;
         ++i) {
        const auto& c = again.plan().commands[i];
        again.mark_sent(at(c.scheduled));
        other.deliver(again, c, c.scheduled);
    }
    EXPECT_FALSE(again.failed()) << again.diagnostic();
    EXPECT_GT(planned_events, 0U);
    EXPECT_EQ(again.events(), planned_events);
    EXPECT_EQ(again.response_digest(), planned_digest);
}

// A tiny hand-built plan for the accounting cases: two NewOrders and a cancel.
hft::workload::Plan small_plan() {
    hft::workload::Plan plan{{}, 0};
    plan.commands.push_back(
        {0, Phase::measurement, 1, hft::NewOrder{1, 1, 1, hft::Side::buy, 100, 5}});
    plan.commands.push_back(
        {10 * ms, Phase::measurement, 1, hft::NewOrder{1, 2, 1, hft::Side::sell, 101, 5}});
    plan.commands.push_back({20 * ms, Phase::measurement, 1, hft::CancelOrder{1, 3, 1, 1}});
    return plan;
}
hft::OrderEvent accepted(std::uint64_t id, std::uint64_t order_id) {
    return hft::OrderAccepted{1, id, order_id, 1, hft::Side::buy, 100, 5};
}

TEST(WorkloadRunner, SchedulesIndependentlyOfResponsesAndRecordsLateness) {
    Runner runner(spec(), small_plan());
    runner.start(t0);
    EXPECT_NE(runner.due(at(0)), nullptr);
    runner.mark_sent(at(0));
    EXPECT_EQ(runner.due(at(9 * ms)), nullptr) << "not due yet";
    // No response has arrived, but the next command is due and is sent anyway.
    ASSERT_NE(runner.due(at(10 * ms)), nullptr);
    runner.mark_sent(at(12 * ms)); // 2 ms late, above the 1 ms threshold
    const auto& c = runner.counters(Phase::measurement);
    EXPECT_EQ(c.sent, 2U);
    EXPECT_EQ(c.outstanding, 2U);
    EXPECT_EQ(c.late_sends, 1U);
    EXPECT_EQ(c.lateness_max_ns, 2 * ms);
    EXPECT_EQ(c.lateness_sum_ns, 2 * ms);
    runner.on_event(1, accepted(2, 2), at(13 * ms)); // 1 ms after its send: on time.
    EXPECT_EQ(c.accepted, 1U);
    EXPECT_EQ(c.response_max_ns, 1 * ms);
    EXPECT_EQ(runner.check_invariants(), "");
}

TEST(WorkloadRunner, SendFailuresTimeoutsLateResponsesAndUnsentAreCounted) {
    Runner runner(spec(), small_plan());
    runner.start(t0);
    runner.mark_sent(at(0));
    ASSERT_NE(runner.due(at(10 * ms)), nullptr);
    runner.mark_send_failed(at(15 * ms), true);
    runner.tick(at(11 * ms)); // 11 ms > 10 ms response timeout for command 1
    const auto& c = runner.counters(Phase::measurement);
    EXPECT_EQ(c.timed_out, 1U);
    EXPECT_EQ(c.outstanding, 0U);
    EXPECT_EQ(c.send_failed, 1U);
    EXPECT_EQ(c.send_timeouts, 1U);
    runner.on_event(1, accepted(1, 1), at(12 * ms)); // late answer
    EXPECT_EQ(c.late_responses, 1U);
    EXPECT_EQ(c.accepted, 0U) << "a late answer does not undo the timeout";
    // The cancel is still planned; the send cutoff (measure 100 + drain 50 ms) passes.
    EXPECT_FALSE(runner.settled(at(140 * ms)));
    runner.tick(at(150 * ms));
    EXPECT_EQ(c.unsent, 1U);
    EXPECT_EQ(runner.due(at(150 * ms)), nullptr);
    EXPECT_TRUE(runner.settled(at(150 * ms)));
    EXPECT_EQ(runner.check_invariants(), "");
    EXPECT_FALSE(runner.failed());
    EXPECT_EQ(c.scheduled, c.sent + c.send_failed + c.unsent);
    // Cleanup cancels the timed-out order, which may rest on the book.
    runner.begin_cleanup(at(150 * ms));
    EXPECT_EQ(runner.counters(Phase::cleanup).scheduled, 1U);
    const auto* cleanup = runner.due(at(150 * ms));
    ASSERT_NE(cleanup, nullptr);
    const auto& cancel = std::get<hft::CancelOrder>(cleanup->command);
    EXPECT_EQ(cancel.orig_client_order_id, 1U);
    EXPECT_EQ(cancel.client_order_id, 4U) << "cleanup uses fresh client order IDs";
    runner.mark_sent(at(151 * ms));
    EXPECT_FALSE(runner.cleanup_settled());
    // Timed out but not yet answered: the order may still rest, so not settled.
    runner.tick(at(170 * ms));
    EXPECT_EQ(runner.counters(Phase::cleanup).timed_out, 1U);
    EXPECT_FALSE(runner.cleanup_settled());
    runner.on_event(1, hft::OrderCancelled{1, 4, 1, 1, 1, 5}, at(172 * ms));
    EXPECT_EQ(runner.counters(Phase::cleanup).late_responses, 1U);
    EXPECT_TRUE(runner.cleanup_settled()) << "a late answer completes cleanup";
    EXPECT_EQ(runner.check_invariants(), "");
}

TEST(WorkloadRunner, DrainWaitsForLateAnswersOnlyUntilItsBound) {
    auto plan = small_plan();
    plan.commands.resize(1);
    Runner runner(spec(), plan);
    runner.start(t0);
    runner.mark_sent(at(0));
    runner.tick(at(20 * ms));
    EXPECT_EQ(runner.counters(Phase::measurement).timed_out, 1U);
    EXPECT_FALSE(runner.settled(at(149 * ms))) << "waiting for a late answer";
    EXPECT_TRUE(runner.settled(at(150 * ms))) << "drain bound reached";
}

// The trader polls before tick(), so an answer can arrive after the deadline
// while its command is still `sent`. It is late by elapsed time, counted once.
TEST(WorkloadRunner, LateReplyBeforeTickIsClassifiedByElapsedTime) {
    Runner runner(spec(), small_plan());
    runner.start(t0);
    runner.mark_sent(at(0));
    runner.on_event(1, accepted(1, 1), at(10 * ms)); // Exactly at the 10 ms deadline.
    ASSERT_NE(runner.due(at(10 * ms)), nullptr);
    runner.mark_sent(at(10 * ms));
    runner.on_event(1, accepted(2, 2), at(21 * ms)); // 11 ms after its send, no tick.
    const auto& c = runner.counters(Phase::measurement);
    EXPECT_EQ(c.accepted, 1U) << "only the reply at the deadline is on time";
    EXPECT_EQ(c.responses, 1U);
    EXPECT_EQ(c.response_max_ns, 10 * ms);
    EXPECT_EQ(c.timed_out, 1U);
    EXPECT_EQ(c.late_responses, 1U);
    EXPECT_EQ(c.outstanding, 0U);
    runner.tick(at(30 * ms)); // A later tick does not count the timeout again.
    EXPECT_EQ(c.timed_out, 1U);
    EXPECT_EQ(c.late_responses, 1U);
    EXPECT_EQ(runner.check_invariants(), "");
    EXPECT_FALSE(runner.failed());
    runner.on_event(1, accepted(2, 2), at(31 * ms));
    EXPECT_TRUE(runner.failed()) << "a second reply is a duplicate";
}

// Sends and accepts the first `orders` NewOrders of small_plan(), settles the
// plan at 150 ms, and begins cleanup (deadline 150 + drain 50 + response 10 ms).
Runner cleanup_runner(std::size_t orders) {
    auto plan = small_plan();
    plan.commands.resize(orders);
    Runner runner(spec(), plan);
    runner.start(t0);
    for (std::uint64_t i = 0; i < orders; ++i) {
        runner.mark_sent(at(i * 10 * ms));
        runner.on_event(1, accepted(i + 1, i + 1), at(i * 10 * ms + 1 * ms));
    }
    runner.tick(at(150 * ms));
    runner.begin_cleanup(at(150 * ms));
    return runner;
}

TEST(WorkloadRunner, CleanupNeedsEvidenceThatItsOrderIsGone) {
    using hft::RejectReason;
    for (const auto reason : {RejectReason::unknown_order, RejectReason::order_already_done,
                              RejectReason::throttled, RejectReason::internal_error}) {
        SCOPED_TRACE(static_cast<int>(reason));
        auto runner = cleanup_runner(1);
        ASSERT_NE(runner.due(at(150 * ms)), nullptr);
        runner.mark_sent(at(151 * ms));
        runner.on_event(1, hft::OrderRejected{1, 2, 1, hft::RequestType::cancel_order, reason},
                        at(152 * ms));
        const bool gone =
            reason == RejectReason::unknown_order || reason == RejectReason::order_already_done;
        EXPECT_EQ(runner.failed(), !gone);
        EXPECT_EQ(runner.cleanup_settled(), gone);
    }
    // OrderCancelled must be for the order the cleanup cancel targeted, even when
    // it names another order of this run: cancel 3 targets order 1, not order 2.
    auto runner = cleanup_runner(2);
    runner.mark_sent(at(151 * ms));
    runner.on_event(1, hft::OrderCancelled{1, 3, 2, 2, 1, 5}, at(152 * ms));
    EXPECT_TRUE(runner.failed());
    EXPECT_FALSE(runner.cleanup_settled());
}

TEST(WorkloadRunner, CleanupCommandsPendingAtTheDeadlineAreUnsent) {
    auto runner = cleanup_runner(2);
    EXPECT_EQ(runner.cleanup_deadline(), at(210 * ms));
    EXPECT_EQ(runner.counters(Phase::cleanup).scheduled, 2U);
    runner.mark_sent(at(151 * ms));
    runner.on_event(1, hft::OrderCancelled{1, 3, 1, 1, 1, 5}, at(152 * ms));
    ASSERT_NE(runner.due(at(209 * ms)), nullptr);
    EXPECT_EQ(runner.due(at(210 * ms)), nullptr) << "nothing is sent past the deadline";
    EXPECT_TRUE(runner.cleanup_expired(at(210 * ms)));
    runner.tick(at(210 * ms));
    const auto& c = runner.counters(Phase::cleanup);
    EXPECT_EQ(c.sent, 1U);
    EXPECT_EQ(c.unsent, 1U);
    EXPECT_EQ(c.cancelled, 1U);
    EXPECT_EQ(c.timed_out, 0U);
    EXPECT_FALSE(runner.cleanup_settled());
    EXPECT_EQ(runner.check_invariants(), "");
}

TEST(WorkloadRunner, CleanupReplyMustArriveByAbsoluteDeadline) {
    for (const bool tick_first : {false, true}) {
        auto runner = cleanup_runner(1);
        runner.mark_sent(at(209 * ms));
        if (tick_first)
            runner.tick(at(210 * ms));
        runner.on_event(1, hft::OrderCancelled{1, 2, 1, 1, 1, 5}, at(211 * ms));
        const auto& c = runner.counters(Phase::cleanup);
        EXPECT_EQ(c.outstanding, 0U);
        EXPECT_EQ(c.timed_out, 1U);
        EXPECT_EQ(c.late_responses, 1U);
        EXPECT_FALSE(runner.cleanup_settled());
        EXPECT_EQ(runner.check_invariants(), "");
    }
    auto runner = cleanup_runner(1);
    runner.mark_sent(at(209 * ms));
    runner.on_event(1, hft::OrderCancelled{1, 2, 1, 1, 1, 5}, at(210 * ms));
    EXPECT_TRUE(runner.cleanup_settled());
}

TEST(WorkloadRunner, CleanupPublicationFailurePreventsSettlement) {
    auto runner = cleanup_runner(1);
    runner.mark_send_failed(at(151 * ms), true);
    EXPECT_FALSE(runner.cleanup_settled());
    EXPECT_EQ(runner.check_invariants(), "");
}

TEST(WorkloadRunner, DrainCapsPublicationAndResponseTimeouts) {
    auto config = spec();
    config.send_timeout_ms = 10;
    auto plan = small_plan();
    plan.commands.resize(1);
    for (const bool reply_first : {false, true}) {
        Runner runner(config, plan);
        runner.start(t0);
        ASSERT_NE(runner.due(at(149 * ms)), nullptr);
        EXPECT_EQ(runner.send_deadline(at(149 * ms)), at(150 * ms));
        runner.mark_sent(at(149 * ms));
        if (reply_first)
            runner.on_event(1, accepted(1, 1), at(150 * ms + 1));
        else
            runner.tick(at(150 * ms));
        EXPECT_TRUE(runner.settled(at(150 * ms)));
        runner.tick(at(151 * ms));
        const auto& c = runner.counters(Phase::measurement);
        EXPECT_EQ(c.outstanding, 0U);
        EXPECT_EQ(c.timed_out, 1U);
        EXPECT_EQ(c.late_responses, reply_first ? 1U : 0U);
        EXPECT_EQ(runner.check_invariants(), "");
    }
}

// A backlog (OrderAccepted plus fills) is read in one go, up to the cap, with
// each event timestamped as read, so the answer stays on time.
TEST(WorkloadRunner, DrainReadsABacklogUpToTheCap) {
    Runner runner(spec(), small_plan());
    runner.start(t0);
    runner.mark_sent(at(0));
    std::deque<hft::OrderEvent> queue{accepted(1, 1)};
    for (std::uint64_t trade = 1; trade <= 3; ++trade)
        queue.push_back(hft::OrderExecuted{1, 1, 1, 1, hft::Side::buy, trade, 100, 1, 5 - trade,
                                           hft::Liquidity::maker});
    const auto poll = [&]() -> std::optional<hft::OrderEvent> {
        if (queue.empty())
            return std::nullopt;
        auto event = queue.front();
        queue.pop_front();
        return event;
    };
    const auto now = [] { return at(5 * ms); };
    EXPECT_EQ(hft::workload::drain_route(runner, 1, 3, poll, now), 3U);
    EXPECT_EQ(queue.size(), 1U) << "the cap leaves the rest for the next iteration";
    const auto& c = runner.counters(Phase::measurement);
    EXPECT_EQ(c.accepted, 1U);
    EXPECT_EQ(c.response_max_ns, 5 * ms);
    EXPECT_EQ(c.fills, 2U);
    EXPECT_EQ(hft::workload::drain_route(runner, 1, 3, poll, now), 1U);
    EXPECT_EQ(hft::workload::drain_route(runner, 1, 3, poll, now), 0U);
    EXPECT_EQ(c.fills, 3U);
    EXPECT_FALSE(runner.failed()) << runner.diagnostic();
}

TEST(WorkloadRunner, ProtocolViolationsFailTheRun) {
    const auto run = [](auto act) {
        Runner runner(spec(), small_plan());
        runner.start(t0);
        runner.mark_sent(at(0));
        act(runner);
        return runner;
    };
    EXPECT_TRUE(run([](Runner& r) { r.on_event(2, accepted(1, 1), at(1)); }).failed())
        << "misrouted";
    EXPECT_TRUE(run([](Runner& r) { r.on_event(1, accepted(9, 1), at(1)); }).failed())
        << "unknown clientOrderId";
    EXPECT_TRUE(run([](Runner& r) {
                    r.on_event(1, accepted(1, 1), at(1));
                    r.on_event(1, accepted(1, 1), at(2));
                }).failed())
        << "duplicate";
    EXPECT_TRUE(run([](Runner& r) { r.on_event(1, accepted(2, 2), at(1)); }).failed())
        << "answer for a command never sent";
    EXPECT_TRUE(run([](Runner& r) {
                    r.on_event(1,
                               hft::OrderExecuted{1, 1, 1, 1, hft::Side::buy, 1, 100, 1, 4,
                                                  hft::Liquidity::maker},
                               at(1));
                }).failed())
        << "fill before acceptance";
    EXPECT_TRUE(run([](Runner& r) {
                    r.on_event(1, hft::OrderCancelled{1, 1, 1, 1, 1, 5}, at(1));
                }).failed())
        << "OrderCancelled correlated to a NewOrder";
    const auto ok = run([](Runner& r) {
        r.on_event(1, accepted(1, 1), at(1));
        r.on_event(
            1, hft::OrderExecuted{1, 1, 1, 1, hft::Side::buy, 1, 100, 5, 0, hft::Liquidity::maker},
            at(2));
    });
    EXPECT_FALSE(ok.failed()) << ok.diagnostic();
    EXPECT_EQ(ok.counters(Phase::measurement).fills, 1U);
    EXPECT_EQ(ok.latencies().final_fill.count(), 1U);
    EXPECT_EQ(ok.latencies().final_fill.min(), 2U);
    EXPECT_EQ(ok.latencies().partial_fill.count(), 0U);
    const auto fill = [](std::uint64_t trade, std::uint64_t quantity, std::uint64_t leaves) {
        return hft::OrderExecuted{1,     1,   1,        1,      hft::Side::buy,
                                  trade, 100, quantity, leaves, hft::Liquidity::maker};
    };
    const auto partial_fills = [&](std::uint64_t second_trade) {
        return run([&](Runner& r) {
            r.on_event(1, accepted(1, 1), at(1));
            r.on_event(1, fill(4, 2, 3), at(2));
            r.on_event(1, fill(second_trade, 1, 2), at(3));
        });
    };
    const auto duplicate = partial_fills(4);
    EXPECT_TRUE(duplicate.failed()) << "a repeated trade ID is a duplicate fill";
    EXPECT_EQ(duplicate.counters(Phase::measurement).fills, 1U) << "not counted twice";
    EXPECT_TRUE(partial_fills(3).failed()) << "an older trade ID is a duplicate fill";
    EXPECT_EQ(duplicate.latencies().partial_fill.count(), 1U);
    const auto distinct = partial_fills(7);
    EXPECT_EQ(distinct.latencies().partial_fill.count(), 2U);
    EXPECT_EQ(distinct.latencies().final_fill.count(), 0U);
    EXPECT_FALSE(distinct.failed()) << distinct.diagnostic();
    EXPECT_EQ(distinct.counters(Phase::measurement).fills, 2U);
    // Nothing fills once the order is done, and fills never exceed its quantity (5).
    const auto after_full_fill = run([&](Runner& r) {
        r.on_event(1, accepted(1, 1), at(1));
        r.on_event(1, fill(4, 5, 0), at(2));
        r.on_event(1, fill(9, 1, 0), at(3));
    });
    EXPECT_TRUE(after_full_fill.failed()) << "a fill after the order was fully filled";
    EXPECT_EQ(after_full_fill.counters(Phase::measurement).fills, 1U) << "not counted";
    EXPECT_TRUE(run([&](Runner& r) {
                    r.on_event(1, accepted(1, 1), at(1));
                    r.mark_sent(at(10 * ms));
                    r.mark_sent(at(20 * ms));
                    r.on_event(1, hft::OrderCancelled{1, 3, 1, 1, 1, 5}, at(21 * ms));
                    r.on_event(1, fill(9, 1, 4), at(22 * ms));
                }).failed())
        << "a fill after the order was cancelled";
    const auto fills = [&](std::uint64_t first, std::uint64_t second) {
        return run([&](Runner& r) {
            r.on_event(1, accepted(1, 1), at(1));
            r.on_event(1, fill(4, first, 5 - first), at(2));
            r.on_event(1, fill(5, second, 0), at(3));
        });
    };
    const auto overfill = fills(3, 3);
    EXPECT_TRUE(overfill.failed()) << "fills total 6 of an order for 5";
    EXPECT_NE(overfill.diagnostic().find("fills 3 of 2 remaining"), std::string::npos)
        << overfill.diagnostic();
    const auto exact = fills(3, 2);
    EXPECT_FALSE(exact.failed()) << exact.diagnostic();
    EXPECT_EQ(exact.counters(Phase::measurement).fills, 2U);
    // leavesQuantity must match the order's own remainder, in both directions.
    const auto leaves = [&](std::uint64_t quantity, std::uint64_t reported) {
        return run([&](Runner& r) {
            r.on_event(1, accepted(1, 1), at(1));
            r.on_event(1, fill(4, quantity, reported), at(2));
        });
    };
    const auto premature = leaves(2, 0);
    EXPECT_TRUE(premature.failed()) << "leaves=0 while 3 of 5 remain";
    EXPECT_NE(premature.diagnostic().find("leavesQuantity=0 but 3 remain"), std::string::npos)
        << premature.diagnostic();
    EXPECT_EQ(premature.counters(Phase::measurement).fills, 0U) << "not counted";
    const auto lingering = leaves(5, 1);
    EXPECT_TRUE(lingering.failed()) << "leaves=1 after an exact fill of 5";
    EXPECT_NE(lingering.diagnostic().find("leavesQuantity=1 but 0 remain"), std::string::npos)
        << lingering.diagnostic();
    EXPECT_EQ(lingering.counters(Phase::measurement).fills, 0U) << "not counted";
}

// The route read first alternates, so neither route always waits for the other's
// backlog of up to `cap` events.
TEST(WorkloadRunner, DrainRoutesAlternatesTheFirstRoute) {
    Runner runner(spec(), small_plan());
    runner.start(t0);
    std::vector<std::uint32_t> order;
    const auto poll = [&](std::uint32_t route) -> std::optional<hft::OrderEvent> {
        order.push_back(route);
        return std::nullopt;
    };
    const auto now = [] { return at(0); };
    std::uint32_t first = 0;
    for (int pass = 0; pass < 3; ++pass)
        EXPECT_EQ(hft::workload::drain_routes(runner, 2, first, 64, poll, now), 0U);
    EXPECT_EQ(order, (std::vector<std::uint32_t>{1, 2, 2, 1, 1, 2}));
    EXPECT_EQ(first, 1U);
}

TEST(WorkloadRunner, MetadataRecordsSpecDigestsAndCounters) {
    const auto s = file_spec("repeat.txt");
    Runner runner(s, hft::workload::generate(s));
    const auto text = hft::workload::metadata(runner, {"commit=abc"});
    for (const auto* key : {"format=2\n",
                            "spec.seed=4242\n",
                            "spec.clients=1\n",
                            "planDigest=",
                            "offeredRate=300\n",
                            "measurement.scheduled=150\n",
                            "warmup.scheduled=30\n",
                            "total.sendFailed=0\n",
                            "invariants=ok\n",
                            "diagnostic=none\n",
                            "commit=abc\n",
                            "latency.unit=ns\n",
                            "latency.clock=steady_clock(CLOCK_MONOTONIC)\n",
                            "histogram.lowestNs=1\n",
                            "histogram.highestNs=3600000000000\n",
                            "histogram.significantDigits=3\n",
                            "latency.response.all.count=0\n",
                            "latency.response.all.p50=none\n",
                            "latency.response.all.denominator=150\n",
                            "latency.response.all.p99.all=unobserved\n",
                            "latency.service.all.denominator=0\n",
                            "latency.sendLag.overflow=0\n",
                            "measurementWallNs=0\n",
                            "achievedAnswerRate=0\n"})
        EXPECT_NE(text.find(key), std::string::npos) << key;
}

// Issue #23: which answers become latency samples, and of what.
TEST(WorkloadLatency, OnlyOnTimeMeasurementAnswersAreSamples) {
    Runner runner(spec(), small_plan());
    runner.start(t0);
    // Command 1: attempt on schedule, published 1 ms later, answered at 3 ms.
    runner.mark_sent(at(0), at(1 * ms));
    runner.on_event(1, accepted(1, 1), at(3 * ms));
    // Command 2: attempt 2 ms late; never answered on time.
    ASSERT_NE(runner.due(at(12 * ms)), nullptr);
    runner.mark_sent(at(12 * ms), at(12 * ms));
    runner.tick(at(23 * ms));
    runner.on_event(1, accepted(2, 2), at(24 * ms)); // late answer: no sample
    // Command 3: the cancel, rejected UnknownOrder 1 ms after its send.
    ASSERT_NE(runner.due(at(24 * ms)), nullptr);
    runner.mark_sent(at(24 * ms), at(24 * ms));
    runner.on_event(1,
                    hft::OrderRejected{1, 3, 1, hft::RequestType::cancel_order,
                                       hft::RejectReason::unknown_order},
                    at(25 * ms));
    ASSERT_FALSE(runner.failed()) << runner.diagnostic();
    const auto& l = runner.latencies();
    const auto& c = runner.counters(Phase::measurement);
    EXPECT_EQ(c.timed_out, 1U);
    EXPECT_EQ(c.late_responses, 1U);
    ASSERT_EQ(l.service[0].count(), 1U) << "the timed-out accept is not a sample";
    EXPECT_TRUE(l.service[0].equivalent(l.service[0].min(), 2 * ms)) << "published -> answer";
    EXPECT_TRUE(l.response[0].equivalent(l.response[0].min(), 3 * ms)) << "scheduled -> answer";
    EXPECT_EQ(l.service[1].count(), 0U);
    ASSERT_EQ(l.service[2].count(), 1U) << "rejects are answers, in their own histogram";
    EXPECT_TRUE(l.service[2].equivalent(l.service[2].min(), 1 * ms));
    EXPECT_TRUE(l.response[2].equivalent(l.response[2].min(), 5 * ms));
    EXPECT_EQ(runner.reject_reasons(Phase::measurement)[9], 1U) << "UnknownOrder";
    EXPECT_EQ(l.send_lag.count(), 3U);
    EXPECT_TRUE(l.send_lag.equivalent(l.send_lag.max(), 4 * ms)) << "the cancel: 24 - 20 ms";
    EXPECT_EQ(l.offer.count(), 3U);
    EXPECT_TRUE(l.offer.equivalent(l.offer.max(), 1 * ms));
    EXPECT_EQ(runner.check_invariants(), "");
    // Censored percentiles over the 3 sent: p50 is the 2nd sample; p99 falls on
    // the timed-out command, so it is unobserved.
    const auto all = l.all_service();
    EXPECT_EQ(all.censored_percentile(hft::p50, 3, 10 * ms),
              all.percentile(hft::Quantile{100'000}));
    EXPECT_FALSE(all.censored_percentile(hft::p99, 3, 10 * ms).has_value());
    const auto text = hft::workload::metadata(runner, {});
    EXPECT_NE(text.find("latency.service.all.p99.all=unobserved\n"), std::string::npos);
    EXPECT_NE(text.find("measurement.rejected.unknownOrder=1\n"), std::string::npos);
    EXPECT_NE(text.find("latency.service.all.count=2\n"), std::string::npos);
}

TEST(WorkloadLatency, SendFailuresUnsentWarmupAndCleanupAreNotSamples) {
    auto plan = small_plan();
    plan.commands[0].phase = Phase::warmup;
    Runner runner(spec(), plan);
    runner.start(t0);
    runner.mark_sent(at(0));
    runner.on_event(1, accepted(1, 1), at(1 * ms)); // warm-up answer
    ASSERT_NE(runner.due(at(10 * ms)), nullptr);
    runner.mark_send_failed(at(15 * ms), true);
    runner.tick(at(150 * ms)); // the cancel becomes unsent
    const auto& l = runner.latencies();
    EXPECT_EQ(l.all_response().count(), 0U);
    EXPECT_EQ(l.all_service().count(), 0U);
    EXPECT_EQ(l.send_lag.count(), 0U) << "no measurement command was published";
    runner.begin_cleanup(at(150 * ms));
    ASSERT_NE(runner.due(at(150 * ms)), nullptr);
    runner.mark_sent(at(151 * ms));
    runner.on_event(1, hft::OrderCancelled{1, 4, 1, 1, 1, 5}, at(152 * ms));
    EXPECT_TRUE(runner.cleanup_settled());
    EXPECT_EQ(l.all_service().count(), 0U) << "cleanup is not measured";
    EXPECT_EQ(l.send_lag.count(), 0U);
    EXPECT_EQ(runner.check_invariants(), "");
    const auto text = hft::workload::metadata(runner, {});
    EXPECT_NE(text.find("latency.response.all.denominator=2\n"), std::string::npos);
    EXPECT_NE(text.find("latency.response.all.p50.all=unobserved\n"), std::string::npos);
}

// PR #59 review: a command sent 1 ms before drain end is timed out after 1 ms,
// not after the 10 ms response timeout. Its missing answer could have taken 2 ms,
// so it may rank ahead of a recorded 5 ms answer: the 5 ms bucket must not be
// reported as a known all-command percentile on either clock.
TEST(WorkloadLatency, DrainLimitedTimeoutBoundsTheCensoredPercentiles) {
    auto plan = small_plan();
    plan.commands.resize(2);
    plan.commands[1].scheduled = 149 * ms; // drain ends at 150 ms
    Runner runner(spec(), plan);
    runner.start(t0);
    runner.mark_sent(at(0));
    runner.on_event(1, accepted(1, 1), at(5 * ms)); // a 5 ms answer on both clocks
    ASSERT_NE(runner.due(at(149 * ms)), nullptr);
    runner.mark_sent(at(149 * ms));
    runner.tick(at(150 * ms));
    ASSERT_FALSE(runner.failed()) << runner.diagnostic();
    const auto& c = runner.counters(Phase::measurement);
    EXPECT_EQ(c.timed_out, 1U);
    EXPECT_EQ(runner.check_invariants(), "");
    const auto& l = runner.latencies();
    ASSERT_EQ(l.all_service().count(), 1U);
    EXPECT_TRUE(l.all_service().equivalent(l.all_service().min(), 5 * ms));
    // Over 2 commands p50 is the 5 ms sample, which a 10 ms bound would admit.
    ASSERT_TRUE(l.all_service().censored_percentile(hft::p50, 2, 10 * ms).has_value());
    const auto text = hft::workload::metadata(runner, {});
    EXPECT_NE(text.find("latency.service.all.denominator=2\n"), std::string::npos);
    EXPECT_EQ(runner.censoring_bounds().service, 1 * ms);
    EXPECT_EQ(runner.censoring_bounds().response, 1 * ms);
    EXPECT_NE(text.find("latency.service.all.censorBoundNs=1000000\n"), std::string::npos);
    EXPECT_NE(text.find("latency.service.all.p50.all=unobserved\n"), std::string::npos) << text;
    EXPECT_NE(text.find("latency.response.all.p50.all=unobserved\n"), std::string::npos);
    // The successful-sample distribution itself is unchanged.
    EXPECT_NE(text.find("latency.service.all.count=1\n"), std::string::npos);
    EXPECT_EQ(text.find("latency.service.all.p50=none\n"), std::string::npos);
}

TEST(WorkloadLatency, OverflowIsCountedAndFailsTheInvariants) {
    auto plan = small_plan();
    plan.commands.resize(1);
    Runner runner(spec(), plan);
    runner.start(t0);
    // A send attempted more than an hour after its schedule: beyond the range.
    const auto late = hft::LatencyHistogram::default_highest_ns + 1;
    runner.mark_sent(at(late), at(late));
    const auto& l = runner.latencies();
    EXPECT_EQ(l.send_lag.count(), 0U);
    EXPECT_EQ(l.send_lag.overflow(), 1U);
    EXPECT_EQ(l.offer.count(), 1U);
    EXPECT_NE(runner.check_invariants().find("overflow"), std::string::npos);
    EXPECT_NE(hft::workload::metadata(runner, {}).find("latency.sendLag.overflow=1\n"),
              std::string::npos);
}

TEST(WorkloadLatency, AcceptanceUsesPublicationWindow) {
    for (const auto published : {9U, 10U, 19U, 20U}) {
        Runner runner(spec({{"warmupMs", "10"}, {"measureMs", "10"}}), small_plan());
        runner.start(t0);
        runner.mark_sent(at(0), at(published * ms));
        runner.on_event(1, accepted(1, 1), at((published + 1) * ms));
        EXPECT_EQ(runner.latencies().accepted_ack.count(), published >= 10 && published < 20);
    }
}

TEST(WorkloadLatency, HistogramFilesRoundTrip) {
    Runner runner(spec(), small_plan());
    runner.start(t0);
    runner.mark_sent(at(0), at(1 * ms));
    runner.on_event(1, accepted(1, 1), at(3 * ms));
    const auto dir = ::testing::TempDir() + "workload-histograms";
    std::filesystem::create_directories(dir);
    hft::workload::write_histograms(runner, dir);
    std::ifstream raw(dir + "/histograms.txt");
    ASSERT_TRUE(raw);
    std::string line;
    std::getline(raw, line);
    ASSERT_EQ(line.rfind("#", 0), 0U);
    std::getline(raw, line);
    std::map<std::string, std::uint64_t> counts;
    while (raw.peek() != EOF) {
        std::string name;
        const auto h = hft::LatencyHistogram::read_raw(raw, &name);
        counts[name] = h.count();
    }
    EXPECT_EQ(counts.size(), 13U);
    EXPECT_EQ(counts["ack.accepted"], 1U);
    EXPECT_EQ(counts["response.all"], 1U);
    EXPECT_EQ(counts["service.accepted"], 1U);
    EXPECT_EQ(counts["service.rejected"], 0U);
    EXPECT_EQ(counts["sendLag"], 1U);
    for (const auto& [name, count] : counts) {
        std::ifstream hgrm(dir + "/" + name + ".hgrm");
        EXPECT_TRUE(hgrm) << name;
    }
}
} // namespace
