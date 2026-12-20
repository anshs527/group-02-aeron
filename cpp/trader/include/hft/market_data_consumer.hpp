#pragma once
#include "hft/market_data.hpp"
#include "hft/retry.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace hft::md {
// Explicit finite limits (docs/architecture/market-data.md, failure and resource policy).
// Storage for all of them is reserved at construction.
struct ConsumerLimits {
    std::size_t levels = 4096;                        // aggregate levels in a book or snapshot
    std::size_t batch_updates = 8192;                 // updateCount of one batch
    std::size_t buffered_updates = 65536;             // updates held while recovering
    std::chrono::milliseconds recovery_timeout{5000}; // recovery start to synchronized
    std::chrono::milliseconds snapshot_timeout{2000}; // SnapshotBegin to SnapshotEnd
    std::chrono::milliseconds batch_timeout{1000};    // first to last update of a batch
};

enum class ConsumerState : std::uint8_t { recovering, synchronized };

struct BookLevel {
    Side side;
    std::int64_t price_ticks;
    std::uint64_t quantity;
    bool operator==(const BookLevel&) const = default;
};

struct ConsumerStats {
    std::uint64_t batches_applied = 0;
    std::uint64_t duplicates_ignored = 0;
    std::uint64_t gaps = 0;
    std::uint64_t recoveries_started = 0;
    std::uint64_t recoveries_completed = 0;
    std::uint64_t snapshots_not_covering = 0;
    std::uint64_t snapshots_discarded = 0;
    std::uint64_t snapshot_fragments_ignored = 0;
    std::uint64_t cross_checks_passed = 0;
    std::uint64_t cross_checks_skipped = 0;
    std::uint64_t cross_check_mismatches = 0;
    std::uint64_t retired_session_frames = 0;
    std::uint64_t unknown_session_frames = 0;
    std::uint64_t malformed_frames = 0;
    std::uint64_t timeouts = 0;
    std::uint64_t limit_breaches = 0;
    bool operator==(const ConsumerStats&) const = default;
};

// Reconstructs one symbol's aggregate book from schema-422 frames. Transport
// independent and single threaded; time is supplied by the caller. Invalid or
// inconsistent feed input never throws: it is counted, marks the book stale and
// starts a fresh recovery. Only construction and select_session throw.
class Consumer {
  public:
    using Time = Clock::time_point;
    Consumer(std::uint32_t symbol_id, std::uint64_t session_id, Time now,
             ConsumerLimits limits = {});
    Consumer(const Consumer&) = delete;
    Consumer& operator=(const Consumer&) = delete;

    void on_frame(std::span<char> frame, Time now);
    void on_message(const Message& message, Time now);
    // A frame the transport could not deliver whole (fragmented or oversized).
    void on_malformed(Time now);
    void tick(Time now);
    // Switch to a new feed session learned from trusted configuration.
    void select_session(std::uint64_t session_id, Time now);

    ConsumerState state() const { return state_; }
    bool synchronized() const { return state_ == ConsumerState::synchronized; }
    // A book from an earlier synchronization exists but is not current.
    bool stale() const { return has_book_ && !synchronized(); }
    bool has_book() const { return has_book_; }
    std::uint64_t session_id() const { return session_; }
    std::uint64_t sequence() const { return sequence_; }
    // Canonical order: bids by descending price, then asks by ascending price.
    std::span<const BookLevel> levels() const { return book_; }
    std::span<const BookLevel> bids() const;
    std::span<const BookLevel> asks() const;
    std::optional<std::int64_t> best_bid() const;
    std::optional<std::int64_t> best_ask() const;
    const ConsumerStats& stats() const { return stats_; }
    // Static reason for the most recent loss of synchronization or failed attempt.
    const char* last_failure() const { return last_failure_; }

  private:
    enum class Staged : std::uint8_t { duplicate, pending, complete, gap, invalid };
    void on_update(const LevelUpdate& update, Time now);
    void on_begin(const SnapshotBegin& begin, Time now);
    void on_level(const SnapshotLevel& level);
    void on_end(const SnapshotEnd& end, Time now);
    Staged stage(const LevelUpdate& update, std::uint64_t sequence, Time now);
    bool apply_batch(const std::vector<BookLevel>& from, std::vector<BookLevel>& to);
    void complete_recovery(std::uint64_t snapshot_sequence, Time now);
    // Marks the book stale and starts a fresh attempt. A snapshot already being
    // received is kept when it may still repair the loss (e.g. after a gap).
    void restart_recovery(const char* reason, Time now, bool keep_snapshot);
    void discard_snapshot();
    bool retired(std::uint64_t session_id) const;

    std::uint32_t symbol_;
    std::uint64_t session_;
    ConsumerLimits limits_;
    ConsumerState state_ = ConsumerState::recovering;
    bool has_book_ = false;
    std::uint64_t sequence_ = 0;
    // The lowest sequence a recovered book may be published at in this session:
    // the last committed sequence, or the highest known update that recovery had
    // to discard. Timeouts and retries only raise it; select_session resets it.
    std::uint64_t required_sequence_ = 0;
    std::vector<BookLevel> book_, candidate_, trial_, staged_;
    std::vector<LevelUpdate> batch_, buffer_;
    std::optional<SnapshotBegin> snapshot_;
    Time recovery_deadline_{}, snapshot_deadline_{}, batch_deadline_{};
    std::array<std::uint64_t, 16> retired_{};
    std::size_t retired_count_ = 0;
    ConsumerStats stats_;
    const char* last_failure_ = "";
    const char* stage_reason_ = "";
};
} // namespace hft::md
