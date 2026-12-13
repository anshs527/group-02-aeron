#include "hft/event_tap.hpp"

#include <atomic>
#include <bit>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/magic.h>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

namespace hft::tap {
namespace {
// Record word indexes.
enum RecordWord : std::size_t {
    r_kind = 0,  // kind | side << 8 | detail << 16 | request type << 24 | flags << 32
    r_route = 1, // from (commands) or to (events) | clientId << 32
    r_id = 2,    // clientOrderId, cancelClientOrderId or replaceClientOrderId
    r_orig = 3,  // origClientOrderId
    r_order = 4, // orderId
    r_symbol = 5,
    r_price = 6, // priceTicks or fillPriceTicks, two's complement
    r_quantity = 7,
    r_leaves = 8,
    r_trade = 9,
    r_amount = 10, // fillQuantity or cancelledQuantity
    r_resting = 11,
    r_time = 12,
};
constexpr Word has_symbol = 1; // flags: OrderRejected carries a symbolId

Record base(Kind kind, std::uint32_t route, std::uint32_t client, std::uint64_t time_ns) {
    Record r;
    r.words[r_kind] = static_cast<Word>(kind);
    r.words[r_route] = route | Word{client} << 32;
    r.words[r_time] = time_ns;
    return r;
}
void set_bytes(Record& r, Side side, std::uint8_t detail = 0, std::uint8_t request = 0,
               Word flags = 0) {
    r.words[r_kind] |= Word{static_cast<std::uint8_t>(side)} << 8 | Word{detail} << 16 |
                       Word{request} << 24 | flags << 32;
}
template <typename E> std::uint8_t raw(E value) { return static_cast<std::uint8_t>(value); }
std::uint8_t byte(const Record& r, unsigned shift) {
    return static_cast<std::uint8_t>(r.words[r_kind] >> shift);
}
std::int64_t price(const Record& r) { return std::bit_cast<std::int64_t>(r.words[r_price]); }

const char* side_name(std::uint8_t side) { return side == raw(Side::buy) ? "Buy" : "Sell"; }
const char* request_name(std::uint8_t value) {
    switch (static_cast<RequestType>(value)) {
    case RequestType::new_order: return "NewOrder";
    case RequestType::cancel_order: return "CancelOrder";
    case RequestType::replace_order: return "ReplaceOrder";
    }
    return "Unknown";
}
const char* reason_name(std::uint8_t value) {
    // Names as in the acceptance fixtures (cpp/trader/src/scenario.cpp).
    static constexpr const char* names[] = {
        "Unknown",       "MalformedMessage", "UnsupportedVersion",
        "UnknownClient", "UnknownSymbol",    "InvalidSide",
        "InvalidPrice",  "InvalidQuantity",  "DuplicateClientOrderId",
        "UnknownOrder",  "OrderAlreadyDone", "Throttled",
        "InternalError"};
    return value < std::size(names) ? names[value] : "Unknown";
}

class Json {
  public:
    Json(std::uint64_t seq, const Record& r, std::optional<std::uint64_t> epoch) {
        text_ = "{\"seq\":" + std::to_string(seq);
        if (epoch)
            text_ += ",\"epoch\":" + std::to_string(*epoch);
        text_ += ",\"timeNs\":" + std::to_string(r.words[r_time]);
    }
    Json& field(const char* key, std::uint64_t value) {
        text_ += ",\"" + std::string(key) + "\":" + std::to_string(value);
        return *this;
    }
    Json& signed_field(const char* key, std::int64_t value) {
        text_ += ",\"" + std::string(key) + "\":" + std::to_string(value);
        return *this;
    }
    Json& name(const char* key, const char* value) {
        text_ += ",\"" + std::string(key) + "\":\"" + value + "\"";
        return *this;
    }
    std::string done() { return text_ + "}"; }

