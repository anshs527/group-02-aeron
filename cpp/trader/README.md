# Scripted trading client (issue #11)

`hft_scripted_client` is a C++20 library for the deterministic acceptance
scenario. It links to `hft_common`, with no Aeron or matching-engine dependency.
Issue #16 adds the `scripted_trader` executable and local launcher; see
[local trading](../../docs/operations/local-trading.md). Issue #17 adds the live book check
in `local_exchange --fixture` and the wrong-book and exchange-crash scenarios.

Issue #22 extends the trader side with an open-loop workload generator: the
library `hft_workload` (`include/hft/workload.hpp`) builds a seeded command plan
and accounts for every command, and `workload_trader` sends that plan on its own
schedule over the same two client routes. See [workload](../../docs/experiments/workload.md).
The scripted client itself is unchanged and remains closed-loop: it sends a step
only after the previous step's gate.

## Loading a scenario

Include `hft/scripted_client.hpp` and call `hft::parse_scenario(std::istream&)`.
The parser returns an owning `Scenario` with read-only access to its name,
version, symbol, requirements and steps. It rejects malformed input with
`std::invalid_argument` containing the source line. Parse the complete fixture
before creating any transport or submitting any command.

The supported ASCII/LF grammar is documented in
[the fixture README](../../tests/fixtures/acceptance/README.md). Schema 421
versions 1 and 2 are accepted for NewOrder, CancelOrder, OrderAccepted,
OrderExecuted, OrderCancelled and OrderRejected. Version 2 fixtures may also
use ReplaceOrder, OrderReplaced, and OrderRejected with
`requestType=ReplaceOrder` (issue #38). A rejection that the fixture does not
expect fails the scenario like any other mismatch.
Identifiers, prices and quantities are range-checked integers. Signs, leading
zeros, fractional values, missing/extra fields and unknown enums are errors.
Zero is allowed for execution and OrderReplaced leaves and book resting counts
only.

`requires:` metadata retains pending-review assumptions; `pending=` references
must resolve. Parsing does not approve those decisions. Book snapshots and
source lines are retained for other consumers; this client does not observe or
verify the exchange book. `local_exchange --fixture` reuses this parser to check
the live book after each command (issue #17). The supplied fixture assumes a fresh engine with
order/trade IDs starting at 1 and valid symbol 1 configuration.

## Driving the client

1. Construct `ScriptedClient` with the parsed scenario. Its initial status is
   `not_started`. Scenario storage and response bookkeeping are allocated here
   or during parsing, before execution.
2. Call `start(now, step_timeout)` once, with a positive `steady_clock` duration.
3. When status is `pending_send`, `pending_command()` returns a pointer to the
   immutable sender/message. Repeated retrieval does not advance the script.
   A transport must retry the same command on backpressure within the current
   step deadline, or call `fail_send(reason)`. Do not resubmit after acceptance.
4. Call `mark_sent(now)` exactly once when transport accepts the command. This
   changes status to `awaiting_responses`; it does not acknowledge the order.
5. Pass each reply to `on_event(recipient, event, now)`. The recipient must come
   from the independently identified delivery route, not from the message's
   own `client_id`. All fields must match the next expected response for that
   client. Responses to different clients may interleave freely.
6. Poll `check_timeout(now)` even when no responses arrive. Completing every
   response in a gate exposes the next command; the last gate completes the
   scenario. Inspect `status()` and `diagnostic()` after each operation.

Supply nondecreasing times from the same steady clock. Each step's fixed
absolute deadline starts when its command becomes pending, covering both
submission and replies; partial progress does not extend it. Arrival exactly
at the deadline fails. The next step starts its deadline at the timestamp of
the preceding gate's last response. Duration/deadline overflow fails clearly.
The transport adapter must use that same deadline for bounded submission.
`pending_command()` does not read the clock; call `check_timeout` before sending.

Wrong, duplicate, premature, misrouted or late replies fail the client.
Mismatch diagnostics include the step, fixture response ref/line, recipient,
and every expected/actual message field. Timeout diagnostics list missing refs.
The first failure is retained and no subsequent operation revives the client.
Restart by constructing a new client. An event delivered after completion also
fails; detecting traffic that has not yet arrived is the live runner's job.
Do not call methods on moved-from clients.

Normal execution does not allocate or synchronously log. Failure diagnostics
may allocate; this is a correctness tool, not a measured performance workload.

## Verification

```bash
bash scripts/format.sh --check
cmake --preset debug
cmake --build --preset debug
ctest --preset debug -L client
ctest --preset debug -L unit
```

Repeat configure/build/unit tests with `release` and `asan`. The client tests
load the real fixture through a CMake-provided absolute path, so they do not
depend on the working directory. Tests use deterministic responses and supplied
timestamps, without sleeps or transport. They cover strict parsing, legal
cross-client interleavings, field mutations, duplicate/wrong responses,
submission failures and exact deadline boundaries.

# Market-data consumer (issue #21)

`hft_market_data_consumer` rebuilds the aggregate book for one symbol from the
market-data feed (schema 422). It links only `hft_market_data`; the Aeron
reader is `md::Subscriptions` in `hft_market_data_transport`. Behaviour,
recovery, the snapshot cross-check, and the default limits are documented in
[market data](../../docs/architecture/market-data.md#consumer-issue-21).

Typical loop:

```cpp
hft::md::Subscriptions feed(aeron_dir, 3001, 3002, std::chrono::seconds(5));
hft::md::Consumer book(symbol_id, session_id, hft::Clock::now());
std::array<char, 64> storage{};
for (;;) {
    for (auto stream : {hft::md::FeedStream::incremental, hft::md::FeedStream::snapshot}) {
        auto frame = feed.poll(stream, storage);
        if (frame.invalid) book.on_malformed(hft::Clock::now());
        else if (frame.size) book.on_frame(std::span(storage).first(frame.size), hft::Clock::now());
    }
    book.tick(hft::Clock::now());
    if (book.synchronized()) { /* read book.best_bid(), book.levels(), ... */ }
}
```

Tests: `ctest --preset debug -R market_data_consumer --output-on-failure` runs
the unit tests (including a randomized order book -> publisher -> lossy channel
-> consumer comparison) and the native-driver IPC tests.
