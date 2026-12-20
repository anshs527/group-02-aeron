#include "hft/workload.hpp"
#include "hft/service_counters.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <limits>
#include <map>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace hft::workload {
namespace {
constexpr std::uint64_t ns_per_ms = 1'000'000;
constexpr std::uint64_t ns_per_s = 1'000'000'000;
constexpr std::uint64_t fnv_offset = 14695981039346656037ULL;
constexpr std::uint64_t fnv_prime = 1099511628211ULL;
// Cancel targets that no client order ever uses: generated client order IDs stay
// far below 2^62, so these always produce UnknownOrder (matching-rules.md M-25).
constexpr std::uint64_t unknown_target_base = std::uint64_t{1} << 62;

[[noreturn]] void invalid(const std::string& reason) {
    throw std::invalid_argument("workload spec: " + reason);
}

// splitmix64: a fixed, documented generator, so the plan does not depend on the
// standard library's distribution implementations.
class Random {
  public:
    explicit Random(std::uint64_t seed) : state_(seed) {}
    std::uint64_t next() {
        auto z = (state_ += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    // Uniform in [0, n) by the multiply-high method; n > 0.
    std::uint64_t below(std::uint64_t n) {
        __extension__ using u128 = unsigned __int128;
        return static_cast<std::uint64_t>((static_cast<u128>(next()) * n) >> 64);
    }

  private:
    std::uint64_t state_;
};

void fold(std::uint64_t& hash, const void* data, std::size_t size) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= fnv_prime;
    }
}
void fold_integer(std::uint64_t& hash, std::uint64_t value, std::size_t width) {
    for (std::size_t i = 0; i < width; ++i) {
        const auto byte = static_cast<unsigned char>((value >> (8 * i)) & 0xffU);
        fold(hash, &byte, 1);
    }
}
template <typename Frame> void fold_frame(std::uint64_t& hash, const Frame& frame) {
    fold(hash, frame.data(), frame.size());
}
void fold_command(std::uint64_t& hash, const OrderCommand& command) {
    std::visit(
        [&](const auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, NewOrder>)
                fold_frame(hash, encode_order(value));
            else if constexpr (std::is_same_v<T, CancelOrder>)
                fold_frame(hash, encode_cancel_order(value));
            else
                fold_frame(hash, encode_replace_order(value));
        },
        command);
}
void fold_event(std::uint64_t& hash, const OrderEvent& event) {
    std::visit(
        [&](const auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, OrderAccepted>)
                fold_frame(hash, encode_order_accepted(value));
            else if constexpr (std::is_same_v<T, OrderRejected>)
                fold_frame(hash, encode_order_rejected(value));
            else if constexpr (std::is_same_v<T, OrderCancelled>)
                fold_frame(hash, encode_order_cancelled(value));
            else if constexpr (std::is_same_v<T, OrderExecuted>)
                fold_frame(hash, encode_order_executed(value));
            else
                fold_frame(hash, encode_order_replaced(value));
        },
        event);
}

std::uint64_t client_order_id_of(const OrderCommand& command) {
    return std::visit([](const auto& value) { return value.client_order_id; }, command);
}

struct Field {
    std::string value;
    bool used = false;
};
class Fields {
  public:
    explicit Fields(std::istream& input) {
        std::string line;
        std::size_t number = 0;
        while (std::getline(input, line)) {
            ++number;
            if (std::any_of(line.begin(), line.end(),
                            [](unsigned char c) { return c > 126 || c < 32; }))
                invalid("line " + std::to_string(number) + ": expected printable ASCII");
            if (line.empty() || line.front() == '#')
                continue;
            const auto equal = line.find('=');
            if (equal == std::string::npos || equal == 0 || equal + 1 == line.size() ||
                line.find_first_of(" =", equal + 1) != std::string::npos || line.find(' ') < equal)
                invalid("line " + std::to_string(number) + ": expected key=value");
            if (!values_.emplace(line.substr(0, equal), Field{line.substr(equal + 1)}).second)
                invalid("duplicate key " + line.substr(0, equal));
        }
        if (input.bad())
            invalid("read failure");
    }
    std::string text(const std::string& key) {
        const auto it = values_.find(key);
        if (it == values_.end())
            invalid("missing " + key);
        it->second.used = true;
        return it->second.value;
    }
    bool has(const std::string& key) const { return values_.contains(key); }
    template <typename T> T number(const std::string& key, T minimum, T maximum) {
        const auto value = text(key);
        T result{};
        const auto [end, error] =
            std::from_chars(value.data(), value.data() + value.size(), result);
        if (value.find_first_not_of("0123456789") != std::string::npos ||
            (value.size() > 1 && value.front() == '0') || error != std::errc{} ||
            end != value.data() + value.size() || result < minimum || result > maximum)
            invalid("invalid " + key + "=" + value);
        return result;
    }
    void finish() const {
        for (const auto& [key, field] : values_)
            if (!field.used)
                invalid("unknown key " + key);
    }

  private:
    std::map<std::string, Field> values_;
};
} // namespace

const char* outcome_name(Outcome outcome) {
    switch (outcome) {
    case Outcome::accepted: return "accepted";
    case Outcome::cancelled: return "cancelled";
    case Outcome::rejected: return "rejected";
    }
    return "unknown";
}

LatencyHistogram Latencies::all_response() const {
    LatencyHistogram all;
    for (const auto& h : response)
        all.add(h);
    return all;
}

LatencyHistogram Latencies::all_service() const {
    LatencyHistogram all;
    for (const auto& h : service)
        all.add(h);
    return all;
}

const char* phase_name(Phase phase) {
    switch (phase) {
    case Phase::warmup: return "warmup";
    case Phase::measurement: return "measurement";
    case Phase::cleanup: return "cleanup";
    }
    return "unknown";
}