  private:
    std::string text_;
};

std::atomic_ref<Word> at(const Word* base, std::size_t index) {
    // Read-only mappings are only ever loaded from.
    return std::atomic_ref<Word>(const_cast<Word*>(base)[index]);
}
[[noreturn]] void fail(const std::string& what) {
    throw std::runtime_error("event tap: " + what +
                             (errno ? std::string(": ") + std::strerror(errno) : ""));
}
} // namespace

Record command_record(const OrderCommand& command, std::uint32_t from, std::uint64_t resting,
                      std::uint64_t time_ns) {
    Record r = std::visit(
        [&](const auto& c) {
            using T = std::decay_t<decltype(c)>;
            Record out;
            if constexpr (std::is_same_v<T, NewOrder>) {
                out = base(Kind::new_order, from, c.client_id, time_ns);
                set_bytes(out, c.side);
                out.words[r_price] = std::bit_cast<Word>(c.price_ticks);
                out.words[r_quantity] = c.quantity;
            } else if constexpr (std::is_same_v<T, CancelOrder>) {
                out = base(Kind::cancel_order, from, c.client_id, time_ns);
                out.words[r_orig] = c.orig_client_order_id;
            } else {
                out = base(Kind::replace_order, from, c.client_id, time_ns);
                out.words[r_orig] = c.orig_client_order_id;
                out.words[r_price] = std::bit_cast<Word>(c.price_ticks);
                out.words[r_quantity] = c.quantity;
            }
            out.words[r_id] = c.client_order_id;
            out.words[r_symbol] = c.symbol_id;
            return out;
        },
        command);
    r.words[r_resting] = resting;
    return r;
}

Record invalid_command_record(std::uint32_t from, std::uint64_t resting, std::uint64_t time_ns) {
    auto r = base(Kind::invalid_command, from, 0, time_ns);
    r.words[r_resting] = resting;
    return r;
}

Record event_record(const OrderEvent& event, std::uint32_t to, std::uint64_t time_ns) {
    return std::visit(
        [&](const auto& e) {
            using T = std::decay_t<decltype(e)>;
            Record r;
            if constexpr (std::is_same_v<T, OrderAccepted>) {
                r = base(Kind::order_accepted, to, e.client_id, time_ns);
                set_bytes(r, e.side);
                r.words[r_id] = e.client_order_id;
                r.words[r_order] = e.order_id;
                r.words[r_symbol] = e.symbol_id;
                r.words[r_price] = std::bit_cast<Word>(e.price_ticks);
                r.words[r_quantity] = e.quantity;
            } else if constexpr (std::is_same_v<T, OrderRejected>) {
                r = base(Kind::order_rejected, to, e.client_id, time_ns);
                set_bytes(r, Side{}, raw(e.reason), raw(e.request_type),
                          e.symbol_id ? has_symbol : 0);
                r.words[r_id] = e.client_order_id;
                r.words[r_symbol] = e.symbol_id.value_or(0);
            } else if constexpr (std::is_same_v<T, OrderCancelled>) {
                r = base(Kind::order_cancelled, to, e.client_id, time_ns);
                r.words[r_id] = e.cancel_client_order_id;
                r.words[r_orig] = e.orig_client_order_id;
                r.words[r_order] = e.order_id;
                r.words[r_symbol] = e.symbol_id;
                r.words[r_amount] = e.cancelled_quantity;
            } else if constexpr (std::is_same_v<T, OrderExecuted>) {
                r = base(Kind::order_executed, to, e.client_id, time_ns);
                set_bytes(r, e.side, raw(e.liquidity));
                r.words[r_id] = e.client_order_id;
                r.words[r_order] = e.order_id;
                r.words[r_symbol] = e.symbol_id;
                r.words[r_trade] = e.trade_id;
                r.words[r_price] = std::bit_cast<Word>(e.fill_price_ticks);
                r.words[r_amount] = e.fill_quantity;
                r.words[r_leaves] = e.leaves_quantity;
            } else {
                r = base(Kind::order_replaced, to, e.client_id, time_ns);
                set_bytes(r, e.side, raw(e.priority));
                r.words[r_id] = e.replace_client_order_id;
                r.words[r_orig] = e.orig_client_order_id;
                r.words[r_order] = e.order_id;
                r.words[r_symbol] = e.symbol_id;
                r.words[r_price] = std::bit_cast<Word>(e.price_ticks);
                r.words[r_quantity] = e.quantity;
                r.words[r_leaves] = e.leaves_quantity;
            }
            return r;
        },
        event);
}

Kind kind(const Record& record) { return static_cast<Kind>(byte(record, 0)); }

std::string to_json(std::uint64_t seq, const Record& r, std::optional<std::uint64_t> epoch) {
    Json j(seq, r, epoch);
    const auto route = static_cast<std::uint32_t>(r.words[r_route]);
    const auto client = r.words[r_route] >> 32;
    const auto k = kind(r);
    const bool command = k == Kind::new_order || k == Kind::cancel_order ||
                         k == Kind::replace_order || k == Kind::invalid_command;
    j.field(command ? "from" : "to", route);
    switch (k) {
    case Kind::new_order:
        j.name("msg", "NewOrder").field("clientId", client).field("clientOrderId", r.words[r_id]);
        j.field("symbolId", r.words[r_symbol]).name("side", side_name(byte(r, 8)));
        j.signed_field("priceTicks", price(r)).field("quantity", r.words[r_quantity]);
        break;
    case Kind::cancel_order:
        j.name("msg", "CancelOrder")
            .field("clientId", client)
            .field("clientOrderId", r.words[r_id]);
        j.field("origClientOrderId", r.words[r_orig]).field("symbolId", r.words[r_symbol]);
        break;
    case Kind::replace_order:
        j.name("msg", "ReplaceOrder")
            .field("clientId", client)
            .field("clientOrderId", r.words[r_id]);
        j.field("origClientOrderId", r.words[r_orig]).field("symbolId", r.words[r_symbol]);
        j.signed_field("priceTicks", price(r)).field("quantity", r.words[r_quantity]);
        break;
    case Kind::invalid_command: j.name("msg", "InvalidCommand"); break;
    case Kind::order_accepted:
        j.name("msg", "OrderAccepted")
            .field("clientId", client)
            .field("clientOrderId", r.words[r_id]);
        j.field("orderId", r.words[r_order]).field("symbolId", r.words[r_symbol]);
        j.name("side", side_name(byte(r, 8))).signed_field("priceTicks", price(r));
        j.field("quantity", r.words[r_quantity]);
        break;
    case Kind::order_rejected:
        j.name("msg", "OrderRejected")
            .field("clientId", client)
            .field("clientOrderId", r.words[r_id]);
        if ((r.words[r_kind] >> 32) & has_symbol)
            j.field("symbolId", r.words[r_symbol]);
        j.name("requestType", request_name(byte(r, 24)));
        j.name("rejectReason", reason_name(byte(r, 16)));
        break;
    case Kind::order_cancelled:
        j.name("msg", "OrderCancelled").field("clientId", client);
        j.field("cancelClientOrderId", r.words[r_id]).field("origClientOrderId", r.words[r_orig]);
        j.field("orderId", r.words[r_order]).field("symbolId", r.words[r_symbol]);
        j.field("cancelledQuantity", r.words[r_amount]);
        break;
    case Kind::order_executed:
        j.name("msg", "OrderExecuted")
            .field("clientId", client)
            .field("clientOrderId", r.words[r_id]);
        j.field("orderId", r.words[r_order]).field("symbolId", r.words[r_symbol]);
        j.name("side", side_name(byte(r, 8))).field("tradeId", r.words[r_trade]);
        j.signed_field("fillPriceTicks", price(r)).field("fillQuantity", r.words[r_amount]);
        j.field("leavesQuantity", r.words[r_leaves]);
        j.name("liquidity", byte(r, 16) == raw(Liquidity::maker) ? "Maker" : "Taker");
        break;
    case Kind::order_replaced:
        j.name("msg", "OrderReplaced").field("clientId", client);
        j.field("replaceClientOrderId", r.words[r_id]).field("origClientOrderId", r.words[r_orig]);
        j.field("orderId", r.words[r_order]).field("symbolId", r.words[r_symbol]);
        j.name("side", side_name(byte(r, 8))).signed_field("priceTicks", price(r));
        j.field("quantity", r.words[r_quantity]).field("leavesQuantity", r.words[r_leaves]);
        j.name("priority", byte(r, 16) == raw(QueuePriority::retained) ? "Retained" : "Lost");
        break;
    default: j.name("msg", "Unknown"); break;
    }
    if (command)
        j.field("resting", r.words[r_resting]);
    return j.done();
}

std::uint64_t file_size(std::uint64_t capacity) {
    return (header_words + capacity * slot_words) * sizeof(Word);
}

Writer::Writer(const std::string& path, std::uint64_t capacity) : capacity_(capacity) {
    errno = 0;
    if (path.empty() || path.front() != '/')
        fail("path must be absolute");
    if (capacity < min_capacity || capacity > max_capacity)
        fail("capacity must be from " + std::to_string(min_capacity) + " to " +
             std::to_string(max_capacity));
    size_ = static_cast<std::size_t>(file_size(capacity));
    const auto temporary = path + ".tmp." + std::to_string(getpid());
    const int fd =
        open(temporary.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        fail("cannot create " + temporary);
    struct statfs fs {};
    void* page = MAP_FAILED;
    std::string error;
    if (fstatfs(fd, &fs) || fs.f_type != TMPFS_MAGIC)
        error = "path is not on tmpfs";
    else if (const int status = posix_fallocate(fd, 0, static_cast<off_t>(size_)); status != 0) {
        errno = status;
        error = "cannot reserve space";
    } else if (page =
                   mmap(nullptr, size_, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd, 0);
               page == MAP_FAILED)
        error = "cannot map";
    close(fd);
    if (!error.empty()) {
        const int saved = errno;
        unlink(temporary.c_str());
        errno = saved;
        fail(error);
    }
    base_ = static_cast<Word*>(page);
    // Touch every page now, so the hot path never faults.
    std::memset(base_, 0, size_);
    base_[h_record_words] = record_words;
    base_[h_capacity] = capacity;
    base_[h_epoch] = static_cast<Word>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::system_clock::now().time_since_epoch())
                                           .count());
    base_[h_pid] = static_cast<Word>(getpid());
    base_[h_version] = version;
    at(base_, h_magic).store(magic, std::memory_order_release);
    if (rename(temporary.c_str(), path.c_str())) {
        const int saved = errno;
        munmap(base_, size_);
        unlink(temporary.c_str());
        errno = saved;
        fail("cannot publish " + path);
    }
}

