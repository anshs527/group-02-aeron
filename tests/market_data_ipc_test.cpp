#include "hft/market_data_publisher.hpp"
#include "hft/market_data_transport.hpp"
#include "hft/order_book.hpp"
#include "market_data_model.hpp"
#include <atomic>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <future>
#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

namespace hft::md {
struct PublicationsTestAccess {
    static auto publication(Publications& p) { return p.incrementals_; }
};
} // namespace hft::md
namespace {
using namespace hft;
using namespace hft::md;
using namespace std::chrono_literals;
Deadline deadline() { return Clock::now() + 5s; }
std::string directory() {
    const auto* value = std::getenv("HFT_TEST_AERON_DIR");
    if (!value)
        throw std::runtime_error("HFT_TEST_AERON_DIR required");
    return value;
}
std::int32_t stream() {
    static std::int32_t next = 4000;
    next += 2;
    return next;
}
class Subscriber {
  public:
    std::shared_ptr<aeron::Aeron> client;
    std::shared_ptr<aeron::Subscription> subscription;
    explicit Subscriber(std::int32_t id) {
        aeron::Context context;
        context.aeronDir(directory());
        client = aeron::Aeron::connect(context);
        const auto registration = client->addSubscription("aeron:ipc", id);
        const auto until = deadline();
        while (Clock::now() < until) {
            subscription = client->findSubscription(registration);
            if (subscription)
                return;
            std::this_thread::yield();
        }
        throw std::runtime_error("subscription registration timeout");
    }
    std::optional<Message> poll() {
        std::array<char, 64> bytes{};
        std::size_t size = 0;
        bool invalid = false;
        subscription->poll(
            [&](aeron::concurrent::AtomicBuffer& buffer, aeron::util::index_t offset,
                aeron::util::index_t length, aeron::Header& header) noexcept {
                if (length <= 0 || static_cast<std::size_t>(length) > bytes.size() ||
                    (header.flags() & 0xc0) != 0xc0) {
                    invalid = true;
                    return;
                }
                size = static_cast<std::size_t>(length);
                std::memcpy(bytes.data(), buffer.buffer() + offset, size);
            },
            1);
        if (invalid)
            throw std::runtime_error("fragmented/oversized feed frame");
        if (!size)
            return std::nullopt;
        return decode(std::span<char>(bytes).first(size));
    }
    Message receive() {
        const auto until = deadline();
        while (Clock::now() < until) {
            if (auto message = poll())
                return *message;
            std::this_thread::yield();
        }
        throw std::runtime_error("feed receive timeout");
    }
};
TEST(MarketDataIpc, SnapshotOverlapsOrderedUpdatesAndReconcilesEngine) {
    const auto id = stream();
    Subscriber incremental(id), snapshot(id + 1);
    Publications transport(directory(), id, id + 1, 5s);
    Publisher p(29, 1);
    OrderBook engine(1);
    std::vector<OrderEvent> events;
    auto publish = [&](NewOrder order) {
        events.clear();
        engine.submit(order, events);
        p.process(events);
        const auto until = deadline();
        p.drain_updates([&](const Message& m) { transport.send(m, until); });
    };
    publish({1, 1, 1, Side::sell, 100, 3});
    EXPECT_EQ(incremental.receive(), (Message{LevelUpdate{29, 1, 1, 0, 1, Side::sell, 100, 3}}));
    publish({1, 2, 1, Side::sell, 101, 4});
    EXPECT_EQ(incremental.receive(), (Message{LevelUpdate{29, 1, 2, 0, 1, Side::sell, 101, 4}}));
    p.capture_snapshot();
    const auto snapshot_deadline = deadline();
    auto send_snapshot = [&] {
        p.drain_snapshot_frame([&](const Message& m) { transport.send(m, snapshot_deadline); });
    };
    md_test::Model model;
    model.select_session(29, {});
    send_snapshot();
    const auto begin = snapshot.receive();
    EXPECT_EQ(begin, (Message{SnapshotBegin{29, 1, 1, 2, 2}}));
    model.accept(begin);
    publish({2, 1, 1, Side::buy, 105, 5});
    for (std::uint32_t i = 0; i < 2; ++i) {
        auto update = incremental.receive();
        const auto& u = std::get<LevelUpdate>(update);
        EXPECT_EQ(u.sequence, 3U);
        EXPECT_EQ(u.update_index, i);
        EXPECT_EQ(u.update_count, 2U);
        model.accept(update);
    }
    for (std::uint32_t index = 0; index < 2; ++index) {
        send_snapshot();
        const auto message = snapshot.receive();
        EXPECT_EQ(message, (Message{SnapshotLevel{29, 1, 1, index, Side::sell,
                                                  100 + static_cast<std::int64_t>(index),
                                                  3 + static_cast<std::uint64_t>(index)}}));
        model.accept(message);
    }
    send_snapshot();
    const auto end = snapshot.receive();
    EXPECT_EQ(end, (Message{SnapshotEnd{29, 1, 1, 2, 2}}));
    model.accept(end);
    EXPECT_FALSE(p.snapshot_pending());
    ASSERT_TRUE(model.synchronized);
    EXPECT_EQ(model.book, (md_test::Book{{{Side::sell, 101}, 2}}));
    EXPECT_EQ(model.book.at({Side::sell, 101}), engine.level_quantity(Side::sell, 101));
    events.clear();
    engine.cancel({1, 3, 2, 1}, events);
    p.process(events);
    p.drain_updates([&](const Message& m) { transport.send(m, deadline()); });
    model.accept(incremental.receive());
    EXPECT_TRUE(model.book.empty());
    EXPECT_EQ(engine.live_order_count(), 0U);
}
TEST(MarketDataIpc, RealBackpressureRetriesThenFailsWithinDeadline) {
    const auto id = stream();
    Subscriber subscriber(id);
    Publications transport(directory(), id, id + 1, 5s);
    const LevelUpdate value{1, 1, 1, 0, 1, Side::buy, 100, 1};
    auto frame = encode(value);
    auto pub = PublicationsTestAccess::publication(transport);
    aeron::concurrent::AtomicBuffer buffer(reinterpret_cast<std::uint8_t*>(frame.data()),
                                           frame.size());
    auto fill = [&] {
        const auto until = deadline();
        while (Clock::now() < until) {
            const auto status = pub->offer(buffer);
            if (status == aeron::BACK_PRESSURED)
                return true;
            if (status < 0 && status != aeron::ADMIN_ACTION && status != aeron::NOT_CONNECTED)
                return false;
            std::this_thread::yield();
        }
        return false;
    };
    ASSERT_TRUE(fill());
    std::atomic<bool> stop = false;
    auto drain = std::async(std::launch::async, [&] {
        std::this_thread::sleep_for(50ms);
        while (!stop.load()) {
            subscriber.subscription->poll([](auto&, auto, auto, auto&) {}, 100);
            std::this_thread::yield();
        }
    });
    const auto start = Clock::now();
    try {
        transport.send(Message{value}, start + 2s);
    } catch (...) {
        stop = true;
        drain.get();
        throw;
    }
    stop = true;
    drain.get();
    EXPECT_GE(Clock::now() - start, 40ms);
    ASSERT_FALSE(transport.failed());
    ASSERT_TRUE(fill());
    const auto failure_start = Clock::now();
    EXPECT_THROW(transport.send(Message{value}, failure_start + 100ms), std::runtime_error);
    EXPECT_GE(Clock::now() - failure_start, 100ms);
    EXPECT_LT(Clock::now() - failure_start, 2s);
    EXPECT_TRUE(transport.failed());
    EXPECT_THROW(transport.send(Message{value}, deadline()), std::runtime_error);
}
TEST(MarketDataIpc, MissingSubscriberAndWholeSnapshotDeadlineFailPermanently) {
    const auto id = stream();
    Publications missing(directory(), id, id + 1, 5s);
    auto start = Clock::now();
    EXPECT_THROW(
        missing.send(Message{LevelUpdate{1, 1, 1, 0, 1, Side::buy, 100, 1}}, start + 100ms),
        std::runtime_error);
    EXPECT_GE(Clock::now() - start, 100ms);
    EXPECT_LT(Clock::now() - start, 2s);
    EXPECT_TRUE(missing.failed());
    const auto next = stream();
    Subscriber snapshots(next + 1);
    Publications transport(directory(), next, next + 1, 5s);
    Publisher p(1, 1);
    p.capture_snapshot();
    const auto until = Clock::now() + 200ms;
    p.drain_snapshot_frame([&](const Message& m) { transport.send(m, until); });
    EXPECT_TRUE(std::holds_alternative<SnapshotBegin>(snapshots.receive()));
    std::this_thread::sleep_until(until);
    EXPECT_THROW(p.drain_snapshot_frame([&](const Message& m) { transport.send(m, until); }),
                 std::runtime_error);
    EXPECT_TRUE(p.failed());
    EXPECT_TRUE(transport.failed());
}
TEST(MarketDataIpc, FailureAfterFirstBatchFrameCannotResume) {
    const auto id = stream();
    Subscriber incremental(id);
    Publications transport(directory(), id, id + 1, 5s);
    Publisher publisher(1, 1);
    OrderBook engine(1);
    std::vector<OrderEvent> events;
    engine.submit({1, 1, 1, Side::sell, 100, 2}, events);
    publisher.process(events);
    publisher.drain_updates([&](const Message& m) { transport.send(m, deadline()); });
    incremental.receive();
    events.clear();
    engine.submit({2, 1, 1, Side::buy, 101, 3}, events);
    publisher.process(events);
    const auto until = Clock::now() + 200ms;
    std::size_t sent = 0;
    EXPECT_THROW(publisher.drain_updates([&](const Message& m) {
        transport.send(m, until);
        if (++sent == 1)
            std::this_thread::sleep_until(until);
    }),
                 std::runtime_error);
    EXPECT_EQ(sent, 1U);
    const auto first = std::get<LevelUpdate>(incremental.receive());
    EXPECT_EQ(first.update_count, 2U);
    EXPECT_EQ(first.update_index, 0U);
    EXPECT_TRUE(publisher.failed());
    EXPECT_TRUE(transport.failed());
    EXPECT_THROW(publisher.drain_updates([&](const Message& m) { transport.send(m, deadline()); }),
                 std::runtime_error);
    EXPECT_FALSE(incremental.poll());
}
class Child {
  public:
    pid_t pid = -1;
    std::filesystem::path runtime;
    Child() {
        char pattern[] = "/tmp/hft-md-exchange.XXXXXX";
        auto* path = ::mkdtemp(pattern);
        if (!path)
            throw std::runtime_error("mkdtemp failed");
        runtime = path;
    }
    ~Child() {
        if (pid > 0) {
            ::kill(pid, SIGKILL);
            ::waitpid(pid, nullptr, 0);
        }
        std::filesystem::remove_all(runtime);
    }
};
void local_exchange_scenario(bool reject_unknown_symbol) {
    Child child;
    TradingOptions options;
    options.aeron_dir = directory();
    options.startup_timeout = 5s;
    TradingEndpoint a(options, TradingRole::client, ConnectionMode::deferred);
    options.command_stream = 2003;
    options.event_stream = 2004;
    TradingEndpoint b(options, TradingRole::client, ConnectionMode::deferred);
    Subscriber updates(3001), snapshots(3002);
    const auto state = (child.runtime / "state").string();
    const auto log = (child.runtime / "exchange.log").string();
    const auto dir = directory();
    child.pid = ::fork();
    ASSERT_GE(child.pid, 0);
    if (child.pid == 0) {
        const int output = ::open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (output < 0 || ::dup2(output, STDOUT_FILENO) < 0 || ::dup2(output, STDERR_FILENO) < 0)
            ::_exit(126);
        ::close(output);
        ::execl(HFT_EXCHANGE_BIN, HFT_EXCHANGE_BIN, "--aeron-dir", dir.c_str(),
                "--md-session-state", state.c_str(), "--md-snapshot-interval-ms", "50",
                "--timeout-ms", "5000", static_cast<char*>(nullptr));
        ::_exit(127);
    }
    a.wait_ready(deadline());
    b.wait_ready(deadline());
    md_test::Model model;
    model.select_session(1, {});
    model.accept(snapshots.receive());
    model.accept(snapshots.receive());
    EXPECT_TRUE(model.synchronized);
    if (reject_unknown_symbol) {
        a.send_command(NewOrder{1, 99, 2, Side::sell, 100, 10}, deadline());
        EXPECT_EQ(a.receive_event(deadline()),
                  (OrderEvent{OrderRejected{1, 99, 2, RequestType::new_order,
                                            RejectReason::unknown_symbol}}));
        EXPECT_FALSE(updates.poll());
    }
    a.send_command(NewOrder{1, 1, 1, Side::sell, 100, 10}, deadline());
    EXPECT_TRUE(std::holds_alternative<OrderAccepted>(a.receive_event(deadline())));
    const auto first_update = updates.receive();
    EXPECT_EQ(first_update, (Message{LevelUpdate{1, 1, 1, 0, 1, Side::sell, 100, 10}}));
    model.accept(first_update);
    b.send_command(NewOrder{2, 1, 1, Side::buy, 100, 4}, deadline());
    EXPECT_TRUE(std::holds_alternative<OrderAccepted>(b.receive_event(deadline())));
    EXPECT_TRUE(std::holds_alternative<OrderExecuted>(b.receive_event(deadline())));
    EXPECT_TRUE(std::holds_alternative<OrderExecuted>(a.receive_event(deadline())));
    model.accept(updates.receive());
    EXPECT_EQ(model.book, (md_test::Book{{{Side::sell, 100}, 6}}));
    // Periodic capture must eventually include the two completed commands.
    const auto until = deadline();
    bool periodic = false;
    while (Clock::now() < until && !periodic) {
        auto message = snapshots.receive();
        if (const auto* begin = std::get_if<SnapshotBegin>(&message)) {
            md_test::Model recovered;
            recovered.select_session(1, {});
            recovered.accept(message);
            for (std::uint32_t i = 0; i < begin->level_count; ++i)
                recovered.accept(snapshots.receive());
            recovered.accept(snapshots.receive());
            if (begin->sequence == 2) {
                EXPECT_EQ(recovered.book, model.book);
                periodic = true;
            }
        }
    }
    EXPECT_TRUE(periodic);
    // Replace (matching-rules.md section 7): total 7 with 4 filled leaves 3 at 101.
    // One batch empties level 100 and creates level 101.
    a.send_command(ReplaceOrder{1, 3, 1, 1, 101, 7}, deadline());
    EXPECT_EQ(a.receive_event(deadline()), (OrderEvent{OrderReplaced{1, 3, 1, 1, 1, Side::sell, 101,
                                                                     7, 3, QueuePriority::lost}}));
    const auto removed = updates.receive();
    EXPECT_EQ(removed, (Message{LevelUpdate{1, 1, 3, 0, 2, Side::sell, 100, 0}}));
    model.accept(removed);
    const auto added = updates.receive();
    EXPECT_EQ(added, (Message{LevelUpdate{1, 1, 3, 1, 2, Side::sell, 101, 3}}));
    model.accept(added);
    EXPECT_EQ(model.book, (md_test::Book{{{Side::sell, 101}, 3}}));
    a.send_command(CancelOrder{1, 2, 1, 1}, deadline());
    EXPECT_EQ(a.receive_event(deadline()), (OrderEvent{OrderCancelled{1, 2, 1, 1, 1, 3}}));
    model.accept(updates.receive());
    EXPECT_TRUE(model.book.empty());
    ASSERT_EQ(::kill(child.pid, SIGTERM), 0);
    int status = 0;
    const auto exit_deadline = deadline();
    pid_t result = 0;
    while (Clock::now() < exit_deadline && (result = ::waitpid(child.pid, &status, WNOHANG)) == 0)
        std::this_thread::sleep_for(1ms);
    ASSERT_EQ(result, child.pid);
    child.pid = -1;
    EXPECT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
}
TEST(MarketDataIpc, LocalExchangeOptInInitialAndPeriodicSnapshots) {
    local_exchange_scenario(false);
}
TEST(MarketDataIpc, LocalExchangeOptInUnknownSymbolRejectionKeepsFeedHealthy) {
    local_exchange_scenario(true);
}
} // namespace
