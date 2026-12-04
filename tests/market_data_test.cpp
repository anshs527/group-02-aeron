#include "hft/market_data.hpp"
#include "hft/order_book.hpp"
#include "market_data_model.hpp"
#include <array>
#include <gtest/gtest.h>
#include <limits>
#include <vector>

namespace {
using namespace hft::md;
using hft::Side;
using namespace std::chrono_literals;
const LevelUpdate update{7, 1, 2, 0, 1, Side::sell, 100, 6};
const SnapshotBegin begin{7, 1, 9, 1, 1};
const SnapshotLevel level{7, 1, 9, 0, Side::sell, 100, 10};
const SnapshotEnd end{7, 1, 9, 1, 1};
std::vector<char> frame(const Message& message) {
    return std::visit(
        [](const auto& value) {
            auto bytes = encode(value);
            return std::vector<char>(bytes.begin(), bytes.end());
        },
        message);
}
void put(std::vector<char>& bytes, std::size_t offset, std::size_t width, std::uint64_t value) {
    for (std::size_t i = 0; i < width; ++i)
        bytes[offset + i] = static_cast<char>((value >> (i * 8)) & 255);
}
TEST(MarketDataCodec, RoundTripsAndHeaderCompatibility) {
    for (const auto& message : {Message{update}, Message{begin}, Message{level}, Message{end}}) {
        auto bytes = frame(message);
        EXPECT_EQ(decode(bytes), message);
        for (std::size_t length = 0; length < bytes.size(); ++length) {
            auto truncated = bytes;
            truncated.resize(length);
            EXPECT_THROW(decode(truncated), std::invalid_argument);
        }
        for (const auto& change : std::vector<std::array<std::uint64_t, 3>>{
                 {4, 2, 421}, {6, 2, 0}, {2, 2, 99}, {0, 2, 0}}) {
            auto bad = bytes;
            put(bad, static_cast<std::size_t>(change[0]), static_cast<std::size_t>(change[1]),
                change[2]);
            EXPECT_THROW(decode(bad), std::invalid_argument);
        }
        auto longer = bytes;
        longer.push_back(0);
        EXPECT_THROW(decode(longer), std::invalid_argument);
        put(longer, 0, 2, longer.size() - 8);
        EXPECT_THROW(decode(longer), std::invalid_argument); // current version cannot extend
        put(longer, 6, 2, 2);
        EXPECT_EQ(decode(longer), message);
        auto shorter = bytes;
        put(shorter, 6, 2, 2);
        put(shorter, 0, 2, bytes.size() - 9);
        shorter.pop_back();
        EXPECT_THROW(decode(shorter), std::invalid_argument);
    }
    auto trading = hft::encode_order({1, 1, 1, Side::buy, 100, 1});
    EXPECT_THROW(decode(trading), std::invalid_argument);
    auto md = encode(update);
    EXPECT_THROW(hft::decode_event(md), std::invalid_argument);
}
TEST(MarketDataCodec, GoldenFrames) {
    // Independently specified little-endian bytes: 8-byte header then documented field order.
    const std::vector<unsigned char> golden_update{
        45, 0, 1, 0, 166, 1, 1, 0, 7, 0, 0,   0, 0, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0,
        0,  0, 0, 0, 0,   1, 0, 0, 0, 2, 100, 0, 0, 0, 0, 0, 0, 0, 6, 0, 0, 0, 0, 0, 0, 0};
    const std::vector<unsigned char> golden_begin{32, 0, 2, 0, 166, 1, 1, 0, 7, 0, 0, 0, 0, 0,
                                                  0,  0, 1, 0, 0,   0, 9, 0, 0, 0, 0, 0, 0, 0,
                                                  1,  0, 0, 0, 0,   0, 0, 0, 1, 0, 0, 0};
    const std::vector<unsigned char> golden_level{
        41, 0, 3, 0, 166, 1, 1, 0, 7,   0, 0, 0, 0, 0, 0, 0, 1,  0, 0, 0, 9, 0, 0, 0, 0,
        0,  0, 0, 0, 0,   0, 0, 2, 100, 0, 0, 0, 0, 0, 0, 0, 10, 0, 0, 0, 0, 0, 0, 0};
    const std::vector<unsigned char> golden_end{32, 0, 4, 0, 166, 1, 1, 0, 7, 0, 0, 0, 0, 0,
                                                0,  0, 1, 0, 0,   0, 9, 0, 0, 0, 0, 0, 0, 0,
                                                1,  0, 0, 0, 0,   0, 0, 0, 1, 0, 0, 0};
    const std::array<Message, 4> messages{update, begin, level, end};
    const std::array goldens{golden_update, golden_begin, golden_level, golden_end};
    for (std::size_t i = 0; i < messages.size(); ++i) {
        auto bytes = frame(messages[i]);
        EXPECT_EQ(std::vector<unsigned char>(bytes.begin(), bytes.end()), goldens[i]);
        std::vector<char> independent(goldens[i].begin(), goldens[i].end());
        EXPECT_EQ(decode(independent), messages[i]);
    }
}
TEST(MarketDataCodec, RejectsInvalidFieldValuesOnEncodeAndDecode) {
    auto u = update;
    for (auto id : {std::uint64_t{0}, UINT64_MAX}) {
        u = update;
        u.session_id = id;
        EXPECT_THROW(encode(u), std::invalid_argument);
        u = update;
        u.sequence = id;
        EXPECT_THROW(encode(u), std::invalid_argument);
    }
    u = update;
    u.symbol_id = UINT32_MAX;
    EXPECT_THROW(encode(u), std::invalid_argument);
    u = update;
    u.update_count = 0;
    EXPECT_THROW(encode(u), std::invalid_argument);
    u = update;
    u.update_index = 1;
    EXPECT_THROW(encode(u), std::invalid_argument);
    u = update;
    u.price_ticks = 0;
    EXPECT_THROW(encode(u), std::invalid_argument);
    u = update;
    u.price_ticks = -1;
    EXPECT_THROW(encode(u), std::invalid_argument);
    u = update;
    u.quantity = UINT64_MAX;
    EXPECT_THROW(encode(u), std::invalid_argument);
    u = update;
    u.side = static_cast<Side>(0);
    EXPECT_THROW(encode(u), std::invalid_argument);
    u = update;
    u.quantity = 0;
    EXPECT_NO_THROW(encode(u));
    u.price_ticks = INT64_MAX;
    u.quantity = UINT64_MAX - 1;
    u.sequence = UINT64_MAX - 1;
    EXPECT_NO_THROW(encode(u));
    auto s = level;
    s.quantity = 0;
    EXPECT_THROW(encode(s), std::invalid_argument);
    auto b = begin;
    b.sequence = 0;
    b.level_count = 0;
    EXPECT_NO_THROW(encode(b));
    b.snapshot_id = 0;
    EXPECT_THROW(encode(b), std::invalid_argument);
    // Exercise every common identifier and per-message numeric/enum boundary in raw frames.
    for (const auto& message : {Message{update}, Message{begin}, Message{level}, Message{end}}) {
        auto bytes = frame(message);
        for (const auto& badfield :
             std::vector<std::array<std::uint64_t, 3>>{{8, 8, 0},
                                                       {8, 8, UINT64_MAX},
                                                       {16, 4, 0},
                                                       {16, 4, UINT32_MAX},
                                                       {20, 8, UINT64_MAX}}) {
            auto bad = bytes;
            put(bad, static_cast<std::size_t>(badfield[0]), static_cast<std::size_t>(badfield[1]),
                badfield[2]);
            EXPECT_THROW(decode(bad), std::invalid_argument);
        }
    }
    for (const auto& badfield : std::vector<std::array<std::uint64_t, 3>>{{20, 8, 0},
                                                                          {28, 4, 1},
                                                                          {32, 4, 0},
                                                                          {32, 4, UINT32_MAX},
                                                                          {36, 1, 3},
                                                                          {37, 8, 0},
                                                                          {37, 8, UINT64_MAX},
                                                                          {45, 8, UINT64_MAX}}) {
        auto bytes = frame(update);
        put(bytes, static_cast<std::size_t>(badfield[0]), static_cast<std::size_t>(badfield[1]),
            badfield[2]);
        EXPECT_THROW(decode(bytes), std::invalid_argument);
    }
}
void snapshot(md_test::Model& model, std::uint64_t sequence = 1) {
    model.select_session(7, {});
    model.accept(SnapshotBegin{7, 1, 9, sequence, 1});
    model.accept(level);
    model.accept(SnapshotEnd{7, 1, 9, sequence, 1});
}
TEST(MarketDataContract, EmptyAndMultiLevelSnapshotsAreAtomic) {
    md_test::Model model;
    model.select_session(7, {});
    model.accept(SnapshotBegin{7, 1, 1, 0, 0});
    EXPECT_FALSE(model.synchronized);
    model.accept(SnapshotEnd{7, 1, 1, 0, 0});
    EXPECT_TRUE(model.synchronized);
    EXPECT_TRUE(model.book.empty());
    model.select_session(7, {});
    model.accept(SnapshotBegin{7, 1, 2, 3, 2});
    model.accept(SnapshotLevel{7, 1, 2, 0, Side::buy, 99, 4});
    model.accept(SnapshotLevel{7, 1, 2, 1, Side::sell, 100, 6});
    EXPECT_TRUE(model.book.empty());
    model.accept(SnapshotEnd{7, 1, 2, 3, 2});
    EXPECT_EQ(model.book.size(), 2U);
    EXPECT_EQ(model.sequence, 3U);
}
TEST(MarketDataContract, MultiLevelBatchDoesNotExposeIntermediateCrossedBook) {
    md_test::Model model;
    snapshot(model);
    model.accept(LevelUpdate{7, 1, 2, 0, 2, Side::buy, 101, 4});
    EXPECT_EQ(model.book.size(), 1U);
    EXPECT_EQ(model.sequence, 1U);
    model.accept(LevelUpdate{7, 1, 2, 1, 2, Side::sell, 100, 0});
    EXPECT_EQ(model.book.size(), 1U);
    EXPECT_EQ(model.book.begin()->first.side, Side::buy);
    EXPECT_EQ(model.sequence, 2U);
}
TEST(MarketDataContract, DuplicatesGapsAndIncompleteBatches) {
    md_test::Model model;
    snapshot(model);
    const LevelUpdate first{7, 1, 2, 0, 2, Side::buy, 99, 4};
    model.accept(first);
    model.accept(first);
    auto conflict = first;
    conflict.quantity = 5;
    EXPECT_THROW(model.accept(conflict), std::invalid_argument);
    EXPECT_FALSE(model.synchronized);
    EXPECT_EQ(model.book.begin()->second, 10U);
    snapshot(model);
    auto gap = update;
    gap.sequence = 3;
    EXPECT_THROW(model.accept(gap), std::invalid_argument);
    snapshot(model);
    model.accept(first);
    EXPECT_THROW(model.tick(md_test::Model::Time{} + 1s), std::invalid_argument);
    snapshot(model);
    model.accept(update);
    model.accept(update);
    EXPECT_EQ(model.book.begin()->second, 6U);
    auto stale = update;
    stale.sequence = 1;
    stale.quantity = 50;
    model.accept(stale);
    EXPECT_EQ(model.book.begin()->second, 6U);
    snapshot(model);
    auto missing = first;
    missing.update_index = 1;
    EXPECT_THROW(model.accept(missing), std::invalid_argument);
}
TEST(MarketDataContract, RejectsMalformedSnapshotsAndLimits) {
    for (int mode = 0; mode < 6; ++mode) {
        md_test::Model model;
        model.select_session(7, {});
        model.accept(begin);
        if (mode == 0) {
            EXPECT_THROW(model.accept(end), std::invalid_argument);
        }
        if (mode == 1) {
            auto l = level;
            l.snapshot_id = 10;
            EXPECT_THROW(model.accept(l), std::invalid_argument);
        }
        if (mode == 2) {
            auto l = level;
            l.level_index = 1;
            EXPECT_THROW(model.accept(l), std::invalid_argument);
        }
        if (mode == 3) {
            model.accept(level);
            auto e = end;
            e.sequence = 2;
            EXPECT_THROW(model.accept(e), std::invalid_argument);
        }
        if (mode == 4) {
            model.accept(level);
            EXPECT_THROW(model.accept(level), std::invalid_argument);
        }
        if (mode == 5) {
            EXPECT_THROW(model.tick(md_test::Model::Time{} + 1s), std::invalid_argument);
        }
        EXPECT_FALSE(model.synchronized);
    }
    md_test::Model limited(1);
    limited.select_session(7, {});
    EXPECT_THROW(limited.accept(SnapshotBegin{7, 1, 9, 0, 2}), std::invalid_argument);
    limited.select_session(7, {});
    limited.accept(update);
    EXPECT_THROW(limited.accept(update), std::invalid_argument);
}
TEST(MarketDataContract, SnapshotOverlapSessionResetAndExhaustion) {
    md_test::Model model;
    model.select_session(7, {});
    auto stale = update;
    stale.sequence = 1;
    model.accept(stale);
    model.accept(begin);
    model.accept(update);
    model.accept(level);
    model.accept(end);
    EXPECT_TRUE(model.synchronized);
    EXPECT_EQ(model.sequence, 2U);
    EXPECT_EQ(model.book.begin()->second, 6U);
    model.select_session(8, {});
    EXPECT_FALSE(model.synchronized);
    model.accept(update); // retired session cannot overwrite new session
    model.accept(SnapshotBegin{8, 1, 1, 0, 0});
    model.accept(SnapshotEnd{8, 1, 1, 0, 0});
    EXPECT_TRUE(model.synchronized);
    EXPECT_TRUE(model.book.empty());
    EXPECT_THROW(model.accept(LevelUpdate{9, 1, 1, 0, 1, Side::buy, 99, 1}), std::invalid_argument);
    md_test::Model exhausted;
    snapshot(exhausted, UINT64_MAX - 1);
    EXPECT_THROW(exhausted.accept(LevelUpdate{7, 1, UINT64_MAX, 0, 1, Side::buy, 99, 1}),
                 std::invalid_argument);
}
TEST(MarketDataContract, ReconstructsAggregatedMatchingScenario) {
    hft::OrderBook engine(1);
    std::vector<hft::OrderEvent> events;
    md_test::Model model;
    model.select_session(7, {});
    model.accept(SnapshotBegin{7, 1, 1, 0, 0});
    model.accept(SnapshotEnd{7, 1, 1, 0, 0});
    engine.submit({1, 101, 1, Side::sell, 100, 10}, events);
    model.accept(LevelUpdate{7, 1, 1, 0, 1, Side::sell, 100, 10});
    EXPECT_EQ(model.book.at({Side::sell, 100}), engine.level_quantity(Side::sell, 100));
    engine.submit({2, 201, 1, Side::buy, 100, 4}, events);
    model.accept(update);
    EXPECT_EQ(model.book.at({Side::sell, 100}), engine.level_quantity(Side::sell, 100));
    engine.cancel({1, 102, 101, 1}, events);
    model.accept(LevelUpdate{7, 1, 3, 0, 1, Side::sell, 100, 0});
    EXPECT_TRUE(model.book.empty());
    EXPECT_EQ(engine.live_order_count(), 0U);
}
TEST(MarketDataCodec, SnapshotRawBoundariesAndTypedTemplateChecks) {
    for (const auto& message : {Message{begin}, Message{end}}) {
        for (const auto& field : std::vector<std::array<std::uint64_t, 3>>{
                 {20, 8, 0}, {28, 8, UINT64_MAX}, {36, 4, UINT32_MAX}}) {
            auto bytes = frame(message);
            put(bytes, static_cast<std::size_t>(field[0]), static_cast<std::size_t>(field[1]),
                field[2]);
            EXPECT_THROW(decode(bytes), std::invalid_argument);
        }
    }
    for (const auto& field : std::vector<std::array<std::uint64_t, 3>>{{20, 8, 0},
                                                                       {28, 4, UINT32_MAX},
                                                                       {32, 1, 0},
                                                                       {32, 1, 255},
                                                                       {33, 8, 0},
                                                                       {33, 8, UINT64_MAX},
                                                                       {41, 8, 0},
                                                                       {41, 8, UINT64_MAX}}) {
        auto bytes = frame(level);
        put(bytes, static_cast<std::size_t>(field[0]), static_cast<std::size_t>(field[1]),
            field[2]);
        EXPECT_THROW(decode(bytes), std::invalid_argument);
    }
    auto bytes = encode(begin);
    EXPECT_THROW(decode_snapshot_end(bytes), std::invalid_argument);
    auto maximum = level;
    maximum.session_id = UINT64_MAX - 1;
    maximum.symbol_id = UINT32_MAX - 1;
    maximum.snapshot_id = UINT64_MAX - 1;
    maximum.level_index = UINT32_MAX - 1;
    maximum.quantity = UINT64_MAX - 1;
    maximum.price_ticks = INT64_MAX;
    auto maximum_bytes = encode(maximum);
    EXPECT_EQ(decode_snapshot_level(maximum_bytes), maximum);
}
TEST(MarketDataContract, RejectsConflictingBatchAndRecoveryWithoutReplacingLastGoodBook) {
    md_test::Model model;
    snapshot(model);
    const auto good = model.book;
    model.accept(LevelUpdate{7, 1, 2, 0, 2, Side::buy, 99, 2});
    EXPECT_THROW(model.accept(LevelUpdate{7, 1, 2, 1, 3, Side::sell, 100, 4}),
                 std::invalid_argument);
    EXPECT_EQ(model.book, good);
    snapshot(model);
    model.accept(LevelUpdate{7, 1, 2, 0, 2, Side::buy, 99, 2});
    EXPECT_THROW(model.accept(LevelUpdate{7, 1, 2, 1, 2, Side::buy, 99, 4}), std::invalid_argument);
    snapshot(model);
    EXPECT_THROW(model.accept(LevelUpdate{7, 1, 2, 0, 1, Side::buy, 100, 2}),
                 std::invalid_argument);
    EXPECT_EQ(model.book, good);
    model.select_session(7, {});
    model.accept(LevelUpdate{7, 1, 3, 0, 1, Side::sell, 100, 3});
    model.accept(begin);
    model.accept(level);
    EXPECT_THROW(model.accept(end), std::invalid_argument);
    EXPECT_EQ(model.book, good);
    EXPECT_FALSE(model.synchronized);
    model.select_session(7, {});
    model.accept(begin);
    EXPECT_THROW(model.accept(begin), std::invalid_argument);
    model.select_session(7, {});
    model.accept(begin);
    auto other_symbol = level;
    other_symbol.symbol_id = 2;
    EXPECT_THROW(model.accept(other_symbol), std::invalid_argument);
}
TEST(MarketDataContract, SnapshotCanonicalOrderAndBookResourceLimit) {
    md_test::Model model;
    model.select_session(7, {});
    model.accept(SnapshotBegin{7, 1, 1, 0, 2});
    model.accept(SnapshotLevel{7, 1, 1, 0, Side::sell, 100, 4});
    EXPECT_THROW(model.accept(SnapshotLevel{7, 1, 1, 1, Side::buy, 99, 2}), std::invalid_argument);
    md_test::Model limited(1);
    snapshot(limited);
    EXPECT_THROW(limited.accept(LevelUpdate{7, 1, 2, 0, 1, Side::buy, 99, 4}),
                 std::invalid_argument);
    snapshot(limited);
    EXPECT_THROW(limited.accept(LevelUpdate{7, 1, 2, 0, 2, Side::buy, 99, 4}),
                 std::invalid_argument);
    md_test::Model reset;
    snapshot(reset, UINT64_MAX - 1);
    reset.select_session(8, {});
    reset.accept(SnapshotBegin{8, 1, 1, 0, 0});
    reset.accept(SnapshotEnd{8, 1, 1, 0, 0});
    reset.accept(LevelUpdate{8, 1, 1, 0, 1, Side::buy, 99, 4});
    EXPECT_EQ(reset.sequence, 1U);
    EXPECT_TRUE(reset.synchronized);
}
} // namespace
