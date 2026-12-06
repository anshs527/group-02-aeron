#pragma once
#include "hft/protocol.hpp"
#include <array>
#include <span>
#include <variant>

namespace hft::md {
struct PublisherLimits {
    std::size_t orders = 65536;
    std::size_t levels = 4096;
    std::size_t updates = 8192;
};

inline constexpr std::uint16_t schema_id = 422;
inline constexpr std::uint16_t schema_version = 1;
struct LevelUpdate {
    std::uint64_t session_id;
    std::uint32_t symbol_id;
    std::uint64_t sequence;
    std::uint32_t update_index;
    std::uint32_t update_count;
    hft::Side side;
    std::int64_t price_ticks;
    std::uint64_t quantity;
    bool operator==(const LevelUpdate&) const = default;
};
using LevelUpdateFrame = std::array<char, 53>;
LevelUpdateFrame encode(const LevelUpdate& value);
LevelUpdate decode_level_update(std::span<char> bytes);
struct SnapshotBegin {
    std::uint64_t session_id;
    std::uint32_t symbol_id;
    std::uint64_t snapshot_id;
    std::uint64_t sequence;
    std::uint32_t level_count;
    bool operator==(const SnapshotBegin&) const = default;
};
using SnapshotBeginFrame = std::array<char, 40>;
SnapshotBeginFrame encode(const SnapshotBegin& value);
SnapshotBegin decode_snapshot_begin(std::span<char> bytes);
struct SnapshotLevel {
    std::uint64_t session_id;
    std::uint32_t symbol_id;
    std::uint64_t snapshot_id;
    std::uint32_t level_index;
    hft::Side side;
    std::int64_t price_ticks;
    std::uint64_t quantity;
    bool operator==(const SnapshotLevel&) const = default;
};
using SnapshotLevelFrame = std::array<char, 49>;
SnapshotLevelFrame encode(const SnapshotLevel& value);
SnapshotLevel decode_snapshot_level(std::span<char> bytes);
struct SnapshotEnd {
    std::uint64_t session_id;
    std::uint32_t symbol_id;
    std::uint64_t snapshot_id;
    std::uint64_t sequence;
    std::uint32_t level_count;
    bool operator==(const SnapshotEnd&) const = default;
};
using SnapshotEndFrame = std::array<char, 40>;
SnapshotEndFrame encode(const SnapshotEnd& value);
SnapshotEnd decode_snapshot_end(std::span<char> bytes);
using Message = std::variant<LevelUpdate, SnapshotBegin, SnapshotLevel, SnapshotEnd>;
Message decode(std::span<char> bytes);
} // namespace hft::md
