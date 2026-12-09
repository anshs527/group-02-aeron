#include "hft/gateway.hpp"
#include "hft/order_book.hpp"
#include "hft/scripted_client.hpp"

#include <gtest/gtest.h>

#include <array>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <span>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
using namespace std::chrono_literals;
using hft::ScriptedClient;
using hft::ScriptStatus;
const ScriptedClient::TimePoint now{};
std::string read_file(const char* path) {
    std::ifstream input(path);
    if (!input)
        throw std::runtime_error(std::string("cannot open acceptance fixture ") + path);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
std::string fixture() { return read_file(HFT_ACCEPTANCE_FIXTURE); }
std::string replace_fixture() { return read_file(HFT_REPLACE_FIXTURE); }
hft::Scenario parse(const std::string& text) {
    std::istringstream input(text);
    return hft::parse_scenario(input);
}
hft::Scenario scenario() { return parse(fixture()); }
std::string replace_once(std::string text, const std::string& from, const std::string& to) {
    auto pos = text.find(from);
    if (pos == std::string::npos)
        throw std::runtime_error("missing test substitution " + from);
    text.replace(pos, from.size(), to);
    return text;
}
void invalid_fixture(const std::string& text) {
    try {
        static_cast<void>(parse(text));
        FAIL() << "accepted invalid fixture";
    } catch (const std::invalid_argument& error) {
        EXPECT_NE(std::string(error.what()).find("fixture line "), std::string::npos);
    }
}
void deliver(ScriptedClient& client, std::size_t step, std::size_t response,
             ScriptedClient::TimePoint time = now) {
    const auto& e = client.scenario().steps()[step].responses[response];
    client.on_event(e.recipient, e.message, time);
}
void reach_step(ScriptedClient& client, std::size_t target) {
    client.start(now, 100ms);
    for (std::size_t step = 0; step < target; ++step) {
        client.mark_sent(now);
        for (std::size_t i = 0; i < client.scenario().steps()[step].responses.size(); ++i)
            deliver(client, step, i);
    }
}
TEST(ScenarioParser, ReadsRealFixtureAndMetadata) {
    auto s = scenario();
    EXPECT_EQ(s.name(), "partial_fill_then_cancel");
    EXPECT_EQ(s.version(), 1);
    EXPECT_EQ(s.symbol_id(), 1U);
    EXPECT_GT(s.line(), 0U);
    ASSERT_EQ(s.requirements().size(), 7U);
    EXPECT_EQ(s.requirements()[3].source, "origin/keshav-issue-4");
    EXPECT_EQ(s.requirements()[0].status, "pending-review");
    ASSERT_EQ(s.steps().size(), 3U);
    EXPECT_EQ(std::get<hft::NewOrder>(s.steps()[0].command.message),
              (hft::NewOrder{1, 101, 1, hft::Side::sell, 100, 10}));
    EXPECT_EQ(std::get<hft::NewOrder>(s.steps()[1].command.message),
              (hft::NewOrder{2, 201, 1, hft::Side::buy, 100, 4}));
    EXPECT_EQ(std::get<hft::CancelOrder>(s.steps()[2].command.message),
              (hft::CancelOrder{1, 102, 101, 1}));
    EXPECT_EQ(s.steps()[1].gate, (std::vector<std::string>{"2a", "2b", "2c"}));
    EXPECT_EQ(s.steps()[1].responses[1].pending, (std::vector<std::string>{"Q-7", "Q-8"}));
    EXPECT_EQ(s.steps()[2].command.pending, (std::vector<std::string>{"B-2"}));
    ASSERT_EQ(s.steps()[1].book.resting.size(), 1U);
    const auto& resting = s.steps()[1].book.resting.front();
    EXPECT_EQ(resting.side, hft::Side::sell);
    EXPECT_EQ(resting.price_ticks, 100);
    EXPECT_EQ(resting.order_id, 1U);
    EXPECT_EQ(resting.client_id, 1U);
    EXPECT_EQ(resting.client_order_id, 101U);
    EXPECT_EQ(resting.leaves_quantity, 6U);
    EXPECT_TRUE(s.steps()[2].book.resting.empty());
    EXPECT_GT(s.steps()[1].gate_line, s.steps()[1].responses.back().line);
    EXPECT_GT(resting.line, s.steps()[1].book.line);
    EXPECT_EQ(parse(replace_once(fixture(), "version=1", "version=2")).version(), 2);
}
TEST(ScenarioParser, RejectsMalformedGrammarAndStructure) {
    const std::pair<std::string, std::string> changes[] = {
        {"schemaId=421", "schemaId=422"},
        {"version=1", "version=0"},
        {"version=1", "version=3"},
        {"step: n=2", "step: n=3"},
        {"step: n=1", "step: n=1 extra=1"},
        {"step: n=1", "step: n=1 n=1"},
        {"step: n=1", "step: n="},
        {"step: n=1", "step: n==1"},
        {"step: n=1", "step: n=1 # inline"},
        {"step: n=1", "unknown: n=1"},
        {"from=1", "from=2"},
        {"to=1", "to=2"},
        {"msg=NewOrder", "msg=ReplaceOrder"},
        {"msg=OrderAccepted", "msg=OrderRejected"},
        {"priceTicks=100", ""},
        {"side=Sell", "side=sell"},
        {"liquidity=Maker", "liquidity=Unknown"},
        {"ref=2a", "ref=1a"},
        {"ref=1a", "ref=1a,other"},
        {"wait=2a,2b,2c", "wait=2a,2b"},
        {"wait=2a,2b,2c", "wait=2a,2b,3a"},
        {"wait=2a,2b,2c", "wait=2a,2b,2b"},
        {"wait=1a", "wait=1a,"},
        {"pending=Q-6", "pending=Unknown"},
        {"pending=Q-6", "pending=Q-6,Q-6"},
        {"id=B-2", "id=B-1"},
        {"id=B-2", "id=B-2,other"},
        {"status=pending-review", "status=approved"},
        {"book: symbolId=1 resting=1", "book: symbolId=2 resting=1"},
        {"book: symbolId=1 resting=1", "book: symbolId=1 resting=0"},
        {"book: symbolId=1 resting=1", "book: symbolId=1 resting=2"},
        {"cmd: from=1", "expect: from=1"},
        {"clientOrderId=101 symbolId=1", "clientOrderId=101 symbolId=2"},
        {"orderId=1 symbolId=1", "orderId=1 symbolId=2"},
    };
    for (const auto& [from, to] : changes) {
        SCOPED_TRACE(from + " -> " + to);
        invalid_fixture(replace_once(fixture(), from, to));
    }
    invalid_fixture("");
    invalid_fixture("# comment only\n");
    auto text = fixture();
    invalid_fixture(text.substr(0, text.find("book: symbolId=1 resting=0")));
    invalid_fixture(text + "step: n=4\n");
    invalid_fixture(text + "\r\n");
    invalid_fixture(text + std::string(1, static_cast<char>(0xff)));
    invalid_fixture(replace_once(text, "step: n=1",
                                 "requires: id=X rule=x status=pending-review\nstep: "
                                 "n=1\nrequires: id=Y rule=y status=pending-review"));
    auto first_expect = text.find("expect:");
    auto first_gate = text.find("gate:");
    text.erase(first_expect, first_gate - first_expect);
    invalid_fixture(text);
}
TEST(ScenarioParser, EnforcesIntegerSyntaxAndRanges) {
    for (const auto* value : {"0", "00", "01", "-1", "+1", "1.5", "1e2", "1x",
                              "18446744073709551615", "18446744073709551616"}) {
        SCOPED_TRACE(value);
        invalid_fixture(replace_once(fixture(), "quantity=10", std::string("quantity=") + value));
    }
    invalid_fixture(replace_once(fixture(), "from=1", "from=4294967295"));
    invalid_fixture(replace_once(fixture(), "from=1", "from=4294967296"));
    invalid_fixture(replace_once(fixture(), "priceTicks=100", "priceTicks=9223372036854775808"));
    invalid_fixture(replace_once(fixture(), "priceTicks=100", "priceTicks=0"));
    invalid_fixture(replace_once(fixture(), "leavesQuantity=10", "leavesQuantity=0"));
    invalid_fixture(replace_once(fixture(), "fillQuantity=4", "fillQuantity=0"));
    invalid_fixture(replace_once(fixture(), "cancelledQuantity=6", "cancelledQuantity=0"));
    EXPECT_NO_THROW(parse(replace_once(fixture(), "quantity=10", "quantity=18446744073709551614")));
    EXPECT_NO_THROW(
        parse(replace_once(fixture(), "priceTicks=100", "priceTicks=9223372036854775807")));
    EXPECT_NO_THROW(parse(replace_once(fixture(), "leavesQuantity=6 liquidity=Maker",
                                       "leavesQuantity=0 liquidity=Maker")));
    auto high_id = replace_once(fixture(), "cmd: from=1 msg=NewOrder clientId=1",
                                "cmd: from=4294967294 msg=NewOrder clientId=4294967294");
    EXPECT_NO_THROW(parse(high_id));
}
TEST(ScenarioParser, ReportsExactLineAndReadFailure) {
    try {
        static_cast<void>(parse("scenario: name=x schemaId=421 version=1 symbolId=1\nstep: n=2\n"));
        FAIL() << "expected invalid step number";
    } catch (const std::invalid_argument& e) {
        EXPECT_NE(std::string(e.what()).find("line 2:"), std::string::npos);
    }
    std::istringstream broken(fixture());
    broken.setstate(std::ios::badbit);
    EXPECT_THROW(hft::parse_scenario(broken), std::invalid_argument);
}
TEST(ScenarioParser, ReadsReplaceFixture) {
    const auto s = parse(replace_fixture());
    EXPECT_EQ(s.name(), "replace_priority_and_fills");
    EXPECT_EQ(s.version(), 2);
    ASSERT_EQ(s.steps().size(), 12U);
    EXPECT_EQ(std::get<hft::ReplaceOrder>(s.steps()[2].command.message),
              (hft::ReplaceOrder{1, 102, 101, 1, 100, 6}));
    EXPECT_EQ(std::get<hft::OrderReplaced>(s.steps()[2].responses[0].message),
              (hft::OrderReplaced{1, 102, 101, 1, 1, hft::Side::sell, 100, 6, 6,
                                  hft::QueuePriority::retained}));
    EXPECT_EQ(std::get<hft::OrderReplaced>(s.steps()[10].responses[0].message),
              (hft::OrderReplaced{1, 106, 101, 1, 1, hft::Side::sell, 97, 5, 0,
                                  hft::QueuePriority::lost}));
    EXPECT_EQ(std::get<hft::OrderRejected>(s.steps()[7].responses[0].message),
              (hft::OrderRejected{1, 105, 1, hft::RequestType::replace_order,
                                  hft::RejectReason::duplicate_client_order_id}));
    EXPECT_EQ(std::get<hft::OrderRejected>(s.steps()[11].responses[0].message),
              (hft::OrderRejected{1, 107, 1, hft::RequestType::cancel_order,
                                  hft::RejectReason::order_already_done}));
    EXPECT_TRUE(s.steps().back().book.resting.empty());
}
TEST(ScenarioParser, RejectsMalformedReplaceMessages) {
    const std::pair<std::string, std::string> changes[] = {
        // Replace messages and ReplaceOrder rejects exist only from version 2.
        {"version=2", "version=1"},
        {"priority=Retained", "priority=retained"},
        {"priority=Lost", "priority=Kept"},
        {"leavesQuantity=6 priority=Retained", "leavesQuantity=6"},
        {"replaceClientOrderId=102", "clientOrderId=102"},
        {"quantity=6 pending=R-1", "pending=R-1"},
        {"origClientOrderId=101 symbolId=1 priceTicks=100 quantity=6",
         "origClientOrderId=0 symbolId=1 priceTicks=100 quantity=6"},
        {"requestType=ReplaceOrder", "requestType=Replace"},
        {"rejectReason=DuplicateClientOrderId", "rejectReason=Duplicate"},
        {"rejectReason=DuplicateClientOrderId", "reason=DuplicateClientOrderId"},
        {"clientOrderId=105 symbolId=1 requestType", "clientOrderId=105 requestType"},
        {"clientOrderId=105 symbolId=1 requestType", "clientOrderId=105 symbolId=2 requestType"},
        {"to=1 msg=OrderRejected clientId=1", "to=1 msg=OrderRejected clientId=2"},
    };
    for (const auto& [from, to] : changes) {
        SCOPED_TRACE(from + " -> " + to);
        invalid_fixture(replace_once(replace_fixture(), from, to));
    }
    // Version 1 fixtures may still expect NewOrder and CancelOrder rejects.
    auto v1 = replace_once(fixture(),
                           "msg=OrderCancelled clientId=1 cancelClientOrderId=102 "
                           "origClientOrderId=101 orderId=1 symbolId=1 "
                           "cancelledQuantity=6",
                           "msg=OrderRejected clientId=1 clientOrderId=102 symbolId=1 "
                           "requestType=CancelOrder rejectReason=UnknownOrder");
    EXPECT_EQ(std::get<hft::OrderRejected>(parse(v1).steps()[2].responses[0].message).reason,
              hft::RejectReason::unknown_order);
    invalid_fixture(replace_once(v1, "requestType=CancelOrder", "requestType=ReplaceOrder"));
}

// The replace fixture is the oracle for the transport-free path: each command is
// encoded, validated by the client's gateway session and applied to the book.
// The single emission stream also fixes the cross-client order (README, Q-8).
struct BookSink final : hft::CommandSink {
    hft::OrderBook book{1};
    std::vector<hft::OrderEvent> events;
    void submit(const hft::NewOrder& order) override { book.submit(order, events); }
    void cancel(const hft::CancelOrder& request) override { book.cancel(request, events); }
    void replace(const hft::ReplaceOrder& request) override { book.replace(request, events); }
};
TEST(ReplaceFixture, GatewayAndEngineReproduceEveryStep) {
    const auto s = parse(replace_fixture());
    BookSink sink;
    const std::array<std::uint32_t, 1> symbols{1};
    hft::GatewaySession first(1, symbols, sink), second(2, symbols, sink);
    for (const auto& step : s.steps()) {
        SCOPED_TRACE("step " + std::to_string(step.number));
        sink.events.clear();
        auto frame = std::visit(
            [](const auto& command) {
                using T = std::decay_t<decltype(command)>;
                const auto bytes = [&] {
                    if constexpr (std::is_same_v<T, hft::NewOrder>)
                        return hft::encode_order(command);
                    else if constexpr (std::is_same_v<T, hft::CancelOrder>)
                        return hft::encode_cancel_order(command);
                    else
                        return hft::encode_replace_order(command);
                }();
                return std::vector<char>(bytes.begin(), bytes.end());
            },
            step.command.message);
        auto& session = step.command.sender == 1 ? first : second;
        const auto outcome = session.on_frame(std::span<char>(frame.data(), frame.size()));
        ASSERT_NE(outcome.action, hft::GatewayAction::session_closed);
        ASSERT_FALSE(outcome.reject);
        ASSERT_EQ(sink.events.size(), step.responses.size());
        for (std::size_t i = 0; i < step.responses.size(); ++i) {
            EXPECT_EQ(sink.events[i], step.responses[i].message) << step.responses[i].ref;
            EXPECT_EQ(std::visit([](const auto& e) { return e.client_id; }, sink.events[i]),
                      step.responses[i].recipient);
        }
        std::vector<hft::ExpectedRestingOrder> actual;
        for (const auto side : {hft::Side::buy, hft::Side::sell})
            for (const auto& o : sink.book.resting(side))
                actual.push_back({o.side, o.price_ticks, o.order_id, o.client_id, o.client_order_id,
                                  o.leaves_quantity, 0});
        ASSERT_EQ(actual.size(), step.book.resting.size());
        for (std::size_t i = 0; i < actual.size(); ++i) {
            const auto& want = step.book.resting[i];
            EXPECT_EQ(std::tie(actual[i].side, actual[i].price_ticks, actual[i].order_id,
                               actual[i].client_id, actual[i].client_order_id,
                               actual[i].leaves_quantity),
                      std::tie(want.side, want.price_ticks, want.order_id, want.client_id,
                               want.client_order_id, want.leaves_quantity))
                << "line " << want.line;
        }
    }
    EXPECT_EQ(sink.book.live_order_count(), 0U);
}
TEST(ScriptedClient, RunsReplaceFixtureAndComparesEveryReplacedField) {
    // Parse once: parsing dominates this test's time under ASan.
    const auto parsed = parse(replace_fixture());
    const auto run = [&](std::size_t step, auto mutate) {
        ScriptedClient client(parsed);
        reach_step(client, step);
        client.mark_sent(now);
        const auto& expected = client.scenario().steps()[step].responses[0];
        auto changed = std::get<hft::OrderReplaced>(expected.message);
        mutate(changed);
        client.on_event(expected.recipient, changed, now);
        return client;
    };
    {
        ScriptedClient client(parsed);
        reach_step(client, client.scenario().steps().size());
        EXPECT_EQ(client.status(), ScriptStatus::complete) << client.diagnostic();
    }
    using R = hft::OrderReplaced;
    const std::vector<std::function<void(R&)>> mutations{
        [](R& r) { r.client_id = 9; },
        [](R& r) { r.replace_client_order_id = 9; },
        [](R& r) { r.orig_client_order_id = 9; },
        [](R& r) { r.order_id = 9; },
        [](R& r) { r.symbol_id = 9; },
        [](R& r) { r.side = hft::Side::buy; },
        [](R& r) { r.price_ticks = 99; },
        [](R& r) { r.quantity = 9; },
        [](R& r) { r.leaves_quantity = 5; },
        [](R& r) { r.priority = hft::QueuePriority::lost; },
    };
    for (std::size_t i = 0; i < mutations.size(); ++i) {
        SCOPED_TRACE(i);
        const auto client = run(2, mutations[i]);
        EXPECT_EQ(client.status(), ScriptStatus::failed);
        EXPECT_NE(client.diagnostic().find("ref=3a"), std::string::npos);
        EXPECT_NE(client.diagnostic().find("OrderReplaced"), std::string::npos);
    }
    // A reject in place of the expected OrderReplaced is a mismatch too.
    ScriptedClient client(parsed);
    reach_step(client, 2);
    client.mark_sent(now);
    client.on_event(1,
                    hft::OrderRejected{1, 102, 1, hft::RequestType::replace_order,
                                       hft::RejectReason::unknown_order},
                    now);
    EXPECT_EQ(client.status(), ScriptStatus::failed);
}
TEST(ScriptedClient, ExecutesAllLegalCrossClientInterleavings) {
    const std::array<std::array<std::size_t, 3>, 3> orders{{{0, 1, 2}, {0, 2, 1}, {1, 0, 2}}};
    for (const auto& order : orders) {
        ScriptedClient client(scenario());
        EXPECT_EQ(client.status(), ScriptStatus::not_started);
        EXPECT_EQ(client.pending_command(), nullptr);
        client.start(now, 100ms);
        const auto* pending = client.pending_command();
        ASSERT_NE(pending, nullptr);
        EXPECT_EQ(pending->sender, 1U);
        EXPECT_EQ(client.pending_command(), pending);
        client.check_timeout(now + 1ms);
        EXPECT_EQ(client.pending_command(), pending);
        client.mark_sent(now + 2ms);
        EXPECT_EQ(client.pending_command(), nullptr);
        EXPECT_EQ(client.status(), ScriptStatus::awaiting_responses);
        deliver(client, 0, 0, now + 3ms);
        ASSERT_NE(client.pending_command(), nullptr);
        EXPECT_EQ(client.pending_command()->sender, 2U);
        client.mark_sent(now + 4ms);
        deliver(client, 1, order[0], now + 5ms);
        EXPECT_EQ(client.pending_command(), nullptr);
        deliver(client, 1, order[1], now + 6ms);
        EXPECT_EQ(client.pending_command(), nullptr);
        deliver(client, 1, order[2], now + 7ms);
        ASSERT_NE(client.pending_command(), nullptr);
        EXPECT_EQ(std::get<hft::CancelOrder>(client.pending_command()->message).client_order_id,
                  102U);
        client.mark_sent(now + 8ms);
        deliver(client, 2, 0, now + 9ms);
        EXPECT_EQ(client.status(), ScriptStatus::complete) << client.diagnostic();
        EXPECT_TRUE(client.diagnostic().empty());
        EXPECT_EQ(client.pending_command(), nullptr);
    }
}
TEST(ScriptedClient, RejectsWrongOrderingRecipientsAndDuplicates) {
    for (int mode = 0; mode < 5; ++mode) {
        ScriptedClient client(scenario());
        reach_step(client, 1);
        client.mark_sent(now);
        if (mode == 0)
            deliver(client, 1, 2); // B fill before B acceptance.
        if (mode == 1) {
            deliver(client, 1, 0);
            deliver(client, 1, 0);
        }
        if (mode == 2) {
            deliver(client, 1, 1);
            deliver(client, 1, 1);
        }
        if (mode == 3)
            client.on_event(99, client.scenario().steps()[1].responses[0].message, now);
        if (mode == 4)
            client.on_event(1, client.scenario().steps()[1].responses[0].message, now);
        EXPECT_EQ(client.status(), ScriptStatus::failed) << mode;
        EXPECT_NE(client.diagnostic().find("recipient="), std::string::npos);
        EXPECT_NE(client.diagnostic().find("actual="), std::string::npos);
        auto diagnostic = client.diagnostic();
        client.start(now, 1ms);
        client.mark_sent(now);
        client.fail_send("another failure");
        deliver(client, 1, 0);
        EXPECT_EQ(client.diagnostic(), diagnostic);
    }
}
// Each supported event field is mutated independently, against the real fixture oracle.
template <typename T, typename M>
void mutation(std::size_t step, std::size_t index, M T::*member, M value) {
    ScriptedClient client(scenario());
    reach_step(client, step);
    client.mark_sent(now);
    for (std::size_t i = 0; i < index; ++i)
        deliver(client, step, i);
    const auto& expected = client.scenario().steps()[step].responses[index];
    auto changed = std::get<T>(expected.message);
    changed.*member = value;
    client.on_event(expected.recipient, changed, now);
    EXPECT_EQ(client.status(), ScriptStatus::failed);
    EXPECT_NE(client.diagnostic().find("ref=" + expected.ref), std::string::npos);
    EXPECT_NE(client.diagnostic().find("expected="), std::string::npos);
    EXPECT_NE(client.diagnostic().find("actual="), std::string::npos);
}
TEST(ScriptedClient, ComparesEveryAcceptedField) {
    using T = hft::OrderAccepted;
    for (std::size_t step : {0U, 1U}) {
        mutation(step, 0, &T::client_id, std::uint32_t{9});
        mutation(step, 0, &T::client_order_id, std::uint64_t{9});
        mutation(step, 0, &T::order_id, std::uint64_t{9});
        mutation(step, 0, &T::symbol_id, std::uint32_t{9});
        mutation(step, 0, &T::side, step == 0 ? hft::Side::buy : hft::Side::sell);
        mutation(step, 0, &T::price_ticks, std::int64_t{99});
        mutation(step, 0, &T::quantity, std::uint64_t{9});
    }
}
TEST(ScriptedClient, ComparesEveryExecutionFieldForBothClients) {
    using T = hft::OrderExecuted;
    for (std::size_t i : {1U, 2U}) {
        mutation(1, i, &T::client_id, std::uint32_t{9});
        mutation(1, i, &T::client_order_id, std::uint64_t{9});
        mutation(1, i, &T::order_id, std::uint64_t{9});
        mutation(1, i, &T::symbol_id, std::uint32_t{9});
        mutation(1, i, &T::side, i == 1 ? hft::Side::buy : hft::Side::sell);
        mutation(1, i, &T::trade_id, std::uint64_t{9});
        mutation(1, i, &T::fill_price_ticks, std::int64_t{99});
        mutation(1, i, &T::fill_quantity, std::uint64_t{9});
        mutation(1, i, &T::leaves_quantity, std::uint64_t{9});
        mutation(1, i, &T::liquidity, i == 1 ? hft::Liquidity::taker : hft::Liquidity::maker);
    }
}
TEST(ScriptedClient, ComparesEveryCancellationField) {
    using T = hft::OrderCancelled;
    mutation(2, 0, &T::client_id, std::uint32_t{9});
    mutation(2, 0, &T::cancel_client_order_id, std::uint64_t{9});
    mutation(2, 0, &T::orig_client_order_id, std::uint64_t{9});
    mutation(2, 0, &T::order_id, std::uint64_t{9});
    mutation(2, 0, &T::symbol_id, std::uint32_t{9});
    mutation(2, 0, &T::cancelled_quantity, std::uint64_t{9});
}
TEST(ScriptedClient, RejectsPrematureLateRejectedAndWrongTypeEvents) {
    for (int mode = 0; mode < 5; ++mode) {
        ScriptedClient client(scenario());
        if (mode != 0)
            client.start(now, 100ms);
        if (mode >= 2)
            client.mark_sent(now);
        if (mode <= 1)
            deliver(client, 0, 0);
        if (mode == 2)
            client.on_event(1,
                            hft::OrderRejected{1, 101, 1, hft::RequestType::new_order,
                                               hft::RejectReason::invalid_price},
                            now);
        if (mode == 3)
            deliver(client, 2, 0);
        if (mode == 4) {
            deliver(client, 0, 0);
            for (std::size_t step = 1; step < 3; ++step) {
                client.mark_sent(now);
                for (std::size_t i = 0; i < client.scenario().steps()[step].responses.size(); ++i)
                    deliver(client, step, i);
            }
            ASSERT_EQ(client.status(), ScriptStatus::complete);
            deliver(client, 2, 0);
        }
        EXPECT_EQ(client.status(), ScriptStatus::failed) << mode;
    }
}
TEST(ScriptedClient, SubmissionFailuresAndInvalidLifecycleAreTerminal) {
    for (int mode = 0; mode < 5; ++mode) {
        ScriptedClient client(scenario());
        if (mode != 0)
            client.start(now, 100ms);
        if (mode == 0)
            client.mark_sent(now);
        if (mode == 1) {
            client.mark_sent(now);
            client.mark_sent(now);
        }
        if (mode == 2)
            client.start(now, 100ms);
        if (mode == 3)
            client.fail_send("publication closed");
        if (mode == 4) {
            client.mark_sent(now);
            client.fail_send("disconnected");
        }
        EXPECT_EQ(client.status(), ScriptStatus::failed);
        EXPECT_EQ(client.pending_command(), nullptr);
    }
}
TEST(ScriptedClient, DeadlinesCoverSubmissionAndAllResponsesWithoutExtension) {
    for (int mode = 0; mode < 4; ++mode) {
        ScriptedClient client(scenario());
        reach_step(client, 1);
        if (mode > 0)
            client.mark_sent(now + 20ms);
        if (mode > 1)
            deliver(client, 1, 0, now + 90ms);
        client.check_timeout(now + 99ms);
        ASSERT_NE(client.status(), ScriptStatus::failed);
        if (mode == 0)
            client.mark_sent(now + 100ms);
        else if (mode == 3)
            deliver(client, 1, 1, now + 100ms);
        else
            client.check_timeout(now + 100ms);
        EXPECT_EQ(client.status(), ScriptStatus::failed);
        EXPECT_NE(client.diagnostic().find("timeout"), std::string::npos);
        EXPECT_NE(client.diagnostic().find("2b"), std::string::npos);
    }
    ScriptedClient client(scenario());
    client.start(now, 100ms);
    client.mark_sent(now);
    deliver(client, 0, 0, now + 90ms);
    client.mark_sent(now + 110ms);
    client.check_timeout(now + 189ms);
    EXPECT_EQ(client.status(), ScriptStatus::awaiting_responses);
    client.check_timeout(now + 190ms);
    EXPECT_EQ(client.status(), ScriptStatus::failed);
}
TEST(ScriptedClient, ReportsPublicationAndResponseProgress) {
    ScriptedClient unpublished(scenario());
    unpublished.start(now, 100ms);
    unpublished.fail_send("publication closed");
    EXPECT_NE(unpublished.command_progress().find(
                  "clientId=1 clientOrderId=101 outcome=unpublished replies=0/1"),
              std::string::npos);

    ScriptedClient partial(scenario());
    reach_step(partial, 1);
    EXPECT_NE(partial.command_progress().find(
                  "clientId=2 clientOrderId=201 outcome=unpublished replies=0/3"),
              std::string::npos);
    partial.mark_sent(now);
    deliver(partial, 1, 0);
    partial.check_timeout(now + 100ms);
    EXPECT_NE(partial.command_progress().find(
                  "outcome=acknowledged-incomplete replies=1/3 received=2a@2 missing=2b@1"),
              std::string::npos);

    ScriptedClient late(scenario());
    late.start(now, 100ms);
    late.mark_sent(now + 100ms);
    EXPECT_EQ(late.status(), ScriptStatus::failed);
    EXPECT_NE(late.command_progress().find("outcome=unknown replies=0/1"), std::string::npos);
}
TEST(ScriptedClient, RejectsInvalidTimeoutAndDeadlineOverflow) {
    for (auto duration : {0ms, -1ms}) {
        ScriptedClient client(scenario());
        client.start(now, duration);
        EXPECT_EQ(client.status(), ScriptStatus::failed);
    }
    ScriptedClient overflow(scenario());
    overflow.start(ScriptedClient::TimePoint::max(), 1ms);
    EXPECT_EQ(overflow.status(), ScriptStatus::failed);
    ScriptedClient boundary(scenario());
    boundary.start(ScriptedClient::TimePoint::max() - 1ms, 1ms);
    EXPECT_EQ(boundary.status(), ScriptStatus::pending_send);
    boundary.check_timeout(ScriptedClient::TimePoint::max());
    EXPECT_EQ(boundary.status(), ScriptStatus::failed);
}
TEST(ScriptedClient, ExposesOnlyActiveStepDeadline) {
    ScriptedClient client(scenario());
    EXPECT_FALSE(client.deadline());
    client.start(now, 100ms);
    EXPECT_EQ(client.deadline(), now + 100ms);
    client.mark_sent(now + 10ms);
    EXPECT_EQ(client.deadline(), now + 100ms);
    deliver(client, 0, 0, now + 20ms);
    EXPECT_EQ(client.deadline(), now + 120ms);
    client.fail_send("closed");
    EXPECT_FALSE(client.deadline());
}
} // namespace
