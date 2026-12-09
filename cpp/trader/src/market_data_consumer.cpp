#include "hft/market_data_consumer.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace hft::md {
namespace {
constexpr auto final_sequence = std::numeric_limits<std::uint64_t>::max() - 1;

bool valid_id(std::uint64_t value) {
    return value != 0 && value != std::numeric_limits<std::uint64_t>::max();
}
// Canonical feed order: bids by descending price, then asks by ascending price.
bool before(Side a_side, std::int64_t a_price, Side b_side, std::int64_t b_price) {
    if (a_side != b_side) {
        return a_side == Side::buy;
    }
    return a_side == Side::buy ? a_price > b_price : a_price < b_price;
}
bool before(const BookLevel& a, const LevelUpdate& b) {
    return before(a.side, a.price_ticks, b.side, b.price_ticks);
}
bool before(const LevelUpdate& a, const LevelUpdate& b) {
    return before(a.side, a.price_ticks, b.side, b.price_ticks);
}
bool before(const BookLevel& a, const SnapshotLevel& b) {
    return before(a.side, a.price_ticks, b.side, b.price_ticks);
}
bool same_level(const BookLevel& a, const LevelUpdate& b) {
    return a.side == b.side && a.price_ticks == b.price_ticks;
}
std::size_t first_ask(std::span<const BookLevel> book) {
    const auto ask = std::find_if(book.begin(), book.end(),
                                  [](const BookLevel& level) { return level.side == Side::sell; });
    return static_cast<std::size_t>(ask - book.begin());
}
bool crossed(std::span<const BookLevel> book) {
    const auto ask = first_ask(book);
    return ask > 0 && ask < book.size() && book.front().price_ticks >= book[ask].price_ticks;
}
} // namespace

Consumer::Consumer(std::uint32_t symbol_id, std::uint64_t session_id, Time now,
                   ConsumerLimits limits)
    : symbol_(symbol_id), session_(session_id), limits_(limits) {
    if (symbol_id == 0 || symbol_id == std::numeric_limits<std::uint32_t>::max() ||
        !valid_id(session_id)) {
        throw std::invalid_argument("market-data consumer: invalid symbol or session");
    }
    if (limits.levels == 0 || limits.batch_updates == 0 || limits.buffered_updates == 0 ||
        limits.recovery_timeout.count() <= 0 || limits.snapshot_timeout.count() <= 0 ||
        limits.batch_timeout.count() <= 0) {
        throw std::invalid_argument("market-data consumer: limits must be positive");
    }
    for (auto* levels : {&book_, &candidate_, &trial_, &staged_}) {
        levels->reserve(limits.levels);
    }
    batch_.reserve(limits.batch_updates);
    buffer_.reserve(limits.buffered_updates);
    recovery_deadline_ = now + limits.recovery_timeout;
    stats_.recoveries_started = 1;
}

void Consumer::on_frame(std::span<char> frame, Time now) {
    std::optional<Message> message;
    try {
        message = decode(frame);
    } catch (const std::invalid_argument&) {
        on_malformed(now);
        return;
    }
    on_message(*message, now);
}

void Consumer::on_malformed(Time now) {
    tick(now);
    ++stats_.malformed_frames;
    restart_recovery("malformed frame", now, false);
}

void Consumer::on_message(const Message& message, Time now) {
    tick(now);
    std::visit(
        [&](const auto& m) {
            if (m.session_id != session_) {
                if (retired(m.session_id)) {
                    ++stats_.retired_session_frames;
                    return;
                }
                // A new session is never adopted from packets alone (select_session).
                ++stats_.unknown_session_frames;
                if (synchronized()) {
                    restart_recovery("unknown session", now, true);
                }
                return;
            }
            if (m.symbol_id != symbol_) {
                ++stats_.malformed_frames;
                restart_recovery("symbol mismatch", now, false);
                return;
            }
            using T = std::decay_t<decltype(m)>;
            if constexpr (std::is_same_v<T, LevelUpdate>) {
                on_update(m, now);
            } else if constexpr (std::is_same_v<T, SnapshotBegin>) {
                on_begin(m, now);
            } else if constexpr (std::is_same_v<T, SnapshotLevel>) {
                on_level(m);
            } else {
                on_end(m, now);
            }
        },
        message);
}

void Consumer::tick(Time now) {
    if (snapshot_ && now >= snapshot_deadline_) {
        ++stats_.timeouts;
        ++stats_.snapshots_discarded;
        discard_snapshot();
        if (!synchronized()) {
            last_failure_ = "snapshot timeout";
        }
    }
    if (synchronized()) {
        if (!batch_.empty() && now >= batch_deadline_) {
            ++stats_.timeouts;
            restart_recovery("batch timeout", now, true);
        }
        return;
    }
    if (now >= recovery_deadline_) {
        ++stats_.timeouts;
        restart_recovery("recovery timeout", now, false);
    }
}

