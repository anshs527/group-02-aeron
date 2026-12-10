#include "../cpp/tools/local_trading/options.hpp"
#include <array>
#include <fstream>
#include <iostream>
#include <sstream>
#include <thread>

int main(int argc, char** argv) {
    try {
        if (argc < 2)
            throw std::invalid_argument("driver directory and scenario required");
        const std::string mode = argv[1];
        const bool remote_slow = mode == "remote-slow-consumer";
        const bool remote_stalled = mode == "remote-stalled-consumer";
        const bool remote_consumer = remote_slow || remote_stalled;
        const bool stalled_consumer = mode == "stalled-consumer" || remote_stalled;
        const bool paused_consumer = mode == "slow-consumer" || stalled_consumer || remote_slow;
        const int config_start = remote_consumer ? 3 : paused_consumer ? 4 : 2;
        if (argc < config_start + 2)
            throw std::invalid_argument("missing peer configuration");
        const auto options =
            hft::local::options(argc - config_start + 1, argv + config_start - 1, false);
        const auto& ao = options.a;
        const auto& bo = options.b;
        if (mode == "missing-response" || mode == "duplicate-response" ||
            mode == "misrouted-response" || mode == "disconnect-after-command") {
            hft::TradingEndpoint a(ao, hft::TradingRole::exchange, hft::ConnectionMode::deferred);
            hft::TradingEndpoint b(bo, hft::TradingRole::exchange, hft::ConnectionMode::deferred);
            const auto deadline = hft::Clock::now() + std::chrono::seconds(10);
            while (hft::Clock::now() < deadline) {
                const bool ar = a.ready(), br = b.ready();
                if (ar && br)
                    break;
                std::this_thread::yield();
            }
            if (!a.ready() || !b.ready())
                throw std::runtime_error("fault peer startup timeout");
            const auto command = a.receive_command(deadline);
            const hft::NewOrder order{1, 101, 1, hft::Side::sell, 100, 10};
            if (command != hft::OrderCommand{order})
                throw std::runtime_error("fault peer received wrong command");
            if (mode == "disconnect-after-command") {
                std::cout << "PEER OK received clientId=1 clientOrderId=101 and exiting\n";
                return 0;
            }
            const hft::OrderAccepted accepted{1, 101, 1, 1, hft::Side::sell, 100, 10};
            if (mode == "duplicate-response") {
                a.send_event(accepted, deadline);
                a.send_event(accepted, deadline);
            }
            if (mode == "misrouted-response")
                b.send_event(accepted, deadline);
            std::this_thread::sleep_for(std::chrono::seconds(2));
            std::cout << "PEER OK injected " << mode << '\n';
            return 0;
        }
        const auto monitor_publication = [&](const char* directory, auto startup) {
            aeron::Context context;
            context.aeronDir(directory);
            auto client = aeron::Aeron::connect(context);
            // A nonexclusive publication on the exchange driver shares its event log.
            const auto registration = client->addPublication(ao.event_channel, ao.event_stream);
            std::shared_ptr<aeron::Publication> publication;
            while (!(publication = client->findPublication(registration))) {
                if (hft::Clock::now() >= startup)
                    throw std::runtime_error("event publication registration timeout");
                std::this_thread::yield();
            }
            return std::pair{client, publication};
        };
        using namespace std::chrono_literals;
        if (mode == "monitor-event-window") {
            const auto startup = hft::Clock::now() + 10s;
            const auto [client, publication] = monitor_publication(ao.aeron_dir.c_str(), startup);
            std::pair<std::int64_t, std::int64_t> previous{-1, -1};
            const auto deadline = hft::Clock::now() + 30s;
            while (hft::Clock::now() < deadline) {
                const std::pair<std::int64_t, std::int64_t> sample{publication->position(),
                                                                   publication->availableWindow()};
                if (publication->isConnected() && sample != previous) {
                    std::cout << "WINDOW " << sample.first << ' ' << sample.second << std::endl;
                    previous = sample;
                }
                std::this_thread::sleep_for(1ms);
            }
            throw std::runtime_error("event window monitor deadline expired");
        }
        if (paused_consumer) {
            hft::TradingEndpoint a(ao, hft::TradingRole::client, hft::ConnectionMode::deferred);
            hft::TradingEndpoint b(bo, hft::TradingRole::client, hft::ConnectionMode::deferred);
            const auto startup = hft::Clock::now() + 10s;
            a.wait_ready(startup);
            b.wait_ready(startup);
            const auto local = remote_consumer ? decltype(monitor_publication(nullptr, startup)){}
                                               : monitor_publication(argv[3], startup);
            std::pair<std::int64_t, std::int64_t> sample{-1, -1};
            const auto read_window = [&] {
                if (!remote_consumer)
                    return std::pair<std::int64_t, std::int64_t>{local.second->position(),
                                                                 local.second->availableWindow()};
                std::ifstream log(argv[2]);
                for (std::string line; std::getline(log, line) && !log.eof();) {
                    if (!line.starts_with("WINDOW "))
                        continue;
                    std::istringstream fields(line.substr(7));
                    std::pair<std::int64_t, std::int64_t> next;
                    if (fields >> next.first >> next.second)
                        sample = next;
                }
                return sample;
            };
            const auto deadline = hft::Clock::now() + (remote_consumer ? 12s : 4s);
            while (read_window().first < 0) {
                if (hft::Clock::now() >= deadline)
                    throw std::runtime_error("event window sample timeout");
                std::this_thread::sleep_for(1ms);
            }
            std::uint64_t sent = 0;
            auto window = read_window();
            while (window.second > 0 || sent == 0) {
                const auto before = window.first;
                a.send_command(hft::CancelOrder{1, ++sent, 999999, 1}, deadline);
                do {
                    if (remote_consumer)
                        std::this_thread::sleep_for(1ms);
                    window = read_window();
                } while (window.first == before && window.second > 0 &&
                         hft::Clock::now() < deadline);
                if (hft::Clock::now() >= deadline)
                    throw std::runtime_error("event window did not fill before deadline");
            }
            a.send_command(hft::CancelOrder{1, ++sent, 999999, 1}, deadline);
            std::cout << "PEER event window exhausted clientOrderId=" << sent << std::endl;
            if (stalled_consumer) {
                const auto shutdown = hft::Clock::now() + 8s;
                const auto marker = "publication timeout";
                bool observed = false;
                while (!observed && hft::Clock::now() < shutdown) {
                    std::ifstream exchange_log(argv[2]);
                    for (std::string line; std::getline(exchange_log, line);)
                        observed = observed || line.find(marker) != line.npos;
                    if (!observed)
                        std::this_thread::sleep_for(1ms);
                }
                if (!observed)
                    throw std::runtime_error("stalled exchange did not report publication timeout");
            } else {
                // A full window is only a readiness hint. Wait for the exchange's actual
                // BACK_PRESSURED offer for this reply before advancing the subscription.
                const auto marker = "EXCHANGE REJECT BACKPRESSURED clientId=1 clientOrderId=" +
                                    std::to_string(sent);
                const auto resume_deadline = remote_consumer ? hft::Clock::now() + 4s : deadline;
                bool observed = false;
                while (!observed && hft::Clock::now() < resume_deadline) {
                    std::ifstream exchange_log(argv[2]);
                    if (!exchange_log && !remote_consumer)
                        throw std::runtime_error("cannot open exchange log");
                    for (std::string line; std::getline(exchange_log, line);) {
                        if (line == marker) {
                            observed = true;
                            break;
                        }
                    }
                    if (!observed)
                        std::this_thread::sleep_for(1ms);
                }
                if (!observed)
                    throw std::runtime_error("exchange did not report " + marker);
                for (std::uint64_t id = 1; id <= sent; ++id) {
                    const hft::OrderRejected expected{1, id, 1, hft::RequestType::cancel_order,
                                                      hft::RejectReason::unknown_order};
                    if (a.receive_event(resume_deadline) != hft::OrderEvent{expected} ||
                        b.poll_event())
                        throw std::runtime_error("slow consumer reply mismatch");
                }
                if (a.poll_event())
                    throw std::runtime_error("extra slow consumer reply");
            }
            std::cout << "PEER OK " << mode << " commands=" << sent << '\n';
            return 0;
        }
        if (mode == "duplicate-command" || mode == "before-restart" || mode == "after-restart") {
            hft::TradingEndpoint a(ao, hft::TradingRole::client, hft::ConnectionMode::deferred);
            hft::TradingEndpoint b(bo, hft::TradingRole::client, hft::ConnectionMode::deferred);
            const auto startup = hft::Clock::now() + std::chrono::seconds(10);
            a.wait_ready(startup);
            b.wait_ready(startup);
            const auto deadline = hft::Clock::now() + std::chrono::seconds(3);
            const auto check = [&](const hft::OrderCommand& command,
                                   const hft::OrderEvent& expected) {
                a.send_command(command, deadline);
                if (a.receive_event(deadline) != expected || b.poll_event())
                    throw std::runtime_error("unexpected event for " + mode);
            };
            const hft::NewOrder order{1, 101, 1, hft::Side::sell, 100, 10};
            if (mode == "after-restart")
                check(hft::CancelOrder{1, 103, 101, 1},
                      hft::OrderRejected{1, 103, 1, hft::RequestType::cancel_order,
                                         hft::RejectReason::unknown_order});
            check(order, hft::OrderAccepted{1, 101, 1, 1, hft::Side::sell, 100, 10});
            if (mode == "duplicate-command")
                check(order, hft::OrderRejected{1, 101, 1, hft::RequestType::new_order,
                                                hft::RejectReason::duplicate_client_order_id});
            if (mode != "before-restart")
                check(hft::CancelOrder{1, 102, 101, 1}, hft::OrderCancelled{1, 102, 101, 1, 1, 10});
            std::cout << "PEER OK " << mode << '\n';
            return 0;
        }
        hft::Options raw;
        raw.aeron_dir = ao.aeron_dir;
        raw.request_stream = ao.command_stream;
        raw.response_stream = ao.event_stream;
        raw.request_channel = ao.command_channel;
        raw.response_channel = ao.event_channel;
        hft::Endpoint a(raw, true, hft::header_size + 65535, hft::ConnectionMode::deferred);
        hft::TradingEndpoint b(bo, hft::TradingRole::client, hft::ConnectionMode::deferred);
        const auto startup = hft::Clock::now() + std::chrono::seconds(10);
        while (hft::Clock::now() < startup) {
            const bool ar = a.ready(), br = b.ready();
            if (ar && br)
                break;
            std::this_thread::yield();
        }
        if (!a.ready() || !b.ready())
            throw std::runtime_error("peer startup timeout");
        if (mode == "peer-exit" || mode == "session-closed") {
            // An application response proves the exchange passed all-route readiness.
            auto probe = hft::encode_cancel_order({1, 100, 999, 1});
            a.send(probe, hft::Clock::now() + std::chrono::seconds(2));
            std::array<char, 1024> response{};
            const auto n = a.receive(response, hft::Clock::now() + std::chrono::seconds(2));
            const auto event = hft::decode_event(std::span<char>(response).first(n));
            const hft::OrderRejected expected{1, 100, 1, hft::RequestType::cancel_order,
                                              hft::RejectReason::unknown_order};
            if (event != hft::OrderEvent{expected})
                throw std::runtime_error("readiness probe mismatch");
        }
        if (mode == "peer-exit") {
            std::cout << "PEER OK exit\n";
            return 0;
        }
        const auto deadline = hft::Clock::now() + std::chrono::seconds(2);
        if (mode == "session-closed") {
            std::array<char, 1> truncated{};
            a.send(truncated, deadline);
            while (a.ready() && hft::Clock::now() < deadline)
                std::this_thread::yield();
            if (a.ready())
                throw std::runtime_error("gateway failed to close session");
            std::cout << "PEER OK malformed\n";
            return 0;
        }
        if (mode != "identity-reject" && mode != "invalid-command")
            throw std::invalid_argument("unknown peer scenario");
        auto command = hft::encode_order(
            {mode == "identity-reject" ? 2U : 1U, 101, 1, hft::Side::sell, 100, 10});
        if (mode == "invalid-command")
            std::fill(command.begin() + 25, command.begin() + 33, 0);
        a.send(command, deadline);
        std::array<char, 1024> storage{};
        const auto length = a.receive(storage, deadline);
        const auto event = hft::decode_event(std::span<char>(storage).first(length));
        const hft::OrderRejected expected{1, 101, 1, hft::RequestType::new_order,
                                          mode == "identity-reject"
                                              ? hft::RejectReason::unknown_client
                                              : hft::RejectReason::invalid_price};
        if (event != hft::OrderEvent{expected})
            throw std::runtime_error("wrong rejection route/correlation");
        if (b.poll_event())
            throw std::runtime_error("rejection leaked to client B");
        std::cout << "PEER OK identity rejection\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "PEER FAILED: " << error.what() << '\n';
        return 1;
    }
}
