#include "hft/transport.hpp"
#include "hft/service_counters.hpp"

#include <concurrent/logbuffer/FrameDescriptor.h>

#include <cstring>
#include <stdexcept>
#include <thread>
#include <type_traits>

namespace hft {
static_assert(aeron::NOT_CONNECTED == -1 && aeron::BACK_PRESSURED == -2 &&
              aeron::ADMIN_ACTION == -3 && aeron::PUBLICATION_CLOSED == -4 &&
              aeron::MAX_POSITION_EXCEEDED == -5);

Endpoint::Endpoint(const Options& options, bool ping, std::size_t frame_limit, ConnectionMode mode)
    : frame_limit_(frame_limit) {
    if ((mode != ConnectionMode::wait && mode != ConnectionMode::deferred) ||
        options.request_stream == options.response_stream || options.aeron_dir.empty() ||
        options.aeron_dir.front() != '/' || options.startup_timeout.count() <= 0 ||
        options.startup_timeout > std::chrono::milliseconds(60000) || frame_limit == 0 ||
        frame_limit > header_size + 65535) {
        throw std::invalid_argument("invalid Aeron endpoint options");
    }
    const auto deadline = Clock::now() + options.startup_timeout;
    aeron::Context context;
    context.aeronDir(options.aeron_dir);
    context.mediaDriverTimeout(static_cast<long>(options.startup_timeout.count()));
    context.errorHandler([state = errors_](const std::exception& error) {
        std::lock_guard lock(state->mutex);
        if (state->message.empty()) {
            state->message = error.what();
        }
    });
    client_ = aeron::Aeron::connect(context);
    publication_id_ =
        client_->addPublication(ping ? options.request_channel : options.response_channel,
                                ping ? options.request_stream : options.response_stream);
    subscription_id_ =
        client_->addSubscription(ping ? options.response_channel : options.request_channel,
                                 ping ? options.response_stream : options.request_stream);
    if (mode == ConnectionMode::wait)
        wait_ready(deadline);
}

bool Endpoint::ready() {
    check();
    if (!publication_)
        publication_ = client_->findPublication(publication_id_);
    if (!subscription_)
        subscription_ = client_->findSubscription(subscription_id_);
    return publication_ && subscription_ && publication_->isConnected() &&
           subscription_->isConnected();
}
void Endpoint::wait_ready(Deadline deadline) {
    while (Clock::now() < deadline) {
        if (ready())
            return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    hft::metrics::timeout("startup timeout waiting for driver/peer and both streams");
}

void Endpoint::check() {
    std::lock_guard lock(errors_->mutex);
    if (!errors_->message.empty()) {
        throw std::runtime_error("Aeron client error: " + errors_->message);
    }
    if (client_ && client_->isClosed()) {
        throw std::runtime_error("Aeron client closed");
    }
}

void Endpoint::send(std::span<char> bytes, Deadline deadline,
                    const std::function<void()>& on_backpressure) {
    if (!publication_)
        throw std::logic_error("endpoint not registered yet");
    if (bytes.empty() || bytes.size() > frame_limit_ ||
        bytes.size() > static_cast<std::size_t>(publication_->maxPayloadLength())) {
        throw std::invalid_argument("tool publication length outside supported frame size");
    }
    aeron::concurrent::AtomicBuffer buffer(reinterpret_cast<std::uint8_t*>(bytes.data()),
                                           bytes.size());
    bool notified = false;
    offer_until(
        [&] {
            check();
            const auto status = publication_->offer(buffer);
            if (status == aeron::BACK_PRESSURED && on_backpressure && !notified) {
                notified = true;
                on_backpressure();
            }
            return status;
        },
        deadline);
}

EchoFrame Endpoint::receive(Deadline deadline) {
    EchoFrame frame{};
    const auto length = receive(frame, deadline);
    if (length != frame.size()) {
        throw std::invalid_argument("invalid message length in Aeron fragment");
    }
    return frame;
}

std::size_t Endpoint::poll(std::span<char> frame) {
    check();
    if (!subscription_)
        throw std::logic_error("endpoint not registered yet");
    std::size_t received = 0;
    bool invalid_length = false;
    // Never throw through the C client's callback. Validate/copy here, decode after poll.
    auto handler = [&](aeron::concurrent::AtomicBuffer& buffer, aeron::util::index_t offset,
                       aeron::util::index_t length, aeron::Header& header) noexcept {
        if ((header.flags() & aeron::concurrent::logbuffer::FrameDescriptor::UNFRAGMENTED) !=
                aeron::concurrent::logbuffer::FrameDescriptor::UNFRAGMENTED ||
            length <= 0 || static_cast<std::size_t>(length) > frame.size() ||
            static_cast<std::size_t>(length) > frame_limit_ || offset < 0 ||
            offset > buffer.capacity() || length > buffer.capacity() - offset) {
            invalid_length = true;
            return;
        }
        std::memcpy(frame.data(), buffer.buffer() + offset, static_cast<std::size_t>(length));
        received = static_cast<std::size_t>(length);
    };
    subscription_->poll(handler, 1);
    if (invalid_length)
        throw std::invalid_argument("invalid message length in Aeron fragment");
    return received;
}
std::size_t Endpoint::receive(std::span<char> frame, Deadline deadline) {
    while (Clock::now() < deadline) {
        if (const auto length = poll(frame))
            return length;
        std::this_thread::yield();
    }
    hft::metrics::timeout("response timeout waiting for complete message");
}

namespace {
Options trading_options(const TradingOptions& input, TradingRole role) {
    if (role != TradingRole::client && role != TradingRole::exchange) {
        throw std::invalid_argument("invalid trading endpoint role");
    }
    Options result;
    result.aeron_dir = input.aeron_dir;
    result.request_stream = input.command_stream;
    result.response_stream = input.event_stream;
    result.startup_timeout = input.startup_timeout;
    result.request_channel = input.command_channel;
    result.response_channel = input.event_channel;
    return result;
}
} // namespace
TradingEndpoint::TradingEndpoint(const TradingOptions& options, TradingRole role,
                                 ConnectionMode mode)
    : role_(role), endpoint_(trading_options(options, role), role == TradingRole::client,
                             header_size + 65535, mode) {}
std::size_t TradingEndpoint::poll_command_frame(std::span<char> storage) {
    require_role(TradingRole::exchange);
    auto length = endpoint_.poll(storage);
    if (length)
        metrics::add(metrics::commands);
    return length;
}
std::optional<OrderEvent> TradingEndpoint::poll_event() {
    require_role(TradingRole::client);
    const auto length = endpoint_.poll(storage_);
    if (!length)
        return std::nullopt;
    auto event = decode_event(std::span<char>(storage_).first(length));
    metrics::add(metrics::events);
    if (std::holds_alternative<OrderRejected>(event))
        metrics::add(metrics::rejected);
    return event;
}
void TradingEndpoint::require_role(TradingRole expected) const {
    if (role_ != expected) {
        throw std::logic_error("operation not permitted for trading endpoint role");
    }
}
void TradingEndpoint::send_command(const OrderCommand& command, Deadline deadline) {
    require_role(TradingRole::client);
    std::visit(
        [&](const auto& value) {
            auto frame = [&] {
                using T = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<T, NewOrder>)
                    return encode_order(value);
                else if constexpr (std::is_same_v<T, CancelOrder>)
                    return encode_cancel_order(value);
                else
                    return encode_replace_order(value);
            }();
            endpoint_.send(frame, deadline);
        },
        command);
    metrics::add(metrics::commands);
}
void TradingEndpoint::send_event(const OrderEvent& event, Deadline deadline,
                                 const std::function<void()>& on_backpressure) {
    require_role(TradingRole::exchange);
    std::visit(
        [&](const auto& value) {
            auto frame = [&] {
                using T = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<T, OrderAccepted>)
                    return encode_order_accepted(value);
                else if constexpr (std::is_same_v<T, OrderRejected>)
                    return encode_order_rejected(value);
                else if constexpr (std::is_same_v<T, OrderCancelled>)
                    return encode_order_cancelled(value);
                else if constexpr (std::is_same_v<T, OrderExecuted>)
                    return encode_order_executed(value);
                else
                    return encode_order_replaced(value);
            }();
            endpoint_.send(frame, deadline, on_backpressure);
        },
        event);
    metrics::add(metrics::events);
    if (std::holds_alternative<OrderRejected>(event))
        metrics::add(metrics::rejected);
}
OrderCommand TradingEndpoint::receive_command(Deadline deadline) {
    require_role(TradingRole::exchange);
    const auto length = endpoint_.receive(storage_, deadline);
    return decode_command(std::span<char>(storage_).first(length));
}
OrderEvent TradingEndpoint::receive_event(Deadline deadline) {
    require_role(TradingRole::client);
    const auto length = endpoint_.receive(storage_, deadline);
    return decode_event(std::span<char>(storage_).first(length));
}
} // namespace hft
