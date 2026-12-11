// The measured workload path allocates nothing (issue #23, AGENTS.md): sending,
// receiving, timeouts and latency recording run on storage reserved before
// start(). Isolated executable: it replaces global operator new to count calls.
// HdrHistogram allocates with calloc only in its constructor, which this test
// does not intercept; its record path is an array increment.
#include "hft/workload.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdlib>
#include <new>
#include <optional>
#include <sstream>
#include <vector>

namespace {
std::atomic<bool> counting{false};
std::atomic<std::size_t> allocations{0};
} // namespace

void* operator new(std::size_t size) {
    if (counting.load(std::memory_order_relaxed))
        allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(size == 0 ? 1 : size))
        return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try {
        return ::operator new(size);
    } catch (...) {
        return nullptr;
    }
}
void* operator new[](std::size_t size, const std::nothrow_t& tag) noexcept {
    return ::operator new(size, tag);
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { std::free(p); }

namespace {
using namespace std::chrono_literals;
using hft::workload::Nanos;
using hft::workload::Phase;
using hft::workload::Runner;

const Runner::TimePoint t0 = Runner::TimePoint{} + 1h;
Runner::TimePoint at(Nanos offset) { return t0 + std::chrono::nanoseconds(offset); }

hft::workload::Spec spec() {
    std::istringstream input("name=alloc\nseed=23\nsymbolId=1\nclients=2\nprofile=steady\n"
                             "rate=2000\nwarmupMs=50\nmeasureMs=200\ndrainMs=100\n"
                             "sendTimeoutMs=5\nresponseTimeoutMs=10\nlateThresholdUs=100\n"
                             "cancelPercent=20\nunknownCancelPercent=5\npriceMin=95\n"
                             "priceMax=105\nquantityMin=1\nquantityMax=20\nmaxCommands=10000\n");
    return hft::workload::parse_spec(input);
}

// The terminal answer for each command, built before counting starts. NewOrders
// are accepted (and some fill), cancels are rejected UnknownOrder, which is a
// valid answer to any cancel.
hft::OrderEvent answer_for(const hft::workload::PlannedCommand& c, std::uint64_t index) {
    if (const auto* o = std::get_if<hft::NewOrder>(&c.command))
        return hft::OrderAccepted{c.sender, o->client_order_id, index + 1,  o->symbol_id,
                                  o->side,  o->price_ticks,     o->quantity};
    const auto& cancel = std::get<hft::CancelOrder>(c.command);
    return hft::OrderRejected{c.sender, cancel.client_order_id, cancel.symbol_id,
                              hft::RequestType::cancel_order, hft::RejectReason::unknown_order};
}

TEST(WorkloadAllocations, WarmupAndMeasurementPathUsesReservedStorage) {
    const auto s = spec();
    Runner runner(s, hft::workload::generate(s));
    const auto& commands = runner.plan().commands;
    std::vector<std::optional<hft::OrderEvent>> answers;
    answers.reserve(commands.size());
    for (std::size_t i = 0; i < commands.size(); ++i)
        answers.emplace_back(answer_for(commands[i], i));
    // One fill for the first NewOrder, one command answered only after its
    // timeout, and one send failure: every accounting branch of the loop.
    std::size_t first_order = 0;
    while (!std::holds_alternative<hft::NewOrder>(commands[first_order].command))
        ++first_order;
    const auto& order = std::get<hft::NewOrder>(commands[first_order].command);
    const hft::OrderEvent fill = hft::OrderExecuted{commands[first_order].sender,
                                                    order.client_order_id,
                                                    first_order + 1,
                                                    order.symbol_id,
                                                    order.side,
                                                    1,
                                                    order.price_ticks,
                                                    1,
                                                    order.quantity - 1,
                                                    hft::Liquidity::maker};
    const std::size_t late = commands.size() / 2, failed = late + 1;
    const std::size_t measured =
        runner.counters(Phase::warmup).scheduled + runner.counters(Phase::measurement).scheduled;
    ASSERT_GT(measured, late + 26);

    runner.start(t0);
    counting = true;
    Nanos now = 0;
    for (std::size_t i = 0; i < measured; ++i) {
        now = commands[i].scheduled;
        const auto* due = runner.due(at(now));
        if (due == nullptr) {
            counting = false;
            FAIL() << "command " << i << " not due";
        }
        if (i == failed) {
            runner.mark_send_failed(at(now + 5'000), true);
            continue;
        }
        runner.mark_sent(at(now), at(now + 2'000));
        if (i != late) { // `late` is answered 25 commands (12.5 ms) later, past its 10 ms timeout
            std::size_t polled = 0;
            const auto poll = [&]() -> std::optional<hft::OrderEvent> {
                return polled++ == 0 ? answers[i] : std::nullopt;
            };
            hft::workload::drain_route(runner, commands[i].sender, hft::workload::drain_cap, poll,
                                       [&] { return at(now + 50'000); });
        }
        if (i == first_order)
            runner.on_event(commands[i].sender, fill, at(now + 60'000));
        if (i == late + 25)
            runner.on_event(commands[late].sender, *answers[late], at(now + 70'000));
        runner.tick(at(now + 80'000));
    }
    (void)runner.settled(at(now + 100'000));
    counting = false;

    EXPECT_EQ(allocations.load(), 0U);
    ASSERT_FALSE(runner.failed()) << runner.diagnostic();
    EXPECT_EQ(runner.check_invariants(), "");
    const auto& m = runner.counters(Phase::measurement);
    EXPECT_EQ(m.timed_out, 1U);
    EXPECT_EQ(m.late_responses, 1U);
    EXPECT_EQ(m.send_failed, 1U);
    EXPECT_EQ(m.fills, first_order < runner.counters(Phase::warmup).scheduled ? 0U : 1U);
    const auto& l = runner.latencies();
    EXPECT_EQ(l.all_service().count(), m.responses);
    EXPECT_EQ(l.send_lag.count(), m.sent);
}
} // namespace
