#include "hft/market_data_consumer.hpp"
#include "hft/market_data_publisher.hpp"
#include "hft/market_data_transport.hpp"
#include "hft/order_book.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdlib>
#include <functional>
#include <thread>

// Consumer over a real Aeron IPC driver (started by scripts/market_data_ipc.sh).
namespace {
using namespace hft;
using namespace hft::md;
using namespace std::chrono_literals;
using Book = std::vector<BookLevel>;

std::string directory() {
    const auto* value = std::getenv("HFT_TEST_AERON_DIR");
    if (!value)
        throw std::runtime_error("HFT_TEST_AERON_DIR required");
    return value;
}
std::int32_t stream() {
    static std::int32_t next = 5000;
    next += 2;
    return next;
}
Deadline deadline() { return Clock::now() + 5s; }

// One consumer process view: real subscriptions feeding a Consumer.
struct Reader {
    Subscriptions feed;
    Consumer consumer;
    Reader(std::int32_t id, std::uint64_t session)
        : feed(directory(), id, id + 1, 5s), consumer(1, session, Clock::now()) {}
    // Polls both streams once; returns true if any frame arrived.
    bool poll_once() {
        std::array<char, 64> storage{};
        bool any = false;
        for (const auto stream : {FeedStream::incremental, FeedStream::snapshot}) {
            const auto frame = feed.poll(stream, storage);
            if (frame.invalid) {
                consumer.on_malformed(Clock::now());
                any = true;
            } else if (frame.size != 0) {
                consumer.on_frame(std::span<char>(storage).first(frame.size), Clock::now());
                any = true;
            }
        }
        consumer.tick(Clock::now());
        return any;
    }
    // Polls until `done` holds, or fails after the test deadline.
    void until(const std::function<bool()>& done) {
        const auto end = deadline();
        while (!done()) {
            ASSERT_LT(Clock::now(), end) << "consumer condition timeout";
            if (!poll_once())
                std::this_thread::yield();
        }
    }
    // Waits until at least one more frame has been handed to the consumer.
    void receive_one() {
        const auto end = deadline();
        while (!poll_once()) {
            ASSERT_LT(Clock::now(), end) << "feed receive timeout";
            std::this_thread::yield();
        }
    }
    Book book() const { return {consumer.levels().begin(), consumer.levels().end()}; }
};

// Real engine and publisher sending through real publications.
struct Exchange {
    Publications transport;
    Publisher publisher;
    OrderBook engine{1};
    std::vector<OrderEvent> events;
    Exchange(std::int32_t id, std::uint64_t session)
        : transport(directory(), id, id + 1, 5s), publisher(session, 1) {}
    void flush() {
        const auto until = deadline();
        publisher.drain_updates([&](const Message& m) { transport.send(m, until); });
    }
    void submit(NewOrder order) {
        events.clear();
        engine.submit(order, events);
        publisher.process(events);
        flush();
    }
    void cancel(CancelOrder order) {
        events.clear();
        engine.cancel(order, events);
        publisher.process(events);
        flush();
    }
    void snapshot() {
        publisher.capture_snapshot();
        const auto until = deadline();
        while (publisher.snapshot_pending())
            publisher.drain_snapshot_frame([&](const Message& m) { transport.send(m, until); });
    }
    Book book() const {
        Book out;
        for (const auto side : {Side::buy, Side::sell})
            for (const auto& order : engine.resting(side)) {
                if (!out.empty() && out.back().side == side &&
                    out.back().price_ticks == order.price_ticks)
                    out.back().quantity += order.leaves_quantity;
                else
                    out.push_back({side, order.price_ticks, order.leaves_quantity});
            }
        return out;
    }
};

TEST(MarketDataConsumerIpc, ReferenceScenarioReconcilesWithEngine) {
    const auto id = stream();
    Reader reader(id, 29);
    Exchange exchange(id, 29);
    exchange.snapshot();
    reader.until([&] { return reader.consumer.synchronized(); });
    EXPECT_TRUE(reader.book().empty());

    exchange.submit({1, 1, 1, Side::sell, 100, 10});
    reader.until([&] { return reader.consumer.sequence() == exchange.publisher.sequence(); });
    EXPECT_EQ(reader.book(), (Book{{Side::sell, 100, 10}}));
    exchange.submit({2, 1, 1, Side::buy, 100, 4});
    reader.until([&] { return reader.consumer.sequence() == exchange.publisher.sequence(); });
    EXPECT_EQ(reader.book(), (Book{{Side::sell, 100, 6}}));
    EXPECT_EQ(reader.book(), exchange.book());
    exchange.cancel({1, 2, 1, 1});
    reader.until([&] { return reader.consumer.sequence() == exchange.publisher.sequence(); });
    EXPECT_TRUE(reader.book().empty());
    EXPECT_EQ(exchange.engine.live_order_count(), 0U);
    EXPECT_TRUE(reader.consumer.synchronized());
    EXPECT_EQ(reader.consumer.stats().gaps, 0U);
}

TEST(MarketDataConsumerIpc, LateJoinerRecoversFromSnapshot) {
    const auto id = stream();
    Reader early(id, 31); // keeps the publications connected
    Exchange exchange(id, 31);
    exchange.snapshot();
    early.until([&] { return early.consumer.synchronized(); });
    exchange.submit({1, 1, 1, Side::sell, 101, 5});
    exchange.submit({1, 2, 1, Side::buy, 99, 3});
    early.until([&] { return early.consumer.sequence() == exchange.publisher.sequence(); });

    Reader late(id, 31); // missed everything so far
    exchange.submit({2, 1, 1, Side::buy, 98, 2});
    late.receive_one(); // buffered: no snapshot yet
    EXPECT_FALSE(late.consumer.synchronized());
    exchange.snapshot();
    exchange.submit({2, 2, 1, Side::sell, 102, 1});
    late.until([&] {
        return late.consumer.synchronized() &&
               late.consumer.sequence() == exchange.publisher.sequence();
    });
    EXPECT_EQ(late.book(), exchange.book());
    early.until([&] { return early.consumer.sequence() == exchange.publisher.sequence(); });
    EXPECT_EQ(early.book(), exchange.book());
}

TEST(MarketDataConsumerIpc, NewSessionIsAdoptedOnlyAfterSelection) {
    const auto id = stream();
    Reader reader(id, 40);
    {
        Exchange first(id, 40);
        first.snapshot();
        first.submit({1, 1, 1, Side::sell, 101, 5});
        reader.until([&] { return reader.consumer.sequence() == 1; });
    }
    Exchange restarted(id, 41); // exchange restart: new session, sequence 1 again
    restarted.submit({1, 1, 1, Side::buy, 90, 1});
    reader.until([&] { return reader.consumer.stats().unknown_session_frames > 0; });
    EXPECT_TRUE(reader.consumer.stale());
    EXPECT_EQ(reader.consumer.session_id(), 40U);
    EXPECT_EQ(reader.book(), (Book{{Side::sell, 101, 5}}));

    reader.consumer.select_session(41, Clock::now());
    restarted.snapshot();
    reader.until([&] { return reader.consumer.synchronized(); });
    EXPECT_EQ(reader.book(), restarted.book());
    EXPECT_EQ(reader.consumer.session_id(), 41U);
}

TEST(MarketDataConsumerIpc, RecoveryWithoutSnapshotTimesOut) {
    const auto id = stream();
    Reader reader(id, 50);
    Exchange exchange(id, 50);
    exchange.submit({1, 1, 1, Side::sell, 101, 5});
    reader.receive_one();
    EXPECT_FALSE(reader.consumer.synchronized());
    reader.consumer.tick(Clock::now() + 5s);
    EXPECT_EQ(reader.consumer.stats().timeouts, 1U);
    EXPECT_STREQ(reader.consumer.last_failure(), "recovery timeout");
    EXPECT_FALSE(reader.consumer.synchronized());
}
} // namespace
