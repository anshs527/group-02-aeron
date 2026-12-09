#include "hft/market_data_consumer.hpp"
#include "hft/market_data_publisher.hpp"
#include "hft/order_book.hpp"

#include <gtest/gtest.h>

#include <limits>
#include <map>
#include <random>
#include <vector>

namespace {
using namespace hft;
using namespace hft::md;
using namespace std::chrono_literals;
using Time = Consumer::Time;
using Book = std::vector<BookLevel>;

constexpr std::uint64_t session = 7;
constexpr std::uint32_t symbol = 1;
const Time t0{};

BookLevel bid(std::int64_t price, std::uint64_t quantity) { return {Side::buy, price, quantity}; }
BookLevel ask(std::int64_t price, std::uint64_t quantity) { return {Side::sell, price, quantity}; }
LevelUpdate update(std::uint64_t sequence, std::uint32_t index, std::uint32_t count,
                   BookLevel level, std::uint64_t feed = session) {
    return {feed, symbol, sequence, index, count, level.side, level.price_ticks, level.quantity};
}
void snapshot(Consumer& c, std::uint64_t id, std::uint64_t sequence, const Book& levels,
              Time now = t0, std::uint64_t feed = session) {
    const auto count = static_cast<std::uint32_t>(levels.size());
    c.on_message(SnapshotBegin{feed, symbol, id, sequence, count}, now);
    for (std::uint32_t i = 0; i < count; ++i) {
        c.on_message(SnapshotLevel{feed, symbol, id, i, levels[i].side, levels[i].price_ticks,
                                   levels[i].quantity},
                     now);
    }
    c.on_message(SnapshotEnd{feed, symbol, id, sequence, count}, now);
}
Book book(const Consumer& c) { return {c.levels().begin(), c.levels().end()}; }
// Consumer synchronized at `sequence` with `levels`.
void sync(Consumer& c, std::uint64_t sequence, const Book& levels) {
    snapshot(c, 1000 + sequence, sequence, levels);
    ASSERT_TRUE(c.synchronized());
    ASSERT_EQ(c.sequence(), sequence);
}

TEST(MarketDataConsumer, StartsRecoveringWithoutABook) {
    Consumer c(symbol, session, t0);
    EXPECT_EQ(c.state(), ConsumerState::recovering);
    EXPECT_FALSE(c.has_book());
    EXPECT_FALSE(c.stale());
    EXPECT_TRUE(c.levels().empty());
}

TEST(MarketDataConsumer, EmptySnapshotSynchronizesAtSequenceZero) {
    Consumer c(symbol, session, t0);
    snapshot(c, 1, 0, {});
    EXPECT_TRUE(c.synchronized());
    EXPECT_EQ(c.sequence(), 0U);
    EXPECT_TRUE(c.levels().empty());
    EXPECT_EQ(c.stats().recoveries_completed, 1U);
}

TEST(MarketDataConsumer, AppliesBatchesWithAbsoluteQuantitiesAndDeletes) {
    Consumer c(symbol, session, t0);
    sync(c, 0, {});
    c.on_message(update(1, 0, 2, bid(99, 5)), t0);
    c.on_message(update(1, 1, 2, ask(101, 3)), t0);
    EXPECT_EQ(book(c), (Book{bid(99, 5), ask(101, 3)}));
    c.on_message(update(2, 0, 1, bid(99, 2)), t0); // sets, not adds
    c.on_message(update(3, 0, 2, bid(98, 4)), t0);
    c.on_message(update(3, 1, 2, ask(101, 0)), t0); // zero deletes
    EXPECT_EQ(book(c), (Book{bid(99, 2), bid(98, 4)}));
    EXPECT_EQ(c.best_bid(), 99);
    EXPECT_EQ(c.best_ask(), std::nullopt);
    EXPECT_EQ(c.bids().size(), 2U);
    EXPECT_TRUE(c.asks().empty());
    EXPECT_EQ(c.sequence(), 3U);
    EXPECT_EQ(c.stats().batches_applied, 3U);
}

TEST(MarketDataConsumer, BatchIsAppliedAtomically) {
    Consumer c(symbol, session, t0);
    sync(c, 0, {ask(101, 5)});
    // A buy at 101 takes the whole ask and rests: alone, index 0 would cross the book.
    c.on_message(update(1, 0, 2, bid(101, 2)), t0);
    EXPECT_EQ(book(c), (Book{ask(101, 5)}));
    EXPECT_EQ(c.sequence(), 0U);
    c.on_message(update(1, 1, 2, ask(101, 0)), t0);
    EXPECT_EQ(book(c), (Book{bid(101, 2)}));
    EXPECT_EQ(c.sequence(), 1U);
}

TEST(MarketDataConsumer, IgnoresDuplicatesAndToleratesIdenticalRepeats) {
    Consumer c(symbol, session, t0);
    sync(c, 0, {});
    c.on_message(update(1, 0, 1, bid(99, 5)), t0);
    c.on_message(update(1, 0, 1, bid(99, 7)), t0); // already applied sequence
    c.on_message(update(2, 0, 2, ask(101, 1)), t0);
    c.on_message(update(2, 0, 2, ask(101, 1)), t0); // identical repeated index
    c.on_message(update(2, 1, 2, ask(102, 1)), t0);
    EXPECT_TRUE(c.synchronized());
    EXPECT_EQ(book(c), (Book{bid(99, 5), ask(101, 1), ask(102, 1)}));
    EXPECT_EQ(c.stats().duplicates_ignored, 2U);
}

TEST(MarketDataConsumer, ConflictingDuplicateLosesSyncButKeepsStaleBook) {
    Consumer c(symbol, session, t0);
    sync(c, 0, {bid(99, 5)});
    c.on_message(update(1, 0, 2, bid(98, 1)), t0);
    c.on_message(update(1, 0, 2, bid(98, 2)), t0);
    EXPECT_FALSE(c.synchronized());
    EXPECT_TRUE(c.stale());
    EXPECT_EQ(book(c), (Book{bid(99, 5)}));
    EXPECT_STREQ(c.last_failure(), "conflicting duplicate update");
}

TEST(MarketDataConsumer, RejectsBadBatchShapes) {
    struct Case {
        const char* name;
        std::vector<LevelUpdate> updates;
        const char* reason;
    };
    const std::vector<Case> cases{
        {"count changes",
         {update(1, 0, 2, bid(99, 1)), update(1, 1, 3, bid(98, 1))},
         "batch count changed"},
        {"out of order",
         {update(1, 0, 2, bid(98, 1)), update(1, 1, 2, bid(99, 1))},
         "batch order or repeated level"},
        {"repeated level",
         {update(1, 0, 2, bid(99, 1)), update(1, 1, 2, bid(99, 2))},
         "batch order or repeated level"},
        {"skipped index", {update(1, 1, 2, bid(99, 1))}, "missing update index"},
        {"crossed result", {update(1, 0, 1, bid(101, 1))}, "crossed book"},
    };
    for (const auto& test : cases) {
        SCOPED_TRACE(test.name);
        Consumer c(symbol, session, t0);
        sync(c, 0, {ask(101, 5)});
        for (const auto& u : test.updates) {
            c.on_message(u, t0);
        }
        EXPECT_FALSE(c.synchronized());
        EXPECT_STREQ(c.last_failure(), test.reason);
        EXPECT_EQ(book(c), (Book{ask(101, 5)}));
    }
}

TEST(MarketDataConsumer, GapMarksBookStaleThenSnapshotAndBufferedBatchesRecover) {
    Consumer c(symbol, session, t0);
    sync(c, 0, {});
    c.on_message(update(1, 0, 1, ask(101, 5)), t0);
    c.on_message(update(3, 0, 1, bid(99, 2)), t0); // sequence 2 was lost
    EXPECT_TRUE(c.stale());
    EXPECT_EQ(book(c), (Book{ask(101, 5)}));
    EXPECT_STREQ(c.last_failure(), "sequence gap");
    c.on_message(update(4, 0, 1, bid(98, 1)), t0);
    snapshot(c, 2, 2, {ask(101, 5), ask(102, 1)});
    EXPECT_TRUE(c.synchronized());
    EXPECT_EQ(c.sequence(), 4U);
    EXPECT_EQ(book(c), (Book{bid(99, 2), bid(98, 1), ask(101, 5), ask(102, 1)}));
    EXPECT_EQ(c.stats().gaps, 1U);
    EXPECT_EQ(c.stats().recoveries_completed, 2U);
}

TEST(MarketDataConsumer, SnapshotThatDoesNotCoverBufferedUpdatesIsSkipped) {
    Consumer c(symbol, session, t0);
    c.on_message(update(5, 0, 1, bid(99, 1)), t0);
    snapshot(c, 1, 3, {}); // sequence 4 missing between snapshot and buffer
    EXPECT_FALSE(c.synchronized());
    EXPECT_EQ(c.stats().snapshots_not_covering, 1U);
    snapshot(c, 2, 4, {ask(101, 1)});
    EXPECT_TRUE(c.synchronized());
    EXPECT_EQ(c.sequence(), 5U);
    EXPECT_EQ(book(c), (Book{bid(99, 1), ask(101, 1)}));
}

TEST(MarketDataConsumer, BufferedUpdatesAtOrBeforeSnapshotAreDiscarded) {
    Consumer c(symbol, session, t0);
    c.on_message(update(1, 0, 1, bid(90, 1)), t0);
    c.on_message(update(2, 0, 1, bid(91, 1)), t0);
    snapshot(c, 1, 2, {bid(95, 3)});
    EXPECT_EQ(book(c), (Book{bid(95, 3)}));
    EXPECT_EQ(c.sequence(), 2U);
}

TEST(MarketDataConsumer, TimeoutAfterGapStillRequiresTheKnownUpdates) {
    Consumer c(symbol, session, t0);
    sync(c, 0, {});
    c.on_message(update(1, 0, 1, bid(99, 1)), t0);
    c.on_message(update(2, 0, 1, bid(98, 1)), t0);
    c.on_message(update(4, 0, 1, bid(97, 1)), t0); // 3 lost; 4 is buffered
    c.tick(t0 + 5s);                               // recovery timeout clears the buffer
    EXPECT_STREQ(c.last_failure(), "recovery timeout");
    snapshot(c, 1, 1, {bid(99, 1)}, t0 + 5s); // older than the committed book (2)
    EXPECT_FALSE(c.synchronized());
    snapshot(c, 2, 3, {bid(99, 1), bid(98, 1), bid(96, 1)}, t0 + 5s); // before known update 4
    EXPECT_FALSE(c.synchronized());
    EXPECT_EQ(c.stats().snapshots_not_covering, 2U);
    EXPECT_EQ(c.sequence(), 2U); // the stale book is unchanged
    EXPECT_EQ(book(c), (Book{bid(99, 1), bid(98, 1)}));
    snapshot(c, 3, 4, {bid(99, 1), bid(98, 1), bid(97, 1)}, t0 + 5s);
    EXPECT_TRUE(c.synchronized());
    EXPECT_EQ(c.sequence(), 4U);
}

TEST(MarketDataConsumer, SnapshotOlderThanCommittedBookIsNotPublished) {
    Consumer c(symbol, session, t0);
    sync(c, 0, {});
    for (std::uint64_t s = 1; s <= 5; ++s) {
        c.on_message(update(s, 0, 1, bid(90 + static_cast<std::int64_t>(s), 1)), t0);
    }
    c.on_malformed(t0); // lose sync with nothing buffered
    snapshot(c, 1, 3, {bid(93, 1), bid(92, 1), bid(91, 1)});
    EXPECT_FALSE(c.synchronized());
    EXPECT_EQ(c.sequence(), 5U);
    EXPECT_EQ(c.stats().snapshots_not_covering, 1U);
    // A buffered replay may carry an older snapshot up to the minimum.
    c.on_message(update(6, 0, 1, bid(96, 1)), t0);
    snapshot(c, 2, 5, {bid(95, 1), bid(94, 1), bid(93, 1), bid(92, 1), bid(91, 1)});
    EXPECT_TRUE(c.synchronized());
    EXPECT_EQ(c.sequence(), 6U);
}

TEST(MarketDataConsumer, FailedReplayCommitsNothing) {
    Consumer c(symbol, session, t0);
    c.on_message(update(1, 0, 1, bid(99, 1)), t0);  // valid on the snapshot
    c.on_message(update(2, 0, 1, bid(101, 1)), t0); // crosses the snapshot's ask
    snapshot(c, 1, 0, {ask(100, 1)});
    EXPECT_FALSE(c.synchronized());
    EXPECT_FALSE(c.has_book());
    EXPECT_STREQ(c.last_failure(), "crossed book");
    EXPECT_EQ(c.stats().batches_applied, 0U);     // batch 1 only reached the scratch book
    snapshot(c, 2, 1, {bid(99, 1), ask(100, 1)}); // update 2 is known: 1 is too old
    EXPECT_FALSE(c.synchronized());
    snapshot(c, 3, 2, {bid(99, 1)});
    EXPECT_TRUE(c.synchronized());
    EXPECT_EQ(c.stats().batches_applied, 0U);
}

TEST(MarketDataConsumer, NewSessionResetsTheMinimumSequence) {
    Consumer c(symbol, session, t0);
    sync(c, 0, {});
    c.on_message(update(1, 0, 1, bid(99, 1)), t0);
    c.on_message(update(2, 0, 1, bid(98, 1)), t0);
    c.select_session(9, t0);
    snapshot(c, 1, 0, {}, t0, 9); // a restarted exchange starts again at 0
    EXPECT_TRUE(c.synchronized());
    EXPECT_EQ(c.sequence(), 0U);
}

TEST(MarketDataConsumer, PartialBufferedBatchContinuesAfterRecovery) {
    Consumer c(symbol, session, t0);
    c.on_message(update(2, 0, 2, bid(99, 1)), t0);
    snapshot(c, 1, 1, {});
    EXPECT_TRUE(c.synchronized());
    EXPECT_EQ(c.sequence(), 1U);
    c.on_message(update(2, 1, 2, ask(101, 1)), t0);
    EXPECT_EQ(c.sequence(), 2U);
    EXPECT_EQ(book(c), (Book{bid(99, 1), ask(101, 1)}));
}

TEST(MarketDataConsumer, LateJoinIgnoresSnapshotFragmentsUntilNextBegin) {
    Consumer c(symbol, session, t0);
    c.on_message(SnapshotLevel{session, symbol, 4, 1, Side::sell, 101, 1}, t0);
    c.on_message(SnapshotEnd{session, symbol, 4, 0, 2}, t0);
    EXPECT_FALSE(c.synchronized());
    EXPECT_EQ(c.stats().snapshot_fragments_ignored, 2U);
    snapshot(c, 5, 0, {});
    EXPECT_TRUE(c.synchronized());
}

TEST(MarketDataConsumer, InvalidOrInterleavedSnapshotsAreDiscarded) {
    Consumer c(symbol, session, t0);
    c.on_message(SnapshotBegin{session, symbol, 1, 0, 1}, t0);
    c.on_message(SnapshotBegin{session, symbol, 2, 0, 0}, t0); // interleaved
    c.on_message(SnapshotEnd{session, symbol, 1, 0, 1}, t0);   // stale end
    EXPECT_FALSE(c.synchronized());
    snapshot(c, 3, 0, {bid(101, 1), ask(101, 1)}); // crossed
    EXPECT_FALSE(c.synchronized());
    snapshot(c, 4, 0, {ask(101, 1), bid(99, 1)}); // wrong order
    EXPECT_FALSE(c.synchronized());
    c.on_message(SnapshotBegin{session, symbol, 5, 0, 1}, t0);
    c.on_message(SnapshotEnd{session, symbol, 5, 0, 1}, t0); // missing level
    EXPECT_FALSE(c.synchronized());
    EXPECT_EQ(c.stats().snapshots_discarded, 5U);
    snapshot(c, 6, 0, {bid(99, 1)});
    EXPECT_TRUE(c.synchronized());
}

TEST(MarketDataConsumer, CrossCheckPassesSkipsAndCorrectsMismatch) {
    Consumer c(symbol, session, t0);
    sync(c, 0, {});
    c.on_message(update(1, 0, 1, ask(101, 5)), t0);
    snapshot(c, 2, 1, {ask(101, 5)});
    EXPECT_EQ(c.stats().cross_checks_passed, 1U);
    snapshot(c, 3, 0, {}); // older boundary: not comparable
    EXPECT_EQ(c.stats().cross_checks_skipped, 1U);
    snapshot(c, 4, 1, {ask(101, 4)}); // same boundary, different book
    EXPECT_EQ(c.stats().cross_check_mismatches, 1U);
    EXPECT_STREQ(c.last_failure(), "cross-check mismatch");
    EXPECT_TRUE(c.synchronized());
    EXPECT_EQ(book(c), (Book{ask(101, 4)}));
}

TEST(MarketDataConsumer, CrossCheckIsSkippedWhileABatchIsIncomplete) {
    Consumer c(symbol, session, t0);
    sync(c, 0, {});
    c.on_message(update(1, 0, 2, bid(99, 1)), t0);
    snapshot(c, 2, 0, {});
    EXPECT_EQ(c.stats().cross_checks_skipped, 1U);
    EXPECT_EQ(c.stats().cross_checks_passed, 0U);
}

TEST(MarketDataConsumer, RetiredSessionsAreIgnoredAndUnknownSessionsAreNotAdopted) {
    Consumer c(symbol, session, t0);
    sync(c, 0, {bid(99, 1)});
    c.on_message(update(1, 0, 1, bid(98, 1), 9), t0);
    EXPECT_EQ(c.stats().unknown_session_frames, 1U);
    EXPECT_TRUE(c.stale());
    EXPECT_EQ(c.session_id(), session);
    snapshot(c, 1, 0, {ask(200, 1)}, t0, 9); // still not adopted
    EXPECT_FALSE(c.synchronized());

    c.select_session(9, t0);
    EXPECT_TRUE(c.stale());
    EXPECT_EQ(book(c), (Book{bid(99, 1)}));
    snapshot(c, 1, 0, {ask(200, 1)}, t0, 9);
    EXPECT_TRUE(c.synchronized());
    EXPECT_EQ(book(c), (Book{ask(200, 1)}));
    c.on_message(update(1, 0, 1, bid(98, 1), session), t0);
    EXPECT_EQ(c.stats().retired_session_frames, 1U);
    EXPECT_TRUE(c.synchronized());
    EXPECT_THROW(c.select_session(session, t0), std::invalid_argument);
    EXPECT_THROW(c.select_session(0, t0), std::invalid_argument);
}

TEST(MarketDataConsumer, TimeoutsAreCountedAndRestartRecovery) {
    Consumer c(symbol, session, t0);
    c.tick(t0 + 4999ms);
    EXPECT_EQ(c.stats().timeouts, 0U);
    c.tick(t0 + 5s);
    EXPECT_EQ(c.stats().timeouts, 1U);
    EXPECT_STREQ(c.last_failure(), "recovery timeout");

    Consumer s(symbol, session, t0);
    s.on_message(SnapshotBegin{session, symbol, 1, 0, 1}, t0);
    s.tick(t0 + 2s);
    EXPECT_EQ(s.stats().snapshots_discarded, 1U);
    s.on_message(SnapshotEnd{session, symbol, 1, 0, 0}, t0 + 2s);
    EXPECT_FALSE(s.synchronized());

    Consumer b(symbol, session, t0);
    sync(b, 0, {});
    b.on_message(update(1, 0, 2, bid(99, 1)), t0);
    b.tick(t0 + 1s);
    EXPECT_FALSE(b.synchronized());
    EXPECT_STREQ(b.last_failure(), "batch timeout");
}

TEST(MarketDataConsumer, LimitsAreCheckedBeforeStorageIsUsed) {
    ConsumerLimits limits;
    limits.levels = 2;
    limits.batch_updates = 2;
    limits.buffered_updates = 2;

    Consumer snap(symbol, session, t0, limits);
    snap.on_message(SnapshotBegin{session, symbol, 1, 0, 3}, t0);
    EXPECT_EQ(snap.stats().limit_breaches, 1U);
    EXPECT_STREQ(snap.last_failure(), "snapshot level limit");

    Consumer batch(symbol, session, t0, limits);
    sync(batch, 0, {});
    batch.on_message(update(1, 0, 3, bid(99, 1)), t0);
    EXPECT_STREQ(batch.last_failure(), "batch update limit");

    Consumer buffer(symbol, session, t0, limits);
    for (std::uint64_t s = 1; s <= 3; ++s) {
        buffer.on_message(update(s, 0, 1, bid(99, s)), t0);
    }
    EXPECT_STREQ(buffer.last_failure(), "recovery buffer overflow");

    Consumer levels(symbol, session, t0, limits);
    sync(levels, 0, {bid(99, 1), bid(98, 1)});
    levels.on_message(update(1, 0, 1, bid(97, 1)), t0);
    EXPECT_STREQ(levels.last_failure(), "book level limit");
    EXPECT_EQ(book(levels), (Book{bid(99, 1), bid(98, 1)}));

    EXPECT_THROW(Consumer(symbol, session, t0, ConsumerLimits{0}), std::invalid_argument);
    EXPECT_THROW(Consumer(0, session, t0), std::invalid_argument);
    EXPECT_THROW(Consumer(symbol, 0, t0), std::invalid_argument);
}

TEST(MarketDataConsumer, LevelLimitRejectsBatchWhenLastRetainedLevelDoesNotFit) {
    ConsumerLimits limits;
    limits.levels = 1;
    Consumer c(symbol, session, t0, limits);
    sync(c, 5, {bid(100, 2)});

    c.on_message(update(6, 0, 1, bid(101, 1)), t0);

    EXPECT_TRUE(c.stale());
    EXPECT_EQ(c.stats().limit_breaches, 1U);
    EXPECT_STREQ(c.last_failure(), "book level limit");
    EXPECT_EQ(book(c), (Book{bid(100, 2)}));
    EXPECT_EQ(c.sequence(), 5U);
    EXPECT_EQ(c.stats().batches_applied, 0U);
}

TEST(MarketDataConsumer, RecoverySnapshotMustCoverFirstUpdateOfOversizedBatch) {
    ConsumerLimits limits;
    limits.batch_updates = 1;
    Consumer c(symbol, session, t0, limits);
    sync(c, 5, {bid(100, 2)});

    c.on_message(update(6, 0, 2, bid(101, 1)), t0);
    ASSERT_TRUE(c.stale());
    EXPECT_EQ(c.stats().limit_breaches, 1U);
    EXPECT_STREQ(c.last_failure(), "batch update limit");

    snapshot(c, 1, 5, {bid(100, 2)});
    EXPECT_TRUE(c.stale());
    EXPECT_EQ(c.stats().snapshots_not_covering, 1U);
    EXPECT_EQ(book(c), (Book{bid(100, 2)}));
    EXPECT_EQ(c.sequence(), 5U);

    snapshot(c, 2, 6, {bid(101, 1), bid(100, 3)});
    EXPECT_TRUE(c.synchronized());
    EXPECT_EQ(book(c), (Book{bid(101, 1), bid(100, 3)}));
    EXPECT_EQ(c.sequence(), 6U);
    EXPECT_EQ(c.stats().batches_applied, 0U);
}

TEST(MarketDataConsumer, MalformedFramesAndWrongSymbolLoseSync) {
    Consumer c(symbol, session, t0);
    sync(c, 0, {});
    std::vector<char> garbage(8, '\0');
    c.on_frame(garbage, t0);
    EXPECT_EQ(c.stats().malformed_frames, 1U);
    EXPECT_FALSE(c.synchronized());

    sync(c, 0, {});
    auto frame = encode(update(1, 0, 1, bid(99, 1)));
    c.on_frame(frame, t0);
    EXPECT_EQ(c.sequence(), 1U);

    LevelUpdate other = update(2, 0, 1, bid(98, 1));
    other.symbol_id = 2;
    c.on_message(other, t0);
    EXPECT_STREQ(c.last_failure(), "symbol mismatch");
    c.on_malformed(t0);
    EXPECT_EQ(c.stats().malformed_frames, 3U);
}

TEST(MarketDataConsumer, NeverWrapsTheFinalSequence) {
    constexpr auto last = std::numeric_limits<std::uint64_t>::max() - 1;
    Consumer c(symbol, session, t0);
    sync(c, last, {});
    c.on_message(update(std::numeric_limits<std::uint64_t>::max(), 0, 1, bid(99, 1)), t0);
    EXPECT_FALSE(c.synchronized());
    EXPECT_STREQ(c.last_failure(), "feed sequence exhausted");
}

// Engine aggregate book in canonical feed order.
Book aggregate(const OrderBook& engine) {
    Book out;
    for (const auto side : {Side::buy, Side::sell}) {
        for (const auto& order : engine.resting(side)) {
            if (!out.empty() && out.back().side == side &&
                out.back().price_ticks == order.price_ticks) {
                out.back().quantity += order.leaves_quantity;
            } else {
                out.push_back({side, order.price_ticks, order.leaves_quantity});
            }
        }
    }
    return out;
}

// Real order book -> real publisher -> lossy, duplicating channel -> consumer.
// Whenever the consumer is synchronized its book equals the engine's book at
// that feed sequence, and after losses stop it converges to the final book.
TEST(MarketDataConsumer, ReconstructsEngineBookThroughLossAndDuplication) {
    for (const std::uint64_t seed : {1U, 2U, 3U}) {
        SCOPED_TRACE(seed);
        std::mt19937_64 rng(seed);
        const auto chance = [&](unsigned percent) { return rng() % 100 < percent; };
        OrderBook engine(symbol);
        Publisher publisher(session, symbol);
        Consumer consumer(symbol, session, t0);
        std::map<std::uint64_t, Book> history{{0, {}}};
        std::vector<OrderEvent> events;
        std::array<std::uint64_t, 4> next_id{};
        Time now = t0;
        bool lossy = true;
        const auto deliver = [&](const Message& message) {
            if (lossy && chance(4)) {
                return;
            }
            const int copies = lossy && chance(3) ? 2 : 1;
            for (int i = 0; i < copies; ++i) {
                if (chance(50)) {
                    consumer.on_message(message, now);
                } else {
                    std::visit(
                        [&](const auto& m) {
                            auto frame = encode(m);
                            consumer.on_frame(frame, now);
                        },
                        message);
                }
            }
        };
        const auto check = [&] {
            if (consumer.synchronized()) {
                ASSERT_EQ(book(consumer), history.at(consumer.sequence()))
                    << "sequence " << consumer.sequence();
            }
        };
        publisher.capture_snapshot();
        for (int step = 0; step < 4000; ++step) {
            now += 1ms;
            if (step == 3000) {
                lossy = false;
            }
            if (chance(70)) {
                const auto client = static_cast<std::uint32_t>(1 + rng() % 3);
                events.clear();
                if (chance(25) && next_id[client] > 0) {
                    const auto target = 1 + rng() % next_id[client];
                    engine.cancel({client, ++next_id[client], target, symbol}, events);
                } else {
                    const auto side = chance(50) ? Side::buy : Side::sell;
                    engine.submit({client, ++next_id[client], symbol, side,
                                   static_cast<std::int64_t>(95 + rng() % 11), 1 + rng() % 20},
                                  events);
                }
                publisher.process(events);
                publisher.drain_updates(deliver);
                history[publisher.sequence()] = aggregate(engine);
            }
            if (publisher.snapshot_pending()) {
                publisher.drain_snapshot_frame(deliver);
            } else if (step % 40 == 0) {
                publisher.capture_snapshot();
            }
            consumer.tick(now);
            check();
        }
        publisher.capture_snapshot();
        while (publisher.snapshot_pending()) {
            publisher.drain_snapshot_frame(deliver);
        }
        ASSERT_TRUE(consumer.synchronized());
        EXPECT_EQ(consumer.sequence(), publisher.sequence());
        EXPECT_EQ(book(consumer), aggregate(engine));
        const auto& stats = consumer.stats();
        EXPECT_GT(stats.gaps, 0U);
        EXPECT_GT(stats.recoveries_completed, 1U);
        EXPECT_GT(stats.duplicates_ignored, 0U);
        EXPECT_GT(stats.cross_checks_passed, 0U);
        EXPECT_EQ(stats.cross_check_mismatches, 0U);
    }
}
} // namespace
