#include "hft/market_data_publisher.hpp"
#include "hft/order_book.hpp"
#include <cstdlib>
#include <gtest/gtest.h>
#include <new>
// Isolated executable: only the operation under test enables allocation failure.
namespace {
thread_local std::ptrdiff_t allocations_left = -1;
}
void* operator new(std::size_t size) {
    if (allocations_left == 0)
        throw std::bad_alloc();
    if (allocations_left > 0)
        --allocations_left;
    if (void* p = std::malloc(size == 0 ? 1 : size))
        return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try {
        return ::operator new(size);
    } catch (...) {
        return nullptr;
    }
}
void* operator new[](std::size_t size, const std::nothrow_t& tag) noexcept {
    return ::operator new(size, tag);
}
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {
TEST(MarketDataAllocations, ProcessingEncodingAndSnapshotDrainUseReservedStorage) {
    hft::md::Publisher publisher(1, 1, {8, 8, 16});
    hft::OrderBook book(1);
    std::vector<hft::OrderEvent> events;
    auto drain = [&](const hft::md::Message& message) {
        std::visit(
            [](const auto& value) {
                auto bytes = hft::md::encode(value);
                static_cast<void>(hft::md::decode(bytes));
            },
            message);
    };
    bool allocated = false;
    for (std::uint64_t i = 1; i <= 6; ++i) {
        events.clear();
        book.submit({1, i, 1, hft::Side::sell, 100 + static_cast<std::int64_t>(i), 3}, events);
        try {
            allocations_left = 0;
            publisher.process(events);
            publisher.drain_updates(drain);
            publisher.capture_snapshot();
            while (publisher.snapshot_pending())
                publisher.drain_snapshot_frame(drain);
        } catch (...) {
            allocated = true;
        }
        allocations_left = -1;
        ASSERT_FALSE(allocated);
    }
    events.clear();
    book.submit({2, 1, 1, hft::Side::buy, 200, 15}, events);
    try {
        allocations_left = 0;
        publisher.process(events);
        publisher.drain_updates(drain);
    } catch (...) {
        allocated = true;
    }
    allocations_left = -1;
    EXPECT_FALSE(allocated);
}
} // namespace
