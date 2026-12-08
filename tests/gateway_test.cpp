#include "hft/gateway.hpp"

#include <hft_sbe/CancelOrder.h>
#include <hft_sbe/MessageHeader.h>
#include <hft_sbe/NewOrder.h>
#include <hft_sbe/ReplaceOrder.h>

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using hft::GatewayAction;
using hft::RejectReason;
using hft::RequestType;
using Bytes = std::vector<char>;

constexpr auto u32_max = std::numeric_limits<std::uint32_t>::max();
constexpr auto u64_max = std::numeric_limits<std::uint64_t>::max();
constexpr auto i64_max = std::numeric_limits<std::int64_t>::max();
constexpr auto i64_min = std::numeric_limits<std::int64_t>::min();
constexpr std::uint32_t client = 7;
constexpr std::uint32_t symbol = 1;
constexpr std::array<std::uint32_t, 1> catalog{symbol};

struct RecordingSink final : hft::CommandSink {
    std::vector<hft::NewOrder> orders;
    std::vector<hft::CancelOrder> cancels;
    std::vector<hft::ReplaceOrder> replaces;
    void submit(const hft::NewOrder& order) override { orders.push_back(order); }
    void cancel(const hft::CancelOrder& request) override { cancels.push_back(request); }
    void replace(const hft::ReplaceOrder& request) override { replaces.push_back(request); }
    bool empty() const { return orders.empty() && cancels.empty() && replaces.empty(); }
};

void put_le(Bytes& bytes, std::size_t offset, std::size_t width, std::uint64_t value) {
    for (std::size_t i = 0; i < width; ++i) {
        bytes[offset + i] =
            static_cast<char>(static_cast<unsigned char>((value >> (8 * i)) & 0xffU));
    }
}
void set_block_length(Bytes& bytes, std::uint64_t value) { put_le(bytes, 0, 2, value); }
void set_template(Bytes& bytes, std::uint64_t value) { put_le(bytes, 2, 2, value); }
void set_schema(Bytes& bytes, std::uint64_t value) { put_le(bytes, 4, 2, value); }
void set_version(Bytes& bytes, std::uint64_t value) { put_le(bytes, 6, 2, value); }

namespace order_field {
constexpr std::size_t client_id = hft::header_size + hft::sbe::NewOrder::clientIdEncodingOffset();
constexpr std::size_t client_order_id =
    hft::header_size + hft::sbe::NewOrder::clientOrderIdEncodingOffset();
constexpr std::size_t symbol_id = hft::header_size + hft::sbe::NewOrder::symbolIdEncodingOffset();
constexpr std::size_t side = hft::header_size + hft::sbe::NewOrder::sideEncodingOffset();
constexpr std::size_t price = hft::header_size + hft::sbe::NewOrder::priceTicksEncodingOffset();
constexpr std::size_t quantity = hft::header_size + hft::sbe::NewOrder::quantityEncodingOffset();
} // namespace order_field
namespace cancel_field {
constexpr std::size_t client_id =
    hft::header_size + hft::sbe::CancelOrder::clientIdEncodingOffset();
constexpr std::size_t client_order_id =
    hft::header_size + hft::sbe::CancelOrder::clientOrderIdEncodingOffset();
constexpr std::size_t orig_client_order_id =
    hft::header_size + hft::sbe::CancelOrder::origClientOrderIdEncodingOffset();
constexpr std::size_t symbol_id =
    hft::header_size + hft::sbe::CancelOrder::symbolIdEncodingOffset();
} // namespace cancel_field
namespace replace_field {
constexpr std::size_t client_id =
    hft::header_size + hft::sbe::ReplaceOrder::clientIdEncodingOffset();
constexpr std::size_t client_order_id =
    hft::header_size + hft::sbe::ReplaceOrder::clientOrderIdEncodingOffset();
constexpr std::size_t orig_client_order_id =
    hft::header_size + hft::sbe::ReplaceOrder::origClientOrderIdEncodingOffset();
constexpr std::size_t symbol_id =
    hft::header_size + hft::sbe::ReplaceOrder::symbolIdEncodingOffset();
constexpr std::size_t price = hft::header_size + hft::sbe::ReplaceOrder::priceTicksEncodingOffset();
constexpr std::size_t quantity =
    hft::header_size + hft::sbe::ReplaceOrder::quantityEncodingOffset();
} // namespace replace_field

