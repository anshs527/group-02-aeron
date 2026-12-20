#include "../local_trading/options.hpp"
#include "hft/event_tap.hpp"
#include "hft/feed_session.hpp"
#include "hft/gateway.hpp"
#include "hft/latency_histogram.hpp"
#include "hft/market_data_publisher.hpp"
#include "hft/market_data_transport.hpp"
#include "hft/order_book.hpp"
#include "hft/scripted_client.hpp"
#include "hft/service_metrics.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {
struct StageTimes {
    hft::LatencyHistogram dispatch, matching, publish;
    hft::Clock::time_point received;

    static void record(hft::LatencyHistogram& histogram, hft::Clock::time_point start,
                       hft::Clock::time_point end) {
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start);
        histogram.record(static_cast<std::uint64_t>(ns.count()));
    }
    void report() const {
        std::cout << "STAGE MODE exchange-local scope=whole-session unit=ns\n";
        for (const auto& [name, histogram] :
             {std::pair{"dispatch", &dispatch}, {"matching", &matching}, {"publish", &publish}}) {
            histogram->write_raw(std::cout, name);
            if (histogram->count())
                std::cout << "STAGE " << name << " count=" << histogram->count()
                          << " p99Ns=" << histogram->percentile(hft::p99) << '\n';
        }
    }
};

