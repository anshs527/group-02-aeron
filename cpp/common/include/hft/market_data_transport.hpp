#pragma once
#include "hft/market_data.hpp"
#include "hft/transport.hpp"

namespace hft::md {
// Publication only: a feed never waits for an artificial reverse stream.
class Publications {
  public:
    Publications(const std::string& directory, std::int32_t incremental_stream,
                 std::int32_t snapshot_stream, std::chrono::milliseconds startup_timeout);
    Publications(const Publications&) = delete;
    Publications& operator=(const Publications&) = delete;
    void send(const Message& message, Deadline deadline);
    bool failed() const { return failed_; }

  private:
    friend struct PublicationsTestAccess;
    void check();
    struct ErrorState {
        std::mutex mutex;
        std::string message;
    };
    bool failed_ = false;
    std::shared_ptr<ErrorState> errors_ = std::make_shared<ErrorState>();
    std::shared_ptr<aeron::Aeron> client_;
    std::shared_ptr<aeron::Publication> incrementals_, snapshots_;
};

enum class FeedStream { incremental, snapshot };
// One received frame. `invalid` marks a fragmented or oversized frame, which the
// consumer must count as malformed rather than decode.
struct FeedFrame {
    std::size_t size = 0;
    bool invalid = false;
};

// Subscription only. The incremental subscription is active before the
// snapshot subscription, so a selected snapshot can cover the subscription point.
class Subscriptions {
  public:
    Subscriptions(const std::string& directory, std::int32_t incremental_stream,
                  std::int32_t snapshot_stream, std::chrono::milliseconds startup_timeout);
    Subscriptions(const Subscriptions&) = delete;
    Subscriptions& operator=(const Subscriptions&) = delete;
    // Copies at most one frame into storage. size 0 means no frame was available.
    FeedFrame poll(FeedStream stream, std::span<char> storage);

  private:
    void check();
    struct ErrorState {
        std::mutex mutex;
        std::string message;
    };
    std::shared_ptr<ErrorState> errors_ = std::make_shared<ErrorState>();
    std::shared_ptr<aeron::Aeron> client_;
    std::shared_ptr<aeron::Subscription> incrementals_, snapshots_;
};
} // namespace hft::md
