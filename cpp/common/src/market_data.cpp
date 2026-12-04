#include "hft/market_data.hpp"
#include <hft_market_data_sbe/LevelUpdate.h>
#include <hft_market_data_sbe/MessageHeader.h>
#include <hft_market_data_sbe/SnapshotBegin.h>
#include <hft_market_data_sbe/SnapshotEnd.h>
#include <hft_market_data_sbe/SnapshotLevel.h>

#include <limits>
#include <stdexcept>

namespace hft::md {
namespace {
namespace wire = hft::market_data::sbe;
static_assert(wire::LevelUpdate::sbeSchemaId() == schema_id);
static_assert(wire::LevelUpdate::sbeSchemaVersion() == schema_version);
static_assert(header_size + wire::LevelUpdate::sbeBlockLength() == LevelUpdateFrame{}.size());
static_assert(header_size + wire::SnapshotBegin::sbeBlockLength() == SnapshotBeginFrame{}.size());
static_assert(header_size + wire::SnapshotLevel::sbeBlockLength() == SnapshotLevelFrame{}.size());
static_assert(header_size + wire::SnapshotEnd::sbeBlockLength() == SnapshotEndFrame{}.size());
template <typename T> void integer(T value, bool zero, const char* field) {
    if ((!zero && value == 0) || value > std::numeric_limits<T>::max() - 1)
        throw std::invalid_argument(field);
}
void price(std::int64_t value) {
    if (value <= 0)
        throw std::invalid_argument("priceTicks");
}
void side(hft::Side value) {
    if (value != hft::Side::buy && value != hft::Side::sell)
        throw std::invalid_argument("side");
}
void validate(const LevelUpdate& v) {
    integer(v.session_id, false, "sessionId");
    integer(v.symbol_id, false, "symbolId");
    integer(v.sequence, false, "sequence");
    integer(v.update_index, true, "updateIndex");
    integer(v.update_count, false, "updateCount");
    side(v.side);
    price(v.price_ticks);
    integer(v.quantity, true, "quantity");
    if (v.update_index >= v.update_count)
        throw std::invalid_argument("updateIndex >= updateCount");
}
void validate(const SnapshotBegin& v) {
    integer(v.session_id, false, "sessionId");
    integer(v.symbol_id, false, "symbolId");
    integer(v.snapshot_id, false, "snapshotId");
    integer(v.sequence, true, "sequence");
    integer(v.level_count, true, "levelCount");
}
void validate(const SnapshotLevel& v) {
    integer(v.session_id, false, "sessionId");
    integer(v.symbol_id, false, "symbolId");
    integer(v.snapshot_id, false, "snapshotId");
    integer(v.level_index, true, "levelIndex");
    side(v.side);
    price(v.price_ticks);
    integer(v.quantity, false, "quantity");
}
void validate(const SnapshotEnd& v) {
    integer(v.session_id, false, "sessionId");
    integer(v.symbol_id, false, "symbolId");
    integer(v.snapshot_id, false, "snapshotId");
    integer(v.sequence, true, "sequence");
    integer(v.level_count, true, "levelCount");
}
template <typename Wire> Wire wrap(std::span<char> bytes) {
    if (bytes.size() < header_size)
        throw std::invalid_argument("short market-data header");
    wire::MessageHeader header(bytes.data(), 0, bytes.size(), 0);
    const auto block = header.blockLength();
    const auto version = header.version();
    if (header.schemaId() != schema_id || header.templateId() != Wire::sbeTemplateId() ||
        version < 1 ||
        (version <= schema_version ? block != Wire::sbeBlockLength()
                                   : block < Wire::sbeBlockLength()) ||
        bytes.size() != header_size + block)
        throw std::invalid_argument("invalid market-data schema/template/version/length");
    Wire message;
    message.wrapForDecode(bytes.data(), header_size, block, version, bytes.size());
    return message;
}
} // namespace
LevelUpdateFrame encode(const LevelUpdate& value) {
    validate(value);
    LevelUpdateFrame bytes{};
    wire::MessageHeader header(bytes.data(), 0, bytes.size(), 0);
    header.blockLength(wire::LevelUpdate::sbeBlockLength())
        .templateId(wire::LevelUpdate::sbeTemplateId())
        .schemaId(schema_id)
        .version(schema_version);
    wire::LevelUpdate message;
    message.wrapForEncode(bytes.data(), header_size, bytes.size());
    message.sessionId(value.session_id);
    message.symbolId(value.symbol_id);
    message.sequence(value.sequence);
    message.updateIndex(value.update_index);
    message.updateCount(value.update_count);
    message.side(static_cast<wire::Side::Value>(value.side));
    message.priceTicks(value.price_ticks);
    message.quantity(value.quantity);
    return bytes;
}
LevelUpdate decode_level_update(std::span<char> bytes) {
    auto message = wrap<wire::LevelUpdate>(bytes);
    LevelUpdate value{message.sessionId(),   message.symbolId(),
                      message.sequence(),    message.updateIndex(),
                      message.updateCount(), static_cast<hft::Side>(message.sideRaw()),
                      message.priceTicks(),  message.quantity()};
    validate(value);
    return value;
}
SnapshotBeginFrame encode(const SnapshotBegin& value) {
    validate(value);
    SnapshotBeginFrame bytes{};
    wire::MessageHeader header(bytes.data(), 0, bytes.size(), 0);
    header.blockLength(wire::SnapshotBegin::sbeBlockLength())
        .templateId(wire::SnapshotBegin::sbeTemplateId())
        .schemaId(schema_id)
        .version(schema_version);
    wire::SnapshotBegin message;
    message.wrapForEncode(bytes.data(), header_size, bytes.size());
    message.sessionId(value.session_id);
    message.symbolId(value.symbol_id);
    message.snapshotId(value.snapshot_id);
    message.sequence(value.sequence);
    message.levelCount(value.level_count);
    return bytes;
}
SnapshotBegin decode_snapshot_begin(std::span<char> bytes) {
    auto message = wrap<wire::SnapshotBegin>(bytes);
    SnapshotBegin value{message.sessionId(), message.symbolId(), message.snapshotId(),
                        message.sequence(), message.levelCount()};
    validate(value);
    return value;
}
SnapshotLevelFrame encode(const SnapshotLevel& value) {
    validate(value);
    SnapshotLevelFrame bytes{};
    wire::MessageHeader header(bytes.data(), 0, bytes.size(), 0);
    header.blockLength(wire::SnapshotLevel::sbeBlockLength())
        .templateId(wire::SnapshotLevel::sbeTemplateId())
        .schemaId(schema_id)
        .version(schema_version);
    wire::SnapshotLevel message;
    message.wrapForEncode(bytes.data(), header_size, bytes.size());
    message.sessionId(value.session_id);
    message.symbolId(value.symbol_id);
    message.snapshotId(value.snapshot_id);
    message.levelIndex(value.level_index);
    message.side(static_cast<wire::Side::Value>(value.side));
    message.priceTicks(value.price_ticks);
    message.quantity(value.quantity);
    return bytes;
}
SnapshotLevel decode_snapshot_level(std::span<char> bytes) {
    auto message = wrap<wire::SnapshotLevel>(bytes);
    SnapshotLevel value{message.sessionId(),
                        message.symbolId(),
                        message.snapshotId(),
                        message.levelIndex(),
                        static_cast<hft::Side>(message.sideRaw()),
                        message.priceTicks(),
                        message.quantity()};
    validate(value);
    return value;
}
SnapshotEndFrame encode(const SnapshotEnd& value) {
    validate(value);
    SnapshotEndFrame bytes{};
    wire::MessageHeader header(bytes.data(), 0, bytes.size(), 0);
    header.blockLength(wire::SnapshotEnd::sbeBlockLength())
        .templateId(wire::SnapshotEnd::sbeTemplateId())
        .schemaId(schema_id)
        .version(schema_version);
    wire::SnapshotEnd message;
    message.wrapForEncode(bytes.data(), header_size, bytes.size());
    message.sessionId(value.session_id);
    message.symbolId(value.symbol_id);
    message.snapshotId(value.snapshot_id);
    message.sequence(value.sequence);
    message.levelCount(value.level_count);
    return bytes;
}
SnapshotEnd decode_snapshot_end(std::span<char> bytes) {
    auto message = wrap<wire::SnapshotEnd>(bytes);
    SnapshotEnd value{message.sessionId(), message.symbolId(), message.snapshotId(),
                      message.sequence(), message.levelCount()};
    validate(value);
    return value;
}
Message decode(std::span<char> bytes) {
    if (bytes.size() < header_size)
        throw std::invalid_argument("short market-data header");
    wire::MessageHeader header(bytes.data(), 0, bytes.size(), 0);
    switch (header.templateId()) {
    case 1: return decode_level_update(bytes);
    case 2: return decode_snapshot_begin(bytes);
    case 3: return decode_snapshot_level(bytes);
    case 4: return decode_snapshot_end(bytes);
    default: throw std::invalid_argument("unknown market-data template");
    }
}
} // namespace hft::md