hft::NewOrder valid_order() { return {client, 100, symbol, hft::Side::buy, 250, 10}; }
hft::CancelOrder valid_cancel() { return {client, 200, 100, symbol}; }
hft::ReplaceOrder valid_replace() { return {client, 300, 100, symbol, 251, 10}; }
Bytes order_frame(const hft::NewOrder& order = valid_order()) {
    const auto frame = hft::encode_order(order);
    return {frame.begin(), frame.end()};
}
Bytes cancel_frame(const hft::CancelOrder& cancel = valid_cancel()) {
    const auto frame = hft::encode_cancel_order(cancel);
    return {frame.begin(), frame.end()};
}
Bytes replace_frame(const hft::ReplaceOrder& replace = valid_replace()) {
    const auto frame = hft::encode_replace_order(replace);
    return {frame.begin(), frame.end()};
}

TEST(Gateway, ForwardsValidNewOrdersUnchanged) {
    const std::vector<hft::NewOrder> orders{
        valid_order(),
        {client, 101, symbol, hft::Side::sell, 1, 1},
        {client, u64_max - 1, symbol, hft::Side::buy, i64_max, u64_max - 1},
    };
    RecordingSink sink;
    hft::GatewaySession session(client, catalog, sink);
    for (const auto& order : orders) {
        auto frame = order_frame(order);
        EXPECT_EQ(session.on_frame(frame), (hft::GatewayResult{GatewayAction::forwarded, {}}));
        EXPECT_EQ(hft::decode_order(frame), order);
    }
    EXPECT_EQ(sink.orders, orders);
    EXPECT_TRUE(sink.cancels.empty());
    EXPECT_FALSE(session.closed());
}

TEST(Gateway, ForwardsValidCancelUnchanged) {
    RecordingSink sink;
    hft::GatewaySession session(client, catalog, sink);
    auto frame = cancel_frame();
    EXPECT_EQ(session.on_frame(frame), (hft::GatewayResult{GatewayAction::forwarded, {}}));
    ASSERT_EQ(sink.cancels.size(), 1U);
    EXPECT_EQ(sink.cancels.front(), valid_cancel());
    EXPECT_TRUE(sink.orders.empty());
}

TEST(Gateway, ForwardsValidReplaceUnchanged) {
    const std::vector<hft::ReplaceOrder> replaces{
        valid_replace(),
        {client, 1, 1, symbol, 1, 1},
        {client, u64_max - 1, u64_max - 1, symbol, i64_max, u64_max - 1},
    };
    RecordingSink sink;
    hft::GatewaySession session(client, catalog, sink);
    for (const auto& replace : replaces) {
        auto frame = replace_frame(replace);
        EXPECT_EQ(session.on_frame(frame), (hft::GatewayResult{GatewayAction::forwarded, {}}));
        EXPECT_EQ(hft::decode_replace_order(frame), replace);
    }
    EXPECT_EQ(sink.replaces, replaces);
    EXPECT_TRUE(sink.orders.empty());
    EXPECT_TRUE(sink.cancels.empty());
    EXPECT_FALSE(session.closed());
}

