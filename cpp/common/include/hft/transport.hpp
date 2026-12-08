#pragma once

#include "hft/options.hpp"
#include "hft/protocol.hpp"
#include "hft/retry.hpp"

#include <Aeron.h>

#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>

namespace hft {
// Deferred mode still connects to the driver; register every route, then wait
// for peer readiness. Every endpoint remains owned by one application thread.
enum class ConnectionMode { wait, deferred };
// Single-threaded tool endpoint. Aeron's conductor owns its own thread.
class Endpoint {
  public:
    Endpoint(const Options& options, bool ping, std::size_t frame_limit = echo_size,
             ConnectionMode mode = ConnectionMode::wait);
    Endpoint(const Endpoint&) = delete;
    Endpoint& operator=(const Endpoint&) = delete;
    bool ready();
    void wait_ready(Deadline deadline);
    // Poll one unfragmented frame. Zero means no frame; malformed input throws.
    // Call ready/wait_ready to complete registration before polling or sending.
    std::size_t poll(std::span<char> storage);
    // Notify once per send, on the first BACK_PRESSURED offer.
    void send(std::span<char> bytes, Deadline deadline,
              const std::function<void()>& on_backpressure = {});
    EchoFrame receive(Deadline deadline);
    std::size_t receive(std::span<char> storage, Deadline deadline);

  private:
    std::size_t frame_limit_;
    std::int64_t publication_id_{};
    std::int64_t subscription_id_{};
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
    std::string command_channel = "aeron:ipc";
    std::string event_channel = "aeron:ipc";
};

// One application thread per endpoint; publication acceptance is not an acknowledgment.
class TradingEndpoint {
  public:
    TradingEndpoint(const TradingOptions& options, TradingRole role,
                    ConnectionMode mode = ConnectionMode::wait);
    bool ready() { return endpoint_.ready(); }
    void wait_ready(Deadline deadline) { endpoint_.wait_ready(deadline); }
    // Keep command bytes raw so gateway policy can produce correlated rejects.
    std::size_t poll_command_frame(std::span<char> storage);
    std::optional<OrderEvent> poll_event();
    void send_command(const OrderCommand& command, Deadline deadline);
    void send_event(const OrderEvent& event, Deadline deadline,
                    const std::function<void()>& on_backpressure = {});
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