Spec parse_spec(std::istream& input) {
    Fields f(input);
    Spec s;
    s.name = f.text("name");
    if (s.name.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
        std::string::npos)
        invalid("name must be letters, digits, '_' or '-'");
    constexpr auto u64_max = std::numeric_limits<std::uint64_t>::max();
    s.seed = f.number<std::uint64_t>("seed", 0, u64_max);
    s.symbol_id =
        f.number<std::uint32_t>("symbolId", 1, std::numeric_limits<std::uint32_t>::max() - 1);
    s.clients = f.number<std::uint32_t>("clients", 1, 2);
    const auto profile = f.text("profile");
    if (profile == "steady")
        s.profile = Profile::steady;
    else if (profile == "burst")
        s.profile = Profile::burst;
    else
        invalid("profile must be steady or burst");
    s.rate = f.number<std::uint64_t>("rate", 1, 1'000'000);
    if (s.profile == Profile::burst) {
        s.burst_rate = f.number<std::uint64_t>("burstRate", 1, 1'000'000);
        s.burst_period_ms = f.number<std::uint64_t>("burstPeriodMs", 2, 3'600'000);
        s.burst_length_ms = f.number<std::uint64_t>("burstLengthMs", 1, s.burst_period_ms - 1);
    }
    s.warmup_ms = f.number<std::uint64_t>("warmupMs", 0, 3'600'000);
    s.measure_ms = f.number<std::uint64_t>("measureMs", 1, 3'600'000);
    s.drain_ms = f.number<std::uint64_t>("drainMs", 1, 600'000);
    s.send_timeout_ms = f.number<std::uint64_t>("sendTimeoutMs", 1, 60'000);
    s.response_timeout_ms = f.number<std::uint64_t>("responseTimeoutMs", 1, 60'000);
    s.late_threshold_us = f.number<std::uint64_t>("lateThresholdUs", 0, 60'000'000);
    s.cancel_percent = f.number<std::uint32_t>("cancelPercent", 0, 100);
    s.unknown_cancel_percent = f.number<std::uint32_t>("unknownCancelPercent", 0, 100);
    if (s.cancel_percent + s.unknown_cancel_percent > 100)
        invalid("cancelPercent + unknownCancelPercent exceeds 100");
    s.price_min = f.number<std::int64_t>("priceMin", 1, std::int64_t{1} << 62);
    s.price_max = f.number<std::int64_t>("priceMax", s.price_min, std::int64_t{1} << 62);
    s.quantity_min = f.number<std::uint64_t>("quantityMin", 1, 1'000'000'000'000);
    s.quantity_max = f.number<std::uint64_t>("quantityMax", s.quantity_min, 1'000'000'000'000);
    s.max_commands = f.number<std::uint64_t>("maxCommands", 1, 10'000'000);
    f.finish();
    return s;
}

std::string canonical(const Spec& s) {
    std::ostringstream out;
    out << "name=" << s.name << "\nseed=" << s.seed << "\nsymbolId=" << s.symbol_id
        << "\nclients=" << s.clients
        << "\nprofile=" << (s.profile == Profile::steady ? "steady" : "burst")
        << "\nrate=" << s.rate << '\n';
    if (s.profile == Profile::burst)
        out << "burstRate=" << s.burst_rate << "\nburstPeriodMs=" << s.burst_period_ms
            << "\nburstLengthMs=" << s.burst_length_ms << '\n';
    out << "warmupMs=" << s.warmup_ms << "\nmeasureMs=" << s.measure_ms
        << "\ndrainMs=" << s.drain_ms << "\nsendTimeoutMs=" << s.send_timeout_ms
        << "\nresponseTimeoutMs=" << s.response_timeout_ms
        << "\nlateThresholdUs=" << s.late_threshold_us << "\ncancelPercent=" << s.cancel_percent
        << "\nunknownCancelPercent=" << s.unknown_cancel_percent << "\npriceMin=" << s.price_min
        << "\npriceMax=" << s.price_max << "\nquantityMin=" << s.quantity_min
        << "\nquantityMax=" << s.quantity_max << "\nmaxCommands=" << s.max_commands << '\n';
    return out.str();
}

Plan generate(const Spec& spec) {
    struct Segment {
        Nanos begin, end;
        std::uint64_t rate;
    };
    const Nanos warmup_end = spec.warmup_ms * ns_per_ms;
    const Nanos total = (spec.warmup_ms + spec.measure_ms) * ns_per_ms;
    std::vector<Segment> segments;
    if (spec.profile == Profile::steady) {
        segments.push_back({0, total, spec.rate});
    } else {
        const Nanos period = spec.burst_period_ms * ns_per_ms;
        const Nanos length = spec.burst_length_ms * ns_per_ms;
        for (Nanos begin = 0; begin < total; begin += period) {
            segments.push_back({begin, std::min(begin + length, total), spec.burst_rate});
            if (begin + length < total)
                segments.push_back({begin + length, std::min(begin + period, total), spec.rate});
        }
    }
    Random random(spec.seed);
    Plan plan{{}, fnv_offset};
    std::array<std::uint64_t, 3> next_id{0, 0, 0};
    std::array<std::vector<std::uint64_t>, 3> orders;
    for (const auto& segment : segments) {
        // The k-th arrival of a segment is at begin + floor(k * 1e9 / rate): exact
        // integer spacing that never drifts, restarting at each segment boundary.
        for (std::uint64_t k = 0;; ++k) {
            const Nanos at = segment.begin + k * ns_per_s / segment.rate;
            if (at >= segment.end)
                break;
            if (plan.commands.size() >= spec.max_commands)
                invalid("schedule exceeds maxCommands=" + std::to_string(spec.max_commands));
            const auto sender = spec.clients == 1 ? std::uint32_t{1}
                                                  : static_cast<std::uint32_t>(1 + random.below(2));
            const auto id = ++next_id[sender];
            const auto roll = random.below(100);
            OrderCommand command;
            if (roll < spec.unknown_cancel_percent) {
                command = CancelOrder{sender, id, unknown_target_base + plan.commands.size(),
                                      spec.symbol_id};
            } else if (roll < spec.unknown_cancel_percent + spec.cancel_percent &&
                       !orders[sender].empty()) {
                const auto target = orders[sender][random.below(orders[sender].size())];
                command = CancelOrder{sender, id, target, spec.symbol_id};
            } else {
                const auto side = random.below(2) == 0 ? Side::buy : Side::sell;
                const auto price =
                    spec.price_min +
                    static_cast<std::int64_t>(random.below(
                        static_cast<std::uint64_t>(spec.price_max - spec.price_min) + 1));
                const auto quantity =
                    spec.quantity_min + random.below(spec.quantity_max - spec.quantity_min + 1);
                command = NewOrder{sender, id, spec.symbol_id, side, price, quantity};
                orders[sender].push_back(id);
            }
            fold_integer(plan.digest, at, 8);
            fold_integer(plan.digest, sender, 4);
            fold_command(plan.digest, command);
            plan.commands.push_back(
                {at, at < warmup_end ? Phase::warmup : Phase::measurement, sender, command});
        }
    }
    // Burst segments are generated in time order, so the plan is already sorted.
    return plan;
}

std::size_t Runner::KeyHash::operator()(const Key& key) const noexcept {
    return std::hash<std::uint64_t>{}(key.client_order_id * 3 + key.client);
}

Runner::Runner(Spec spec, Plan plan)
    : spec_(std::move(spec)), plan_(std::move(plan)), response_digest_(fnv_offset) {
    censoring_.response = censoring_.service = spec_.response_timeout_ms * ns_per_ms;
    if (plan_.commands.empty())
        throw std::invalid_argument("workload: empty plan");
    planned_ = plan_.commands.size();
    std::size_t new_orders = 0;
    for (const auto& c : plan_.commands)
        new_orders += std::holds_alternative<NewOrder>(c.command) ? 1U : 0U;
    // Cleanup adds at most one cancel per NewOrder; reserve so nothing reallocates.
    plan_.commands.reserve(planned_ + new_orders);
    records_.reserve(planned_ + new_orders);
    records_.resize(planned_);
    index_.reserve(planned_ + new_orders);
    for (std::size_t i = 0; i < planned_; ++i) {
        const auto& c = plan_.commands[i];
        if (c.sender < 1 || c.sender > 2 ||
            (i > 0 && c.scheduled < plan_.commands[i - 1].scheduled))
            throw std::invalid_argument("workload: plan out of order or bad sender");
        index(i);
        auto& next = next_client_order_id_[c.sender];
        next = std::max(next, client_order_id_of(c.command) + 1);
        ++counters_for(i).scheduled;
    }
}

void Runner::index(std::size_t position) {
    const auto& c = plan_.commands[position];
    if (!index_.emplace(Key{c.sender, client_order_id_of(c.command)}, position).second)
        throw std::invalid_argument("workload: duplicate client order id in plan");
}

std::size_t* Runner::find(std::uint32_t client, std::uint64_t client_order_id) {
    const auto it = index_.find(Key{client, client_order_id});
    return it == index_.end() ? nullptr : &it->second;
}

Phase Runner::phase_of(std::size_t index) const { return plan_.commands[index].phase; }
Counters& Runner::counters_for(std::size_t index) {
    return counters_[static_cast<std::size_t>(phase_of(index))];
}

void Runner::fail(const std::string& reason) {
    if (diagnostic_.empty())
        diagnostic_ = reason;
}

Nanos Runner::elapsed(TimePoint now) const {
    if (!started_ || now <= start_)
        return 0;
    return static_cast<Nanos>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now - start_).count());
}

void Runner::start(TimePoint now) {
    if (started_)
        throw std::logic_error("workload: already started");
    start_ = now;
    started_ = true;
}

const PlannedCommand* Runner::due(TimePoint now) const {
    if (!started_ || failed() || next_ >= plan_.commands.size())
        return nullptr;
    if (!cleanup_) {
        if (next_ >= planned_)
            return nullptr;
        const auto at = elapsed(now);
        if (at < plan_.commands[next_].scheduled || at >= drain_end())
            return nullptr;
    } else if (elapsed(now) >= cleanup_end()) {
        return nullptr;
    }
    return &plan_.commands[next_];
}

Runner::TimePoint Runner::send_deadline(TimePoint now) const {
    const auto phase_end =
        cleanup_ ? cleanup_deadline() : start_ + std::chrono::nanoseconds(drain_end());
    return std::min(now + std::chrono::milliseconds(spec_.send_timeout_ms), phase_end);
}

void Runner::mark_sent(TimePoint attempt_time, TimePoint now) {
    if (next_ >= plan_.commands.size() || records_[next_].state != State::planned)
        throw std::logic_error("workload: no command to mark sent");
    const auto at = elapsed(now);
    if (phase_of(next_) == Phase::measurement) {
        // Allocation-free: the histograms were sized in the constructor.
        const auto attempt = elapsed(attempt_time);
        const auto planned_at = plan_.commands[next_].scheduled;
        latencies_.send_lag.record(attempt > planned_at ? attempt - planned_at : 0);
        latencies_.offer.record(at > attempt ? at - attempt : 0);
    }
    auto& record = records_[next_];
    record.state = State::sent;
    record.sent_at = at;
    auto& c = counters_for(next_);
    const auto scheduled = plan_.commands[next_].scheduled;
    const auto lateness = at > scheduled ? at - scheduled : 0;
    if (c.sent == 0)
        c.first_send_ns = at;
    c.last_send_ns = at;
    ++c.sent;
    ++c.outstanding;
    c.lateness_sum_ns += lateness;
    c.lateness_max_ns = std::max(c.lateness_max_ns, lateness);
    if (lateness > spec_.late_threshold_us * 1000)
        ++c.late_sends;
    ++next_;
}

void Runner::mark_send_failed(TimePoint, bool timeout) {
    if (next_ >= plan_.commands.size() || records_[next_].state != State::planned)
        throw std::logic_error("workload: no command to mark failed");
    records_[next_].state = State::send_failed;
    auto& c = counters_for(next_);
    ++c.send_failed;
    if (timeout)
        ++c.send_timeouts;
    ++next_;
}

void Runner::tick(TimePoint now) {
    const auto at = elapsed(now);
    const Nanos timeout = spec_.response_timeout_ms * ns_per_ms;
    // Sends happen in index order with nondecreasing times, so the oldest
    // outstanding command always has the lowest index.
    static_assert(std::is_unsigned_v<Nanos>);
    for (; timeout_cursor_ < next_; ++timeout_cursor_) {
        auto& record = records_[timeout_cursor_];
        if (record.state != State::sent)
            continue;
        if (at < (phase_of(timeout_cursor_) == Phase::cleanup ? cleanup_end() : drain_end()) &&
            at - record.sent_at <= timeout)
            break;
        record.state = State::timed_out;
        censor(timeout_cursor_);
        auto& c = counters_for(timeout_cursor_);
        --c.outstanding;
        ++c.timed_out;
        metrics::add(metrics::timeouts);
        ++awaiting_late_;
    }
    const auto limit = cleanup_ ? plan_.commands.size() : planned_;
    if (at >= (cleanup_ ? cleanup_end() : drain_end())) {
        for (; next_ < limit; ++next_) {
            records_[next_].state = State::unsent;
            ++counters_for(next_).unsent;
        }
    }
}

void Runner::answer(std::size_t position, State outcome, Nanos at, RejectReason reason) {
    auto& record = records_[position];
    auto& c = counters_for(position);
    const bool cleanup = phase_of(position) == Phase::cleanup;
    if (cleanup && at <= cleanup_end() &&
        (record.state == State::sent ||
         (record.state == State::timed_out && !record.answered_late)))
        ++cleanup_answers_;
    // An answer past the response timeout is late even if tick() has not yet
    // run since the deadline. Exactly at the deadline is still on time, as in tick().
    if (record.state == State::sent &&
        (at - record.sent_at > spec_.response_timeout_ms * ns_per_ms ||
         (cleanup ? at > cleanup_end() : at >= drain_end()))) {
        record.state = State::timed_out;
        censor(position);
        record.answered_late = true;
        --c.outstanding;
        ++c.timed_out;
        metrics::add(metrics::timeouts);
        ++c.late_responses;
        return;
    }
    if (record.state == State::sent) {
        record.state = outcome;
        --c.outstanding;
        if (outcome == State::accepted)
            ++c.accepted;
        else if (outcome == State::cancelled)
            ++c.cancelled;
        else
            ++c.rejected;
        const auto response = at - record.sent_at;
        ++c.responses;
        c.response_sum_ns += response;
        c.response_max_ns = std::max(c.response_max_ns, response);
        c.last_answer_ns = std::max(c.last_answer_ns, at);
        const auto phase = static_cast<std::size_t>(phase_of(position));
        if (outcome == State::rejected) {
            const auto slot = static_cast<std::size_t>(reason);
            ++reject_reasons_[phase][slot < reject_reason_slots ? slot : 0];
        }
        if (outcome == State::accepted && measured_send(record.sent_at))
            latencies_.accepted_ack.record(response);
        if (phase_of(position) == Phase::measurement) {
            const auto kind =
                static_cast<std::size_t>(outcome == State::accepted    ? Outcome::accepted
                                         : outcome == State::cancelled ? Outcome::cancelled
                                                                       : Outcome::rejected);
            const auto scheduled = plan_.commands[position].scheduled;
            latencies_.response[kind].record(at > scheduled ? at - scheduled : 0);
            latencies_.service[kind].record(response);
        }
    } else if (record.state == State::timed_out && !record.answered_late) {
        record.answered_late = true;
        ++c.late_responses;
        --awaiting_late_;
    } else {
        fail("response for command " + std::to_string(position) + " clientOrderId=" +
             std::to_string(client_order_id_of(plan_.commands[position].command)) +
             (record.state == State::planned || record.state == State::send_failed ||
                      record.state == State::unsent
                  ? " that was never sent"
                  : " that was already answered"));
    }
}

// A sent measurement command just timed out: it was watched until the earlier of
// its response deadline and drain end, the same thresholds tick() and answer()
// apply. Integer arithmetic only, so the measured loop stays allocation-free.
void Runner::censor(std::size_t position) {
    if (phase_of(position) != Phase::measurement)
        return;
    const auto sent_at = records_[position].sent_at;
    const auto deadline = std::min(sent_at + spec_.response_timeout_ms * ns_per_ms, drain_end());
    const auto scheduled = plan_.commands[position].scheduled;
    censoring_.service = std::min(censoring_.service, deadline > sent_at ? deadline - sent_at : 0);
    censoring_.response =
        std::min(censoring_.response, deadline > scheduled ? deadline - scheduled : 0);
}

void Runner::on_event(std::uint32_t recipient, const OrderEvent& event, TimePoint now) {
    if (!started_)
        throw std::logic_error("workload: event before start");
    ++events_;
    fold_integer(response_digest_, recipient, 4);
    fold_event(response_digest_, event);
    const auto at = elapsed(now);
    const auto client = std::visit([](const auto& e) { return e.client_id; }, event);
    if (client != recipient) {
        fail("event for clientId=" + std::to_string(client) + " arrived on route " +
             std::to_string(recipient));
        return;
    }
    const auto lookup = [&](std::uint64_t id, bool want_new_order) -> std::size_t* {
        auto* position = find(client, id);
        if (!position) {
            fail("event for unknown clientId=" + std::to_string(client) +
                 " clientOrderId=" + std::to_string(id));
            return nullptr;
        }
        if (std::holds_alternative<NewOrder>(plan_.commands[*position].command) != want_new_order) {
            fail("event type does not match command clientOrderId=" + std::to_string(id));
            return nullptr;
        }
        return position;
    };
    if (const auto* e = std::get_if<OrderAccepted>(&event)) {
        if (auto* p = lookup(e->client_order_id, true)) {
            if (records_[*p].accept_seen) {
                fail("duplicate OrderAccepted clientOrderId=" + std::to_string(e->client_order_id));
                return;
            }
            records_[*p].accept_seen = true;
            answer(*p, State::accepted, at);
        }
    } else if (const auto* e = std::get_if<OrderRejected>(&event)) {
        auto* p = find(client, e->client_order_id);
        if (!p) {
            fail("OrderRejected for unknown clientOrderId=" + std::to_string(e->client_order_id));
            return;
        }
        if (std::holds_alternative<NewOrder>(plan_.commands[*p].command))
            records_[*p].order_done = true;
        // A cleanup cancel must show its order is gone: UnknownOrder (it never
        // rested) or OrderAlreadyDone. Any other reject may leave it live.
        if (phase_of(*p) == Phase::cleanup && e->reason != RejectReason::unknown_order &&
            e->reason != RejectReason::order_already_done) {
            fail("cleanup cancel clientOrderId=" + std::to_string(e->client_order_id) +
                 " rejected with reason " + std::to_string(static_cast<unsigned>(e->reason)) +
                 "; its order may still rest");
            return;
        }
        answer(*p, State::rejected, at, e->reason);
    } else if (const auto* e = std::get_if<OrderCancelled>(&event)) {
        if (auto* p = lookup(e->cancel_client_order_id, false)) {
            const auto& request = std::get<CancelOrder>(plan_.commands[*p].command);
            if (e->orig_client_order_id != request.orig_client_order_id) {
                fail("OrderCancelled for clientOrderId=" + std::to_string(e->orig_client_order_id) +
                     " but cancel " + std::to_string(e->cancel_client_order_id) + " targeted " +
                     std::to_string(request.orig_client_order_id));
                return;
            }
            answer(*p, State::cancelled, at);
            if (auto* order = lookup(e->orig_client_order_id, true)) {
                if (!records_[*order].accept_seen)
                    fail("OrderCancelled before OrderAccepted clientOrderId=" +
                         std::to_string(e->orig_client_order_id));
                records_[*order].order_done = true;
            }
        }
    } else if (const auto* e = std::get_if<OrderExecuted>(&event)) {
        if (auto* p = lookup(e->client_order_id, true)) {
            if (!records_[*p].accept_seen) {
                fail("OrderExecuted before OrderAccepted clientOrderId=" +
                     std::to_string(e->client_order_id));
                return;
            }
            // Trade IDs increase, so a repeated or older trade ID is a duplicate fill.
            if (e->trade_id <= records_[*p].last_trade_id) {
                fail("duplicate OrderExecuted tradeId=" + std::to_string(e->trade_id) +
                     " clientOrderId=" + std::to_string(e->client_order_id));
                return;
            }
            // Nothing fills after the order is done (fully filled, cancelled or
            // rejected), and fills never add up to more than the order quantity.
            auto& record = records_[*p];
            if (record.order_done) {
                fail("OrderExecuted after the order was done tradeId=" +
                     std::to_string(e->trade_id) +
                     " clientOrderId=" + std::to_string(e->client_order_id));
                return;
            }
            const auto quantity = std::get<NewOrder>(plan_.commands[*p].command).quantity;
            if (e->fill_quantity > quantity - record.filled) {
                fail("OrderExecuted fills " + std::to_string(e->fill_quantity) + " of " +
                     std::to_string(quantity - record.filled) +
                     " remaining clientOrderId=" + std::to_string(e->client_order_id));
                return;
            }
            // leavesQuantity must be what this run's own fills leave, so a wrong
            // value can neither end the order early (cleanup would then skip a
            // resting remainder) nor keep a fully filled order open.
            const auto remaining = quantity - record.filled - e->fill_quantity;
            if (e->leaves_quantity != remaining) {
                fail("OrderExecuted leavesQuantity=" + std::to_string(e->leaves_quantity) +
                     " but " + std::to_string(remaining) +
                     " remain after this fill tradeId=" + std::to_string(e->trade_id) +
                     " clientOrderId=" + std::to_string(e->client_order_id));
                return;
            }
            record.last_trade_id = e->trade_id;
            if (at < record.sent_at) {
                fail("fill precedes publication");
                return;
            }
            if (measured_send(record.sent_at)) {
                auto& histogram = remaining ? latencies_.partial_fill : latencies_.final_fill;
                histogram.record(at - record.sent_at);
            }
            record.filled += e->fill_quantity;
            ++counters_for(*p).fills;
            if (remaining == 0)
                record.order_done = true;
        }
    } else {
        fail("unexpected OrderReplaced: the workload sends no ReplaceOrder");
    }
}

bool Runner::settled(TimePoint now) const {
    if (cleanup_ || next_ < planned_)
        return false;
    for (const auto& c : counters_)
        if (c.outstanding != 0)
            return false;
    return awaiting_late_ == 0 || elapsed(now) >= drain_end();
}

void Runner::begin_cleanup(TimePoint now) {
    if (cleanup_ || next_ < planned_)
        throw std::logic_error("workload: cleanup before the plan is settled");
    cleanup_ = true;
    cleanup_start_ = elapsed(now);
    for (std::size_t i = 0; i < planned_; ++i) {
        const auto* order = std::get_if<NewOrder>(&plan_.commands[i].command);
        const auto state = records_[i].state;
        if (!order || records_[i].order_done ||
            (state != State::accepted && state != State::timed_out))
            continue;
        // A timed-out order may never have reached the book; its cancel is then
        // answered with UnknownOrder, which is still a complete answer.
        const auto sender = plan_.commands[i].sender;
        const auto id = next_client_order_id_[sender]++;
        plan_.commands.push_back(
            {cleanup_start_, Phase::cleanup, sender,
             CancelOrder{sender, id, order->client_order_id, spec_.symbol_id}});
        records_.emplace_back();
        index(plan_.commands.size() - 1);
        ++counters_[static_cast<std::size_t>(Phase::cleanup)].scheduled;
    }
}

bool Runner::cleanup_settled() const {
    return cleanup_ && !failed() && cleanup_answers_ == counters(Phase::cleanup).scheduled;
}

Nanos Runner::drain_end() const {
    return (spec_.warmup_ms + spec_.measure_ms + spec_.drain_ms) * ns_per_ms;
}

Nanos Runner::cleanup_end() const {
    return cleanup_start_ + (spec_.drain_ms + spec_.response_timeout_ms) * ns_per_ms;
}

Runner::TimePoint Runner::cleanup_deadline() const {
    if (!cleanup_)
        throw std::logic_error("workload: no cleanup deadline before cleanup");
    return start_ + std::chrono::nanoseconds(cleanup_end());
}

bool Runner::cleanup_expired(TimePoint now) const {
    return cleanup_ && elapsed(now) >= cleanup_end();
}

Counters Runner::total() const {
    Counters t;
    for (const auto& c : counters_) {
        t.scheduled += c.scheduled;
        t.sent += c.sent;
        t.send_failed += c.send_failed;
        t.send_timeouts += c.send_timeouts;
        t.unsent += c.unsent;
        t.accepted += c.accepted;
        t.cancelled += c.cancelled;
        t.rejected += c.rejected;
        t.timed_out += c.timed_out;
        t.outstanding += c.outstanding;
        t.late_responses += c.late_responses;
        t.fills += c.fills;
        t.late_sends += c.late_sends;
        t.lateness_sum_ns += c.lateness_sum_ns;
        t.lateness_max_ns = std::max(t.lateness_max_ns, c.lateness_max_ns);
        t.responses += c.responses;
        t.response_sum_ns += c.response_sum_ns;
        t.response_max_ns = std::max(t.response_max_ns, c.response_max_ns);
    }
    return t;
}

std::string Runner::check_invariants() const {
    std::ostringstream out;
    std::array<std::uint64_t, phase_count> pending{};
    for (std::size_t i = next_; i < plan_.commands.size(); ++i)
        ++pending[static_cast<std::size_t>(phase_of(i))];
    for (std::size_t p = 0; p < phase_count; ++p) {
        const auto& c = counters_[p];
        const auto* name = phase_name(static_cast<Phase>(p));
        if (c.scheduled != c.sent + c.send_failed + c.unsent + pending[p])
            out << name << ": scheduled != sent + sendFailed + unsent + pending; ";
        if (c.sent != c.accepted + c.cancelled + c.rejected + c.timed_out + c.outstanding)
            out << name << ": sent != accepted + cancelled + rejected + timedOut + outstanding; ";
        if (c.send_timeouts > c.send_failed)
            out << name << ": sendTimeouts > sendFailed; ";
        if (c.late_responses > c.timed_out)
            out << name << ": lateResponses > timedOut; ";
        if (c.responses != c.accepted + c.cancelled + c.rejected)
            out << name << ": responses != accepted + cancelled + rejected; ";
        std::uint64_t reasons = 0;
        for (const auto n : reject_reasons_[p])
            reasons += n;
        if (reasons != c.rejected)
            out << name << ": reject reasons != rejected; ";
    }
    // Every on-time measurement answer is one sample of its outcome; every
    // measurement send is one send-lag and one offer sample. Overflow is counted
    // with the samples, so nothing disappears, but it still fails the run.
    const auto& m = counters_[static_cast<std::size_t>(Phase::measurement)];
    const std::array<std::uint64_t, outcome_count> answered{m.accepted, m.cancelled, m.rejected};
    bool overflow = latencies_.send_lag.overflow() + latencies_.offer.overflow() != 0;
    for (std::size_t o = 0; o < outcome_count; ++o) {
        const auto* name = outcome_name(static_cast<Outcome>(o));
        const auto& response = latencies_.response[o];
        const auto& service = latencies_.service[o];
        if (response.count() + response.overflow() != answered[o])
            out << "measurement: response." << name << " samples != " << name << "; ";
        if (service.count() + service.overflow() != answered[o])
            out << "measurement: service." << name << " samples != " << name << "; ";
        overflow = overflow || response.overflow() + service.overflow() != 0;
    }
    if (latencies_.send_lag.count() + latencies_.send_lag.overflow() != m.sent)
        out << "measurement: sendLag samples != sent; ";
    if (latencies_.offer.count() + latencies_.offer.overflow() != m.sent)
        out << "measurement: offer samples != sent; ";
    if (overflow || latencies_.accepted_ack.overflow() || latencies_.partial_fill.overflow() ||
        latencies_.final_fill.overflow())
        out << "measurement: latency above histogram.highestNs (overflow); ";
    return out.str();
}

namespace {
void put_counters(std::ostream& out, const std::string& prefix, const Counters& c) {
    out << prefix << "scheduled=" << c.scheduled << '\n'
        << prefix << "sent=" << c.sent << '\n'
        << prefix << "sendFailed=" << c.send_failed << '\n'
        << prefix << "sendTimeouts=" << c.send_timeouts << '\n'
        << prefix << "unsent=" << c.unsent << '\n'
        << prefix << "accepted=" << c.accepted << '\n'
        << prefix << "cancelled=" << c.cancelled << '\n'
        << prefix << "rejected=" << c.rejected << '\n'
        << prefix << "timedOut=" << c.timed_out << '\n'
        << prefix << "outstanding=" << c.outstanding << '\n'
        << prefix << "lateResponses=" << c.late_responses << '\n'
        << prefix << "fills=" << c.fills << '\n'
        << prefix << "lateSends=" << c.late_sends << '\n'
        << prefix << "latenessSumNs=" << c.lateness_sum_ns << '\n'
        << prefix << "latenessMaxNs=" << c.lateness_max_ns << '\n'
        << prefix << "responses=" << c.responses << '\n'
        << prefix << "responseSumNs=" << c.response_sum_ns << '\n'
        << prefix << "responseMaxNs=" << c.response_max_ns << '\n';
}
} // namespace

namespace {
const char* reject_reason_name(std::size_t slot) {
    static constexpr std::array<const char*, reject_reason_slots> names{
        "unknownValue",           "malformedMessage", "unsupportedVersion", "unknownClient",
        "unknownSymbol",          "invalidSide",      "invalidPrice",       "invalidQuantity",
        "duplicateClientOrderId", "unknownOrder",     "orderAlreadyDone",   "throttled",
        "internalError"};
    return names[slot];
}

std::string value_or_none(const LatencyHistogram& h,
                          std::uint64_t (LatencyHistogram::*get)() const) {
    return h.count() == 0 ? std::string("none") : std::to_string((h.*get)());
}

// Distribution statistics in ns. An empty histogram reports `none`, never 0.
void put_histogram(std::ostream& out, const std::string& name, const LatencyHistogram& h) {
    const auto prefix = "latency." + name + ".";
    out << prefix << "count=" << h.count() << '\n'
        << prefix << "overflow=" << h.overflow() << '\n'
        << prefix << "overflowMaxNs=" << h.overflow_max() << '\n'
        << prefix << "min=" << value_or_none(h, &LatencyHistogram::min) << '\n';
    if (h.count() == 0) {
        out << prefix << "mean=none\n";
    } else {
        out << prefix << "mean=" << static_cast<std::uint64_t>(h.mean() + 0.5) << '\n';
    }
    for (const auto& [label, q] : {std::pair{"p50", p50}, std::pair{"p95", p95},
                                   std::pair{"p99", p99}, std::pair{"p999", p999}})
        out << prefix << label << '='
            << (h.count() == 0 ? std::string("none") : std::to_string(h.percentile(q))) << '\n';
    out << prefix << "max=" << value_or_none(h, &LatencyHistogram::max) << '\n';
}

// Percentiles over every command that should have had an answer, counting the
// unanswered ones as worse than any recorded sample (docs/experiments/workload.md 8.2).
void put_censored(std::ostream& out, const std::string& name, const LatencyHistogram& h,
                  std::uint64_t denominator, std::uint64_t bound) {
    const auto prefix = "latency." + name + ".";
    out << prefix << "denominator=" << denominator << '\n'
        << prefix << "censorBoundNs=" << bound << '\n';
    for (const auto& [label, q] :
         {std::pair{"p50", p50}, std::pair{"p95", p95}, std::pair{"p99", p99}}) {
        const auto value = h.censored_percentile(q, denominator, bound);
        out << prefix << label << ".all=" << (value ? std::to_string(*value) : "unobserved")
            << '\n';
    }
}
} // namespace

std::string metadata(const Runner& runner, const std::vector<std::string>& extra) {
    std::ostringstream out;
    out << "# Workload run metadata (docs/experiments/workload.md sections 5 and 8). Times are "
           "nanoseconds\n"
           "# from the run start on the trader's steady clock; rates are commands per second.\n"
        << "format=2\n";
    std::istringstream spec(canonical(runner.spec()));
    std::string line;
    while (std::getline(spec, line))
        out << "spec." << line << '\n';
    out << "planDigest=" << runner.plan().digest << "\nresponseDigest=" << runner.response_digest()
        << "\nevents=" << runner.events() << '\n';
    const auto& measured = runner.counters(Phase::measurement);
    const auto& s = runner.spec();
    out << "offeredRate=" << measured.scheduled * 1000 / s.measure_ms << '\n';
    const auto span = measured.last_send_ns - measured.first_send_ns;
    out << "achievedSendRate="
        << (measured.sent > 1 && span > 0 ? (measured.sent - 1) * ns_per_s / span : 0) << '\n';
    const auto wall = measured.responses > 0 && measured.last_answer_ns > measured.first_send_ns
                          ? measured.last_answer_ns - measured.first_send_ns
                          : 0;
    out << "measurementWallNs=" << wall << '\n'
        << "achievedAnswerRate=" << (wall > 0 ? measured.responses * ns_per_s / wall : 0) << '\n';
    for (std::size_t p = 0; p < phase_count; ++p)
        put_counters(out, std::string(phase_name(static_cast<Phase>(p))) + ".",
                     runner.counters(static_cast<Phase>(p)));
    put_counters(out, "total.", runner.total());
    for (std::size_t p = 0; p < phase_count; ++p) {
        const auto& reasons = runner.reject_reasons(static_cast<Phase>(p));
        for (std::size_t r = 0; r < reject_reason_slots; ++r)
            if (reasons[r] != 0)
                out << phase_name(static_cast<Phase>(p)) << ".rejected." << reject_reason_name(r)
                    << '=' << reasons[r] << '\n';
    }
    const auto& l = runner.latencies();
    out << "latency.unit=ns\n"
           "latency.clock=steady_clock(CLOCK_MONOTONIC)\n"
           "latency.origin=runStart\n"
           "latency.phase=measurement\n"
           "latency.sampleCompletes=OrderAccepted|OrderCancelled|OrderRejected within "
           "responseTimeoutMs\n"
           "latency.excluded=timedOut,lateResponses,sendFailed,unsent,warmup,cleanup\n"
           "latency.correction=none\n"
        << "histogram.lowestNs=" << LatencyHistogram::default_lowest_ns << '\n'
        << "histogram.highestNs=" << LatencyHistogram::default_highest_ns << '\n'
        << "histogram.significantDigits=" << LatencyHistogram::default_significant_digits << '\n';
    // A numeric .all percentile must be no worse than every missing answer: use
    // the shortest time any missing command was actually watched on each clock.
    const auto& bounds = runner.censoring_bounds();
    const auto response_all = l.all_response();
    const auto service_all = l.all_service();
    put_histogram(out, "response.all", response_all);
    put_censored(out, "response.all", response_all, measured.scheduled, bounds.response);
    put_histogram(out, "service.all", service_all);
    put_censored(out, "service.all", service_all, measured.sent, bounds.service);
    for (std::size_t o = 0; o < outcome_count; ++o) {
        const std::string name = outcome_name(static_cast<Outcome>(o));
        put_histogram(out, "response." + name, l.response[o]);
        put_histogram(out, "service." + name, l.service[o]);
    }
    put_histogram(out, "fill.partial", l.partial_fill);
    put_histogram(out, "fill.final", l.final_fill);
    put_histogram(out, "ack.accepted", l.accepted_ack);
    put_histogram(out, "sendLag", l.send_lag);
    put_histogram(out, "offer", l.offer);
    const auto invariants = runner.check_invariants();
    out << "invariants=" << (invariants.empty() ? "ok" : invariants) << '\n';
    out << "diagnostic=" << (runner.failed() ? runner.diagnostic() : "none") << '\n';
    for (const auto& line_text : extra)
        out << line_text << '\n';
    return out.str();
}

void write_histograms(const Runner& runner, const std::string& directory) {
    const auto& l = runner.latencies();
    std::vector<std::pair<std::string, const LatencyHistogram*>> all;
    const auto response_all = l.all_response();
    const auto service_all = l.all_service();
    all.emplace_back("response.all", &response_all);
    all.emplace_back("service.all", &service_all);
    for (std::size_t o = 0; o < outcome_count; ++o) {
        const std::string name = outcome_name(static_cast<Outcome>(o));
        all.emplace_back("response." + name, &l.response[o]);
        all.emplace_back("service." + name, &l.service[o]);
    }
    all.emplace_back("fill.partial", &l.partial_fill);
    all.emplace_back("fill.final", &l.final_fill);
    all.emplace_back("ack.accepted", &l.accepted_ack);
    all.emplace_back("sendLag", &l.send_lag);
    all.emplace_back("offer", &l.offer);
    std::ostringstream raw;
    raw << "# Raw latency histograms (docs/experiments/workload.md section 8.3): one block per "
           "histogram,\n"
           "# '<lowestEquivalentValueNs> <count>' per non-empty bucket. Measurement phase only.\n";
    for (const auto& [name, h] : all) {
        h->write_raw(raw, name);
        const auto path = directory + "/" + name + ".hgrm";
        std::FILE* file = std::fopen(path.c_str(), "w");
        if (!file)
            throw std::runtime_error("cannot open " + path);
        const bool written = h->write_percentiles(file);
        if (std::fclose(file) != 0 || !written)
            throw std::runtime_error("cannot write " + path);
    }
    const auto path = directory + "/histograms.txt";
    std::FILE* file = std::fopen(path.c_str(), "w");
    if (!file)
        throw std::runtime_error("cannot open " + path);
    const auto text = raw.str();
    const bool written = std::fwrite(text.data(), 1, text.size(), file) == text.size();
    if (std::fclose(file) != 0 || !written)
        throw std::runtime_error("cannot write " + path);
}

std::string summary(const Runner& runner) {
    std::ostringstream out;
    const auto line = [&](const std::string& name, const Counters& c) {
        out << "WORKLOAD phase=" << name << " scheduled=" << c.scheduled << " sent=" << c.sent
            << " sendFailed=" << c.send_failed << " unsent=" << c.unsent
            << " accepted=" << c.accepted << " cancelled=" << c.cancelled
            << " rejected=" << c.rejected << " timedOut=" << c.timed_out
            << " outstanding=" << c.outstanding << " lateResponses=" << c.late_responses
            << " fills=" << c.fills << " lateSends=" << c.late_sends
            << " latenessMaxNs=" << c.lateness_max_ns << '\n';
    };
    for (std::size_t p = 0; p < phase_count; ++p)
        line(phase_name(static_cast<Phase>(p)), runner.counters(static_cast<Phase>(p)));
    line("total", runner.total());
    const auto& l = runner.latencies();
    const auto latency = [&](const std::string& name, const LatencyHistogram& h) {
        out << "WORKLOAD latency=" << name << " unit=ns count=" << h.count()
            << " overflow=" << h.overflow();
        if (h.count() != 0)
            out << " p50=" << h.percentile(p50) << " p95=" << h.percentile(p95)
                << " p99=" << h.percentile(p99) << " max=" << h.max();
        out << '\n';
    };
    latency("response.all", l.all_response());
    latency("service.all", l.all_service());
    latency("sendLag", l.send_lag);
    latency("offer", l.offer);
    return out.str();
}
} // namespace hft::workload