TEST(Gateway, ReplaceNeedsVersionTwoAndAcceptsNewer) {
    RecordingSink sink;
    hft::GatewaySession session(client, catalog, sink);
    for (const std::uint16_t version : {std::uint16_t{0}, std::uint16_t{1}}) {
        auto old_frame = replace_frame();
        set_version(old_frame, version);
        const auto result = session.on_frame(old_frame);
        EXPECT_EQ(result.action, GatewayAction::rejected);
        ASSERT_TRUE(result.reject);
        EXPECT_EQ(*result.reject, (hft::OrderRejected{client, valid_replace().client_order_id,
                                                      std::nullopt, RequestType::replace_order,
                                                      RejectReason::unsupported_version}));
    }
    EXPECT_TRUE(sink.empty());
    // D-22: a newer sender may append fields; the gateway reads only known ones.
    auto newer = replace_frame();
    newer.resize(newer.size() + 4, '\x5a');
    set_version(newer, hft::schema_version + 1U);
    set_block_length(newer, hft::sbe::ReplaceOrder::sbeBlockLength() + 4U);
    EXPECT_EQ(session.on_frame(newer).action, GatewayAction::forwarded);
    EXPECT_EQ(sink.replaces, std::vector<hft::ReplaceOrder>{valid_replace()});
    EXPECT_FALSE(session.closed());
}

TEST(Gateway, AcceptsEveryCatalogSymbol) {
    const std::array<std::uint32_t, 2> symbols{1, 5};
    RecordingSink sink;
    hft::GatewaySession session(client, symbols, sink);
    auto order = valid_order();
    order.symbol_id = 5;
    auto frame = order_frame(order);
    EXPECT_EQ(session.on_frame(frame).action, GatewayAction::forwarded);
    ASSERT_EQ(sink.orders.size(), 1U);
    EXPECT_EQ(sink.orders.front().symbol_id, 5U);
}

TEST(Gateway, AcceptsVersionZeroAndNewerNewOrders) {
    RecordingSink sink;
    hft::GatewaySession session(client, catalog, sink);

    auto old_frame = order_frame();
    set_version(old_frame, 0);
    EXPECT_EQ(session.on_frame(old_frame).action, GatewayAction::forwarded);

    // D-22: a newer sender may append fields; the gateway reads only known ones.
    auto newer = order_frame();
    newer.resize(newer.size() + 4, '\x5a');
    set_version(newer, hft::schema_version + 1U);
    set_block_length(newer, hft::sbe::NewOrder::sbeBlockLength() + 4U);
    EXPECT_EQ(session.on_frame(newer).action, GatewayAction::forwarded);

    EXPECT_EQ(sink.orders, (std::vector<hft::NewOrder>{valid_order(), valid_order()}));
}

struct RejectCase {
    std::string name;
    bool cancel;
    std::function<void(Bytes&)> mutate;
    RejectReason reason;
    std::optional<std::uint32_t> echoed_symbol;
};

