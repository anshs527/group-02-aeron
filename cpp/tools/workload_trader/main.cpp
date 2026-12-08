// Open-loop workload trader (issue #22, docs/workload.md). Sends a seeded command
// plan on its own schedule over the two client routes, independent of responses,
// then drains, cancels its remaining orders and reports the accounting.
#include "../local_trading/options.hpp"
#include "hft/workload.hpp"

#include <array>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>

namespace {
using hft::workload::Runner;

std::string host_name() {
    std::array<char, 256> name{};
    if (::gethostname(name.data(), name.size() - 1) != 0)
        return "unknown";
    return name.data();
}

// One loop iteration: poll both routes, apply timeouts, send at most one due
// command. A send that is not published within sendTimeoutMs is recorded as
// failed; the command is never retried later and never silently dropped.
bool step(Runner& runner, std::array<hft::TradingEndpoint*, 2>& routes,
          std::chrono::milliseconds send_timeout) {
    bool progress = false;
    for (std::size_t route = 0; route < routes.size(); ++route) {
        if (const auto event = routes[route]->poll_event()) {
            runner.on_event(static_cast<std::uint32_t>(route + 1), *event, hft::Clock::now());
            progress = true;
        }
    }
    runner.tick(hft::Clock::now());
    if (const auto* command = runner.due(hft::Clock::now())) {
        try {
            routes[command->sender - 1]->send_command(command->command,
                                                      hft::Clock::now() + send_timeout);
            runner.mark_sent(hft::Clock::now());
        } catch (const std::runtime_error& error) {
            const bool timeout =
                std::string(error.what()).find("publication timeout") != std::string::npos;
            runner.mark_send_failed(hft::Clock::now(), timeout);
        }
        progress = true;
    }
    return progress;
}
} // namespace

int main(int argc, char** argv) {
    try {
        const auto config = hft::local::options(argc, argv, true);
        if (config.workload.empty())
            throw std::invalid_argument("workload_trader requires --workload");
        std::ifstream input(config.workload);
        if (!input)
            throw std::runtime_error("cannot open workload spec");
        const auto spec = hft::workload::parse_spec(input);
        if (spec.symbol_id != 1)
            throw std::invalid_argument("demo supports symbol 1");
        Runner runner(spec, hft::workload::generate(spec));
        std::signal(SIGINT, hft::local::stop);
        std::signal(SIGTERM, hft::local::stop);
        hft::TradingEndpoint a(config.a, hft::TradingRole::client, hft::ConnectionMode::deferred);
        hft::TradingEndpoint b(config.b, hft::TradingRole::client, hft::ConnectionMode::deferred);
        hft::local::wait_ready(a, b, hft::Clock::now() + config.a.startup_timeout);
        std::array<hft::TradingEndpoint*, 2> routes{&a, &b};
        const std::chrono::milliseconds send_timeout(spec.send_timeout_ms);
        std::cout << "WORKLOAD READY name=" << spec.name << " seed=" << spec.seed
                  << " scheduled=" << runner.plan().commands.size()
                  << " planDigest=" << runner.plan().digest << std::endl;
        const auto started_at = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::system_clock::now().time_since_epoch())
                                    .count();
        runner.start(hft::Clock::now());
        // Warm-up and measurement, then the bounded drain.
        while (!hft::local::stopping && !runner.failed() && !runner.settled(hft::Clock::now())) {
            if (!step(runner, routes, send_timeout))
                std::this_thread::yield();
        }
        // Cleanup: cancel every order that may still rest, so the book ends empty.
        if (!hft::local::stopping && !runner.failed()) {
            runner.begin_cleanup(hft::Clock::now());
            while (!hft::local::stopping && !runner.failed() && !runner.cleanup_settled() &&
                   !runner.cleanup_expired(hft::Clock::now())) {
                if (!step(runner, routes, send_timeout))
                    std::this_thread::yield();
            }
            // Bounded check for stray or duplicate events after the last answer.
            const auto until = hft::Clock::now() + std::chrono::milliseconds(100);
            while (!runner.failed() && hft::Clock::now() < until) {
                if (!step(runner, routes, send_timeout))
                    std::this_thread::yield();
            }
        }
        const auto& cleanup = runner.counters(hft::workload::Phase::cleanup);
        std::string failure;
        if (hft::local::stopping)
            failure = "interrupted";
        else if (runner.failed())
            failure = runner.diagnostic();
        else if (const auto invariants = runner.check_invariants(); !invariants.empty())
            failure = "invariant violated: " + invariants;
        else if (runner.total().outstanding != 0)
            failure = "commands still outstanding after drain";
        else if (!runner.cleanup_settled() || cleanup.send_failed != 0)
            failure = "cleanup incomplete: the exchange may still hold orders";
        std::cout << hft::workload::summary(runner);
        if (!config.metadata_out.empty()) {
            std::ofstream out(config.metadata_out);
            out << hft::workload::metadata(
                runner, {"commit=" + (config.commit.empty() ? "unknown" : config.commit),
                         "host=" + host_name(), "startedAtUnixNs=" + std::to_string(started_at),
                         "aCommandChannel=" + config.a.command_channel,
                         "result=" + (failure.empty() ? std::string("ok") : failure)});
            if (!out.flush())
                throw std::runtime_error("cannot write workload metadata");
        }
        if (!failure.empty())
            throw std::runtime_error(failure);
        const auto total = runner.total();
        std::cout << "WORKLOAD OK sent=" << total.sent << " events=" << runner.events()
                  << " planDigest=" << runner.plan().digest
                  << " responseDigest=" << runner.response_digest() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "WORKLOAD FAILED: " << error.what() << '\n';
        return 1;
    }
}