class MatchingSink final : public hft::CommandSink {
  public:
    hft::OrderBook book{1};
    std::vector<hft::OrderEvent> events;
    std::optional<StageTimes> stages;
    MatchingSink() {
        events.reserve(16);
        if (const auto* mode = std::getenv("HFT_STAGE_TIMING");
            mode && std::string_view(mode) == "1")
            stages.emplace();
    }
    template <class Operation> void measure(Operation operation) {
        if (!stages) {
            operation();
            return;
        }
        const auto start = hft::Clock::now();
        operation();
        const auto end = hft::Clock::now();
        StageTimes::record(stages->dispatch, stages->received, start);
        StageTimes::record(stages->matching, start, end);
    }
    void submit(const hft::NewOrder& order) override {
        measure([&] { book.submit(order, events); });
    }
    void cancel(const hft::CancelOrder& order) override {
        measure([&] { book.cancel(order, events); });
    }
    void replace(const hft::ReplaceOrder& order) override {
        measure([&] { book.replace(order, events); });
    }
};
std::uint64_t wall_ns() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::system_clock::now().time_since_epoch())
                                          .count());
}
const char* side_name(hft::Side side) { return side == hft::Side::buy ? "Buy" : "Sell"; }
template <typename Order> std::string describe(const Order& order, std::uint64_t leaves) {
    return std::string("side=") + side_name(order.side) +
           " priceTicks=" + std::to_string(order.price_ticks) +
           " orderId=" + std::to_string(order.order_id) +
           " clientId=" + std::to_string(order.client_id) +
           " clientOrderId=" + std::to_string(order.client_order_id) +
           " leavesQuantity=" + std::to_string(leaves);
}
// Runs only with --fixture, once per processed command: step k's book: is the
// state after command k. Each side is compared in priority order, field by field.
void check_book(const hft::OrderBook& book, const hft::ScenarioStep& step) {
    const auto fail = [&](std::size_t line, const std::string& expected,
                          const std::string& actual) {
        throw std::runtime_error("book mismatch step=" + std::to_string(step.number) +
                                 " fixture line=" + std::to_string(line) + " expected=" + expected +
                                 " actual=" + actual);
    };
    if (step.book.symbol_id != book.symbol_id())
        fail(step.book.line, "symbolId=" + std::to_string(step.book.symbol_id),
             "symbolId=" + std::to_string(book.symbol_id()));
    for (const auto side : {hft::Side::buy, hft::Side::sell}) {
        const auto actual = book.resting(side);
        std::vector<const hft::ExpectedRestingOrder*> expected;
        for (const auto& order : step.book.resting)
            if (order.side == side)
                expected.push_back(&order);
        for (std::size_t i = 0; i < std::max(actual.size(), expected.size()); ++i) {
            const auto* want = i < expected.size() ? expected[i] : nullptr;
            const auto* have = i < actual.size() ? &actual[i] : nullptr;
            if (want && have && want->side == have->side &&
                want->price_ticks == have->price_ticks && want->order_id == have->order_id &&
                want->client_id == have->client_id &&
                want->client_order_id == have->client_order_id &&
                want->leaves_quantity == have->leaves_quantity)
                continue;
            fail(want ? want->line : step.book.line,
                 want ? describe(*want, want->leaves_quantity) : std::string("none"),
                 have ? describe(*have, have->leaves_quantity) : std::string("none"));
        }
    }
}
} // namespace
int main(int argc, char** argv) {
    hft::metrics::Writer metrics("local_exchange.v1");
    try {
        const auto config = hft::local::options(argc, argv, false);
        // Without --fixture there is no parsing, no per-command check and no extra output.
        std::optional<hft::Scenario> scenario;
        if (!config.fixture.empty()) {
            std::ifstream fixture(config.fixture);
            if (!fixture)
                throw std::runtime_error("cannot open fixture");
            scenario = hft::parse_scenario(fixture);
            if (scenario->symbol_id() != 1)
                throw std::invalid_argument("demo supports symbol 1");
        }
        std::signal(SIGINT, hft::local::stop);
        std::signal(SIGTERM, hft::local::stop);
        // Off unless --event-tap is given (never in benchmarks, docs/operations/live-replay.md).
        // Created before the clients connect, so a viewer can attach first.
        // Writing never waits; a slow or absent reader only misses records.
        std::unique_ptr<hft::tap::Writer> tap;
        if (!config.event_tap.empty()) {
            tap = std::make_unique<hft::tap::Writer>(config.event_tap, config.event_tap_capacity);
            std::cout << "EXCHANGE EVENT TAP path=" << config.event_tap
                      << " capacity=" << tap->capacity() << std::endl;
        }
        hft::TradingEndpoint a(config.a, hft::TradingRole::exchange, hft::ConnectionMode::deferred);
        hft::TradingEndpoint b(config.b, hft::TradingRole::exchange, hft::ConnectionMode::deferred);
        hft::local::wait_ready(a, b, hft::Clock::now() + config.a.startup_timeout);
        std::unique_ptr<hft::md::FeedSession> feed_session;
        std::unique_ptr<hft::md::Publisher> feed;
        std::unique_ptr<hft::md::Publications> publications;
        if (!config.md_session_state.empty()) {
            feed_session = std::make_unique<hft::md::FeedSession>(config.md_session_state);
            feed = std::make_unique<hft::md::Publisher>(feed_session->id(), 1, config.md_limits);
            publications = std::make_unique<hft::md::Publications>(
                config.a.aeron_dir, config.md_incremental_stream, config.md_snapshot_stream,
                config.a.startup_timeout);
            feed->capture_snapshot();
        }
        auto snapshot_deadline = hft::Clock::now() + config.timeout;
        auto next_snapshot = hft::Clock::now() + config.md_snapshot_interval;
        MatchingSink engine;
        const std::array<std::uint32_t, 1> symbols{1};
        hft::GatewaySession session_a(1, symbols, engine), session_b(2, symbols, engine);
        std::array<hft::TradingEndpoint*, 2> routes{&a, &b};
        std::array<hft::GatewaySession*, 2> sessions{&session_a, &session_b};
        std::array<char, hft::header_size + 65535> storage{};
        auto idle_deadline = hft::Clock::now() + config.timeout;
        const bool trace_backpressure = std::getenv("HFT_TEST_TRACE_EVENT_BACKPRESSURE") != nullptr;
        std::size_t first = 0, commands = 0, sent = 0;
        std::cout << "EXCHANGE READY clients=1,2\n" << std::flush;
        while (!hft::local::stopping) {
            bool progress = false;
            for (std::size_t i = 0; i < routes.size(); ++i) {
                const auto route = (first + i) % routes.size();
                const auto length = routes[route]->poll_command_frame(storage);
                if (!length)
                    continue;
                progress = true;
                if (engine.stages)
                    engine.stages->received = hft::Clock::now();
                engine.events.clear();
                const auto outcome =
                    sessions[route]->on_frame(std::span<char>(storage).first(length));
                if (outcome.action == hft::GatewayAction::session_closed)
                    throw std::runtime_error("gateway session closed client=" +
                                             std::to_string(route + 1));
                if (outcome.reject)
                    engine.events.emplace_back(*outcome.reject);
                ++commands;
                if (tap) {
                    const auto from = static_cast<std::uint32_t>(route + 1);
                    const auto resting = engine.book.live_order_count();
                    try {
                        tap->write(hft::tap::command_record(
                            hft::decode_command(std::span<char>(storage).first(length)), from,
                            resting, wall_ns()));
                    } catch (const std::exception&) {
                        tap->write(hft::tap::invalid_command_record(from, resting, wall_ns()));
                    }
                }
                if (scenario) {
                    if (commands > scenario->steps().size())
                        throw std::runtime_error(
                            "book check: command " + std::to_string(commands) +
                            " beyond fixture steps=" + std::to_string(scenario->steps().size()));
                    check_book(engine.book, scenario->steps()[commands - 1]);
                }
                const auto deadline = hft::Clock::now() + config.timeout;
                if (feed) {
                    feed->process(engine.events);
                    feed->drain_updates([&](const hft::md::Message& message) {
                        publications->send(message, deadline);
                    });
                }
                for (const auto& event : engine.events) {
                    const auto recipient =
                        std::visit([](const auto& e) { return e.client_id; }, event);
                    if (recipient < 1 || recipient > 2)
                        throw std::runtime_error("unknown event recipient");
                    try {
                        std::function<void()> on_backpressure;
                        if (const auto* rejection = std::get_if<hft::OrderRejected>(&event);
                            trace_backpressure && rejection) {
                            on_backpressure = [rejection] {
                                std::cout << "EXCHANGE REJECT BACKPRESSURED clientId="
                                          << rejection->client_id
                                          << " clientOrderId=" << rejection->client_order_id
                                          << std::endl;
                            };
                        }
                        const auto start =
                            engine.stages ? hft::Clock::now() : hft::Clock::time_point{};
                        routes[recipient - 1]->send_event(event, deadline, on_backpressure);
                        if (engine.stages)
                            StageTimes::record(engine.stages->publish, start, hft::Clock::now());
                    } catch (const std::exception& error) {
                        const auto frame = std::span<char>(storage).first(length);
                        const auto id =
                            outcome.reject
                                ? outcome.reject->client_order_id
                                : std::visit(
                                      [](const auto& command) { return command.client_order_id; },
                                      hft::decode_command(frame));
                        throw std::runtime_error(
                            std::string(error.what()) +
                            " sending event to clientId=" + std::to_string(recipient) +
                            " for command clientId=" + std::to_string(route + 1) +
                            " clientOrderId=" + std::to_string(id));
                    }
                    if (tap)
                        tap->write(hft::tap::event_record(event, recipient, wall_ns()));
                    ++sent;
                }
                idle_deadline = hft::Clock::now() + config.timeout;
            }
            if (feed) {
                if (!feed->snapshot_pending() && hft::Clock::now() >= next_snapshot) {
                    feed->capture_snapshot();
                    snapshot_deadline = hft::Clock::now() + config.timeout;
                }
                if (feed->snapshot_pending()) {
                    feed->drain_snapshot_frame([&](const hft::md::Message& message) {
                        publications->send(message, snapshot_deadline);
                    });
                    if (!feed->snapshot_pending())
                        next_snapshot = hft::Clock::now() + config.md_snapshot_interval;
                }
            }
            first = (first + 1) % routes.size();
            if (hft::Clock::now() >= idle_deadline)
                hft::metrics::timeout("exchange idle timeout");
            if (!progress)
                std::this_thread::yield();
        }
        if (engine.stages)
            engine.stages->report();
        std::cout << "EXCHANGE STOP commands=" << commands << " events=" << sent
                  << " resting=" << engine.book.live_order_count() << '\n';
        if (scenario) {
            if (commands != scenario->steps().size())
                throw std::runtime_error(
                    "book check incomplete: checked=" + std::to_string(commands) +
                    " fixture steps=" + std::to_string(scenario->steps().size()));
            std::cout << "EXCHANGE BOOK OK steps=" << commands << '\n';
        }
        if (engine.book.live_order_count() != 0) {
            hft::metrics::add(hft::metrics::failures);
            return 1;
        }
        return 0;
    } catch (const std::exception& error) {
        hft::metrics::add(hft::metrics::failures);
        std::cerr << "EXCHANGE FAILED: " << error.what() << '\n';
        return 1;
    }
}