TEST(Gateway, RejectsInvalidCommandsWithTheirReasonAndNeverForwards) {
    using R = RejectReason;
    const auto field = [](std::size_t offset, std::size_t width, std::uint64_t value) {
        return [=](Bytes& bytes) { put_le(bytes, offset, width, value); };
    };
    const auto signed_price = [](std::int64_t value) { return static_cast<std::uint64_t>(value); };
    const std::vector<RejectCase> cases{
        {"client zero", false, field(order_field::client_id, 4, 0), R::unknown_client, symbol},
        {"client null", false, field(order_field::client_id, 4, u32_max), R::unknown_client,
         symbol},
        {"other client", false, field(order_field::client_id, 4, client + 1), R::unknown_client,
         symbol},
        {"symbol zero", false, field(order_field::symbol_id, 4, 0), R::unknown_symbol,
         std::nullopt},
        {"symbol null", false, field(order_field::symbol_id, 4, u32_max), R::unknown_symbol,
         std::nullopt},
        {"symbol not in catalog", false, field(order_field::symbol_id, 4, 2), R::unknown_symbol, 2},
        {"side zero", false, field(order_field::side, 1, 0), R::invalid_side, symbol},
        {"side three", false, field(order_field::side, 1, 3), R::invalid_side, symbol},
        {"side null", false, field(order_field::side, 1, 255), R::invalid_side, symbol},
        {"price zero", false, field(order_field::price, 8, 0), R::invalid_price, symbol},
        {"price negative", false, field(order_field::price, 8, signed_price(-1)), R::invalid_price,
         symbol},
        {"price null", false, field(order_field::price, 8, signed_price(i64_min)), R::invalid_price,
         symbol},
        {"quantity zero", false, field(order_field::quantity, 8, 0), R::invalid_quantity, symbol},
        {"quantity null", false, field(order_field::quantity, 8, u64_max), R::invalid_quantity,
         symbol},
        {"block length disagrees", false,
         [](Bytes& b) { set_block_length(b, hft::sbe::NewOrder::sbeBlockLength() - 1U); },
         R::malformed_message, std::nullopt},
        {"truncated body", false, [](Bytes& b) { b.pop_back(); }, R::malformed_message,
         std::nullopt},
        {"shortest correlatable frame", false, [](Bytes& b) { b.resize(20); }, R::malformed_message,
         std::nullopt},
        {"trailing byte", false, [](Bytes& b) { b.push_back('\0'); }, R::malformed_message,
         std::nullopt},
        {"newer version with short block", false,
         [](Bytes& b) {
             set_version(b, hft::schema_version + 1U);
             set_block_length(b, hft::sbe::NewOrder::sbeBlockLength() - 1U);
             b.pop_back();
         },
         R::malformed_message, std::nullopt},
        {"newer version, length disagrees", false,
         [](Bytes& b) {
             set_version(b, hft::schema_version + 1U);
             b.push_back('\0');
         },
         R::malformed_message, std::nullopt},
        {"priority: client before price", false,
         [](Bytes& b) {
             put_le(b, order_field::client_id, 4, client + 1);
             put_le(b, order_field::price, 8, 0);
         },
         R::unknown_client, symbol},
        {"priority: symbol before side", false,
         [](Bytes& b) {
             put_le(b, order_field::symbol_id, 4, 2);
             put_le(b, order_field::side, 1, 3);
         },
         R::unknown_symbol, 2},
        {"priority: side before price and quantity", false,
         [](Bytes& b) {
             put_le(b, order_field::side, 1, 3);
             put_le(b, order_field::price, 8, 0);
             put_le(b, order_field::quantity, 8, 0);
         },
         R::invalid_side, symbol},
        {"priority: price before quantity", false,
         [](Bytes& b) {
             put_le(b, order_field::price, 8, 0);
             put_le(b, order_field::quantity, 8, 0);
         },
         R::invalid_price, symbol},
        {"priority: framing before fields", false,
         [](Bytes& b) {
             put_le(b, order_field::client_id, 4, 0);
             b.push_back('\0');
         },
         R::malformed_message, std::nullopt},
        {"cancel version zero", true, [](Bytes& b) { set_version(b, 0); }, R::unsupported_version,
         std::nullopt},
        {"priority: cancel version before length", true,
         [](Bytes& b) {
             set_version(b, 0);
             b.pop_back();
         },
         R::unsupported_version, std::nullopt},
        {"cancel other client", true, field(cancel_field::client_id, 4, client + 1),
         R::unknown_client, symbol},
        {"cancel symbol not in catalog", true, field(cancel_field::symbol_id, 4, 2),
         R::unknown_symbol, 2},
        {"cancel target zero", true, field(cancel_field::orig_client_order_id, 8, 0),
         R::malformed_message, symbol},
        {"cancel target null", true, field(cancel_field::orig_client_order_id, 8, u64_max),
         R::malformed_message, symbol},
        {"cancel block length disagrees", true,
         [](Bytes& b) { set_block_length(b, hft::sbe::CancelOrder::sbeBlockLength() + 1U); },
         R::malformed_message, std::nullopt},
    };
    for (const auto& c : cases) {
        SCOPED_TRACE(c.name);
        RecordingSink sink;
        hft::GatewaySession session(client, catalog, sink);
        auto frame = c.cancel ? cancel_frame() : order_frame();
        c.mutate(frame);
        const auto result = session.on_frame(frame);
        EXPECT_EQ(result.action, GatewayAction::rejected);
        ASSERT_TRUE(result.reject);
        const hft::OrderRejected expected{
            client, c.cancel ? valid_cancel().client_order_id : valid_order().client_order_id,
            c.echoed_symbol, c.cancel ? RequestType::cancel_order : RequestType::new_order,
            c.reason};
        EXPECT_EQ(*result.reject, expected);
        EXPECT_NO_THROW(hft::encode_order_rejected(*result.reject));
        EXPECT_TRUE(sink.empty());
        EXPECT_FALSE(session.closed());
    }
}

