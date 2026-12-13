#include "hft/event_tap.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <linux/magic.h>
#include <string>
#include <sys/mman.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
using hft::tap::Reader;
using hft::tap::Record;
using hft::tap::Writer;
using hft::tap::WriterState;
using Type = Reader::Result::Type;

// A unique tap path on tmpfs, removed when the test ends.
struct TapPath {
    std::string path;
    explicit TapPath(const std::string& name)
        : path("/dev/shm/hft-tap-test-" + std::to_string(getpid()) + "-" + name) {
        std::remove(path.c_str());
    }
    ~TapPath() { std::remove(path.c_str()); }
};

Record numbered(std::uint64_t n) {
    // The order quantity carries the sequence, so torn reads are detectable.
    return hft::tap::command_record(hft::NewOrder{1, n, 1, hft::Side::buy, 100, n}, 1, 0, n);
}

std::vector<Reader::Result> read_all(const Reader& reader, std::uint64_t& cursor) {
    std::vector<Reader::Result> out;
    while (true) {
        auto result = reader.next(cursor);
        if (result.type == Type::none)
            return out;
        out.push_back(result);
    }
}

// The partial-fill-then-cancel acceptance scenario, as the exchange taps it,
// uses the fixture's message and field names (tests/fixtures/acceptance).
TEST(EventTap, RecordsUseFixtureNames) {
    using namespace hft;
    const std::vector<std::string> expected{
        R"({"seq":1,"timeNs":7,"from":1,"msg":"NewOrder","clientId":1,"clientOrderId":101,"symbolId":1,"side":"Sell","priceTicks":100,"quantity":10,"resting":1})",
        R"({"seq":2,"timeNs":7,"to":1,"msg":"OrderAccepted","clientId":1,"clientOrderId":101,"orderId":1,"symbolId":1,"side":"Sell","priceTicks":100,"quantity":10})",
        R"({"seq":3,"timeNs":7,"to":1,"msg":"OrderExecuted","clientId":1,"clientOrderId":101,"orderId":1,"symbolId":1,"side":"Sell","tradeId":1,"fillPriceTicks":100,"fillQuantity":4,"leavesQuantity":6,"liquidity":"Maker"})",
        R"({"seq":4,"timeNs":7,"from":1,"msg":"CancelOrder","clientId":1,"clientOrderId":102,"origClientOrderId":101,"symbolId":1,"resting":0})",
        R"({"seq":5,"timeNs":7,"to":1,"msg":"OrderCancelled","clientId":1,"cancelClientOrderId":102,"origClientOrderId":101,"orderId":1,"symbolId":1,"cancelledQuantity":6})",
        R"({"seq":6,"timeNs":7,"to":2,"msg":"OrderRejected","clientId":2,"clientOrderId":9,"symbolId":1,"requestType":"CancelOrder","rejectReason":"UnknownOrder"})",
        R"({"seq":7,"timeNs":7,"to":2,"msg":"OrderRejected","clientId":2,"clientOrderId":9,"requestType":"NewOrder","rejectReason":"MalformedMessage"})",
        R"({"seq":8,"timeNs":7,"from":2,"msg":"ReplaceOrder","clientId":2,"clientOrderId":11,"origClientOrderId":10,"symbolId":1,"priceTicks":-3,"quantity":5,"resting":2})",
        R"({"seq":9,"timeNs":7,"to":2,"msg":"OrderReplaced","clientId":2,"replaceClientOrderId":11,"origClientOrderId":10,"orderId":4,"symbolId":1,"side":"Buy","priceTicks":-3,"quantity":5,"leavesQuantity":5,"priority":"Lost"})",
        R"({"seq":10,"timeNs":7,"from":2,"msg":"InvalidCommand","resting":2})",
    };
    const std::vector<Record> records{
        tap::command_record(NewOrder{1, 101, 1, Side::sell, 100, 10}, 1, 1, 7),
        tap::event_record(OrderAccepted{1, 101, 1, 1, Side::sell, 100, 10}, 1, 7),
        tap::event_record(OrderExecuted{1, 101, 1, 1, Side::sell, 1, 100, 4, 6, Liquidity::maker},
                          1, 7),
        tap::command_record(CancelOrder{1, 102, 101, 1}, 1, 0, 7),
        tap::event_record(OrderCancelled{1, 102, 101, 1, 1, 6}, 1, 7),
        tap::event_record(
            OrderRejected{2, 9, 1, RequestType::cancel_order, RejectReason::unknown_order}, 2, 7),
        tap::event_record(OrderRejected{2, 9, std::nullopt, RequestType::new_order,
                                        RejectReason::malformed_message},
                          2, 7),
        tap::command_record(ReplaceOrder{2, 11, 10, 1, -3, 5}, 2, 2, 7),
        tap::event_record(OrderReplaced{2, 11, 10, 4, 1, Side::buy, -3, 5, 5, QueuePriority::lost},
                          2, 7),
        tap::invalid_command_record(2, 2, 7),
    };
    ASSERT_EQ(records.size(), expected.size());
    for (std::size_t i = 0; i < records.size(); ++i)
        EXPECT_EQ(tap::to_json(i + 1, records[i]), expected[i]);
    EXPECT_EQ(tap::to_json(1, records[0], 42).rfind(R"({"seq":1,"epoch":42,"timeNs":7,)", 0), 0U);
}

