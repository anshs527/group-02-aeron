#include "../local_trading/options.hpp"
#include "hft/feed_session.hpp"
#include "hft/gateway.hpp"
#include "hft/market_data_publisher.hpp"
#include "hft/market_data_transport.hpp"
#include "hft/order_book.hpp"
#include <array>
#include <iostream>

namespace {
class MatchingSink final : public hft::CommandSink {
  public:
    hft::OrderBook book{1};
    std::vector<hft::OrderEvent> events;
    MatchingSink() { events.reserve(16); }
    void submit(const hft::NewOrder& order) override { book.submit(order, events); }
    void cancel(const hft::CancelOrder& order) override { book.cancel(order, events); }
};
} // namespace
int main(int argc, char** argv) {
    try {
        const auto config = hft::local::options(argc, argv, false);
        std::signal(SIGINT, hft::local::stop);
        std::signal(SIGTERM, hft::local::stop);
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
                engine.events.clear();
                const auto outcome =
                    sessions[route]->on_frame(std::span<char>(storage).first(length));
                if (outcome.action == hft::GatewayAction::session_closed)
                    throw std::runtime_error("gateway session closed client=" +
                                             std::to_string(route + 1));
                if (outcome.reject)
                    engine.events.emplace_back(*outcome.reject);
                ++commands;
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
                    routes[recipient - 1]->send_event(event, deadline);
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
                throw std::runtime_error("exchange idle timeout");
            if (!progress)
                std::this_thread::yield();
        }
        std::cout << "EXCHANGE STOP commands=" << commands << " events=" << sent
                  << " resting=" << engine.book.live_order_count() << '\n';
        return engine.book.live_order_count() == 0 ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "EXCHANGE FAILED: " << error.what() << '\n';
        return 1;
    }
}