// protocol.md D-40: framing, client, symbol, target, price, quantity.
TEST(Gateway, RejectsInvalidReplaceInCheckOrderAndNeverForwards) {
    using R = RejectReason;
    struct Case {
        std::string name;
        std::function<void(Bytes&)> mutate;
        RejectReason reason;
        std::optional<std::uint32_t> echoed_symbol;
    };
    const auto field = [](std::size_t offset, std::size_t width, std::uint64_t value) {
        return [=](Bytes& bytes) { put_le(bytes, offset, width, value); };
    };
    const auto signed_price = [](std::int64_t value) { return static_cast<std::uint64_t>(value); };
    namespace f = replace_field;
    const std::vector<Case> cases{
        {"version zero", [](Bytes& b) { set_version(b, 0); }, R::unsupported_version, std::nullopt},
        {"version one", [](Bytes& b) { set_version(b, 1); }, R::unsupported_version, std::nullopt},
        {"block length disagrees",
         [](Bytes& b) { set_block_length(b, hft::sbe::ReplaceOrder::sbeBlockLength() - 1U); },
         R::malformed_message, std::nullopt},
        {"truncated body", [](Bytes& b) { b.pop_back(); }, R::malformed_message, std::nullopt},
        {"shortest correlatable frame", [](Bytes& b) { b.resize(20); }, R::malformed_message,
         std::nullopt},
        {"trailing byte", [](Bytes& b) { b.push_back('\0'); }, R::malformed_message, std::nullopt},
        {"client zero", field(f::client_id, 4, 0), R::unknown_client, symbol},
        {"client null", field(f::client_id, 4, u32_max), R::unknown_client, symbol},
        {"other client", field(f::client_id, 4, client + 1), R::unknown_client, symbol},
        {"symbol zero", field(f::symbol_id, 4, 0), R::unknown_symbol, std::nullopt},
        {"symbol null", field(f::symbol_id, 4, u32_max), R::unknown_symbol, std::nullopt},
        {"symbol not in catalog", field(f::symbol_id, 4, 2), R::unknown_symbol, 2},
        {"target zero", field(f::orig_client_order_id, 8, 0), R::malformed_message, symbol},
        {"target null", field(f::orig_client_order_id, 8, u64_max), R::malformed_message, symbol},
        {"price zero", field(f::price, 8, 0), R::invalid_price, symbol},
        {"price negative", field(f::price, 8, signed_price(-1)), R::invalid_price, symbol},
        {"price null", field(f::price, 8, signed_price(i64_min)), R::invalid_price, symbol},
        {"quantity zero", field(f::quantity, 8, 0), R::invalid_quantity, symbol},
        {"quantity null", field(f::quantity, 8, u64_max), R::invalid_quantity, symbol},
        {"priority: version before length",
         [](Bytes& b) {
             set_version(b, 1);
             b.pop_back();
         },
         R::unsupported_version, std::nullopt},
        {"priority: framing before client",
         [](Bytes& b) {
             put_le(b, f::client_id, 4, 0);
             b.push_back('\0');
         },
         R::malformed_message, std::nullopt},
        {"priority: client before symbol",
         [](Bytes& b) {
             put_le(b, f::client_id, 4, client + 1);
             put_le(b, f::symbol_id, 4, 2);
         },
         R::unknown_client, 2},
        {"priority: symbol before target",
         [](Bytes& b) {
             put_le(b, f::symbol_id, 4, 2);
             put_le(b, f::orig_client_order_id, 8, 0);
         },
         R::unknown_symbol, 2},
        {"priority: target before price",
         [](Bytes& b) {
             put_le(b, f::orig_client_order_id, 8, 0);
             put_le(b, f::price, 8, 0);
         },
         R::malformed_message, symbol},
        {"priority: price before quantity",
         [](Bytes& b) {
             put_le(b, f::price, 8, 0);
             put_le(b, f::quantity, 8, 0);
         },
         R::invalid_price, symbol},
    };
    for (const auto& c : cases) {
        SCOPED_TRACE(c.name);
        RecordingSink sink;
        hft::GatewaySession session(client, catalog, sink);
        auto frame = replace_frame();
        c.mutate(frame);
        const auto result = session.on_frame(frame);
        EXPECT_EQ(result.action, GatewayAction::rejected);
        ASSERT_TRUE(result.reject);
        EXPECT_EQ(*result.reject,
                  (hft::OrderRejected{client, valid_replace().client_order_id, c.echoed_symbol,
                                      RequestType::replace_order, c.reason}));
        EXPECT_NO_THROW(hft::encode_order_rejected(*result.reject));
        EXPECT_TRUE(sink.empty());
        EXPECT_FALSE(session.closed());
    }
}

