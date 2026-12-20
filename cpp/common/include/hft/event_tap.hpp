#pragma once
// Opt-in, read-only event tap for local live viewing (issue #72, docs/operations/live-replay.md).
//
// The exchange copies each processed command and each sent event into a
// fixed-size ring in a shared-memory file on tmpfs. Writing never waits, never
// allocates and makes no system call: when the ring is full the oldest records
// are overwritten. Readers run in other processes; a slow, stopped or crashed
// reader cannot block the exchange, and sees what it missed as a sequence gap.
#include "hft/protocol.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <sys/types.h>

namespace hft::tap {
using Word = std::uint64_t;
inline constexpr Word magic = 0x31504154544648ULL; // "HFTTAP1"
inline constexpr std::uint32_t version = 1;
inline constexpr std::size_t record_words = 16;
inline constexpr std::size_t header_words = 16;
inline constexpr std::size_t slot_words = record_words + 1; // stamp + record
inline constexpr std::uint64_t min_capacity = 16;
inline constexpr std::uint64_t max_capacity = std::uint64_t{1} << 20;
inline constexpr std::uint64_t default_capacity = std::uint64_t{1} << 16;

// Header word indexes. `next` is the sequence of the last record written
// (records start at 1); `closed` is set when the writer shuts down cleanly.
enum HeaderWord : std::size_t {
    h_magic = 0,
    h_version = 1,
    h_record_words = 2,
    h_capacity = 3,
    h_epoch = 4, // CLOCK_REALTIME ns when the writer opened the tap
    h_pid = 5,
    h_closed = 6,
    h_next = 8, // own cache line from the read-mostly fields above
};

enum class Kind : std::uint8_t {
    new_order = 1,
    cancel_order = 2,
    replace_order = 3,
    invalid_command = 4, // a frame the gateway could not decode; it was rejected
    order_accepted = 5,
    order_rejected = 6,
    order_cancelled = 7,
    order_executed = 8,
    order_replaced = 9,
};

// One fixed-size record. Commands carry the sending client route (`from`) and
// the number of live orders after the command (`resting`); events carry the
// recipient route (`to`). Field meaning per kind is in event_tap.cpp's to_json.
struct Record {
    std::array<Word, record_words> words{};
};

Record command_record(const OrderCommand& command, std::uint32_t from, std::uint64_t resting,
                      std::uint64_t time_ns);
Record invalid_command_record(std::uint32_t from, std::uint64_t resting, std::uint64_t time_ns);
Record event_record(const OrderEvent& event, std::uint32_t to, std::uint64_t time_ns);
// One JSON object (no trailing newline) with fixture field names, for example
// {"seq":1,"epoch":..,"timeNs":..,"from":1,"msg":"NewOrder","clientId":1,...}.
// `epoch` (the writer's, Reader::epoch()) is included when given, so a consumer
// can tell that `seq` restarted even if it missed the reader's "open" status.
std::string to_json(std::uint64_t seq, const Record& record,
                    std::optional<std::uint64_t> epoch = std::nullopt);
Kind kind(const Record& record);

std::uint64_t file_size(std::uint64_t capacity);

class Writer {
  public:
    // `path` must be an absolute path on tmpfs; the file is created afresh
    // (written to a temporary name, then renamed), so a reader of an earlier
    // run sees its file closed or its writer gone, never mixed records.
    // Throws on any failure: the tap is explicit opt-in and must not silently
    // do nothing. All pages are faulted in before this returns.
    Writer(const std::string& path, std::uint64_t capacity);
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;
    ~Writer();
    // Hot path: copies into the ring with relaxed/release stores only.
    void write(const Record& record) noexcept;
    std::uint64_t written() const noexcept { return seq_; }
    std::uint64_t capacity() const noexcept { return capacity_; }

  private:
    Word* base_ = nullptr;
    std::uint64_t capacity_ = 0;
    std::uint64_t seq_ = 0;
    std::size_t size_ = 0;
};

enum class WriterState { live, closed, exited, replaced };
const char* state_name(WriterState state);

class Reader {
  public:
    // Validates magic, version, record size, capacity and file size.
    explicit Reader(const std::string& path);
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;
    ~Reader();

    struct Result {
        enum class Type { none, record, gap } type = Type::none;
        std::uint64_t seq = 0;      // record: its sequence
        std::uint64_t gap_from = 0; // gap: first and last missed sequence
        std::uint64_t gap_to = 0;
        Record record;
    };
    // Next record at or after `cursor`, or a gap if it was overwritten, or
    // none if nothing new was written. Advances `cursor` past what it returns.
    Result next(std::uint64_t& cursor) const noexcept;
    std::uint64_t last() const noexcept; // last written sequence, 0 if none
    std::uint64_t capacity() const noexcept { return capacity_; }
    std::uint64_t epoch() const noexcept { return epoch_; }
    pid_t pid() const noexcept { return pid_; }
    // closed (clean shutdown), exited (process gone without closing), replaced
    // (a new writer created a fresh file at the path) or live.
    WriterState state() const;
    // A different file now exists at the path (a new writer started).
    bool replaced() const;

  private:
    const Word* base_ = nullptr;
    std::uint64_t capacity_ = 0;
    std::uint64_t epoch_ = 0;
    pid_t pid_ = 0;
    std::size_t size_ = 0;
    std::string path_;
    ino_t inode_ = 0;
    dev_t device_ = 0;
};
} // namespace hft::tap
