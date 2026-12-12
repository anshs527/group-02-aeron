#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <stdexcept>

namespace hft::metrics {
// Append-only within a layout version. One application thread owns all writes.
enum Counter { starts, commands, events, rejected, failures, timeouts, backpressure, count };
inline constexpr std::array names{"starts",   "commands", "events",      "rejected",
                                  "failures", "timeouts", "backpressure"};
using Word = std::uint64_t;
using Page = Word[count];
static_assert(std::atomic_ref<Word>::is_always_lock_free);
inline Word* counters = nullptr;
inline void add(Counter key, Word amount = 1) {
    if (counters) {
        std::atomic_ref<Word> value(counters[key]);
        value.store(value.load(std::memory_order_relaxed) + amount, std::memory_order_relaxed);
    }
}
[[noreturn]] inline void timeout(const char* message) {
    add(timeouts);
    throw std::runtime_error(message);
}
} // namespace hft::metrics