TEST(EventTap, ReaderSeesRecordsInWriteOrder) {
    TapPath tap("order");
    Writer writer(tap.path, 16);
    Reader reader(tap.path);
    std::uint64_t cursor = 0;
    EXPECT_TRUE(read_all(reader, cursor).empty());
    for (std::uint64_t n = 1; n <= 10; ++n)
        writer.write(numbered(n));
    const auto results = read_all(reader, cursor);
    ASSERT_EQ(results.size(), 10U);
    for (std::uint64_t n = 1; n <= 10; ++n) {
        EXPECT_EQ(results[n - 1].type, Type::record);
        EXPECT_EQ(results[n - 1].seq, n);
        EXPECT_EQ(results[n - 1].record.words, numbered(n).words);
    }
    EXPECT_EQ(cursor, 11U);
    EXPECT_EQ(reader.last(), 10U);
}

// Without a reader the writer keeps going; the reader later sees exactly what
// it missed as one gap, then the newest `capacity` records.
TEST(EventTap, OverwrittenRecordsAreReportedAsAGap) {
    TapPath tap("gap");
    Writer writer(tap.path, 16);
    for (std::uint64_t n = 1; n <= 40; ++n)
        writer.write(numbered(n));
    EXPECT_EQ(writer.written(), 40U);
    Reader reader(tap.path);
    std::uint64_t cursor = 1;
    const auto results = read_all(reader, cursor);
    ASSERT_EQ(results.size(), 17U);
    EXPECT_EQ(results[0].type, Type::gap);
    EXPECT_EQ(results[0].gap_from, 1U);
    EXPECT_EQ(results[0].gap_to, 24U);
    for (std::uint64_t i = 1; i < results.size(); ++i) {
        EXPECT_EQ(results[i].type, Type::record);
        EXPECT_EQ(results[i].seq, 24 + i);
    }
}

// A reader racing the writer never returns a torn record: each record it
// returns is the one written with that sequence, and records plus gaps
// account for every sequence exactly once.
TEST(EventTap, ConcurrentReaderGetsWholeRecordsOrGaps) {
    TapPath tap("race");
    // A small ring and many writes make the reader race slot reuse constantly.
    // The writer runs for a fixed time, not a fixed count: millions of writes
    // in Debug/Release, and still bounded under the much slower sanitizers.
    Writer writer(tap.path, 16);
    Reader reader(tap.path);
    std::atomic<bool> done{false};
    std::atomic<std::uint64_t> written{0};
    std::thread producer([&] {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
        std::uint64_t n = 0;
        do {
            for (int i = 0; i < 1024; ++i)
                writer.write(numbered(++n));
        } while (std::chrono::steady_clock::now() < until);
        written.store(n);
        done.store(true);
    });
    std::uint64_t cursor = 1, records = 0, missed = 0, expected_next = 1;
    bool torn = false, out_of_order = false;
    while (!done.load() || cursor <= written.load()) {
        const auto result = reader.next(cursor);
        if (result.type == Type::none) {
            if (done.load() && reader.last() < cursor)
                break;
            continue;
        }
        const auto first = result.type == Type::gap ? result.gap_from : result.seq;
        out_of_order = out_of_order || first != expected_next;
        if (result.type == Type::gap) {
            missed += result.gap_to - result.gap_from + 1;
            expected_next = result.gap_to + 1;
        } else {
            ++records;
            torn = torn || result.record.words != numbered(result.seq).words;
            expected_next = result.seq + 1;
        }
    }
    producer.join();
    const auto total = written.load();
    EXPECT_FALSE(torn);
    EXPECT_FALSE(out_of_order);
    EXPECT_EQ(records + missed, total);
    EXPECT_GT(records, 0U);
}

