// Captures a market-data gap and snapshot recovery (issue #71,
// docs/operations/replay-demo.md "Market-data recovery") as replay trace body lines
// (docs/architecture/replay-format.md section 11). Runs the consumer's recovery scenario
// (tests/market_data_consumer_test.cpp GapMarksBookStaleThenSnapshotAndBuffered-
// BatchesRecover) over a real Aeron IPC driver, with the real engine,
// publisher, transport and consumer:
//   1. the subscriber synchronizes from the initial snapshot and takes seq 1;
//   2. it leaves the feed, misses seq 2, and joins again;
//   3. the publisher captures a snapshot at 2 and, before delivering it,
//      publishes seq 3: the subscriber sees 3 after 1 (a real sequence gap)
//      and keeps its old book, stale;
//   4. the snapshot arrives: the consumer validates it, replays the buffered
//      seq 3 and is synchronized at 3 with the exchange's book (recovered);
//   5. seq 4 is applied normally (current).
// Every frame the subscriber receives is written as an `md` line, followed by
// a `book` line when the consumer's state, sequence, book or counters changed;
// the exchange's own book after each command is a `book` line too. Exits 1 if
// the subscriber's books disagree with the engine's.
//
// Usage (needs a running media driver; scripts/market_data_ipc.sh starts one):
//   HFT_TEST_AERON_DIR=... md_recovery_capture --output FILE
#include "hft/market_data_consumer.hpp"
#include "hft/market_data_publisher.hpp"
#include "hft/market_data_transport.hpp"
#include "hft/order_book.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <variant>
#include <vector>

namespace {
using namespace hft;
using namespace hft::md;
using namespace std::chrono_literals;
using Book = std::vector<BookLevel>;

constexpr std::uint64_t session = 71;
constexpr std::uint32_t symbol = 1;
constexpr std::int32_t incremental_stream = 7101;
constexpr std::int32_t snapshot_stream = 7102;
constexpr const char* subscriber = "subscriber-1";
constexpr const char* subscriber_tap = "subscriber-tap";
constexpr const char* exchange_publisher = "exchange-publisher";

std::uint64_t realtime_ns() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::system_clock::now().time_since_epoch())
                                          .count());
}
const char* side_name(Side side) { return side == Side::buy ? "Buy" : "Sell"; }
std::string levels_json(const Book& book) {
    std::string out = "[";
    for (std::size_t i = 0; i < book.size(); ++i) {
        out += (i ? "," : "") + std::string("{\"side\":\"") + side_name(book[i].side) +
               "\",\"priceTicks\":" + std::to_string(book[i].price_ticks) +
               ",\"quantity\":" + std::to_string(book[i].quantity) + "}";
    }
    return out + "]";
}

class Trace {
  public:
    explicit Trace(std::ostream& out) : out_(out) {}
    void line(const std::string& json) { out_ << json << '\n'; }
    std::uint64_t next_seq() { return ++seq_; }

  private:
    std::ostream& out_;
    std::uint64_t seq_ =
        0; // the subscriber tap's own order (docs/architecture/replay-format.md section 6)
};

