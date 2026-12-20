#include "hft/market_data_transport.hpp"

#include <concurrent/logbuffer/FrameDescriptor.h>

#include <cstring>
#include <type_traits>

namespace hft::md {
Publications::Publications(const std::string& directory, std::int32_t incremental_stream,
                           std::int32_t snapshot_stream, std::chrono::milliseconds timeout) {
    if (directory.empty() || directory.front() != '/' || incremental_stream <= 0 ||
        snapshot_stream <= 0 || incremental_stream == snapshot_stream || timeout.count() <= 0 ||
        timeout > std::chrono::milliseconds(60000))
        throw std::invalid_argument("invalid market-data IPC options");
    aeron::Context context;
    context.aeronDir(directory);
    context.mediaDriverTimeout(static_cast<long>(timeout.count()));
    context.errorHandler([state = errors_](const std::exception& error) {
        std::lock_guard lock(state->mutex);
        if (state->message.empty())
            state->message = error.what();
    });
    client_ = aeron::Aeron::connect(context);
    const auto incremental = client_->addPublication("aeron:ipc", incremental_stream);
    const auto snapshot = client_->addPublication("aeron:ipc", snapshot_stream);
    const auto deadline = Clock::now() + timeout;
    while (Clock::now() < deadline) {
        check();
        if (!incrementals_)
            incrementals_ = client_->findPublication(incremental);
        if (!snapshots_)
            snapshots_ = client_->findPublication(snapshot);
        if (incrementals_ && snapshots_)
            return;
        std::this_thread::yield();
    }
    hft::metrics::timeout("market-data feed: publication registration timeout");
}
void Publications::check() {
    std::lock_guard lock(errors_->mutex);
    if (!errors_->message.empty())
        throw std::runtime_error("market-data feed: Aeron error: " + errors_->message);
    if (client_->isClosed())
        throw std::runtime_error("market-data feed: Aeron client closed");
}
void Publications::send(const Message& message, Deadline deadline) {
    if (failed_)
        throw std::runtime_error("market-data feed failed; establish a new session");
    try {
        std::visit(
            [&](const auto& value) {
                auto frame = encode(value);
                auto& publication = std::is_same_v<std::decay_t<decltype(value)>, LevelUpdate>
                                        ? incrementals_
                                        : snapshots_;
                if (frame.size() > static_cast<std::size_t>(publication->maxPayloadLength()))
                    throw std::runtime_error(
                        "market-data feed: frame exceeds unfragmented payload");
                aeron::concurrent::AtomicBuffer buffer(
                    reinterpret_cast<std::uint8_t*>(frame.data()), frame.size());
                offer_until(
                    [&] {
                        check();
                        return publication->offer(buffer);
                    },
                    deadline);
            },
            message);
    } catch (const std::exception& error) {
        failed_ = true;
        throw std::runtime_error(std::string("market-data feed: ") + error.what());
    } catch (...) {
        failed_ = true;
        throw;
    }
}

Subscriptions::Subscriptions(const std::string& directory, std::int32_t incremental_stream,
                             std::int32_t snapshot_stream, std::chrono::milliseconds timeout) {
    if (directory.empty() || directory.front() != '/' || incremental_stream <= 0 ||
        snapshot_stream <= 0 || incremental_stream == snapshot_stream || timeout.count() <= 0 ||
        timeout > std::chrono::milliseconds(60000))
        throw std::invalid_argument("invalid market-data IPC options");
    aeron::Context context;
    context.aeronDir(directory);
    context.mediaDriverTimeout(static_cast<long>(timeout.count()));
    context.errorHandler([state = errors_](const std::exception& error) {
        std::lock_guard lock(state->mutex);
        if (state->message.empty())
            state->message = error.what();
    });
    client_ = aeron::Aeron::connect(context);
    const auto deadline = Clock::now() + timeout;
    const auto subscribe = [&](std::int32_t stream) {
        const auto registration = client_->addSubscription("aeron:ipc", stream);
        while (Clock::now() < deadline) {
            check();
            if (auto subscription = client_->findSubscription(registration))
                return subscription;
            std::this_thread::yield();
        }
        hft::metrics::timeout("market-data consumer: subscription registration timeout");
    };
    // Order matters: incrementals first (docs/architecture/market-data.md, recovery step 1).
    incrementals_ = subscribe(incremental_stream);
    snapshots_ = subscribe(snapshot_stream);
}
void Subscriptions::check() {
    std::lock_guard lock(errors_->mutex);
    if (!errors_->message.empty())
        throw std::runtime_error("market-data consumer: Aeron error: " + errors_->message);
    if (client_->isClosed())
        throw std::runtime_error("market-data consumer: Aeron client closed");
}
FeedFrame Subscriptions::poll(FeedStream stream, std::span<char> storage) {
    check();
    FeedFrame frame;
    auto& subscription = stream == FeedStream::incremental ? incrementals_ : snapshots_;
    subscription->poll(
        [&](aeron::concurrent::AtomicBuffer& buffer, aeron::util::index_t offset,
            aeron::util::index_t length, aeron::Header& header) noexcept {
            if (length <= 0 || static_cast<std::size_t>(length) > storage.size() ||
                (header.flags() & aeron::concurrent::logbuffer::FrameDescriptor::UNFRAGMENTED) !=
                    aeron::concurrent::logbuffer::FrameDescriptor::UNFRAGMENTED) {
                frame.invalid = true;
                return;
            }
            frame.size = static_cast<std::size_t>(length);
            std::memcpy(storage.data(), buffer.buffer() + offset, frame.size);
        },
        1);
    return frame;
}
} // namespace hft::md