// The reader's side of the seqlock, made deterministic: a slot whose stamp
// says it is being rewritten (0) or already holds a later lap is reported as a
// gap, never returned as a record.
TEST(EventTap, SlotBeingRewrittenIsAGapNotARecord) {
    TapPath tap("seqlock");
    Writer writer(tap.path, 16);
    for (std::uint64_t n = 1; n <= 20; ++n)
        writer.write(numbered(n));
    const int fd = open(tap.path.c_str(), O_RDWR);
    ASSERT_GE(fd, 0);
    const auto size = static_cast<std::size_t>(hft::tap::file_size(16));
    auto* words = static_cast<hft::tap::Word*>(
        mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    close(fd);
    ASSERT_NE(words, MAP_FAILED);
    const auto stamp = [&](std::uint64_t seq) -> hft::tap::Word& {
        return words[hft::tap::header_words + ((seq - 1) % 16) * hft::tap::slot_words];
    };
    Reader reader(tap.path);
    stamp(10) = 0; // seq 10's slot is mid-write for seq 26
    std::uint64_t cursor = 9;
    auto result = reader.next(cursor);
    ASSERT_EQ(result.type, Type::record);
    EXPECT_EQ(result.seq, 9U);
    result = reader.next(cursor);
    EXPECT_EQ(result.type, Type::gap);
    EXPECT_EQ(result.gap_from, 10U);
    EXPECT_EQ(result.gap_to, 10U);
    stamp(11) = 27; // already a later lap
    result = reader.next(cursor);
    EXPECT_EQ(result.type, Type::gap);
    EXPECT_EQ(result.gap_from, 11U);
    result = reader.next(cursor);
    ASSERT_EQ(result.type, Type::record);
    EXPECT_EQ(result.seq, 12U);
    munmap(words, size);
}

TEST(EventTap, WriterRejectsInvalidConfiguration) {
    EXPECT_THROW(Writer("relative/tap", 16), std::runtime_error);
    TapPath tap("bounds");
    EXPECT_THROW(Writer(tap.path, 15), std::runtime_error);
    EXPECT_THROW(Writer(tap.path, hft::tap::max_capacity + 1), std::runtime_error);
    EXPECT_THROW(Writer("/dev/shm/no-such-dir/tap", 16), std::runtime_error);
    // Not tmpfs: the current directory (the build tree), unless it is on tmpfs.
    struct statfs fs {};
    char cwd[4096];
    ASSERT_NE(getcwd(cwd, sizeof(cwd)), nullptr);
    ASSERT_EQ(statfs(cwd, &fs), 0);
    if (fs.f_type != TMPFS_MAGIC) {
        const auto path = std::string(cwd) + "/hft-tap-not-tmpfs-" + std::to_string(getpid());
        EXPECT_THROW(Writer(path, 16), std::runtime_error);
        EXPECT_NE(access(path.c_str(), F_OK), 0) << "nothing left behind";
        EXPECT_NE(access((path + ".tmp." + std::to_string(getpid())).c_str(), F_OK), 0);
    }
}

TEST(EventTap, ReaderRejectsMissingOrForeignFiles) {
    TapPath tap("foreign");
    EXPECT_THROW(Reader{tap.path}, std::runtime_error);
    {
        std::ofstream file(tap.path);
        file << std::string(4096, 'x');
    }
    EXPECT_THROW(Reader{tap.path}, std::runtime_error);
    {
        // Right size for its header but truncated slots.
        Writer writer(tap.path, 16);
    }
    ASSERT_EQ(truncate(tap.path.c_str(), static_cast<off_t>(hft::tap::file_size(16) - 8)), 0);
    EXPECT_THROW(Reader{tap.path}, std::runtime_error);
}

TEST(EventTap, ReaderReportsHowTheWriterStopped) {
    TapPath tap("state");
    auto writer = std::make_unique<Writer>(tap.path, 16);
    Reader first(tap.path);
    EXPECT_EQ(first.state(), WriterState::live);
    EXPECT_EQ(first.pid(), getpid());
    writer.reset();
    EXPECT_EQ(first.state(), WriterState::closed);
    // A restarted writer creates a fresh file: the old reader sees it replaced
    // only after the old writer closed, so its last records stay readable.
    Writer second(tap.path, 16);
    EXPECT_EQ(first.state(), WriterState::closed);
    EXPECT_TRUE(first.replaced());
    Reader reopened(tap.path);
    EXPECT_FALSE(reopened.replaced());
    EXPECT_NE(reopened.epoch(), 0U);

    // A writer process that dies without closing is reported as exited.
    TapPath crashed("crashed");
    const pid_t child = fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        auto* leaked = new Writer(crashed.path, 16);
        leaked->write(numbered(1));
        _exit(0); // no destructor: no clean close
    }
    int status = 0;
    ASSERT_EQ(waitpid(child, &status, 0), child);
    Reader orphan(crashed.path);
    EXPECT_EQ(orphan.pid(), child);
    EXPECT_EQ(orphan.state(), WriterState::exited);
    std::uint64_t cursor = 1;
    const auto results = read_all(orphan, cursor);
    ASSERT_EQ(results.size(), 1U) << "records written before the crash stay readable";
    EXPECT_EQ(results[0].record.words, numbered(1).words);
}

