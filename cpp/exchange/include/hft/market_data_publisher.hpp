#pragma once
#include "hft/market_data.hpp"
#include <vector>

namespace hft::md {
// Single owner. Feed state is derived only from completed command event batches.
class Publisher {
  public:
    Publisher(std::uint64_t session, std::uint32_t symbol, PublisherLimits limits = {});
    Publisher(const Publisher&) = delete;
    Publisher& operator=(const Publisher&) = delete;
    void process(std::span<const OrderEvent> events);
    void capture_snapshot();
    std::uint64_t sequence() const { return sequence_; }
    bool snapshot_pending() const { return snapshot_active_; }
    bool failed() const { return failed_; }
    void fail() noexcept { failed_ = true; }
    template <typename Send> void drain_updates(Send&& send) {
        require_healthy();
        try {
            for (const auto& update : updates_)
                send(Message{update});
            updates_.clear();
        } catch (...) {
            fail();
            throw;
        }
    }
    template <typename Send> void drain_snapshot_frame(Send&& send) {
        require_healthy();
        if (!snapshot_active_)
            return;
        try {
            if (snapshot_cursor_ == 0)
                send(Message{SnapshotBegin{session_, symbol_, snapshot_id_, snapshot_sequence_,
                                           static_cast<std::uint32_t>(snapshot_.size())}});
            else if (snapshot_cursor_ <= snapshot_.size()) {
                const auto& level = snapshot_[snapshot_cursor_ - 1];
                send(Message{SnapshotLevel{session_, symbol_, snapshot_id_,
                                           static_cast<std::uint32_t>(snapshot_cursor_ - 1),
                                           level.side, level.price, level.quantity}});
            } else {
                send(Message{SnapshotEnd{session_, symbol_, snapshot_id_, snapshot_sequence_,
                                         static_cast<std::uint32_t>(snapshot_.size())}});
                snapshot_active_ = false;
            }
            ++snapshot_cursor_;
        } catch (...) {
            fail();
            throw;
        }
    }

  private:
    friend struct PublisherTestAccess;
    struct Order {
        std::uint64_t id, client_order;
        std::uint32_t client;
        Side side;
        std::int64_t price;
        std::uint64_t quantity; // Open quantity.
        std::uint64_t total;    // Current total; total - quantity is the cumulative fill.
    };
    struct Level {
        Side side;
        std::int64_t price;
        std::uint64_t quantity;
    };
    static bool before(const Level& a, const Level& b);
    void require_healthy() const;
    Order& find(std::uint64_t id, std::uint32_t client, std::uint64_t client_order);
    void apply(std::span<const OrderEvent> events);
    std::uint64_t session_, sequence_ = 0, snapshot_id_ = 0, snapshot_sequence_ = 0;
    std::uint32_t symbol_;
    PublisherLimits limits_;
    bool failed_ = false, snapshot_active_ = false;
    std::size_t snapshot_cursor_ = 0;
    std::vector<Order> orders_;
    std::vector<Level> levels_, next_, snapshot_;
    std::vector<LevelUpdate> updates_;
};
} // namespace hft::md
