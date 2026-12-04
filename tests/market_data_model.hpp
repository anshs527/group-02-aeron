#pragma once
// Test oracle only: contract semantics, not a production consumer or recovery service.
#include "hft/market_data.hpp"
#include <algorithm>
#include <chrono>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <vector>

namespace md_test {
struct Key {
    hft::Side side;
    std::int64_t price;
    bool operator==(const Key&) const = default;
    bool operator<(const Key& other) const {
        if (side != other.side)
            return side == hft::Side::buy;
        return side == hft::Side::buy ? price > other.price : price < other.price;
    }
};
using Book = std::map<Key, std::uint64_t>;
class Model {
  public:
    using Time = std::chrono::steady_clock::time_point;
    explicit Model(std::size_t limit = 1024) : limit_(limit) {}
    Book book;
    bool synchronized = false;
    std::uint64_t sequence = 0;
    void select_session(std::uint64_t session, Time now) {
        if (session == 0 || session == UINT64_MAX || retired_.contains(session))
            fail("invalid session");
        if (session_ && session_ != session)
            retired_.insert(session_);
        session_ = session;
        synchronized = false;
        snapshot_.reset();
        staged_.clear();
        batch_.clear();
        buffered_.clear();
        recovery_deadline_ = now + std::chrono::seconds(1);
    }
    void tick(Time now) {
        if ((!synchronized && now >= recovery_deadline_) ||
            (!batch_.empty() && now >= batch_deadline_))
            fail("timeout");
    }
    void accept(const hft::md::Message& message, Time now = {}) {
        try {
            tick(now);
            std::visit(
                [&](const auto& m) {
                    auto bytes = hft::md::encode(m);
                    static_cast<void>(hft::md::decode(bytes));
                    if (retired_.contains(m.session_id))
                        return;
                    if (m.session_id != session_ || m.symbol_id != 1)
                        fail("session/symbol mismatch");
                    consume(m, now);
                },
                message);
        } catch (...) {
            synchronized = false;
            snapshot_.reset();
            staged_.clear();
            batch_.clear();
            buffered_.clear();
            throw;
        }
    }

  private:
    [[noreturn]] void fail(const char* reason) {
        synchronized = false;
        snapshot_.reset();
        staged_.clear();
        batch_.clear();
        buffered_.clear();
        throw std::invalid_argument(reason);
    }
    void consume(const hft::md::SnapshotBegin& m, Time) {
        if (snapshot_ || synchronized || !batch_.empty() || m.level_count > limit_)
            fail("snapshot start");
        snapshot_ = m;
        staged_.clear();
    }
    void consume(const hft::md::SnapshotLevel& m, Time) {
        if (!snapshot_ || m.snapshot_id != snapshot_->snapshot_id ||
            m.level_index != staged_.size() || m.level_index >= snapshot_->level_count)
            fail("snapshot level identity/index");
        Key key{m.side, m.price_ticks};
        if (!staged_.empty() && !(staged_.rbegin()->first < key))
            fail("snapshot order/duplicate");
        staged_.emplace(key, m.quantity);
    }
    void consume(const hft::md::SnapshotEnd& m, Time now) {
        if (!snapshot_ || m.snapshot_id != snapshot_->snapshot_id ||
            m.sequence != snapshot_->sequence || m.level_count != snapshot_->level_count ||
            staged_.size() != m.level_count)
            fail("snapshot end");
        validate_book(staged_);
        // Preserve last complete book if buffered recovery cannot be reconciled.
        const auto previous = book;
        const auto previous_sequence = sequence;
        book = staged_;
        sequence = m.sequence;
        synchronized = true;
        snapshot_.reset();
        staged_.clear();
        auto buffered = std::move(buffered_);
        buffered_.clear();
        try {
            for (const auto& update : buffered)
                consume(update, now);
        } catch (...) {
            book = previous;
            sequence = previous_sequence;
            throw;
        }
    }
    void consume(const hft::md::LevelUpdate& m, Time now) {
        if (!synchronized) {
            if (buffered_.size() >= limit_)
                fail("recovery buffer overflow");
            buffered_.push_back(m);
            return;
        }
        if (m.sequence <= sequence)
            return;
        if (sequence == UINT64_MAX - 1 || m.sequence != sequence + 1 || m.update_count > limit_)
            fail("sequence gap or count limit");
        if (batch_.empty())
            batch_deadline_ = now + std::chrono::seconds(1);
        if (!batch_.empty() && m.update_count != batch_.front().update_count)
            fail("batch count conflict");
        if (m.update_index < batch_.size()) {
            if (batch_[m.update_index] != m)
                fail("conflicting duplicate");
            return;
        }
        if (m.update_index != batch_.size())
            fail("missing update index");
        Key key{m.side, m.price_ticks};
        if (!batch_.empty() && !(Key{batch_.back().side, batch_.back().price_ticks} < key))
            fail("batch ordering/duplicate level");
        batch_.push_back(m);
        if (batch_.size() != m.update_count)
            return;
        auto next = book;
        for (const auto& update : batch_) {
            Key k{update.side, update.price_ticks};
            if (update.quantity == 0)
                next.erase(k);
            else
                next[k] = update.quantity;
        }
        if (next.size() > limit_)
            fail("book limit");
        validate_book(next);
        book.swap(next);
        sequence = m.sequence;
        batch_.clear();
    }
    void validate_book(const Book& candidate) {
        std::optional<std::int64_t> bid, ask;
        for (const auto& [key, quantity] : candidate) {
            if (!quantity)
                fail("zero snapshot level");
            if (key.side == hft::Side::buy && !bid)
                bid = key.price;
            if (key.side == hft::Side::sell && !ask)
                ask = key.price;
        }
        if (bid && ask && *bid >= *ask)
            fail("crossed book");
    }
    std::size_t limit_;
    std::uint64_t session_ = 0;
    std::set<std::uint64_t> retired_;
    Time recovery_deadline_{}, batch_deadline_{};
    std::optional<hft::md::SnapshotBegin> snapshot_;
    Book staged_;
    std::vector<hft::md::LevelUpdate> batch_, buffered_;
};
} // namespace md_test
