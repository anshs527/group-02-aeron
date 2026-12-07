#include "hft/transport.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <future>
#include <limits>
#include <thread>
#include <type_traits>
#include <vector>

static_assert(!std::is_copy_constructible_v<hft::Endpoint>);
static_assert(!std::is_move_constructible_v<hft::Endpoint>);
static_assert(!std::is_copy_constructible_v<hft::TradingEndpoint>);
static_assert(!std::is_move_constructible_v<hft::TradingEndpoint>);

namespace {
using namespace std::chrono_literals;
hft::Deadline deadline() { return hft::Clock::now() + 5s; }
const hft::NewOrder order{7, 101, 1, hft::Side::buy, 500, 20};
const hft::CancelOrder cancel{7, 102, 101, 1};
const hft::ReplaceOrder replace{7, 103, 101, 1, 501, 18};
const std::array<hft::OrderEvent, 6> events{
    hft::OrderAccepted{7, 101, 900, 1, hft::Side::buy, 500, 20},
    hft::OrderRejected{7, 102, 1, hft::RequestType::cancel_order, hft::RejectReason::unknown_order},
    hft::OrderCancelled{7, 102, 101, 900, 1, 15},
    hft::OrderExecuted{7, 101, 900, 1, hft::Side::buy, 800, 499, 5, 15, hft::Liquidity::taker},
    hft::OrderReplaced{7, 103, 101, 900, 1, hft::Side::buy, 501, 18, 13, hft::QueuePriority::lost},
    hft::OrderRejected{7, 103, 1, hft::RequestType::replace_order,
                       hft::RejectReason::order_already_done}};
hft::TradingOptions options() {
    const auto* dir = std::getenv("HFT_TEST_AERON_DIR");
    if (!dir)
        throw std::runtime_error("HFT_TEST_AERON_DIR required");
    static std::int32_t stream = 2001;
    hft::TradingOptions result;
    result.aeron_dir = dir;
    result.command_stream = stream;
    result.event_stream = stream + 1;
    stream += 2;
    result.startup_timeout = 5s;
    return result;
}

// Raw peer deliberately bypasses validation for fault injection.
struct RawPeer {
    std::shared_ptr<aeron::Aeron> client;
    std::shared_ptr<aeron::Publication> publication;
    std::shared_ptr<aeron::Subscription> subscription;
    RawPeer(const hft::TradingOptions& opts, bool exchange) {
        aeron::Context context;
        context.aeronDir(opts.aeron_dir);
        client = aeron::Aeron::connect(context);
        const auto pub =
            client->addPublication("aeron:ipc", exchange ? opts.event_stream : opts.command_stream);
        const auto sub = client->addSubscription("aeron:ipc", exchange ? opts.command_stream
                                                                       : opts.event_stream);
        const auto until = deadline();
        while (hft::Clock::now() < until) {
            if (!publication)
                publication = client->findPublication(pub);
            if (!subscription)
                subscription = client->findSubscription(sub);
            if (publication && subscription)
                return;
            std::this_thread::yield();
        }
        throw std::runtime_error("raw peer registration timeout");
    }
    std::int64_t offer(std::span<char> frame) {
        aeron::concurrent::AtomicBuffer buffer(reinterpret_cast<std::uint8_t*>(frame.data()),
                                               frame.size());
        return publication->offer(buffer);
    }
    void send(std::span<char> frame) {
        hft::offer_until([&] { return offer(frame); }, deadline());
    }
};

TEST(TradingIpc, TypedRoundTripAndRoles) {
    const auto opts = options();
    auto future = std::async(std::launch::async, [&] {
        return std::make_unique<hft::TradingEndpoint>(opts, hft::TradingRole::exchange);
    });
    hft::TradingEndpoint client(opts, hft::TradingRole::client);
    auto exchange = future.get();
    client.send_command(order, deadline());
    EXPECT_EQ(exchange->receive_command(deadline()), hft::OrderCommand(order));
    client.send_command(cancel, deadline());
    EXPECT_EQ(exchange->receive_command(deadline()), hft::OrderCommand(cancel));
    client.send_command(replace, deadline());
    EXPECT_EQ(exchange->receive_command(deadline()), hft::OrderCommand(replace));
    for (const auto& event : events) {
        exchange->send_event(event, deadline());
        EXPECT_EQ(client.receive_event(deadline()), event);
    }
    EXPECT_THROW(client.send_event(events[0], deadline()), std::logic_error);
    EXPECT_THROW(client.receive_command(deadline()), std::logic_error);
    EXPECT_THROW(exchange->send_command(order, deadline()), std::logic_error);
    EXPECT_THROW(exchange->receive_event(deadline()), std::logic_error);
}

TEST(TradingIpc, MalformedFramesBothDirectionsAndFutureVersion) {
    for (const bool receiving_commands : {true, false}) {
        const auto opts = options();
        RawPeer raw(opts, !receiving_commands);
        hft::TradingEndpoint endpoint(opts, receiving_commands ? hft::TradingRole::exchange
                                                               : hft::TradingRole::client);
        auto receive = [&] {
            if (receiving_commands) {
                (void)endpoint.receive_command(deadline());
            } else {
                (void)endpoint.receive_event(deadline());
            }
        };
        const auto encoded = hft::encode_order(order);
        const auto accepted = hft::encode_order_accepted(std::get<hft::OrderAccepted>(events[0]));
        std::vector<char> valid = receiving_commands
                                      ? std::vector<char>(encoded.begin(), encoded.end())
                                      : std::vector<char>(accepted.begin(), accepted.end());
        std::vector<std::vector<char>> bad;
        for (std::size_t size = 1; size < valid.size(); ++size)
            bad.emplace_back(valid.begin(), valid.begin() + static_cast<std::ptrdiff_t>(size));
        for (const std::size_t offset : {0U, 2U, 4U, 6U, 8U}) {
            auto frame = valid;
            frame[offset] = static_cast<char>(255);
            frame[offset + 1] = static_cast<char>(255);
            if (offset == 6) {
                frame[0] = 0;
                frame[1] = 0;
            }
            if (offset == 8) {
                for (std::size_t i = 8; i < 12; ++i)
                    frame[i] = 0;
            }
            bad.push_back(frame);
        }
        auto oversized = valid;
        oversized.push_back(0);
        bad.push_back(oversized);
        auto wrong_version = std::vector<char>(hft::cancel_order_size);
        auto cancel_frame = hft::encode_cancel_order(cancel);
        wrong_version.assign(cancel_frame.begin(), cancel_frame.end());
        wrong_version[6] = 0;
        bad.push_back(wrong_version);
        bad.push_back(receiving_commands ? std::vector<char>(accepted.begin(), accepted.end())
                                         : std::vector<char>(encoded.begin(), encoded.end()));
        for (auto& frame : bad) {
            raw.send(frame);
            EXPECT_THROW(receive(), std::invalid_argument);
        }
        auto future = valid;
        future[6] = static_cast<char>(hft::schema_version + 1);
        future.push_back(42);
        future[0] = static_cast<char>(future.size() - hft::header_size);
        raw.send(future);
        EXPECT_NO_THROW(receive());
        raw.send(valid);
        EXPECT_NO_THROW(receive());
    }
}

TEST(TradingIpc, RejectsFragmentedInput) {
    const auto opts = options();
    RawPeer raw(opts, true);
    hft::TradingEndpoint client(opts, hft::TradingRole::client);
    auto event = hft::encode_order_accepted(std::get<hft::OrderAccepted>(events[0]));
    std::vector<char> fragmented(static_cast<std::size_t>(raw.publication->maxPayloadLength()) + 1,
                                 0);
    std::copy(event.begin(), event.end(), fragmented.begin());
    // Make the first fragment a valid future-version frame in isolation: flags
    // must reject it even though its SBE header and known fields would decode.
    const auto block = static_cast<std::uint16_t>(
        static_cast<std::size_t>(raw.publication->maxPayloadLength()) - hft::header_size);
    fragmented[0] = static_cast<char>(block & 255);
    fragmented[1] = static_cast<char>(block >> 8);
    fragmented[6] = static_cast<char>(hft::schema_version + 1);
    raw.send(fragmented);
    EXPECT_THROW(client.receive_event(deadline()), std::invalid_argument);
    EXPECT_THROW(client.receive_event(deadline()), std::invalid_argument);
    raw.send(event);
    EXPECT_EQ(client.receive_event(deadline()), events[0]);
}

TEST(TradingIpc, RealBackpressureAndTypedSendDeadline) {
    const auto opts = options();
    RawPeer raw(opts, true);
    hft::TradingEndpoint client(opts, hft::TradingRole::client);
    auto frame = hft::encode_order_accepted(std::get<hft::OrderAccepted>(events[0]));
    const auto fill_deadline = deadline();
    std::int64_t status = 0;
    while (hft::Clock::now() < fill_deadline) {
        status = raw.offer(frame);
        if (status == aeron::BACK_PRESSURED)
            break;
        ASSERT_NE(status, aeron::PUBLICATION_CLOSED);
    }
    ASSERT_EQ(status, aeron::BACK_PRESSURED);
    const auto start = hft::Clock::now();
    EXPECT_THROW(hft::offer_until([&] { return raw.offer(frame); }, start + 100ms),
                 std::runtime_error);
    EXPECT_GE(hft::Clock::now() - start, 100ms);
    EXPECT_LT(hft::Clock::now() - start, 2s);

    const auto until = deadline();
    bool timed_out = false;
    std::size_t accepted_count = 0;
    while (hft::Clock::now() < until) {
        const auto sent_at = hft::Clock::now();
        try {
            client.send_command(order, sent_at + 100ms);
            ++accepted_count;
        } catch (const std::runtime_error& error) {
            EXPECT_NE(std::string(error.what()).find("publication timeout"), std::string::npos);
            EXPECT_GE(hft::Clock::now() - sent_at, 100ms);
            EXPECT_LT(hft::Clock::now() - sent_at, 2s);
            timed_out = true;
            break;
        }
    }
    EXPECT_GT(accepted_count, 0U);
    EXPECT_TRUE(timed_out);
    EXPECT_TRUE(raw.subscription->isConnected());
}

TEST(TradingIpc, SlowEventConsumerResumesAfterBackpressure) {
    const auto opts = options();
    RawPeer raw(opts, true);
    hft::TradingEndpoint client(opts, hft::TradingRole::client);
    const auto until = deadline();
    auto event = std::get<hft::OrderAccepted>(events[0]);
    const auto first = event.order_id;
    for (; hft::Clock::now() < until; ++event.order_id) {
        auto frame = hft::encode_order_accepted(event);
        std::int64_t result;
        do {
            result = raw.offer(frame);
            if (result == aeron::BACK_PRESSURED)
                break;
        } while (hft::classify_offer(result) == hft::OfferResult::retry &&
                 hft::Clock::now() < until);
        if (result != aeron::BACK_PRESSURED) {
            ASSERT_GE(result, 0);
            continue;
        }
        ASSERT_GT(event.order_id, first);
        const auto resumed = deadline();
        for (auto expected = std::get<hft::OrderAccepted>(events[0]);
             expected.order_id < event.order_id; ++expected.order_id)
            ASSERT_EQ(client.receive_event(resumed), hft::OrderEvent{expected});
        hft::offer_until([&] { return raw.offer(frame); }, resumed);
        EXPECT_EQ(client.receive_event(resumed), hft::OrderEvent{event});
        EXPECT_FALSE(client.poll_event());
        return;
    }
    FAIL() << "event publication never reported backpressure";
}

TEST(TradingIpc, InvalidOptionsFailBeforeConnecting) {
    auto opts = options();
    EXPECT_THROW((hft::TradingEndpoint(opts, static_cast<hft::TradingRole>(99))),
                 std::invalid_argument);
    opts.startup_timeout = std::chrono::milliseconds::max();
    EXPECT_THROW((hft::TradingEndpoint(opts, hft::TradingRole::client)), std::invalid_argument);
    opts.startup_timeout = 60001ms;
    EXPECT_THROW((hft::TradingEndpoint(opts, hft::TradingRole::client)), std::invalid_argument);
    opts.startup_timeout = 0ms;
    EXPECT_THROW((hft::TradingEndpoint(opts, hft::TradingRole::client)), std::invalid_argument);
    opts.startup_timeout = 5s;
    opts.event_stream = opts.command_stream;
    EXPECT_THROW((hft::TradingEndpoint(opts, hft::TradingRole::client)), std::invalid_argument);
}
TEST(TradingIpc, DeferredRegistrationNonblockingPollingAndRawGatewayFrames) {
    const auto opts = options();
    hft::TradingEndpoint client(opts, hft::TradingRole::client, hft::ConnectionMode::deferred);
    hft::TradingEndpoint exchange(opts, hft::TradingRole::exchange, hft::ConnectionMode::deferred);
    client.wait_ready(deadline());
    exchange.wait_ready(deadline());
    ASSERT_TRUE(client.ready());
    ASSERT_TRUE(exchange.ready());
    std::array<char, 1024> storage{};
    EXPECT_EQ(exchange.poll_command_frame(storage), 0U);
    EXPECT_FALSE(client.poll_event());
    EXPECT_THROW(client.poll_command_frame(storage), std::logic_error);
    EXPECT_THROW(exchange.poll_event(), std::logic_error);
    client.send_command(order, deadline());
    std::size_t length = 0;
    const auto until = deadline();
    while (!length && hft::Clock::now() < until)
        length = exchange.poll_command_frame(storage);
    ASSERT_GT(length, 0U);
    EXPECT_EQ(hft::decode_command(std::span<char>(storage).first(length)),
              hft::OrderCommand{order});
    EXPECT_EQ(exchange.poll_command_frame(storage), 0U);
    exchange.send_event(events[0], deadline());
    std::optional<hft::OrderEvent> received;
    while (!received && hft::Clock::now() < until)
        received = client.poll_event();
    ASSERT_TRUE(received);
    EXPECT_EQ(*received, events[0]);
    EXPECT_FALSE(client.poll_event());

    const auto raw_opts = options();
    RawPeer raw(raw_opts, false);
    hft::TradingEndpoint raw_exchange(raw_opts, hft::TradingRole::exchange);
    std::array<char, 1> malformed{};
    raw.send(malformed);
    length = 0;
    const auto raw_until = deadline();
    while (!length && hft::Clock::now() < raw_until)
        length = raw_exchange.poll_command_frame(storage);
    EXPECT_EQ(length, 1U); // Framing succeeds; the gateway, not transport, owns SBE rejection.
}

TEST(TradingIpc, DeferredReadinessHasDeadlineAndRejectsInvalidMode) {
    const auto opts = options();
    EXPECT_THROW((hft::TradingEndpoint(opts, hft::TradingRole::client,
                                       static_cast<hft::ConnectionMode>(99))),
                 std::invalid_argument);
    hft::TradingEndpoint endpoint(opts, hft::TradingRole::client, hft::ConnectionMode::deferred);
    EXPECT_FALSE(endpoint.ready());
    EXPECT_THROW(endpoint.wait_ready(hft::Clock::now() + 20ms), std::runtime_error);
}
} // namespace
