#pragma once

#include "hft/options.hpp"
#include "hft/protocol.hpp"
#include "hft/retry.hpp"

#include <Aeron.h>

#include <memory>
#include <mutex>
#include <span>
#include <string>

namespace hft {
// Single-threaded tool endpoint. Aeron's conductor owns its own thread.
class Endpoint {
  public:
    Endpoint(const Options& options, bool ping, std::size_t frame_limit = echo_size);
    Endpoint(const Endpoint&) = delete;
    Endpoint& operator=(const Endpoint&) = delete;
    void send(std::span<char> bytes, Deadline deadline);
    EchoFrame receive(Deadline deadline);
    std::size_t receive(std::span<char> storage, Deadline deadline);

  private:
    std::size_t frame_limit_;
    struct ErrorState {
        std::mutex mutex;
        std::string message;
    };
    void check();
    // Outlives the client and its asynchronous error callback.
    std::shared_ptr<ErrorState> errors_ = std::make_shared<ErrorState>();
    std::shared_ptr<aeron::Aeron> client_;
    std::shared_ptr<aeron::Publication> publication_;
    std::shared_ptr<aeron::Subscription> subscription_;
};
enum class TradingRole { client, exchange };
struct TradingOptions {
    std::string aeron_dir;
    std::int32_t command_stream = 2001;
    std::int32_t event_stream = 2002;
    std::chrono::milliseconds startup_timeout{10000};
};

// One application thread per endpoint; publication acceptance is not an acknowledgment.
class TradingEndpoint {
  public:
    TradingEndpoint(const TradingOptions& options, TradingRole role);
    void send_command(const OrderCommand& command, Deadline deadline);
    void send_event(const OrderEvent& event, Deadline deadline);
    OrderCommand receive_command(Deadline deadline);
    OrderEvent receive_event(Deadline deadline);

  private:
    void require_role(TradingRole expected) const;
    TradingRole role_;
    Endpoint endpoint_;
    // Full SBE uint16 block-length range, bounded further by Aeron's fragment size.
    std::array<char, header_size + 65535> storage_{};
};
} // namespace hft
