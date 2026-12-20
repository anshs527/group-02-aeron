#pragma once

#include "hft/latency_histogram.hpp"
#include "hft/protocol.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <istream>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// Deterministic open-loop workload (issue #22, docs/experiments/workload.md). The generator
// turns a seed and a spec into a fixed command plan with scheduled send offsets.
// The runner sends on that schedule whatever the responses do, and accounts for
// every planned command. Neither part touches a transport or reads a clock.
namespace hft::workload {

using Nanos = std::uint64_t; // offset from the run start, in nanoseconds

enum class Profile : std::uint8_t { steady, burst };
enum class Phase : std::uint8_t { warmup = 0, measurement = 1, cleanup = 2 };
inline constexpr std::size_t phase_count = 3;
const char* phase_name(Phase phase);

struct Spec {
    std::string name;
    std::uint64_t seed{};
    std::uint32_t symbol_id{};
    std::uint32_t clients{}; // 1: client 1 only; 2: clients 1 and 2
    Profile profile{};
    std::uint64_t rate{};       // commands per second (the base rate for burst)
    std::uint64_t burst_rate{}; // burst profile only
    std::uint64_t burst_period_ms{};
    std::uint64_t burst_length_ms{};
    std::uint64_t warmup_ms{};
    std::uint64_t measure_ms{};
    std::uint64_t drain_ms{};
    std::uint64_t send_timeout_ms{};
    std::uint64_t response_timeout_ms{};
    std::uint64_t late_threshold_us{};
    std::uint32_t cancel_percent{};
    std::uint32_t unknown_cancel_percent{};
    std::int64_t price_min{};
    std::int64_t price_max{};
    std::uint64_t quantity_min{};
    std::uint64_t quantity_max{};
    std::uint64_t max_commands{};
};
// One `key=value` per line; `#` comment lines and blank lines are ignored. Every
// key is required (burst keys only with profile=burst); unknown or duplicate keys,
// malformed integers and inconsistent values throw std::invalid_argument.
Spec parse_spec(std::istream& input);
// Canonical text of every field in a fixed order; parse_spec(canonical) == spec.
std::string canonical(const Spec& spec);

struct PlannedCommand {
    Nanos scheduled;
    Phase phase;
    std::uint32_t sender;
    OrderCommand command;
};
struct Plan {
    std::vector<PlannedCommand> commands;
    std::uint64_t digest; // FNV-1a over scheduled offsets, senders and encoded frames
};
// Same spec, same plan, on every platform: own PRNG, integer arithmetic only.
Plan generate(const Spec& spec);

struct Counters {
    std::uint64_t scheduled = 0, sent = 0, send_failed = 0, send_timeouts = 0, unsent = 0;
    std::uint64_t accepted = 0, cancelled = 0, rejected = 0, timed_out = 0, outstanding = 0;
    std::uint64_t late_responses = 0, fills = 0;
    std::uint64_t late_sends = 0, lateness_sum_ns = 0, lateness_max_ns = 0;
    std::uint64_t responses = 0, response_sum_ns = 0, response_max_ns = 0;
    std::uint64_t first_send_ns = 0, last_send_ns = 0;
    std::uint64_t last_answer_ns = 0; // latest on-time answer; not in metadata counters
};

// Measurement-phase latency distributions (issue #23, docs/experiments/workload.md section 8).
// Nanoseconds on the trader's steady clock. A sample is recorded only for a
// command answered on time (OrderAccepted, OrderCancelled or OrderRejected within
// responseTimeoutMs); timeouts, late answers, failed and unsent sends never are.
enum class Outcome : std::uint8_t { accepted = 0, cancelled = 1, rejected = 2 };
inline constexpr std::size_t outcome_count = 3;
const char* outcome_name(Outcome outcome);
struct Latencies {
    LatencyHistogram partial_fill;
    LatencyHistogram final_fill;
    LatencyHistogram accepted_ack;                        // publication cohort, new orders only
    std::array<LatencyHistogram, outcome_count> response; // scheduled send -> answer
    std::array<LatencyHistogram, outcome_count> service;  // published send -> answer
    LatencyHistogram send_lag;                            // scheduled -> send attempt
    LatencyHistogram offer;                               // send attempt -> published
    // The three outcomes merged; built on demand, after the run.
    LatencyHistogram all_response() const;
    LatencyHistogram all_service() const;
};
// Lower bounds on how long the missing measurement answers were watched for, per
// latency clock (docs/experiments/workload.md section 8.2). A timed-out command was watched
// until the earlier of its response deadline (published + responseTimeoutMs) and
// drain end, so its answer, if any, took at least that long minus its send time
// (service) or its scheduled time (response). Each starts at responseTimeoutMs,
// the bound used for failed and unsent commands, and only ever decreases.
struct CensoringBounds {
    Nanos response;
    Nanos service;
};
// Reject reasons are 1..12 (protocol.md section 7); index 0 counts unknown values.
inline constexpr std::size_t reject_reason_slots = 13;

class Runner {
  public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;
    // Allocates every record and the correlation index here, before the run.
    Runner(Spec spec, Plan plan);
    void start(TimePoint now);
    // The next command whose scheduled time has come, or none. Late commands are
    // sent late, never skipped; only the send cutoff turns them into `unsent`.
    const PlannedCommand* due(TimePoint now) const;
    TimePoint send_deadline(TimePoint now) const;
    // `attempt` is when the send call started, `published` when Aeron accepted the
    // frame. The response timeout runs from `published`.
    void mark_sent(TimePoint attempt, TimePoint published);
    void mark_sent(TimePoint now) { mark_sent(now, now); }
    // The transport did not publish the command (deadline or closed publication).
    void mark_send_failed(TimePoint now, bool timeout);
    // recipient is the route the event arrived on, independent of its clientId.
    void on_event(std::uint32_t recipient, const OrderEvent& event, TimePoint now);
    // Applies response timeouts and the send cutoff.
    void tick(TimePoint now);
    // Planned work is over: everything sent or unsent, nothing outstanding, and
    // either every timed-out command answered late or the drain bound passed.
    bool settled(TimePoint now) const;
    // Queues one CancelOrder per sent NewOrder not known to be done, so the book
    // can end empty. Cleanup commands are accounted in Phase::cleanup.
    void begin_cleanup(TimePoint now);
    // Every cleanup command was sent and answered by the absolute cleanup deadline.
    bool cleanup_settled() const;
    // Cleanup ends at begin_cleanup + drainMs + responseTimeoutMs. No cleanup
    // command is due, and no send may block, past this absolute deadline.
    TimePoint cleanup_deadline() const;
    bool cleanup_expired(TimePoint now) const;

