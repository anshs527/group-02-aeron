#include "hft/protocol.hpp"

#include <gtest/gtest.h>

#include <vector>

namespace {
template <typename T, typename Frame> void command(const T& value, Frame frame) {
    EXPECT_EQ(hft::decode_command(frame), hft::OrderCommand(value));
    EXPECT_THROW(hft::decode_event(frame), std::invalid_argument);
    for (std::size_t n = 0; n < frame.size(); ++n) {
        EXPECT_THROW(hft::decode_command(std::span<char>(frame).first(n)), std::invalid_argument);
    }
    std::vector<char> future(frame.begin(), frame.end());
    future[6] = static_cast<char>(hft::schema_version + 1);
    future.push_back(42);
    future[0] = static_cast<char>(future.size() - hft::header_size);
    EXPECT_EQ(hft::decode_command(future), hft::OrderCommand(value));
}
template <typename T, typename Frame> void event(const T& value, Frame frame) {
    EXPECT_EQ(hft::decode_event(frame), hft::OrderEvent(value));
    EXPECT_THROW(hft::decode_command(frame), std::invalid_argument);
    for (std::size_t n = 0; n < frame.size(); ++n) {
        EXPECT_THROW(hft::decode_event(std::span<char>(frame).first(n)), std::invalid_argument);
    }
    std::vector<char> future(frame.begin(), frame.end());
    future[6] = static_cast<char>(hft::schema_version + 1);
    future.push_back(42);
    future[0] = static_cast<char>(future.size() - hft::header_size);
    EXPECT_EQ(hft::decode_event(future), hft::OrderEvent(value));
}
TEST(TradingDispatch, AllCommandsAndEvents) {
    const hft::NewOrder order{7, 101, 1, hft::Side::buy, 500, 20};
    const hft::CancelOrder cancel{7, 102, 101, 1};
    command(order, hft::encode_order(order));
    command(cancel, hft::encode_cancel_order(cancel));
    const hft::ReplaceOrder replace{7, 103, 101, 1, 501, 18};
    command(replace, hft::encode_replace_order(replace));
    const hft::OrderAccepted accepted{7, 101, 900, 1, hft::Side::buy, 500, 20};
    const hft::OrderRejected rejected{7, 102, std::nullopt, hft::RequestType::cancel_order,
                                      hft::RejectReason::unknown_order};
    const hft::OrderCancelled cancelled{7, 102, 101, 900, 1, 15};
    const hft::OrderExecuted executed{7,   101, 900, 1,  hft::Side::buy,
                                      800, 499, 5,   15, hft::Liquidity::taker};
    event(accepted, hft::encode_order_accepted(accepted));
    event(rejected, hft::encode_order_rejected(rejected));
    event(cancelled, hft::encode_order_cancelled(cancelled));
    event(executed, hft::encode_order_executed(executed));
    const hft::OrderReplaced replaced{
        7, 103, 101, 900, 1, hft::Side::buy, 501, 18, 13, hft::QueuePriority::lost};
    const hft::OrderRejected replace_rejected{7, 103, 1U, hft::RequestType::replace_order,
                                              hft::RejectReason::order_already_done};
    event(replaced, hft::encode_order_replaced(replaced));
    event(replace_rejected, hft::encode_order_rejected(replace_rejected));
    for (auto kind : {hft::EchoKind::ping, hft::EchoKind::pong}) {
        auto frame = hft::encode_echo(kind, 1);
        EXPECT_THROW(hft::decode_command(frame), std::invalid_argument);
        EXPECT_THROW(hft::decode_event(frame), std::invalid_argument);
    }
}
} // namespace