struct CloseCase {
    std::string name;
    std::function<Bytes()> frame;
};

TEST(Gateway, ClosesSessionForUncorrelatableFramesAndForwardsNothingAfter) {
    const auto mutated = [](std::function<void(Bytes&)> mutate, bool cancel = false) {
        return [=] {
            auto bytes = cancel ? cancel_frame() : order_frame();
            mutate(bytes);
            return bytes;
        };
    };
    std::vector<CloseCase> cases{
        {"empty frame", [] { return Bytes{}; }},
        {"partial header", mutated([](Bytes& b) { b.resize(hft::header_size - 1); })},
        {"wrong schema", mutated([](Bytes& b) { set_schema(b, hft::schema_id + 1U); })},
        {"clientOrderId truncated", mutated([](Bytes& b) { b.resize(19); })},
        {"clientOrderId zero",
         mutated([](Bytes& b) { put_le(b, order_field::client_order_id, 8, 0); })},
        {"clientOrderId null",
         mutated([](Bytes& b) { put_le(b, order_field::client_order_id, 8, u64_max); })},
        {"cancel clientOrderId zero",
         mutated([](Bytes& b) { put_le(b, cancel_field::client_order_id, 8, 0); }, true)},
        {"replace clientOrderId null",
         [] {
             auto bytes = replace_frame();
             put_le(bytes, replace_field::client_order_id, 8, u64_max);
             return bytes;
         }},
        {"replace wrong schema",
         [] {
             auto bytes = replace_frame();
             set_schema(bytes, hft::schema_id + 1U);
             return bytes;
         }},
    };
    for (const std::uint16_t id : std::array<std::uint16_t, 8>{0, 1, 2, 5, 6, 7, 8, 10}) {
        cases.push_back(
            {"template " + std::to_string(id), mutated([id](Bytes& b) { set_template(b, id); })});
    }
    for (const auto& c : cases) {
        SCOPED_TRACE(c.name);
        RecordingSink sink;
        hft::GatewaySession session(client, catalog, sink);
        auto frame = c.frame();
        EXPECT_EQ(session.on_frame(frame), (hft::GatewayResult{GatewayAction::session_closed, {}}));
        EXPECT_TRUE(session.closed());
        EXPECT_EQ(session.uncorrelatable_frames(), 1U);

        auto valid = order_frame();
        EXPECT_EQ(session.on_frame(valid).action, GatewayAction::session_closed);
        EXPECT_EQ(session.frames_after_close(), 1U);
        EXPECT_EQ(session.uncorrelatable_frames(), 1U);
        EXPECT_TRUE(sink.empty());
    }
}

