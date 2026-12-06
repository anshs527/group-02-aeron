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
} // namespace hft::md
