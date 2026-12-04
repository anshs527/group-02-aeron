#include "hft/transport.hpp"
#include <array>
#include <iostream>
#include <thread>

int main(int argc, char** argv) {
    try {
        if (argc != 3)
            throw std::invalid_argument("driver directory and scenario required");
        const std::string mode = argv[2];
        hft::TradingOptions ao{argv[1]}, bo{argv[1], 2003, 2004};
        if (mode == "missing-response" || mode == "duplicate-response" ||
            mode == "misrouted-response") {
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
            static_cast<void>(a.receive_command(deadline));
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
        hft::Options raw;
        raw.aeron_dir = argv[1];
        raw.request_stream = 2001;
        raw.response_stream = 2002;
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
