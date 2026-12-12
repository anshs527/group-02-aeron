#include "hft/scripted_client.hpp"
#include "hft/service_counters.hpp"

#include <algorithm>
#include <sstream>
#include <type_traits>
#include <utility>

namespace hft {
namespace {
std::string describe(const OrderEvent& event) {
    std::ostringstream out;
    std::visit(
        [&](const auto& m) {
            using T = std::decay_t<decltype(m)>;
            if constexpr (std::is_same_v<T, OrderAccepted>)
                out << "OrderAccepted";
            else if constexpr (std::is_same_v<T, OrderExecuted>)
                out << "OrderExecuted";
            else if constexpr (std::is_same_v<T, OrderCancelled>)
                out << "OrderCancelled";
            else if constexpr (std::is_same_v<T, OrderRejected>)
                out << "OrderRejected";
            else
                out << "OrderReplaced";
            out << " clientId=" << m.client_id;
            if constexpr (std::is_same_v<T, OrderRejected>) {
                out << " symbolId=";
                if (m.symbol_id)
                    out << *m.symbol_id;
                else
                    out << "null";
                out << " requestType=" << static_cast<unsigned>(m.request_type)
                    << " reason=" << static_cast<unsigned>(m.reason);
            } else
                out << " symbolId=" << m.symbol_id;
            if constexpr (requires { m.client_order_id; })
                out << " clientOrderId=" << m.client_order_id;
            if constexpr (requires { m.order_id; })
                out << " orderId=" << m.order_id;
            if constexpr (requires { m.orig_client_order_id; })
                out << " origClientOrderId=" << m.orig_client_order_id;
            if constexpr (requires { m.cancel_client_order_id; })
                out << " cancelClientOrderId=" << m.cancel_client_order_id;
            if constexpr (requires { m.replace_client_order_id; })
                out << " replaceClientOrderId=" << m.replace_client_order_id;
            if constexpr (requires { m.side; })
                out << " side=" << static_cast<unsigned>(m.side);
            if constexpr (requires { m.price_ticks; })
                out << " priceTicks=" << m.price_ticks;
            if constexpr (requires { m.quantity; })
                out << " quantity=" << m.quantity;
            if constexpr (requires { m.trade_id; })
                out << " tradeId=" << m.trade_id;
            if constexpr (requires { m.fill_price_ticks; })
                out << " fillPriceTicks=" << m.fill_price_ticks;
            if constexpr (requires { m.fill_quantity; })
                out << " fillQuantity=" << m.fill_quantity;
            if constexpr (requires { m.leaves_quantity; })
                out << " leavesQuantity=" << m.leaves_quantity;
            if constexpr (requires { m.liquidity; })
                out << " liquidity=" << static_cast<unsigned>(m.liquidity);
            if constexpr (requires { m.cancelled_quantity; })
                out << " cancelledQuantity=" << m.cancelled_quantity;
            if constexpr (requires { m.priority; })
                out << " priority=" << static_cast<unsigned>(m.priority);
        },
        event);
    return out.str();
}
} // namespace
ScriptedClient::ScriptedClient(Scenario scenario) : scenario_(std::move(scenario)) {
    std::size_t maximum = 0;
    for (const auto& step : scenario_.steps())
        maximum = std::max(maximum, step.responses.size());
    received_.resize(maximum);
}
void ScriptedClient::fail(const std::string& reason) {
    if (status_ == ScriptStatus::failed)
        return;
    diagnostic_ = "step " + std::to_string(step_ + 1) + ": " + reason;
    status_ = ScriptStatus::failed;
}
void ScriptedClient::begin_step(TimePoint now) {
    published_ = false;
    std::fill(received_.begin(), received_.end(), 0);
    // Subtract the positive duration from max, avoiding overflowing time-point addition.
    if (now > TimePoint::max() - timeout_) {
        fail("deadline overflow");
        return;
    }
    deadline_ = now + timeout_;
    status_ = ScriptStatus::pending_send;
}
void ScriptedClient::start(TimePoint now, Clock::duration step_timeout) {
    if (status_ == ScriptStatus::failed)
        return;
    if (status_ != ScriptStatus::not_started) {
        fail("start called more than once");
        return;
    }
    if (step_timeout <= Clock::duration::zero()) {
        fail("step timeout must be positive");
        return;
    }
    if (scenario_.steps().empty()) {
        fail("empty scenario (possibly moved from)");
        return;
    }
    timeout_ = step_timeout;
    begin_step(now);
}
const ScriptCommand* ScriptedClient::pending_command() const {
    return status_ == ScriptStatus::pending_send ? &scenario_.steps()[step_].command : nullptr;
}
void ScriptedClient::check_timeout(TimePoint now) {
    if ((status_ == ScriptStatus::pending_send || status_ == ScriptStatus::awaiting_responses) &&
        now >= deadline_) {
        metrics::add(metrics::timeouts);
        std::ostringstream reason;
        reason << "timeout";
        if (status_ == ScriptStatus::pending_send)
            reason << " awaiting submission";
        reason << "; missing responses:";
        const auto& responses = scenario_.steps()[step_].responses;
        for (std::size_t i = 0; i < responses.size(); ++i)
            if (!received_[i])
                reason << " " << responses[i].ref << " to=" << responses[i].recipient;
        fail(reason.str());
    }
}
void ScriptedClient::mark_sent(TimePoint now) {
    if (status_ == ScriptStatus::failed)
        return;
    if (status_ != ScriptStatus::pending_send) {
        fail("submission confirmation without a pending command");
        return;
    }
    published_ = true;
    status_ = ScriptStatus::awaiting_responses;
    check_timeout(now);
}
std::string ScriptedClient::command_progress() const {
    if (status_ == ScriptStatus::not_started || status_ == ScriptStatus::complete ||
        step_ >= scenario_.steps().size())
        return {};
    const auto& step = scenario_.steps()[step_];
    std::ostringstream out;
    out << "clientId=" << step.command.sender << " clientOrderId="
        << std::visit([](const auto& command) { return command.client_order_id; },
                      step.command.message);
    bool acknowledged = false;
    for (std::size_t i = 0; i < step.responses.size(); ++i) {
        const auto& reply = step.responses[i];
        acknowledged |= received_[i] && reply.recipient == step.command.sender &&
                        !std::holds_alternative<OrderExecuted>(reply.message);
    }
    const auto count = std::count(received_.begin(), received_.end(), 1);
    out << " outcome="
        << (!published_                                                   ? "unpublished"
            : count == static_cast<std::ptrdiff_t>(step.responses.size()) ? "resolved"
            : acknowledged ? "acknowledged-incomplete"
                           : "unknown")
        << " replies=" << count << "/" << step.responses.size();
    for (std::size_t i = 0; i < step.responses.size(); ++i)
        out << (received_[i] ? " received=" : " missing=") << step.responses[i].ref << "@"
            << step.responses[i].recipient;
    return out.str();
}
void ScriptedClient::fail_send(const std::string& reason) { fail("submission failed: " + reason); }
void ScriptedClient::on_event(std::uint32_t recipient, const OrderEvent& event, TimePoint now) {
    check_timeout(now);
    if (status_ == ScriptStatus::failed)
        return;
    if (status_ != ScriptStatus::awaiting_responses) {
        fail("unexpected response before submission or after completion; recipient=" +
             std::to_string(recipient) + " actual=" + describe(event));
        return;
    }
    const auto& responses = scenario_.steps()[step_].responses;
    for (std::size_t i = 0; i < responses.size(); ++i) {
        const auto& expected = responses[i];
        if (received_[i] || expected.recipient != recipient)
            continue;
        if (expected.message != event) {
            fail("response mismatch ref=" + expected.ref + " fixture line=" +
                 std::to_string(expected.line) + " recipient=" + std::to_string(recipient) +
                 " expected=" + describe(expected.message) + " actual=" + describe(event));
            return;
        }
        received_[i] = 1;
        for (std::size_t j = 0; j < responses.size(); ++j)
            if (!received_[j])
                return;
        if (step_ + 1 == scenario_.steps().size())
            status_ = ScriptStatus::complete;
        else {
            ++step_;
            begin_step(now);
        }
        return;
    }
    std::ostringstream reason;
    reason << "unexpected/duplicate recipient=" << recipient << " actual=" << describe(event)
           << "; pending expectations:";
    for (std::size_t i = 0; i < responses.size(); ++i)
        if (!received_[i])
            reason << " ref=" << responses[i].ref << " recipient=" << responses[i].recipient
                   << " expected=" << describe(responses[i].message);
    fail(reason.str());
}
} // namespace hft
