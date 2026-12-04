#include "../local_trading/options.hpp"
#include "hft/gateway.hpp"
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
