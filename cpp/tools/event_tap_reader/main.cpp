// Reads the exchange's opt-in event tap (issue #72, docs/operations/live-replay.md) and
// prints one JSON object per line: records, gaps and writer status. Runs in its
// own process; however slowly it reads, or if it stops, the exchange never waits.
#include "hft/event_tap.hpp"

#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

namespace {
volatile std::sig_atomic_t stopping = 0;
void stop(int) { stopping = 1; }

struct Options {
    std::string tap;
    bool follow = false;
    bool from_latest = false;
    std::chrono::milliseconds poll{2};
    std::chrono::milliseconds open_timeout{0};
};

int number(const std::string& key, const std::string& value, int low, int high) {
    int n{};
    const auto end = value.data() + value.size();
    const auto [ptr, error] = std::from_chars(value.data(), end, n);
    if (error != std::errc{} || ptr != end || n < low || n > high)
        throw std::invalid_argument(key + " requires an integer from " + std::to_string(low) +
                                    " to " + std::to_string(high));
    return n;
}

Options parse(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string key = argv[i];
        const auto value = [&]() -> std::string {
            if (i + 1 >= argc)
                throw std::invalid_argument("missing value for " + key);
            return argv[++i];
        };
        if (key == "--tap")
            o.tap = value();
        else if (key == "--follow")
            o.follow = true;
        else if (key == "--from-latest")
            o.from_latest = true;
        else if (key == "--poll-ms")
            o.poll = std::chrono::milliseconds(number(key, value(), 1, 1000));
        else if (key == "--open-timeout-ms")
            o.open_timeout = std::chrono::milliseconds(number(key, value(), 0, 600000));
        else
            throw std::invalid_argument("unknown option " + key);
    }
    if (o.tap.empty() || o.tap.front() != '/')
        throw std::invalid_argument("absolute --tap required");
    return o;
}

bool emit(const std::string& line) {
    return std::fwrite(line.data(), 1, line.size(), stdout) == line.size() &&
           std::fputc('\n', stdout) != EOF;
}

std::string status(const char* state, const hft::tap::Reader* reader) {
    std::string text = std::string("{\"type\":\"status\",\"state\":\"") + state + "\"";
    if (reader)
        text += ",\"epoch\":" + std::to_string(reader->epoch()) +
                ",\"pid\":" + std::to_string(reader->pid()) +
                ",\"capacity\":" + std::to_string(reader->capacity()) +
                ",\"last\":" + std::to_string(reader->last());
    return text + "}";
}

// Records and gaps carry the writer's epoch: `seq` restarts at 1 for each
// epoch, and a consumer may miss the "open" status that announces a new one.
std::string gap(std::uint64_t epoch, std::uint64_t from, std::uint64_t to) {
    return "{\"type\":\"gap\",\"epoch\":" + std::to_string(epoch) +
           ",\"fromSeq\":" + std::to_string(from) + ",\"toSeq\":" + std::to_string(to) +
           ",\"missed\":" + std::to_string(to - from + 1) + "}";
}

// Opens the tap, waiting up to the timeout for a writer to create it.
std::unique_ptr<hft::tap::Reader> open_tap(const Options& o, bool& waiting_reported) {
    const auto deadline = std::chrono::steady_clock::now() + o.open_timeout;
    while (true) {
        try {
            return std::make_unique<hft::tap::Reader>(o.tap);
        } catch (const std::runtime_error&) {
            if (stopping || std::chrono::steady_clock::now() >= deadline)
                throw;
        }
        if (!waiting_reported) {
            if (!emit(status("waiting", nullptr)) || std::fflush(stdout))
                throw std::runtime_error("output closed");
            waiting_reported = true;
        }
        std::this_thread::sleep_for(o.poll);
    }
}

// Drains one bounded batch of what is readable now. Adjacent gaps are merged
// into one line. Returns false if stdout is gone.
constexpr int batch = 4096;
bool drain(const hft::tap::Reader& reader, std::uint64_t& cursor) {
    const auto epoch = reader.epoch();
    std::optional<std::pair<std::uint64_t, std::uint64_t>> pending;
    for (int i = 0; i < batch; ++i) {
        const auto result = reader.next(cursor);
        using Type = hft::tap::Reader::Result::Type;
        if (result.type == Type::gap) {
            if (pending && pending->second + 1 == result.gap_from)
                pending->second = result.gap_to;
            else {
                if (pending && !emit(gap(epoch, pending->first, pending->second)))
                    return false;
                pending.emplace(result.gap_from, result.gap_to);
            }
            continue;
        }
        if (pending) {
            if (!emit(gap(epoch, pending->first, pending->second)))
                return false;
            pending.reset();
        }
        if (result.type == Type::none)
            break;
        if (!emit(hft::tap::to_json(result.seq, result.record, epoch)))
            return false;
    }
    if (pending && !emit(gap(epoch, pending->first, pending->second)))
        return false;
    return std::fflush(stdout) == 0;
}
} // namespace

int main(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGINT, stop);
    std::signal(SIGTERM, stop);
    try {
        const auto o = parse(argc, argv);
        bool waiting_reported = false;
        auto reader = open_tap(o, waiting_reported);
        while (!stopping) {
            std::uint64_t cursor = o.from_latest ? reader->last() + 1 : 1;
            if (!emit(status("open", reader.get())) || std::fflush(stdout))
                return 1;
            hft::tap::WriterState state = hft::tap::WriterState::live;
            while (!stopping) {
                // Read the state first: once it is terminal, the writer publishes
                // nothing more, so last() is its final sequence.
                state = reader->state();
                if (state == hft::tap::WriterState::live) {
                    if (!drain(*reader, cursor))
                        return 1;
                    std::this_thread::sleep_for(o.poll);
                    continue;
                }
                // Drain the whole retained ring before reporting the stop or
                // reopening, in bounded batches with an interruption check
                // between them. Each batch advances the cursor.
                const auto final_seq = reader->last();
                while (!stopping && cursor <= final_seq)
                    if (!drain(*reader, cursor))
                        return 1;
                break;
            }
            if (stopping)
                break;
            if (!emit(status(hft::tap::state_name(state), reader.get())) || std::fflush(stdout))
                return 1;
            if (!o.follow)
                return 0;
            // Follow a restarted exchange: wait for a new file at the path.
            while (!stopping && !reader->replaced())
                std::this_thread::sleep_for(o.poll);
            if (stopping)
                break;
            Options reopen = o;
            reopen.open_timeout = std::chrono::milliseconds(600000);
            reader = open_tap(reopen, waiting_reported);
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "EVENT TAP READER FAILED: " << error.what() << '\n';
        return 1;
    }
}