Writer::~Writer() {
    if (!base_)
        return;
    at(base_, h_closed).store(1, std::memory_order_release);
    munmap(base_, size_);
}

void Writer::write(const Record& record) noexcept {
    ++seq_;
    Word* slot = base_ + header_words + ((seq_ - 1) % capacity_) * slot_words;
    // Seqlock: 0 marks the slot as being written; the final stamp is its sequence.
    at(slot, 0).store(0, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    for (std::size_t i = 0; i < record_words; ++i)
        at(slot, 1 + i).store(record.words[i], std::memory_order_relaxed);
    at(slot, 0).store(seq_, std::memory_order_release);
    at(base_, h_next).store(seq_, std::memory_order_release);
}

const char* state_name(WriterState state) {
    switch (state) {
    case WriterState::live: return "live";
    case WriterState::closed: return "closed";
    case WriterState::exited: return "exited";
    case WriterState::replaced: return "replaced";
    }
    return "unknown";
}

Reader::Reader(const std::string& path) : path_(path) {
    errno = 0;
    const int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        fail("cannot open " + path);
    struct stat info {};
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) ||
        static_cast<std::uint64_t>(info.st_size) < header_words * sizeof(Word)) {
        close(fd);
        fail("not a tap file " + path);
    }
    inode_ = info.st_ino;
    device_ = info.st_dev;
    size_ = static_cast<std::size_t>(info.st_size);
    void* page = mmap(nullptr, size_, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (page == MAP_FAILED)
        fail("cannot map " + path);
    base_ = static_cast<const Word*>(page);
    capacity_ = base_[h_capacity];
    const bool valid = at(base_, h_magic).load(std::memory_order_acquire) == magic &&
                       base_[h_version] == version && base_[h_record_words] == record_words &&
                       capacity_ >= min_capacity && capacity_ <= max_capacity &&
                       file_size(capacity_) == size_;
    if (!valid) {
        munmap(const_cast<Word*>(base_), size_);
        base_ = nullptr;
        errno = 0;
        fail("unsupported or corrupt tap file " + path);
    }
    epoch_ = base_[h_epoch];
    pid_ = static_cast<pid_t>(base_[h_pid]);
}