    bool failed() const { return !diagnostic_.empty(); }
    const std::string& diagnostic() const { return diagnostic_; }
    const Counters& counters(Phase phase) const {
        return counters_[static_cast<std::size_t>(phase)];
    }
    Counters total() const;
    const Latencies& latencies() const { return latencies_; }
    const CensoringBounds& censoring_bounds() const { return censoring_; }
    // On-time rejects of the phase by RejectReason value; they sum to `rejected`.
    const std::array<std::uint64_t, reject_reason_slots>& reject_reasons(Phase phase) const {
        return reject_reasons_[static_cast<std::size_t>(phase)];
    }
    // Empty when every invariant of docs/experiments/workload.md section 4 holds.
    std::string check_invariants() const;
    std::uint64_t events() const { return events_; }
    std::uint64_t response_digest() const { return response_digest_; }
    const Spec& spec() const { return spec_; }
    const Plan& plan() const { return plan_; }
    Nanos elapsed(TimePoint now) const;

  private:
    enum class State : std::uint8_t {
        planned,
        sent,
        send_failed,
        unsent,
        accepted,
        cancelled,
        rejected,
        timed_out
    };
    struct Record {
        Nanos sent_at = 0;
        State state = State::planned;
        bool answered_late = false;
        bool accept_seen = false;        // NewOrder: OrderAccepted arrived (on time or late)
        bool order_done = false;         // NewOrder: filled, cancelled or rejected
        std::uint64_t last_trade_id = 0; // NewOrder: trade IDs increase per order
        std::uint64_t filled = 0;        // NewOrder: quantity filled so far
    };
    struct Key {
        std::uint32_t client;
        std::uint64_t client_order_id;
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        std::size_t operator()(const Key& key) const noexcept;
    };
    Counters& counters_for(std::size_t index);
    Phase phase_of(std::size_t index) const;
    void fail(const std::string& reason);
    void index(std::size_t position);
    std::size_t* find(std::uint32_t client, std::uint64_t client_order_id);
    void answer(std::size_t position, State outcome, Nanos now, RejectReason reason = {});
    void censor(std::size_t position);
    Nanos drain_end() const;
    Nanos cleanup_end() const;

