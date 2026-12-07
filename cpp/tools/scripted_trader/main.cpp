#include "../local_trading/options.hpp"
#include "hft/scripted_client.hpp"
#include <array>
#include <fstream>
#include <iostream>

int main(int argc, char** argv) {
    try {
        const auto config = hft::local::options(argc, argv, true);
        std::ifstream fixture(config.fixture);
        if (!fixture)
            throw std::runtime_error("cannot open fixture");
        hft::ScriptedClient client(hft::parse_scenario(fixture));
        if (client.scenario().symbol_id() != 1)
            throw std::invalid_argument("demo supports symbol 1");
        for (const auto& step : client.scenario().steps()) {
            if (step.command.sender < 1 || step.command.sender > 2)
                throw std::invalid_argument("demo supports clients 1 and 2");
            for (const auto& response : step.responses)
                if (response.recipient < 1 || response.recipient > 2)
                    throw std::invalid_argument("unknown expected recipient");
        }
        if (config.stop_after_step >= client.scenario().steps().size())
            throw std::invalid_argument("--stop-after-step must precede the last step");
        std::signal(SIGINT, hft::local::stop);
        std::signal(SIGTERM, hft::local::stop);
        hft::TradingEndpoint a(config.a, hft::TradingRole::client, hft::ConnectionMode::deferred);
        hft::TradingEndpoint b(config.b, hft::TradingRole::client, hft::ConnectionMode::deferred);
        hft::local::wait_ready(a, b, hft::Clock::now() + config.a.startup_timeout);
        std::array<hft::TradingEndpoint*, 2> routes{&a, &b};
        std::cout << "TRADER READY clients=1,2\n" << std::flush;
        client.start(hft::Clock::now(), config.timeout);
        std::size_t first = 0, sent = 0, received = 0;
<<<<<<< Updated upstream
        while (!hft::local::stopping && client.status() != hft::ScriptStatus::complete &&
               client.status() != hft::ScriptStatus::failed) {
            client.check_timeout(hft::Clock::now());
            // Test hook (exchange-crash): once step N's gate is met, report it and stop
            // this process so the launcher can kill the exchange before step N+1 is sent.
            if (config.stop_after_step != 0 &&
                client.pending_command() ==
                    &client.scenario().steps()[config.stop_after_step].command) {
                std::cout << "TRADER STEP " << config.stop_after_step << " DONE\n" << std::flush;
                std::raise(SIGSTOP);
            }
            if (const auto* command = client.pending_command()) {
                try {
                    routes[command->sender - 1]->send_command(command->message, *client.deadline());
                } catch (const std::exception& e) {
                    client.fail_send(e.what());
                    break;
=======
        try {
            while (!hft::local::stopping && client.status() != hft::ScriptStatus::complete &&
                   client.status() != hft::ScriptStatus::failed) {
                client.check_timeout(hft::Clock::now());
                if (const auto* command = client.pending_command()) {
                    try {
                        routes[command->sender - 1]->send_command(command->message,
                                                                  *client.deadline());
                    } catch (const std::exception& e) {
                        client.fail_send(e.what());
                        break;
                    }
                    ++sent;
                    client.mark_sent(hft::Clock::now());
>>>>>>> Stashed changes
                }
                bool progress = false;
                for (std::size_t i = 0; i < routes.size(); ++i) {
                    const auto route = (first + i) % routes.size();
                    if (const auto event = routes[route]->poll_event()) {
                        client.on_event(static_cast<std::uint32_t>(route + 1), *event,
                                        hft::Clock::now());
                        ++received;
                        progress = true;
                    }
                }
                first = (first + 1) % routes.size();
                if (!progress)
                    std::this_thread::yield();
            }
            // Drain already queued duplicates after the last gate; this is a bounded
            // demo check, not a promise about arbitrarily late network traffic.
            const auto drain_until = hft::Clock::now() + std::chrono::milliseconds(100);
            while (client.status() == hft::ScriptStatus::complete && !hft::local::stopping &&
                   hft::Clock::now() < drain_until) {
                for (std::size_t route = 0; route < routes.size(); ++route) {
                    if (const auto event = routes[route]->poll_event())
                        client.on_event(static_cast<std::uint32_t>(route + 1), *event,
                                        hft::Clock::now());
                }
                std::this_thread::yield();
            }
            if (client.status() != hft::ScriptStatus::complete || hft::local::stopping)
                throw std::runtime_error(hft::local::stopping ? "interrupted"
                                                              : client.diagnostic());
        } catch (const std::exception& error) {
            const auto progress = client.command_progress();
            if (!progress.empty())
                throw std::runtime_error(std::string(error.what()) + " | " + progress);
            throw;
        }
        std::cout << "TRADER OK commands=" << sent << " events=" << received << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "TRADER FAILED: " << error.what() << '\n';
        return 1;
    }
}
