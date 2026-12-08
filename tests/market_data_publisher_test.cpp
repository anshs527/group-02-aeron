#include "hft/feed_session.hpp"
#include "hft/market_data_publisher.hpp"
#include "hft/order_book.hpp"
#include "market_data_model.hpp"
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <random>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace hft::md {
struct PublisherTestAccess {
    static void sequence(Publisher& p, std::uint64_t value) { p.sequence_ = value; }
    static void snapshot_id(Publisher& p, std::uint64_t value) { p.snapshot_id_ = value; }
};
} // namespace hft::md
namespace {
using namespace hft;
using namespace hft::md;
struct Harness {
    OrderBook engine{1};
    Publisher publisher{17, 1};
    md_test::Model model;
    std::vector<OrderEvent> events;
    std::vector<Message> received;
    Harness() {
        model.select_session(17, {});
        publisher.capture_snapshot();
        while (publisher.snapshot_pending())
            publisher.drain_snapshot_frame([&](const Message& m) { model.accept(m); });
    }
    md_test::Book expected() {
        md_test::Book result;
        for (auto side : {Side::buy, Side::sell})
            for (const auto& o : engine.resting(side))
                result[{side, o.price_ticks}] += o.leaves_quantity;
        return result;
    }
    void check() {
        publisher.process(events);
        received.clear();
        publisher.drain_updates([&](const Message& m) {
            auto bytes = std::visit(
                [](const auto& value) {
                    auto frame = encode(value);
                    return std::vector<char>(frame.begin(), frame.end());
                },
                m);
            auto decoded = decode(bytes);
            received.push_back(decoded);
            model.accept(decoded);
        });
        EXPECT_TRUE(model.synchronized);
        EXPECT_EQ(model.book, expected());
        EXPECT_EQ(model.sequence, publisher.sequence());
    }
    void submit(NewOrder order) {
        events.clear();
        engine.submit(order, events);
        check();
    }
    void cancel(CancelOrder order) {
        events.clear();
        engine.cancel(order, events);
        check();
    }
    void replace(ReplaceOrder order) {
        events.clear();
        engine.replace(order, events);
        check();
    }
};
TEST(MarketDataPublisher, EngineReconciliationCoalescingAndCanonicalOrder) {
    Harness h;
    h.submit({1, 1, 1, Side::sell, 100, 3});
    h.submit({1, 2, 1, Side::sell, 100, 4});
    h.submit({1, 3, 1, Side::sell, 101, 5});
    h.submit({1, 4, 1, Side::buy, 90, 2});
    h.submit({2, 1, 1, Side::buy, 105, 10}); // Two makers at 100; partial at 101.
    ASSERT_EQ(h.received.size(), 2U);
    EXPECT_EQ(std::get<LevelUpdate>(h.received[0]),
              (LevelUpdate{17, 1, 5, 0, 2, Side::sell, 100, 0}));
    EXPECT_EQ(std::get<LevelUpdate>(h.received[1]),
              (LevelUpdate{17, 1, 5, 1, 2, Side::sell, 101, 2}));
    h.submit({2, 2, 1, Side::buy, 105, 7}); // Remaining taker rests at its limit, not fill price.
    ASSERT_EQ(h.received.size(), 2U);
    EXPECT_EQ(std::get<LevelUpdate>(h.received[0]),
              (LevelUpdate{17, 1, 6, 0, 2, Side::buy, 105, 5}));
    h.cancel({2, 3, 2, 1});
    h.cancel({1, 5, 4, 1});
    EXPECT_TRUE(h.model.book.empty());
    const auto seq = h.publisher.sequence();
    h.cancel({1, 6, 999, 1});
    EXPECT_TRUE(h.received.empty());
    h.submit({1, 1, 1, Side::sell, 100, 3}); // Rejected duplicate.
    EXPECT_EQ(h.publisher.sequence(), seq);
}
TEST(MarketDataPublisher, FixedSeedCommandsReconcileEveryBoundary) {
    Harness h;
    std::mt19937 random(421);
    for (std::uint64_t id = 1; id <= 500; ++id) {
        const auto side = random() % 2 == 0 ? Side::buy : Side::sell;
        const auto resting = h.engine.resting(side);
        if (!resting.empty() && random() % 4 == 0) {
            const auto& order = resting[random() % resting.size()];
            h.cancel({1, id, order.client_order_id, 1});
        } else {
            h.submit({1, id, 1, side, 90 + static_cast<std::int64_t>(random() % 21),
                      1 + static_cast<std::uint64_t>(random() % 10)});
        }
    }
}
// matching-rules.md section 7: a replace moves quantity between levels and may trade.
TEST(MarketDataPublisher, ReplacesReconcileWithEngine) {
    Harness h;
    h.submit({1, 1, 1, Side::sell, 100, 3});
    h.submit({1, 2, 1, Side::sell, 101, 4});
    h.submit({2, 1, 1, Side::buy, 98, 5});
    h.replace({1, 3, 1, 1, 100, 2}); // Same price, smaller: one level changes.
    ASSERT_EQ(h.received.size(), 1U);
    EXPECT_EQ(std::get<LevelUpdate>(h.received[0]),
              (LevelUpdate{17, 1, 4, 0, 1, Side::sell, 100, 2}));
    h.replace({1, 4, 1, 1, 101, 2}); // Move: the old level empties, the new one grows.
    ASSERT_EQ(h.received.size(), 2U);
    EXPECT_EQ(std::get<LevelUpdate>(h.received[0]),
              (LevelUpdate{17, 1, 5, 0, 2, Side::sell, 100, 0}));
    EXPECT_EQ(std::get<LevelUpdate>(h.received[1]),
              (LevelUpdate{17, 1, 5, 1, 2, Side::sell, 101, 6}));
    h.replace({2, 2, 1, 1, 101, 7}); // Crossing: takes 6 at 101, rests 1 at 101.
    EXPECT_EQ(h.model.book, (md_test::Book{{{Side::buy, 101}, 1}}));
    h.submit({1, 5, 1, Side::sell, 103, 4});
    h.submit({2, 3, 1, Side::buy, 103, 1}); // Fills 1 of 4; leaves 3 at 103.
    h.replace({1, 6, 5, 1, 103, 1});        // Total at filled: terminal, level removed.
    EXPECT_FALSE(h.engine.live_order(1, 5));
    EXPECT_EQ(h.model.book, (md_test::Book{{{Side::buy, 101}, 1}}));
    h.replace({2, 4, 1, 1, 101, 7}); // Same price and total: no level changes, no sequence.
    EXPECT_TRUE(h.received.empty());
    EXPECT_EQ(h.engine.live_order(2, 1)->leaves_quantity, 1U);
    const auto seq = h.publisher.sequence();
    h.replace({2, 4, 1, 1, 102, 1}); // Duplicate request ID: rejected, nothing published.
    h.replace({2, 5, 9, 1, 102, 1}); // Unknown target.
    h.replace({2, 6, 3, 1, 102, 1}); // Filled target.
    EXPECT_TRUE(h.received.empty());
    EXPECT_EQ(h.publisher.sequence(), seq);
}
// The book rejects a level the wire cannot carry, so the feed never fails on it.
TEST(MarketDataPublisher, LevelCapRejectionKeepsFeedPublishing) {
    Harness h;
    h.submit({1, 1, 1, Side::buy, 100, UINT64_MAX - 1}); // The largest valid level.
    ASSERT_EQ(h.received.size(), 1U);
    EXPECT_EQ(std::get<LevelUpdate>(h.received[0]),
              (LevelUpdate{17, 1, 1, 0, 1, Side::buy, 100, UINT64_MAX - 1}));
    h.submit({2, 1, 1, Side::buy, 100, 1}); // Level 100 would reach UINT64_MAX.
    ASSERT_TRUE(std::holds_alternative<OrderRejected>(h.events.at(0)));
    EXPECT_TRUE(h.received.empty());
    h.submit({1, 2, 1, Side::buy, 99, 1});
    const auto seq = h.publisher.sequence();
    h.replace({1, 3, 2, 1, 100, 1}); // Move order 2 onto the full level.
    ASSERT_TRUE(std::holds_alternative<OrderRejected>(h.events.at(0)));
    EXPECT_TRUE(h.received.empty());
    EXPECT_EQ(h.publisher.sequence(), seq);
    EXPECT_FALSE(h.publisher.failed());
    h.submit({2, 2, 1, Side::sell, 120, 4});
    ASSERT_EQ(h.received.size(), 1U);
    EXPECT_EQ(std::get<LevelUpdate>(h.received[0]),
              (LevelUpdate{17, 1, seq + 1, 0, 1, Side::sell, 120, 4}));
    EXPECT_FALSE(h.publisher.failed());
}
TEST(MarketDataPublisher, FixedSeedCommandsWithReplacesReconcileEveryBoundary) {
    Harness h;
    std::mt19937 random(38);
    for (std::uint64_t id = 1; id <= 1000; ++id) {
        const auto side = random() % 2 == 0 ? Side::buy : Side::sell;
        const auto resting = h.engine.resting(side);
        const auto roll = random() % 8;
        const auto price = 90 + static_cast<std::int64_t>(random() % 21);
        const auto quantity = 1 + static_cast<std::uint64_t>(random() % 10);
        if (!resting.empty() && roll < 2) {
            const auto& order = resting[random() % resting.size()];
            h.cancel({1, id, order.client_order_id, 1});
        } else if (!resting.empty() && roll < 5) {
            const auto& order = resting[random() % resting.size()];
            h.replace({1, id, order.client_order_id, 1, price, quantity});
        } else {
            h.submit({1, id, 1, side, price, quantity});
        }
    }
}
TEST(MarketDataPublisher, InconsistentReplaceEventsFailFeed) {
    for (int field = 0; field < 7; ++field) {
        OrderBook book(1);
        Publisher p(1, 1);
        std::vector<OrderEvent> events;
        book.submit({1, 1, 1, Side::sell, 100, 5}, events);
        book.submit({2, 1, 1, Side::buy, 98, 4}, events);
        p.process(std::span<const OrderEvent>(events).first(1));
        p.drain_updates([](const Message&) {});
        p.process(std::span<const OrderEvent>(events).subspan(1));
        p.drain_updates([](const Message&) {});
        events.clear();
        book.replace({2, 2, 1, 1, 100, 4}, events); // Crosses 4 of the 5 at 100.
        ASSERT_EQ(events.size(), 3U);
        auto& r = std::get<OrderReplaced>(events[0]);
        auto& taker = std::get<OrderExecuted>(events[2]);
        if (field == 0)
            r.side = Side::sell;
        if (field == 1)
            r.orig_client_order_id = 2;
        if (field == 2)
            r.leaves_quantity = 3; // Fills would exceed the open quantity.
        if (field == 3)
            r.price_ticks = 99; // The taker could not have paid 100.
        if (field == 4)
            r.leaves_quantity = 0; // A terminal replace never trades.
        if (field == 5)
            taker.order_id = 1;
        if (field == 6)
            r.symbol_id = 2;
        SCOPED_TRACE(field);
        EXPECT_THROW(p.process(events), std::runtime_error);
        EXPECT_TRUE(p.failed());
    }
}
// matching-rules.md M-29, M-32: a replace keeps the order's cumulative fills, so
// reported total minus reported leaves must equal the fills already published.
TEST(MarketDataPublisher, ReplaceThatChangesCumulativeFillsFailsFeed) {
    for (int variant = 0; variant < 3; ++variant) {
        SCOPED_TRACE(variant);
        OrderBook book(1);
        Publisher p(1, 1);
        std::vector<OrderEvent> events;
        const auto feed = [&] {
            p.process(events);
            p.drain_updates([](const Message&) {});
            events.clear();
        };
        book.submit({1, 1, 1, Side::sell, 100, 10}, events);
        feed();
        book.submit({2, 1, 1, Side::buy, 100, 4}, events); // Fills 4; 6 stay open.
        feed();
        book.replace({1, 2, 1, 1, 100, 4}, events); // Terminal: total 4 = filled.
        ASSERT_EQ(events.size(), 1U);
        auto& r = std::get<OrderReplaced>(events[0]);
        ASSERT_EQ(r.quantity, 4U);
        ASSERT_EQ(r.leaves_quantity, 0U);
        if (variant == 0) { // The genuine acknowledgement is accepted.
            feed();
            EXPECT_FALSE(p.failed());
            continue;
        }
        if (variant == 1)
            r.quantity = 10; // False terminal acknowledgement: claims all 10 filled.
        if (variant == 2)
            r = OrderReplaced{1, 2, 1, 1, 1, Side::sell, 100, 10, 8, QueuePriority::lost};
        EXPECT_THROW(p.process(events), std::runtime_error);
        EXPECT_TRUE(p.failed());
        EXPECT_THROW(p.process(events), std::runtime_error) << "the failure is permanent";
    }
}
TEST(MarketDataPublisher, ReplacesAfterPartialFillsReconcile) {
    Harness h;
    h.submit({1, 1, 1, Side::sell, 100, 10});
    h.submit({2, 1, 1, Side::buy, 100, 4}); // 4 filled, 6 open at 100.
    h.submit({2, 2, 1, Side::buy, 97, 3});
    h.replace({1, 2, 1, 1, 97, 12}); // Crossing: 8 open, takes 3 at 97, rests 5.
    EXPECT_EQ(h.model.book, (md_test::Book{{{Side::sell, 97}, 5}}));
    h.replace({1, 3, 1, 1, 97, 6}); // Terminal: 6 is below the 7 filled.
    EXPECT_TRUE(h.model.book.empty());
    EXPECT_FALSE(h.publisher.failed());
}
TEST(MarketDataPublisher, FullOrderCapacityAllowsFullyFilledIncomingTaker) {
    Publisher p(1, 1, {1, 1, 2});
    OrderBook book(1);
    std::vector<OrderEvent> events;
    book.submit({1, 1, 1, Side::buy, 100, 5}, events);
    p.process(events);
    p.drain_updates([](const Message&) {});
    events.clear();
    book.submit({2, 1, 1, Side::sell, 100, 5}, events);
    p.process(events);
    std::vector<Message> messages;
    p.drain_updates([&](const Message& m) { messages.push_back(m); });
    ASSERT_EQ(messages.size(), 1U);
    EXPECT_EQ(std::get<LevelUpdate>(messages[0]).quantity, 0U);
    EXPECT_FALSE(p.failed());
}
TEST(MarketDataPublisher, SellTakerAndImmutableSnapshotDuringUpdates) {
    Harness h;
    h.submit({1, 1, 1, Side::buy, 100, 3});
    h.submit({1, 2, 1, Side::buy, 99, 4});
    h.submit({1, 3, 1, Side::sell, 110, 5});
    const auto captured = h.expected();
    h.publisher.capture_snapshot();
    md_test::Model recovery;
    recovery.select_session(17, {});
    h.publisher.drain_snapshot_frame([&](const Message& m) { recovery.accept(m); });
    h.submit({2, 1, 1, Side::sell, 98, 5});
    for (const auto& m : h.received)
        recovery.accept(m);
    std::vector<Message> snapshot;
    while (h.publisher.snapshot_pending())
        h.publisher.drain_snapshot_frame([&](const Message& m) {
            snapshot.push_back(m);
            recovery.accept(m);
        });
    ASSERT_EQ(snapshot.size(), captured.size() + 1);
    md_test::Book snapshot_book;
    for (const auto& message : snapshot) {
        if (const auto* level = std::get_if<SnapshotLevel>(&message))
            snapshot_book[{level->side, level->price_ticks}] = level->quantity;
    }
    EXPECT_EQ(snapshot_book, captured);
    EXPECT_EQ(std::get<SnapshotEnd>(snapshot.back()).sequence, 3U);
    EXPECT_EQ(recovery.book, h.expected());
    EXPECT_EQ(recovery.sequence, 4U);
}
TEST(MarketDataPublisher, EmptyAndRejectedBatchesDoNotAdvanceSequence) {
    Publisher p(1, 1);
    std::vector<OrderEvent> events{OrderAccepted{1, 1, 1, 1, Side::buy, 100, 5}};
    p.process(events);
    p.drain_updates([](const Message&) {});
    // A zero-event command is a no-op as well.
    p.process({});
    const std::array<OrderEvent, 1> rejected{
        OrderRejected{1, 2, 1, RequestType::new_order, RejectReason::duplicate_client_order_id}};
    p.process(rejected);
    EXPECT_EQ(p.sequence(), 1U);
    p.drain_updates([](const Message&) {});
}
TEST(MarketDataPublisher, StandaloneRejectionsIgnoreSymbolButMixedBatchesFail) {
    const OrderEvent accepted = OrderAccepted{1, 1, 1, 1, Side::buy, 100, 5};
    for (const auto symbol : {std::optional<std::uint32_t>{1}, std::optional<std::uint32_t>{2},
                              std::optional<std::uint32_t>{}}) {
        const OrderEvent rejected =
            OrderRejected{1, 99, symbol, RequestType::new_order, RejectReason::unknown_symbol};
        Publisher p(1, 1);
        p.process(std::span<const OrderEvent>(&rejected, 1));
        EXPECT_FALSE(p.failed());
        EXPECT_EQ(p.sequence(), 0U);
        bool emitted = false;
        p.drain_updates([&](const Message&) { emitted = true; });
        EXPECT_FALSE(emitted);
        p.process(std::span<const OrderEvent>(&accepted, 1));
        p.drain_updates([&](const Message& m) {
            emitted = true;
            EXPECT_EQ(m, (Message{LevelUpdate{1, 1, 1, 0, 1, Side::buy, 100, 5}}));
        });
        EXPECT_TRUE(emitted);
        for (const auto& batch : {std::array<OrderEvent, 2>{rejected, accepted},
                                  std::array<OrderEvent, 2>{accepted, rejected},
                                  std::array<OrderEvent, 2>{rejected, rejected}}) {
            Publisher mixed(1, 1);
            EXPECT_THROW(mixed.process(batch), std::runtime_error);
            EXPECT_TRUE(mixed.failed());
        }
    }
}
TEST(MarketDataPublisher, LimitsAndInconsistentEventsPermanentlyFailFeed) {
    const std::array<OrderEvent, 1> first{OrderAccepted{1, 1, 1, 1, Side::buy, 100, 5}};
    const std::array<OrderEvent, 1> second{OrderAccepted{1, 2, 2, 1, Side::buy, 99, 5}};
    for (const auto limits : {PublisherLimits{1, 4, 4}, PublisherLimits{4, 1, 4}}) {
        Publisher p(1, 1, limits);
        p.process(first);
        p.drain_updates([](const Message&) {});
        EXPECT_THROW(p.process(second), std::runtime_error);
        EXPECT_TRUE(p.failed());
        EXPECT_THROW(p.capture_snapshot(), std::runtime_error);
        EXPECT_THROW(p.drain_updates([](const Message&) {}), std::runtime_error);
    }
    Publisher p(1, 1, {4, 4, 1});
    p.process(first);
    p.drain_updates([](const Message&) {});
    OrderBook engine(1);
    std::vector<OrderEvent> events;
    engine.submit({1, 1, 1, Side::buy, 100, 5}, events);
    events.clear();
    engine.submit({2, 1, 1, Side::sell, 99, 10}, events);
    EXPECT_THROW(p.process(events),
                 std::runtime_error); // Delete bid plus add ask exceeds batch limit.
    for (auto bad :
         {OrderEvent{OrderCancelled{1, 2, 1, 999, 1, 5}},
          OrderEvent{OrderReplaced{1, 2, 1, 1, 1, Side::buy, 99, 5, 5, QueuePriority::lost}},
          OrderEvent{OrderAccepted{1, 2, 2, 2, Side::buy, 99, 5}}}) {
        Publisher invalid(1, 1);
        EXPECT_THROW(invalid.process(std::span<const OrderEvent>(&bad, 1)), std::runtime_error);
        EXPECT_TRUE(invalid.failed());
    }
}
TEST(MarketDataPublisher, BadFillsAndPendingBatchFail) {
    for (int field = 0; field < 5; ++field) {
        OrderBook book(1);
        Publisher p(1, 1);
        std::vector<OrderEvent> events;
        book.submit({1, 1, 1, Side::sell, 100, 5}, events);
        p.process(events);
        p.drain_updates([](const Message&) {});
        events.clear();
        book.submit({2, 1, 1, Side::buy, 101, 2}, events);
        auto& e = std::get<OrderExecuted>(events[1]);
        if (field == 0)
            e.fill_quantity = 6;
        if (field == 1)
            e.leaves_quantity = 4;
        if (field == 2)
            e.fill_price_ticks = 99;
        if (field == 3)
            e.liquidity = Liquidity::taker;
        if (field == 4)
            e.order_id = 9;
        EXPECT_THROW(p.process(events), std::runtime_error);
        EXPECT_TRUE(p.failed());
    }
    Publisher p(1, 1);
    const std::array<OrderEvent, 1> events{OrderAccepted{1, 1, 1, 1, Side::buy, 100, 5}};
    p.process(events);
    EXPECT_THROW(p.process({}), std::runtime_error);
}
TEST(MarketDataPublisher, ExhaustionAndPartialPublicationAreSticky) {
    Publisher p(1, 1);
    PublisherTestAccess::sequence(p, UINT64_MAX - 2);
    const std::array<OrderEvent, 1> events{OrderAccepted{1, 1, 1, 1, Side::buy, 100, 5}};
    p.process(events);
    EXPECT_EQ(p.sequence(), UINT64_MAX - 1);
    p.drain_updates([](const Message&) {});
    const std::array<OrderEvent, 1> cancel{OrderCancelled{1, 2, 1, 1, 1, 5}};
    EXPECT_THROW(p.process(cancel), std::runtime_error);
    Publisher snapshots(1, 1);
    PublisherTestAccess::snapshot_id(snapshots, UINT64_MAX - 2);
    snapshots.capture_snapshot();
    while (snapshots.snapshot_pending())
        snapshots.drain_snapshot_frame([](const Message&) {});
    EXPECT_THROW(snapshots.capture_snapshot(), std::runtime_error);
    Publisher partial(1, 1);
    partial.capture_snapshot();
    partial.drain_snapshot_frame([](const Message&) {});
    EXPECT_THROW(partial.drain_snapshot_frame([](const Message&) {
        throw std::runtime_error("injected publication failure");
    }),
                 std::runtime_error);
    EXPECT_TRUE(partial.failed());
    EXPECT_THROW(partial.drain_snapshot_frame([](const Message&) {}), std::runtime_error);
}
struct SessionTest : testing::Test {
    std::filesystem::path directory;
    std::string path;
    void SetUp() override {
        char pattern[] = "/tmp/hft-md-session.XXXXXX";
        const auto* result = ::mkdtemp(pattern);
        ASSERT_NE(result, nullptr);
        directory = result;
        path = (directory / "session").string();
    }
    void TearDown() override { std::filesystem::remove_all(directory); }
    void write(const std::string& value) { std::ofstream(path) << value; }
};
TEST_F(SessionTest, PersistentReservationAndConcurrentProcessLock) {
    {
        FeedSession first(path);
        EXPECT_EQ(first.id(), 1U);
        EXPECT_THROW(FeedSession{path}, std::runtime_error);
        const auto child = ::fork();
        ASSERT_GE(child, 0);
        if (child == 0) {
            try {
                FeedSession another(path);
                ::_exit(1);
            } catch (...) {
                ::_exit(0);
            }
        }
        int status = 0;
        ASSERT_EQ(::waitpid(child, &status, 0), child);
        EXPECT_TRUE(WIFEXITED(status));
        EXPECT_EQ(WEXITSTATUS(status), 0);
    }
    FeedSession second(path);
    EXPECT_EQ(second.id(), 2U);
}
TEST_F(SessionTest, MalformedExhaustedAndFilesystemFailures) {
    for (const auto* value :
         {"", "0\n", "1", "abc\n", "2\ntrailing", "-1\n", "18446744073709551615\n"}) {
        write(value);
        EXPECT_THROW(FeedSession{path}, std::runtime_error);
    }
    write("18446744073709551614\n");
    {
        FeedSession last(path);
        EXPECT_EQ(last.id(), UINT64_MAX - 1);
    }
    EXPECT_THROW(FeedSession{path}, std::runtime_error);
    EXPECT_THROW(FeedSession{(directory / "missing" / "state").string()}, std::runtime_error);
    std::filesystem::remove(path);
    std::filesystem::create_symlink(directory / "absent", path);
    EXPECT_THROW(FeedSession{path}, std::runtime_error);
    EXPECT_THROW(FeedSession{"relative"}, std::invalid_argument);
    std::filesystem::remove(path);
    ASSERT_EQ(::mkfifo(path.c_str(), 0600), 0);
    EXPECT_THROW(FeedSession{path}, std::runtime_error);
}
} // namespace