// The exchange: real engine and publisher, sending on real publications.
struct Exchange {
    Publications transport;
    Publisher publisher{session, symbol};
    OrderBook engine{symbol};
    std::vector<OrderEvent> events;
    Trace& trace;
    Exchange(const std::string& directory, Trace& t)
        : transport(directory, incremental_stream, snapshot_stream, 5s), trace(t) {}
    Deadline deadline() const { return Clock::now() + 5s; }
    void flush() {
        const auto until = deadline();
        publisher.drain_updates([&](const Message& m) { transport.send(m, until); });
    }
    void submit(NewOrder order) {
        events.clear();
        engine.submit(order, events);
        publisher.process(events);
        flush();
        record();
    }
    void capture_snapshot() { publisher.capture_snapshot(); }
    void deliver_snapshot() {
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
    // The book the exchange has published, at its sequence.
    void record() {
        trace.line(std::string("{\"type\":\"book\",\"observer\":\"") + exchange_publisher +
                   "\",\"state\":\"published\",\"sequence\":" +
                   std::to_string(publisher.sequence()) + ",\"levels\":" + levels_json(book()) +
                   ",\"timeNs\":" + std::to_string(realtime_ns()) + "}");
    }
};

// What the trace last said about the subscriber's book.
struct Shown {
    std::string state;
    std::uint64_t sequence = 0;
    Book levels;
    std::string failure;
    std::uint64_t gaps = 0, recoveries = 0;
    bool operator==(const Shown&) const = default;
};

// The subscriber: real subscriptions feeding a real consumer. The feed can be
// dropped and re-created while the consumer keeps its book, which is how it
// misses updates.
struct Subscriber {
    std::string directory;
    std::unique_ptr<Subscriptions> feed;
    Consumer consumer;
    Trace& trace;
    std::optional<Shown> shown;
    Subscriber(std::string dir, Trace& t)
        : directory(std::move(dir)), consumer(symbol, session, Clock::now()), trace(t) {
        join();
    }
    void join() {
        feed = std::make_unique<Subscriptions>(directory, incremental_stream, snapshot_stream, 5s);
        trace.line(std::string("{\"type\":\"subscription\",\"observer\":\"") + subscriber_tap +
                   "\",\"state\":\"joined\",\"timeNs\":" + std::to_string(realtime_ns()) + "}");
    }
    void leave() {
        feed.reset();
        trace.line(std::string("{\"type\":\"subscription\",\"observer\":\"") + subscriber_tap +
                   "\",\"state\":\"left\",\"timeNs\":" + std::to_string(realtime_ns()) + "}");
    }
    std::string state() const {
        return consumer.synchronized() ? "synchronized" : consumer.stale() ? "stale" : "recovering";
    }
    Book book() const { return {consumer.levels().begin(), consumer.levels().end()}; }
    // One frame, as the subscriber tap saw it, then the consumer's view if it changed.
    void record(const Message& message, FeedStream stream, std::uint64_t seq, std::uint64_t at) {
        std::ostringstream md;
        md << "{\"seq\":" << seq << ",\"type\":\"md\",\"observer\":\"" << subscriber_tap
           << "\",\"hop\":{\"from\":\"exchange\",\"to\":\"" << subscriber << "\"},\"stream\":\""
           << (stream == FeedStream::incremental ? "incremental" : "snapshot") << "\",";
        std::visit(
            [&](const auto& m) {
                using T = std::decay_t<decltype(m)>;
                if constexpr (std::is_same_v<T, LevelUpdate>)
                    md << "\"msg\":\"LevelUpdate\",\"sessionId\":" << m.session_id
                       << ",\"symbolId\":" << m.symbol_id << ",\"sequence\":" << m.sequence
                       << ",\"updateIndex\":" << m.update_index
                       << ",\"updateCount\":" << m.update_count << ",\"side\":\""
                       << side_name(m.side) << "\",\"priceTicks\":" << m.price_ticks
                       << ",\"quantity\":" << m.quantity;
                else if constexpr (std::is_same_v<T, SnapshotLevel>)
                    md << "\"msg\":\"SnapshotLevel\",\"sessionId\":" << m.session_id
                       << ",\"symbolId\":" << m.symbol_id << ",\"snapshotId\":" << m.snapshot_id
                       << ",\"levelIndex\":" << m.level_index << ",\"side\":\"" << side_name(m.side)
                       << "\",\"priceTicks\":" << m.price_ticks << ",\"quantity\":" << m.quantity;
                else
                    md << "\"msg\":\""
                       << (std::is_same_v<T, SnapshotBegin> ? "SnapshotBegin" : "SnapshotEnd")
                       << "\",\"sessionId\":" << m.session_id << ",\"symbolId\":" << m.symbol_id
                       << ",\"snapshotId\":" << m.snapshot_id << ",\"sequence\":" << m.sequence
                       << ",\"levelCount\":" << m.level_count;
            },
            message);
        md << ",\"timeNs\":" << at << "}";
        trace.line(md.str());
        Shown now{state(),
                  consumer.sequence(),
                  book(),
                  consumer.last_failure(),
                  consumer.stats().gaps,
                  consumer.stats().recoveries_completed};
        if (shown && *shown == now)
            return;
        shown = now;
        std::string line = std::string("{\"type\":\"book\",\"observer\":\"") + subscriber_tap +
                           "\",\"afterSeq\":" + std::to_string(seq) + ",\"state\":\"" + now.state +
                           "\",\"sequence\":" + std::to_string(now.sequence) +
                           ",\"levels\":" + levels_json(now.levels);
        if (!now.failure.empty())
            line +=
                ",\"failure\":\"" + now.failure + "\""; // static ASCII strings from the consumer
        line += ",\"gaps\":" + std::to_string(now.gaps) +
                ",\"recoveries\":" + std::to_string(now.recoveries) + "}";
        trace.line(line);
    }
    bool poll_once() {
        std::array<char, 64> storage{};
        bool any = false;
        for (const auto stream : {FeedStream::incremental, FeedStream::snapshot}) {
            const auto frame = feed->poll(stream, storage);
            if (frame.invalid)
                throw std::runtime_error("fragmented or oversized market-data frame");
            if (frame.size == 0)
                continue;
            const auto at = realtime_ns();
            const auto bytes = std::span<char>(storage).first(frame.size);
            const auto message = decode(bytes);
            consumer.on_frame(bytes, Clock::now());
            consumer.tick(Clock::now());
            record(message, stream, trace.next_seq(), at);
            any = true;
        }
        consumer.tick(Clock::now());
        return any;
    }
    void until(const std::function<bool()>& done, const char* what) {
        const auto end = Clock::now() + 5s;
        while (!done()) {
            if (Clock::now() > end)
                throw std::runtime_error(std::string("timeout waiting for ") + what);
            if (!poll_once())
                std::this_thread::yield();
        }
    }
};

void require(bool ok, const std::string& what) {
    if (!ok)
        throw std::runtime_error("RECOVERY CHECK FAILED: " + what);
}

int run(const std::string& directory, std::ostream& out) {
    Trace trace(out);
    trace.line("{\"type\":\"status\",\"state\":\"open\",\"epoch\":" + std::to_string(session) +
               "}");
    // Keeps the publications connected while the subscriber is away, as in
    // MarketDataConsumerIpc.LateJoinerRecoversFromSnapshot, and records
    // nothing. It reads (and drops) every frame: an IPC subscription that
    // joins starts at the slowest existing subscriber's position, so a keeper
    // left behind would hand the rejoining subscriber everything it missed.
    Subscriptions keeper(directory, incremental_stream, snapshot_stream, 5s);
    const auto drain_keeper = [&] {
        std::array<char, 64> storage{};
        for (bool any = true; any;) {
            any = false;
            for (const auto stream : {FeedStream::incremental, FeedStream::snapshot})
                any = keeper.poll(stream, storage).size != 0 || any;
        }
    };
    Subscriber sub(directory, trace);
    Exchange exchange(directory, trace);

    // 1. Initial snapshot at 0, then seq 1.
    exchange.record();
    exchange.capture_snapshot();
    exchange.deliver_snapshot();
    sub.until([&] { return sub.consumer.synchronized(); }, "the initial snapshot");
    exchange.submit({1, 1, symbol, Side::sell, 101, 5});
    sub.until([&] { return sub.consumer.sequence() == 1; }, "seq 1");
    require(sub.book() == exchange.book(), "book at seq 1");

    // 2. The subscriber leaves; seq 2 is published while it is away.
    sub.leave();
    exchange.submit({2, 1, symbol, Side::buy, 99, 2});
    drain_keeper();
    // The driver recomputes the IPC join position (the slowest subscriber's
    // position) on its own duty cycle; give it time to see the keeper past seq
    // 2 and the old subscription gone. If it has not, the subscriber would
    // receive seq 2 after all, and the gap check below fails the capture.
    std::this_thread::sleep_for(200ms);
    sub.join();

    // 3. Snapshot captured at 2, delivered only after seq 3: the subscriber sees
    //    3 after 1 and keeps its old book, stale.
    const auto before_gap = sub.book();
    exchange.capture_snapshot();
    const auto gap_publish_start = std::chrono::steady_clock::now();
    exchange.submit({2, 2, symbol, Side::buy, 98, 1});
    sub.until([&] { return sub.consumer.stats().gaps == 1; }, "the sequence gap");
    const auto gap_detected = std::chrono::steady_clock::now();
    require(sub.consumer.stale(), "stale after the gap");
    require(std::string(sub.consumer.last_failure()) == "sequence gap",
            "failure is a sequence gap");
    require(sub.book() == before_gap, "the stale book is the last synchronized one");

    // 4. The snapshot (at 2) plus the buffered seq 3 recover the book.
    exchange.deliver_snapshot();
    sub.until([&] { return sub.consumer.synchronized() && sub.consumer.sequence() == 3; },
              "recovery at seq 3");
    const auto recovered = std::chrono::steady_clock::now();
    require(sub.book() == exchange.book(), "recovered book equals the engine's at seq 3");

    // 5. Normal updates resume: an aggressive buy takes 2 of the 5 at 101.
    exchange.submit({1, 2, symbol, Side::buy, 101, 2});
    sub.until([&] { return sub.consumer.sequence() == 4; }, "seq 4");
    require(sub.consumer.synchronized() && sub.book() == exchange.book(), "current book at seq 4");
    require(sub.consumer.stats().gaps == 1, "exactly one gap");
    trace.line("{\"type\":\"status\",\"state\":\"closed\",\"epoch\":" + std::to_string(session) +
               "}");
    const auto ns = [](auto duration) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
    };
    std::cerr << "RECOVERY TIMING gapPublishToDetectionNs=" << ns(gap_detected - gap_publish_start)
              << " detectionToSynchronizedNs=" << ns(recovered - gap_detected)
              << " missingSequences=1 finalSequence=" << sub.consumer.sequence() << '\n';
    std::cerr << "RECOVERY CAPTURE OK sequence=" << sub.consumer.sequence()
              << " gaps=" << sub.consumer.stats().gaps
              << " recoveries=" << sub.consumer.stats().recoveries_completed
              << " book=" << levels_json(sub.book()) << '\n';
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    std::string output;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--output" && i + 1 < argc)
            output = argv[++i];
        else {
            std::cerr << "usage: md_recovery_capture [--output FILE]\n";
            return 2;
        }
    }
    const auto* dir = std::getenv("HFT_TEST_AERON_DIR");
    if (!dir) {
        std::cerr << "HFT_TEST_AERON_DIR required (run under scripts/market_data_ipc.sh)\n";
        return 2;
    }
    try {
        std::ofstream file;
        if (!output.empty()) {
            file.open(output);
            if (!file)
                throw std::runtime_error("cannot write " + output);
        }
        return run(dir, output.empty() ? std::cout : file);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