// Runs the event_tap_reader tool (path from CMake) and returns its output
// lines. With `stop_after_terminal`, it is stopped with SIGTERM once it prints
// a terminal status, as a following reader otherwise waits for a restart.
std::vector<std::string> run_reader(const std::vector<std::string>& args,
                                    bool stop_after_terminal) {
    const char* tool = std::getenv("HFT_EVENT_TAP_READER");
    int fds[2];
    if (!tool || pipe(fds) != 0)
        return {};
    const pid_t child = fork();
    if (child == 0) {
        dup2(fds[1], STDOUT_FILENO);
        close(fds[0]);
        close(fds[1]);
        std::vector<char*> argv{const_cast<char*>(tool)};
        for (const auto& arg : args)
            argv.push_back(const_cast<char*>(arg.c_str()));
        argv.push_back(nullptr);
        execv(tool, argv.data());
        _exit(127);
    }
    close(fds[1]);
    std::vector<std::string> lines;
    FILE* out = fdopen(fds[0], "r");
    char* buffer = nullptr;
    std::size_t size = 0;
    ssize_t length = 0;
    while ((length = getline(&buffer, &size, out)) > 0) {
        lines.emplace_back(buffer, static_cast<std::size_t>(length) - 1);
        if (stop_after_terminal && lines.back().find(R"("type":"status")") != std::string::npos &&
            lines.back().find(R"("state":"open")") == std::string::npos)
            kill(child, SIGTERM);
    }
    std::free(buffer);
    std::fclose(out);
    int status = 0;
    waitpid(child, &status, 0);
    return lines;
}

// Regression: a stopped writer's ring holding more than one reader batch (4096)
// is drained completely, in order, before the terminal status is printed.
TEST(EventTap, ReaderToolDrainsTheWholeRingBeforeTheTerminalStatus) {
    if (!std::getenv("HFT_EVENT_TAP_READER"))
        GTEST_SKIP() << "HFT_EVENT_TAP_READER is not set (set by ctest)";
    TapPath tap("drain");
    // More than one batch, all retained. Kept modest: under ASan the reader's
    // JSON formatting costs milliseconds per record.
    constexpr std::uint64_t total = 4500;
    auto writer = std::make_unique<Writer>(tap.path, 8192);
    for (std::uint64_t n = 1; n <= total; ++n)
        writer->write(numbered(n));
    const auto epoch = Reader(tap.path).epoch();
    writer.reset(); // clean close
    for (const bool follow : {false, true}) {
        SCOPED_TRACE(follow ? "--follow" : "one-shot");
        std::vector<std::string> args{"--tap", tap.path, "--poll-ms", "1"};
        if (follow)
            args.push_back("--follow");
        const auto lines = run_reader(args, follow);
        ASSERT_EQ(lines.size(), total + 2) << (lines.empty() ? "" : lines.back());
        EXPECT_NE(lines.front().find(R"("state":"open")"), std::string::npos);
        for (std::uint64_t n = 1; n <= total; ++n) {
            const auto prefix =
                "{\"seq\":" + std::to_string(n) + ",\"epoch\":" + std::to_string(epoch) + ",";
            ASSERT_EQ(lines[n].rfind(prefix, 0), 0U) << "line " << n << ": " << lines[n];
        }
        EXPECT_EQ(lines.back().rfind(R"({"type":"status","state":"closed")", 0), 0U)
            << lines.back();
        EXPECT_NE(lines.back().find("\"last\":" + std::to_string(total)), std::string::npos);
    }
}

// Gaps carry the epoch too, so a consumer can place them without the open status.
TEST(EventTap, ReaderToolGapsCarryTheEpoch) {
    if (!std::getenv("HFT_EVENT_TAP_READER"))
        GTEST_SKIP() << "HFT_EVENT_TAP_READER is not set (set by ctest)";
    TapPath tap("gap-epoch");
    auto writer = std::make_unique<Writer>(tap.path, 16);
    for (std::uint64_t n = 1; n <= 40; ++n)
        writer->write(numbered(n));
    const auto epoch = Reader(tap.path).epoch();
    writer.reset();
    const auto lines = run_reader({"--tap", tap.path}, false);
    ASSERT_EQ(lines.size(), 1U + 1U + 16U + 1U);
    EXPECT_EQ(lines[1], R"({"type":"gap","epoch":)" + std::to_string(epoch) +
                            R"(,"fromSeq":1,"toSeq":24,"missed":24})");
    EXPECT_EQ(lines[2].rfind("{\"seq\":25,\"epoch\":" + std::to_string(epoch), 0), 0U);
}
} // namespace