void Consumer::select_session(std::uint64_t session_id, Time now) {
    if (!valid_id(session_id) || retired(session_id)) {
        throw std::invalid_argument("market-data consumer: invalid or retired session");
    }
    if (session_id == session_) {
        return;
    }
    if (retired_count_ == retired_.size()) {
        std::rotate(retired_.begin(), retired_.begin() + 1, retired_.end());
        --retired_count_;
    }
    retired_[retired_count_++] = session_;
    session_ = session_id;
    restart_recovery("session changed", now, false);
    required_sequence_ = 0; // the old session's sequence numbers mean nothing now
}

std::span<const BookLevel> Consumer::bids() const {
    return std::span<const BookLevel>(book_).first(first_ask(book_));
}
std::span<const BookLevel> Consumer::asks() const {
    return std::span<const BookLevel>(book_).subspan(first_ask(book_));
}
std::optional<std::int64_t> Consumer::best_bid() const {
    const auto levels = bids();
    return levels.empty() ? std::nullopt : std::optional(levels.front().price_ticks);
}
std::optional<std::int64_t> Consumer::best_ask() const {
    const auto levels = asks();
    return levels.empty() ? std::nullopt : std::optional(levels.front().price_ticks);
}

void Consumer::on_update(const LevelUpdate& update, Time now) {
    if (!synchronized()) {
        if (buffer_.size() >= limits_.buffered_updates) {
            ++stats_.limit_breaches;
            restart_recovery("recovery buffer overflow", now, true);
        }
        buffer_.push_back(update);
        return;
    }
    if (update.sequence <= sequence_) {
        ++stats_.duplicates_ignored;
        return;
    }
    switch (stage(update, sequence_, now)) {
    case Staged::duplicate: ++stats_.duplicates_ignored; return;
    case Staged::pending: return;
    case Staged::complete:
        if (!apply_batch(book_, candidate_)) {
            restart_recovery(stage_reason_, now, true);
            return;
        }
        book_.swap(candidate_);
        sequence_ = update.sequence;
        required_sequence_ = sequence_;
        batch_.clear();
        ++stats_.batches_applied;
        return;
    case Staged::gap:
        ++stats_.gaps;
        restart_recovery(stage_reason_, now, true);
        buffer_.push_back(update);
        return;
    case Staged::invalid:
        if (valid_id(update.sequence)) {
            required_sequence_ = std::max(required_sequence_, update.sequence);
        }
        restart_recovery(stage_reason_, now, true);
        return;
    }
}

Consumer::Staged Consumer::stage(const LevelUpdate& update, std::uint64_t sequence, Time now) {
    if (sequence == final_sequence) {
        stage_reason_ = "feed sequence exhausted";
        return Staged::invalid;
    }
    if (update.sequence != sequence + 1) {
        stage_reason_ = "sequence gap";
        return Staged::gap;
    }
    if (update.update_count > limits_.batch_updates) {
        ++stats_.limit_breaches;
        stage_reason_ = "batch update limit";
        return Staged::invalid;
    }
    if (!batch_.empty() && update.update_count != batch_.front().update_count) {
        stage_reason_ = "batch count changed";
        return Staged::invalid;
    }
    if (update.update_index < batch_.size()) {
        if (batch_[update.update_index] == update) {
            return Staged::duplicate;
        }
        stage_reason_ = "conflicting duplicate update";
        return Staged::invalid;
    }
    if (update.update_index != batch_.size()) {
        stage_reason_ = "missing update index";
        return Staged::gap;
    }
    if (!batch_.empty() && !before(batch_.back(), update)) {
        stage_reason_ = "batch order or repeated level";
        return Staged::invalid;
    }
    if (batch_.empty()) {
        batch_deadline_ = now + limits_.batch_timeout;
    }
    batch_.push_back(update);
    return batch_.size() == update.update_count ? Staged::complete : Staged::pending;
}

// Merge one complete batch into `from`, writing the result to `to`. Both books
// and the batch are in canonical order, so this is a single linear pass.
bool Consumer::apply_batch(const std::vector<BookLevel>& from, std::vector<BookLevel>& to) {
    to.clear();
    std::size_t i = 0;
    auto update = batch_.begin();
    const auto emit = [&](const BookLevel& level) {
        if (to.size() >= limits_.levels) {
            ++stats_.limit_breaches;
            stage_reason_ = "book level limit";
            return false;
        }
        to.push_back(level);
        return true;
    };
    while (i < from.size() || update != batch_.end()) {
        if (update == batch_.end() || (i < from.size() && before(from[i], *update))) {
            if (!emit(from[i++])) {
                return false;
            }
            continue;
        }
        if (i < from.size() && same_level(from[i], *update)) {
            ++i;
        }
        if (update->quantity != 0 &&
            !emit(BookLevel{update->side, update->price_ticks, update->quantity})) {
            return false;
        }
        ++update;
    }
    if (crossed(to)) {
        stage_reason_ = "crossed book";
        return false;
    }
    return true;
}

void Consumer::on_begin(const SnapshotBegin& begin, Time now) {
    if (snapshot_) {
        ++stats_.snapshots_discarded;
    }
    discard_snapshot();
    if (begin.level_count > limits_.levels) {
        ++stats_.limit_breaches;
        ++stats_.snapshots_discarded;
        if (!synchronized()) {
            last_failure_ = "snapshot level limit";
        }
        return;
    }
    snapshot_ = begin;
    snapshot_deadline_ = now + limits_.snapshot_timeout;
}