Reader::~Reader() {
    if (base_)
        munmap(const_cast<Word*>(base_), size_);
}

std::uint64_t Reader::last() const noexcept {
    return at(base_, h_next).load(std::memory_order_acquire);
}

Reader::Result Reader::next(std::uint64_t& cursor) const noexcept {
    Result result;
    if (cursor == 0)
        cursor = 1;
    const auto newest = last();
    if (cursor > newest)
        return result;
    const auto oldest = [this](std::uint64_t latest) {
        return latest >= capacity_ ? latest - capacity_ + 1 : std::uint64_t{1};
    };
    const auto gap = [&](std::uint64_t to) {
        result.type = Result::Type::gap;
        result.gap_from = cursor;
        result.gap_to = to;
        cursor = to + 1;
        return result;
    };
    if (cursor < oldest(newest))
        return gap(oldest(newest) - 1);
    const Word* slot = base_ + header_words + ((cursor - 1) % capacity_) * slot_words;
    const auto before = at(slot, 0).load(std::memory_order_acquire);
    Record record;
    for (std::size_t i = 0; i < record_words; ++i)
        record.words[i] = at(slot, 1 + i).load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    const auto after = at(slot, 0).load(std::memory_order_relaxed);
    if (before != cursor || after != cursor) {
        // Overwritten while or before it was read: skip to what is still there.
        const auto first = oldest(last());
        return gap(first > cursor ? first - 1 : cursor);
    }
    result.type = Result::Type::record;
    result.seq = cursor++;
    result.record = record;
    return result;
}

bool Reader::replaced() const {
    struct stat info {};
    return stat(path_.c_str(), &info) == 0 && (info.st_ino != inode_ || info.st_dev != device_);
}

WriterState Reader::state() const {
    if (at(base_, h_closed).load(std::memory_order_acquire))
        return WriterState::closed;
    if (replaced())
        return WriterState::replaced;
    if (pid_ > 0 && kill(pid_, 0) != 0 && errno == ESRCH) {
        // The writer may have closed and exited after the first check (this
        // reader can be preempted or stopped between them). A clean close
        // happens before the exit, so it is visible now if it happened.
        return at(base_, h_closed).load(std::memory_order_acquire) ? WriterState::closed
                                                                   : WriterState::exited;
    }
    return WriterState::live;
}
} // namespace hft::tap
