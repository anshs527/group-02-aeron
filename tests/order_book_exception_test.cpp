#include "hft/order_book.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <limits>
#include <new>
#include <sstream>
#include <string>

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
using Events = std::vector<hft::OrderEvent>;
struct FailAllocation {
    explicit FailAllocation(std::ptrdiff_t after) { allocations_left = after; }
    ~FailAllocation() { allocations_left = -1; }
};
std::string snapshot(const hft::OrderBook& book) {
    std::ostringstream out;
    for (const auto side : {hft::Side::buy, hft::Side::sell}) {
        out << book.side_quantity(side) << ':';
        for (const auto& order : book.resting(side)) {
            out << order.client_id << ',' << order.client_order_id << ',' << order.order_id << ','
                << order.price_ticks << ',' << order.quantity << ',' << order.leaves_quantity
                << ';';
        }
    }
    return out.str();
}
void seed(hft::OrderBook& book, hft::Side maker_side) {
    Events events;
    book.submit({1, 1, 7, maker_side, 100, 2}, events);
    book.submit({1, 2, 7, maker_side, 100, 3}, events);
}

void no_extra(hft::OrderBook&) {}

template <typename Operation, typename Extra = decltype(&no_extra)>
void check_allocation_failures(hft::Side maker_side, Operation operation, Extra extra = &no_extra) {
    std::size_t failures = 0;
    for (std::ptrdiff_t fail_at = 0; fail_at < 40; ++fail_at) {
        hft::OrderBook book(7), expected(7);
        seed(book, maker_side);
        seed(expected, maker_side);
        extra(book);
        extra(expected);
        const auto before = snapshot(book);
        Events actual_events, expected_events;
        operation(expected, expected_events);
        bool threw = false;
        try {
            FailAllocation inject(fail_at);
            operation(book, actual_events);
        } catch (const std::bad_alloc&) {
            threw = true;
        }
        if (threw) {
            ++failures;
            EXPECT_TRUE(actual_events.empty());
            EXPECT_EQ(snapshot(book), before);
            operation(book, actual_events);
        }
        EXPECT_EQ(actual_events, expected_events);
        EXPECT_EQ(snapshot(book), snapshot(expected));
        // Exercise the live-order index after both allocation rollback and commit.
        Events actual_cancel, expected_cancel;
        book.cancel({1, 99, 2, 7}, actual_cancel);
        expected.cancel({1, 99, 2, 7}, expected_cancel);
        EXPECT_EQ(actual_cancel, expected_cancel);
        EXPECT_EQ(snapshot(book), snapshot(expected));
        if (!threw) {
            EXPECT_GT(failures, 0U);
            return;
        }
    }
    FAIL() << "allocation sweep never reached a successful operation";
}
TEST(OrderBookExceptions, SubmitIsAtomicAtEveryAllocation) {
    for (const auto maker : {hft::Side::buy, hft::Side::sell}) {
        const auto taker = maker == hft::Side::buy ? hft::Side::sell : hft::Side::buy;
        for (const std::uint64_t quantity : {1U, 5U, 8U}) {
            check_allocation_failures(maker, [&](auto& book, auto& events) {
                book.submit({2, 1, 7, taker, 100, quantity}, events);
            });
        }
        for (const std::int64_t price : {100, 101}) {
            check_allocation_failures(maker, [&](auto& book, auto& events) {
                book.submit({2, 1, 7, maker, price, 1}, events);
            });
        }
        check_allocation_failures(maker, [&](auto& book, auto& events) {
            book.submit({2, 1, 7, maker, 100, std::numeric_limits<std::uint64_t>::max() - 1},
                        events);
        });
        check_allocation_failures(maker, [&](auto& book, auto& events) {
            book.submit({1, 1, 7, maker, 100, 1}, events);
        });
    }
}
TEST(OrderBookExceptions, ReplaceIsAtomicAtEveryAllocation) {
    constexpr auto u64_max = std::numeric_limits<std::uint64_t>::max();
    for (const auto maker : {hft::Side::buy, hft::Side::sell}) {
        const bool buy = maker == hft::Side::buy;
        const auto opposite = buy ? hft::Side::sell : hft::Side::buy;
        const auto away = [&](std::int64_t ticks) { return buy ? 100 + ticks : 100 - ticks; };
        const auto replace = [&](std::uint64_t id, std::uint64_t orig, std::int64_t price,
                                 std::uint64_t quantity) {
            return [=](auto& book, auto& events) {
                book.replace({1, id, orig, 7, price, quantity}, events);
            };
        };
        // Same price: reduce, unchanged, increase. New level away from the book, and
        // moving the first order of a two-order level. Rejects: duplicate, unknown.
        for (const auto& operation :
             {replace(3, 1, 100, 1), replace(3, 1, 100, 2), replace(3, 1, 100, 4),
              replace(3, 1, away(-1), 2), replace(3, 2, away(-1), 9), replace(1, 1, 100, 1),
              replace(3, 50, 100, 1), replace(3, 1, 100, u64_max - 1)}) {
            check_allocation_failures(maker, operation);
        }
        // Crossing price changes against a resting opposite order of 4 at away(2).
        const auto opposite_order = [=](hft::OrderBook& book) {
            Events events;
            book.submit({2, 1, 7, opposite, buy ? 102 : 98, 4}, events);
        };
        for (const std::uint64_t quantity : {2U, 4U, 6U}) {
            check_allocation_failures(maker, replace(3, 1, away(3), quantity), opposite_order);
            check_allocation_failures(maker, replace(3, 2, away(2), quantity), opposite_order);
        }
    }
}
TEST(OrderBookExceptions, CancelIsAtomicAtEveryAllocation) {
    for (const std::uint64_t target : {1U, 50U}) {
        check_allocation_failures(hft::Side::sell, [&](auto& book, auto& events) {
            book.cancel({1, 3, target, 7}, events);
        });
    }
}
} // namespace