    Spec spec_;
    Plan plan_;
    std::vector<Record> records_;
    std::unordered_map<Key, std::size_t, KeyHash> index_;
    std::array<Counters, phase_count> counters_{};
    bool measured_send(Nanos sent) const {
        return sent >= spec_.warmup_ms * 1'000'000 &&
               sent < (spec_.warmup_ms + spec_.measure_ms) * 1'000'000;
    }
    Latencies latencies_;
    CensoringBounds censoring_{};
    std::array<std::array<std::uint64_t, reject_reason_slots>, phase_count> reject_reasons_{};
    std::array<std::uint64_t, 3> next_client_order_id_{};
    TimePoint start_{};
    std::size_t next_ = 0;
    std::size_t timeout_cursor_ = 0; // lowest index that may still be outstanding
    std::size_t planned_ = 0;        // size of the seeded plan, before cleanup commands
    std::size_t awaiting_late_ = 0;
    bool started_ = false;
    bool cleanup_ = false;
    Nanos cleanup_start_ = 0;
    std::uint64_t events_ = 0;
    std::size_t cleanup_answers_ = 0;
    std::uint64_t response_digest_;
    std::string diagnostic_;
};

// Key=value metadata for one run (docs/experiments/workload.md sections 5 and 8.4). `extra`
// lines such as the commit, host and start time are appended unchanged.
std::string metadata(const Runner& runner, const std::vector<std::string>& extra);
// Writes histograms.txt (lossless raw dump) and one <name>.hgrm percentile
// distribution per histogram into an existing directory. After the run only.
void write_histograms(const Runner& runner, const std::string& directory);
// One summary line per phase plus a total line, for logs and scripts.
std::string summary(const Runner& runner);

// Events read from one route per loop iteration before the next send. One
// command can produce several events (OrderAccepted plus fills), so reading one
// per iteration lets a backlog build after a stall and timestamps answers late.
// The cap keeps a flood of events from stopping sends altogether.
inline constexpr std::size_t drain_cap = 64;

// Reads up to `cap` events from one route, each timestamped as it is read.
// `poll` returns std::optional<OrderEvent>; `now` returns a Runner::TimePoint.
// Returns the number of events read. Reading stops once the runner has failed:
// the run is already lost, and local_workload.sh stops on the trader's failure
// status before it reconciles event counts or digests.
template <typename Poll, typename Now>
std::size_t drain_route(Runner& runner, std::uint32_t route, std::size_t cap, Poll&& poll,
                        Now&& now) {
    std::size_t received = 0;
    while (received < cap && !runner.failed()) {
        auto event = poll();
        if (!event)
            break;
        runner.on_event(route, *event, now());
        ++received;
    }
    return received;
}

// Drains every route once, up to `cap` events each. The route read first
// alternates on each call (`first` is the caller's state), as the exchange's
// polling does, so after a backlog one route's answers are not always
// timestamped up to `cap` events later than the other's. `poll(route)` reads
// route `route` (1-based). Returns the number of events read.
template <typename Poll, typename Now>
std::size_t drain_routes(Runner& runner, std::uint32_t routes, std::uint32_t& first,
                         std::size_t cap, Poll&& poll, Now&& now) {
    std::size_t received = 0;
    for (std::uint32_t i = 0; i < routes; ++i) {
        const std::uint32_t route = (first + i) % routes + 1;
        received += drain_route(runner, route, cap, [&] { return poll(route); }, now);
    }
    first = (first + 1) % routes;
    return received;
}
} // namespace hft::workload