// Template 9 is a command (protocol.md section 5.1): another template's body
// relabelled as ReplaceOrder is a correlatable frame with a bad length.
TEST(Gateway, OtherCommandBodyLabelledReplaceIsMalformedNotClosed) {
    RecordingSink sink;
    hft::GatewaySession session(client, catalog, sink);
    auto frame = order_frame();
    set_template(frame, hft::sbe::ReplaceOrder::sbeTemplateId());
    const auto result = session.on_frame(frame);
    EXPECT_EQ(result.action, GatewayAction::rejected);
    ASSERT_TRUE(result.reject);
    EXPECT_EQ(result.reject->request_type, RequestType::replace_order);
    EXPECT_EQ(result.reject->reason, RejectReason::malformed_message);
    EXPECT_FALSE(session.closed());
    EXPECT_TRUE(sink.empty());
}

TEST(Gateway, UnboundSessionClosesOnFirstFrame) {
    RecordingSink sink;
    hft::GatewaySession session(std::nullopt, catalog, sink);
    auto frame = order_frame();
    EXPECT_EQ(session.on_frame(frame).action, GatewayAction::session_closed);
    EXPECT_TRUE(session.closed());
    EXPECT_EQ(session.uncorrelatable_frames(), 1U);
    EXPECT_TRUE(sink.empty());
}

TEST(Gateway, RejectsInvalidConfiguration) {
    RecordingSink sink;
    const std::array<std::uint32_t, 0> none{};
    const std::array<std::uint32_t, 2> zero{1, 0};
    const std::array<std::uint32_t, 1> null{u32_max};
    EXPECT_THROW(hft::GatewaySession(0U, catalog, sink), std::invalid_argument);
    EXPECT_THROW(hft::GatewaySession(u32_max, catalog, sink), std::invalid_argument);
    EXPECT_THROW(hft::GatewaySession(client, none, sink), std::invalid_argument);
    EXPECT_THROW(hft::GatewaySession(client, zero, sink), std::invalid_argument);
    EXPECT_THROW(hft::GatewaySession(client, null, sink), std::invalid_argument);
    EXPECT_NO_THROW(hft::GatewaySession(std::nullopt, catalog, sink));
}

// For every single-byte corruption of a valid frame, the gateway forwards exactly
// the frames the protocol adapter decodes for this client and catalog, unchanged.
template <typename Command, typename Decode, typename Commands>
void check_agrees_with_adapter(const Bytes& original, Decode decode,
                               Commands RecordingSink::*recorded) {
    const std::array<unsigned, 6> values{0x00U, 0x01U, 0x02U, 0x7fU, 0x80U, 0xffU};
    for (std::size_t i = 0; i < original.size(); ++i) {
        for (const unsigned value : values) {
            SCOPED_TRACE("byte " + std::to_string(i) + " = " + std::to_string(value));
            auto frame = original;
            frame[i] = static_cast<char>(static_cast<unsigned char>(value));
            std::optional<Command> decoded;
            try {
                auto copy = frame;
                decoded = decode(copy);
            } catch (const std::invalid_argument&) {
            }
            const bool expected =
                decoded && decoded->client_id == client && decoded->symbol_id == symbol;
            RecordingSink sink;
            hft::GatewaySession session(client, catalog, sink);
            const auto result = session.on_frame(frame);
            EXPECT_EQ(result.action == GatewayAction::forwarded, expected);
            if (expected) {
                ASSERT_EQ((sink.*recorded).size(), 1U);
                EXPECT_EQ((sink.*recorded).front(), *decoded);
            } else {
                EXPECT_TRUE(sink.empty());
            }
        }
    }
}

TEST(Gateway, AgreesWithProtocolAdapterOnEverySingleByteCorruption) {
    check_agrees_with_adapter<hft::NewOrder>(
        order_frame(), [](Bytes& b) { return hft::decode_order(b); }, &RecordingSink::orders);
    check_agrees_with_adapter<hft::CancelOrder>(
        cancel_frame(), [](Bytes& b) { return hft::decode_cancel_order(b); },
        &RecordingSink::cancels);
    check_agrees_with_adapter<hft::ReplaceOrder>(
        replace_frame(), [](Bytes& b) { return hft::decode_replace_order(b); },
        &RecordingSink::replaces);
}
} // namespace
