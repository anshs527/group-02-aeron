#include "hft/gateway.hpp"

#include <hft_sbe/CancelOrder.h>
#include <hft_sbe/MessageHeader.h>
#include <hft_sbe/NewOrder.h>
#include <hft_sbe/ReplaceOrder.h>

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace hft {
namespace {
// protocol.md section 5.1: all three command templates carry clientOrderId at body
// offset 4 in every accepted version, so a frame of at least 20 bytes has it.
static_assert(sbe::NewOrder::clientOrderIdEncodingOffset() == 4);
static_assert(sbe::CancelOrder::clientOrderIdEncodingOffset() == 4);
static_assert(sbe::ReplaceOrder::clientOrderIdEncodingOffset() == 4);
static_assert(sbe::ReplaceOrder::sbeTemplateId() ==
              static_cast<std::uint16_t>(TemplateId::replace_order));
static_assert(sbe::NewOrder::sbeTemplateId() == static_cast<std::uint16_t>(TemplateId::new_order));
static_assert(sbe::CancelOrder::sbeTemplateId() ==
              static_cast<std::uint16_t>(TemplateId::cancel_order));
constexpr std::size_t client_order_id_offset =
    header_size + sbe::NewOrder::clientOrderIdEncodingOffset();
constexpr std::size_t min_correlatable_size = client_order_id_offset + sizeof(std::uint64_t);
static_assert(min_correlatable_size == 20);

bool valid_id32(std::uint32_t value) {
    return value != 0 && value != std::numeric_limits<std::uint32_t>::max();
}
bool valid_id64(std::uint64_t value) {
    return value != 0 && value != std::numeric_limits<std::uint64_t>::max();
}
std::uint64_t read_u64(std::span<const char> bytes, std::size_t offset) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < sizeof(std::uint64_t); ++i) {
        value |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[offset + i]))
                 << (8U * i);
    }
    return value;
}

enum class Framing : std::uint8_t { ok, unsupported_version, malformed };

// Same version and length rules as the protocol adapter (protocol.md section 10),
// reported as a reason instead of an exception.
template <typename Message>
Framing check_framing(std::size_t size, std::uint16_t version, std::uint16_t block,
                      std::uint16_t min_version) {
    if (version < min_version) {
        return Framing::unsupported_version;
    }
    const bool newer = version > Message::sbeSchemaVersion();
    if (newer ? block < Message::sbeBlockLength() : block != Message::sbeBlockLength()) {
        return Framing::malformed;
    }
    if (size != header_size + block) {
        return Framing::malformed;
    }
    return Framing::ok;
}
std::optional<RejectReason> framing_reason(Framing framing) {
    switch (framing) {
    case Framing::ok: return std::nullopt;
    case Framing::unsupported_version: return RejectReason::unsupported_version;
    case Framing::malformed: return RejectReason::malformed_message;
    }
    return RejectReason::malformed_message;
}
} // namespace

GatewaySession::GatewaySession(std::optional<std::uint32_t> bound_client_id,
                               std::span<const std::uint32_t> symbols, CommandSink& engine)
    : bound_client_id_(bound_client_id), symbols_(symbols.begin(), symbols.end()), engine_(engine) {
    if (bound_client_id_ && !valid_id32(*bound_client_id_)) {
        throw std::invalid_argument("invalid bound client id");
    }
    if (symbols_.empty() || !std::all_of(symbols_.begin(), symbols_.end(), valid_id32)) {
        throw std::invalid_argument("symbol catalog must hold valid symbol ids");
    }
}

GatewayResult GatewaySession::on_frame(std::span<char> frame) {
    if (closed_) {
        ++frames_after_close_;
        return {GatewayAction::session_closed, std::nullopt};
    }
    // D-27: an unbound session has no clientId to put in OrderRejected.
    if (!bound_client_id_ || frame.size() < header_size) {
        return close();
    }
    sbe::MessageHeader header(frame.data(), 0, frame.size(), schema_version);
    const std::uint16_t template_id = header.templateId();
    const bool new_order = template_id == sbe::NewOrder::sbeTemplateId();
    const bool cancel_order = template_id == sbe::CancelOrder::sbeTemplateId();
    const bool replace_order = template_id == sbe::ReplaceOrder::sbeTemplateId();
    // D-26: without a valid command template and clientOrderId, no reject can be sent.
    if (header.schemaId() != schema_id || !(new_order || cancel_order || replace_order) ||
        frame.size() < min_correlatable_size) {
        return close();
    }
    const std::uint64_t client_order_id = read_u64(frame, client_order_id_offset);
    if (!valid_id64(client_order_id)) {
        return close();
    }
    if (new_order) {
        return on_new_order(frame, header.version(), header.blockLength(), client_order_id);
    }
    if (replace_order) {
        return on_replace_order(frame, header.version(), header.blockLength(), client_order_id);
    }
    return on_cancel_order(frame, header.version(), header.blockLength(), client_order_id);
}