void Consumer::on_level(const SnapshotLevel& level) {
    if (!snapshot_) {
        ++stats_.snapshot_fragments_ignored;
        return;
    }
    if (level.snapshot_id != snapshot_->snapshot_id || level.level_index != staged_.size() ||
        level.level_index >= snapshot_->level_count ||
        (!staged_.empty() && !before(staged_.back(), level))) {
        ++stats_.snapshots_discarded;
        discard_snapshot();
        return;
    }
    staged_.push_back(BookLevel{level.side, level.price_ticks, level.quantity});
}

void Consumer::on_end(const SnapshotEnd& end, Time now) {
    if (!snapshot_) {
        ++stats_.snapshot_fragments_ignored;
        return;
    }
    if (end.snapshot_id != snapshot_->snapshot_id || end.sequence != snapshot_->sequence ||
        end.level_count != snapshot_->level_count || staged_.size() != end.level_count ||
        crossed(staged_)) {
        ++stats_.snapshots_discarded;
        discard_snapshot();
        return;
    }
    if (!synchronized()) {
        complete_recovery(end.sequence, now);
        return;
    }
    // Cross-check: a snapshot at exactly the applied sequence must equal the book.
    if (end.sequence != sequence_ || !batch_.empty()) {
        ++stats_.cross_checks_skipped;
    } else if (staged_ == book_) {
        ++stats_.cross_checks_passed;
    } else {
        // Same boundary, validated snapshot: it is authoritative.
        ++stats_.cross_check_mismatches;
        ++stats_.recoveries_started;
        ++stats_.recoveries_completed;
        last_failure_ = "cross-check mismatch";
        book_.swap(staged_);
    }
    discard_snapshot();
}

// Snapshot S plus buffered batches S+1, S+2, ... becomes the synchronized book,
// but only if it reaches required_sequence_: never behind the last committed
// book, and never before an update this session is known to have sent.
void Consumer::complete_recovery(std::uint64_t snapshot_sequence, Time now) {
    buffer_.erase(std::remove_if(buffer_.begin(), buffer_.end(),
                                 [&](const LevelUpdate& update) {
                                     return update.sequence <= snapshot_sequence;
                                 }),
                  buffer_.end());
    if (!buffer_.empty() &&
        (buffer_.front().sequence != snapshot_sequence + 1 || buffer_.front().update_index != 0)) {
        // Updates between S and the first buffered one were missed: wait for a later snapshot.
        ++stats_.snapshots_not_covering;
        discard_snapshot();
        return;
    }
    trial_ = staged_;
    auto sequence = snapshot_sequence;
    std::uint64_t replayed = 0;
    batch_.clear();
    for (const auto& update : buffer_) {
        if (update.sequence <= sequence) {
            ++stats_.duplicates_ignored;
            continue;
        }
        switch (stage(update, sequence, now)) {
        case Staged::duplicate: ++stats_.duplicates_ignored; break;
        case Staged::pending: break;
        case Staged::complete:
            if (!apply_batch(trial_, candidate_)) {
                restart_recovery(stage_reason_, now, false);
                return;
            }
            trial_.swap(candidate_);
            sequence = update.sequence;
            batch_.clear();
            ++replayed;
            break;
        case Staged::gap: ++stats_.gaps; [[fallthrough]];
        case Staged::invalid: restart_recovery(stage_reason_, now, false); return;
        }
    }
    if (sequence < required_sequence_) {
        // Too old: publishing it would move the book backwards or skip known updates.
        // Keep the buffer and wait for a snapshot that reaches the minimum.
        ++stats_.snapshots_not_covering;
        batch_.clear();
        discard_snapshot();
        return;
    }
    // Any partial batch left in batch_ continues as the live batch.
    book_.swap(trial_);
    sequence_ = sequence;
    required_sequence_ = sequence;
    has_book_ = true;
    state_ = ConsumerState::synchronized;
    buffer_.clear();
    discard_snapshot();
    stats_.batches_applied += replayed;
    ++stats_.recoveries_completed;
}

void Consumer::restart_recovery(const char* reason, Time now, bool keep_snapshot) {
    last_failure_ = reason;
    state_ = ConsumerState::recovering;
    // Discarded updates still happened: a recovered book must reach them.
    for (const auto* updates : {&batch_, &buffer_}) {
        for (const auto& update : *updates) {
            required_sequence_ = std::max(required_sequence_, update.sequence);
        }
    }
    batch_.clear();
    buffer_.clear();
    if (!keep_snapshot) {
        discard_snapshot();
    }
    recovery_deadline_ = now + limits_.recovery_timeout;
    ++stats_.recoveries_started;
}

void Consumer::discard_snapshot() {
    snapshot_.reset();
    staged_.clear();
}

bool Consumer::retired(std::uint64_t session_id) const {
    const auto end = retired_.begin() + static_cast<std::ptrdiff_t>(retired_count_);
    return std::find(retired_.begin(), end, session_id) != end;
}
} // namespace hft::md