GatewayResult GatewaySession::on_new_order(std::span<char> frame, std::uint16_t version,
                                           std::uint16_t block, std::uint64_t client_order_id) {
    const auto type = RequestType::new_order;
    if (const auto reason = framing_reason(
            check_framing<sbe::NewOrder>(frame.size(), version, block, new_order_min_version))) {
        return reject(client_order_id, std::nullopt, type, *reason);
    }
    sbe::NewOrder message;
    message.wrapForDecode(frame.data(), header_size, block, version, frame.size());
    const std::uint32_t symbol_id = message.symbolId();
    if (message.clientId() != *bound_client_id_) {
        return reject(client_order_id, symbol_id, type, RejectReason::unknown_client);
    }
    if (!known_symbol(symbol_id)) {
        return reject(client_order_id, symbol_id, type, RejectReason::unknown_symbol);
    }
    const std::uint8_t side = message.sideRaw();
    if (side != static_cast<std::uint8_t>(Side::buy) &&
        side != static_cast<std::uint8_t>(Side::sell)) {
        return reject(client_order_id, symbol_id, type, RejectReason::invalid_side);
    }
    const std::int64_t price_ticks = message.priceTicks();
    if (price_ticks <= 0) {
        return reject(client_order_id, symbol_id, type, RejectReason::invalid_price);
    }
    const std::uint64_t quantity = message.quantity();
    if (!valid_id64(quantity)) {
        return reject(client_order_id, symbol_id, type, RejectReason::invalid_quantity);
    }
    engine_.submit(NewOrder{*bound_client_id_, client_order_id, symbol_id, static_cast<Side>(side),
                            price_ticks, quantity});
    return {GatewayAction::forwarded, std::nullopt};
}

GatewayResult GatewaySession::on_cancel_order(std::span<char> frame, std::uint16_t version,
                                              std::uint16_t block, std::uint64_t client_order_id) {
    const auto type = RequestType::cancel_order;
    if (const auto reason = framing_reason(check_framing<sbe::CancelOrder>(
            frame.size(), version, block, order_message_min_version))) {
        return reject(client_order_id, std::nullopt, type, *reason);
    }
    sbe::CancelOrder message;
    message.wrapForDecode(frame.data(), header_size, block, version, frame.size());
    const std::uint32_t symbol_id = message.symbolId();
    if (message.clientId() != *bound_client_id_) {
        return reject(client_order_id, symbol_id, type, RejectReason::unknown_client);
    }
    if (!known_symbol(symbol_id)) {
        return reject(client_order_id, symbol_id, type, RejectReason::unknown_symbol);
    }
    // No reason code names an invalid cancel target ID, and UnknownOrder belongs
    // to the engine (protocol.md section 7), so the gateway uses its catch-all.
    const std::uint64_t orig_client_order_id = message.origClientOrderId();
    if (!valid_id64(orig_client_order_id)) {
        return reject(client_order_id, symbol_id, type, RejectReason::malformed_message);
    }
    engine_.cancel(
        CancelOrder{*bound_client_id_, client_order_id, orig_client_order_id, symbol_id});
    return {GatewayAction::forwarded, std::nullopt};
}

// protocol.md D-40: framing, client, symbol, target, price, then quantity.
GatewayResult GatewaySession::on_replace_order(std::span<char> frame, std::uint16_t version,
                                               std::uint16_t block, std::uint64_t client_order_id) {
    const auto type = RequestType::replace_order;
    if (const auto reason = framing_reason(
            check_framing<sbe::ReplaceOrder>(frame.size(), version, block, replace_min_version))) {
        return reject(client_order_id, std::nullopt, type, *reason);
    }
    sbe::ReplaceOrder message;
    message.wrapForDecode(frame.data(), header_size, block, version, frame.size());
    const std::uint32_t symbol_id = message.symbolId();
    if (message.clientId() != *bound_client_id_) {
        return reject(client_order_id, symbol_id, type, RejectReason::unknown_client);
    }
    if (!known_symbol(symbol_id)) {
        return reject(client_order_id, symbol_id, type, RejectReason::unknown_symbol);
    }
    const std::uint64_t orig_client_order_id = message.origClientOrderId();
    if (!valid_id64(orig_client_order_id)) {
        return reject(client_order_id, symbol_id, type, RejectReason::malformed_message);
    }
    const std::int64_t price_ticks = message.priceTicks();
    if (price_ticks <= 0) {
        return reject(client_order_id, symbol_id, type, RejectReason::invalid_price);
    }
    const std::uint64_t quantity = message.quantity();
    if (!valid_id64(quantity)) {
        return reject(client_order_id, symbol_id, type, RejectReason::invalid_quantity);
    }
    engine_.replace(ReplaceOrder{*bound_client_id_, client_order_id, orig_client_order_id,
                                 symbol_id, price_ticks, quantity});
    return {GatewayAction::forwarded, std::nullopt};
}

GatewayResult GatewaySession::close() {
    ++uncorrelatable_frames_;
    closed_ = true;
    return {GatewayAction::session_closed, std::nullopt};
}

GatewayResult GatewaySession::reject(std::uint64_t client_order_id,
                                     std::optional<std::uint32_t> symbol_id, RequestType type,
                                     RejectReason reason) const {
    // D-5: the reject carries the bound clientId, never the received value.
    // protocol.md 4.4: symbolId is echoed, or null when it is itself out of range.
    if (symbol_id && !valid_id32(*symbol_id)) {
        symbol_id.reset();
    }
    return {GatewayAction::rejected,
            OrderRejected{*bound_client_id_, client_order_id, symbol_id, type, reason}};
}

bool GatewaySession::known_symbol(std::uint32_t symbol_id) const {
    return std::find(symbols_.begin(), symbols_.end(), symbol_id) != symbols_.end();
}
} // namespace hft
