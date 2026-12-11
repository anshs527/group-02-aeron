# Open-loop workload (issue #22)

`workload_trader` drives the real trading loop (`local_exchange` over Aeron)
with a seeded, open-loop command plan. Commands are sent at their scheduled
times whatever the responses do, and every planned command is accounted for.
This is roadmap task 6's workload part. Latency histograms (HdrHistogram) are
not part of it, and `docs/dependencies.md` still defers them.

The generator and the accounting live in the transport-free library
`hft_workload` (`cpp/trader/include/hft/workload.hpp`). The executable
`cpp/tools/workload_trader` connects them to two `TradingEndpoint` client
routes, the same routes `scripted_trader` uses.

## 1. Spec file

One `key=value` per line. Lines starting with `#` and blank lines are ignored.
Every key is required; unknown, duplicate or malformed keys are errors.
Integers are decimal with no sign or leading zeros. Times are milliseconds
(`...Ms`) or microseconds (`...Us`). Prices are integer ticks and quantities
integer units; nothing is floating point.

| Key | Range | Meaning |
| --- | --- | --- |
| `name` | letters, digits, `_`, `-` | label copied into metadata |
| `seed` | 0..2^64−1 | generator seed |
| `symbolId` | 1..2^32−2 | the demo exchange supports symbol 1 |
| `clients` | 1 or 2 | 1 sends from client 1 only; 2 picks a client per command |
| `profile` | `steady` or `burst` | arrival schedule |
| `rate` | 1..1 000 000 | commands per second (the base rate for `burst`) |
| `burstRate` | 1..1 000 000 | burst only: rate inside a burst |
| `burstPeriodMs` | 2..3 600 000 | burst only: a burst starts every period |
| `burstLengthMs` | 1..period−1 | burst only: burst duration |
| `warmupMs` | 0..3 600 000 | warm-up window |
| `measureMs` | 1..3 600 000 | measurement window, after warm-up |
| `drainMs` | 1..600 000 | bounded drain after measurement |
| `sendTimeoutMs` | 1..60 000 | how long one send may retry under backpressure |
| `responseTimeoutMs` | 1..60 000 | answer deadline after a send |
| `lateThresholdUs` | 0..60 000 000 | a send later than this counts as a late send |
| `cancelPercent` | 0..100 | cancels of the client's own earlier orders |
| `unknownCancelPercent` | 0..100 − cancelPercent | cancels of IDs never used, always rejected UnknownOrder |
| `priceMin`, `priceMax` | 1..2^62 | NewOrder price band, inclusive |
| `quantityMin`, `quantityMax` | 1..10^12 | NewOrder quantity range, inclusive |
| `maxCommands` | 1..10 000 000 | the plan may not exceed this |

Examples are in `tests/fixtures/workload/`.

## 2. Plan generation

- **Schedule.** Times are integer nanoseconds from the run start. A schedule is
  a list of segments with a rate: `steady` is one segment covering warm-up and
  measurement; `burst` alternates a `burstRate` segment of `burstLengthMs` and a
  `rate` segment for the rest of each period. The k-th arrival of a segment is
  at `begin + floor(k × 10^9 / rate)`, so spacing never drifts and each segment
  starts with an arrival. The schedule does not depend on the seed.
- **Phase.** A command belongs to warm-up if its *scheduled* time is before
  `warmupMs`, otherwise to measurement. A late send never changes its phase.
- **Commands.** A splitmix64 generator seeded with `seed` picks, per arrival,
  the client (when `clients=2`), the kind, and the side, price and quantity.
  The multiply-high method maps values to ranges. No standard-library
  distribution is used, so the plan is the same on every compiler and
  architecture. Client order IDs are 1, 2, 3, ... per client. A cancel of an
  own order picks one of the client's earlier NewOrders, without looking at
  responses; if it has filled already, the exchange answers OrderAlreadyDone.
  Unknown-target cancels use `2^62 + index`, which no order ever uses.
- **Plan digest.** FNV-1a over each command's scheduled time, sender and
  encoded SBE frame. Same spec, same digest; the unit tests pin a golden value.

## 3. Sending and the run

One thread runs a loop: read up to `drain_cap` events from each route
(`cpp/trader/include/hft/workload.hpp`), apply timeouts, then send at most one
due command. One command can produce several events (OrderAccepted plus fills),
so reading only one per route per iteration would let a backlog build after a
stall and timestamp answers late; the cap keeps a flood of events from stopping
sends. The route read first alternates on each iteration, as in the exchange,
so neither client's answers are always read after the other's backlog. A command is due once its scheduled time has
passed. A command whose time has passed is sent late, never skipped, and its
lateness (actual minus scheduled send time) is recorded. The actual send time
is taken when `send_command` returns, after Aeron accepted the frame.

`send_command` retries a backpressured offer until `sendTimeoutMs`
(AGENTS.md: retry within a deadline or report failure). A send that is not
published in time, or whose publication is closed, is `send_failed` and is
never retried. While a send blocks, the loop does not poll; events wait in the
Aeron subscription.

Phases of one run:

1. **Warm-up and measurement:** send on schedule.
2. **Drain:** commands still unsent when `warmupMs + measureMs + drainMs` passes
   become `unsent`. The run waits until nothing is outstanding and every
   timed-out command has been answered late, or until the drain bound.
3. **Cleanup:** one CancelOrder per sent NewOrder not known to be done (filled,
   cancelled or rejected), with fresh client order IDs, so `local_exchange` ends
   with an empty book. Cleanup commands are counted in their own phase and must
   all be answered by the cleanup deadline, `drainMs + responseTimeoutMs` after
   cleanup starts. An answer after `responseTimeoutMs` still completes cleanup;
   it counts as `timedOut` and `lateResponses`, as in the other phases. A
   cleanup cancel is complete only with evidence that its order is gone:
   OrderCancelled for the targeted order, or OrderRejected with UnknownOrder or
   OrderAlreadyDone. Any other reject fails the run, because the order may still
   rest. No cleanup send starts or blocks past the deadline; cleanup commands
   not yet sent then become `unsent`, and the run fails.
4. **Trailing check:** 100 ms of receive-only polling; nothing is published.
   Any stray or duplicate event fails the run.

## 4. Accounting

Each command is answered by exactly one of OrderAccepted (NewOrder),
OrderCancelled (CancelOrder) or OrderRejected. OrderExecuted reports are counted
as `fills` of their order. Counters are kept per phase (`warmup`,
`measurement`, `cleanup`) and in total:

| Counter | Meaning |
| --- | --- |
| `scheduled` | commands in the plan for the phase |
| `sent` | published by Aeron |
| `sendFailed` | not published within `sendTimeoutMs`, or publication closed |
| `sendTimeouts` | the part of `sendFailed` caused by the deadline |
| `unsent` | never attempted before the send cutoff (cleanup: the cleanup deadline) |
| `accepted`, `cancelled`, `rejected` | answered within `responseTimeoutMs` of the send (exactly at it counts as on time) |
| `timedOut` | not answered within `responseTimeoutMs`, whether the timeout is applied by a timer tick or by a later answer |
| `outstanding` | sent and still within the response timeout |
| `lateResponses` | timed-out commands answered later; not counted again above |
| `fills` | OrderExecuted reports received for the phase's orders |
| `lateSends`, `latenessSumNs`, `latenessMaxNs` | send lateness |
| `responses`, `responseSumNs`, `responseMaxNs` | send-to-answer time of on-time answers |

Invariants, checked in every phase:

- `scheduled = sent + sendFailed + unsent + pending` (pending is 0 at the end)
- `sent = accepted + cancelled + rejected + timedOut + outstanding`
- `sendTimeouts ≤ sendFailed`, `lateResponses ≤ timedOut`,
  `responses = accepted + cancelled + rejected`

The run fails if an invariant breaks, if anything is outstanding at the end, if
cleanup is incomplete, or on any protocol violation: an event on the wrong
route, an unknown client order ID, a duplicate answer, an answer to a command
that was never sent, a fill or cancel before OrderAccepted, a repeated fill (an
OrderExecuted whose trade ID is not above the order's previous one), a fill after
the order was done (fully filled, cancelled or rejected), a fill of more than
the order's unfilled quantity, a fill whose leavesQuantity differs from the
order's own remainder, an OrderCancelled
for an order other than the one the cancel targeted, or OrderReplaced.

`scripts/local_workload.sh` also reconciles the two processes: the exchange's
`EXCHANGE STOP commands=` must equal the trader's total `sent`, and its
`events=` the trader's received events, with `resting=0`.

## 5. Metadata

`--metadata-out <file>` writes `key=value` lines: `format=1`, the canonical spec
as `spec.<key>`, `planDigest`, `responseDigest` (FNV-1a over every received
event's route and encoded frame), `events`, `offeredRate` (measurement commands
per second of `measureMs`), `achievedSendRate` (measurement sends per second
between the first and last measurement send), every counter as
`<phase>.<counter>` and `total.<counter>`, `invariants`, `diagnostic`, then
`commit` (from `--commit`), `host`, `startedAtUnixNs`, `aCommandChannel` and
`result`. Times are nanoseconds on the trader's steady clock from the run
start.

## 6. Running

```bash
build/debug/bin/workload_trader --aeron-dir /dev/shm/aeron \
  --workload tests/fixtures/workload/steady.txt \
  --metadata-out /tmp/steady-metadata.txt --commit "$(git rev-parse --short HEAD)"
ctest --preset debug -L workload --output-on-failure
```

The trader takes the same route options as `scripted_trader` and needs a
running driver and `local_exchange`. The `local_workload_<scenario>` tests run
the whole loop:

| Scenario | Checks |
| --- | --- |
| `steady`, `burst` | no failed, unsent or timed-out commands; rejects and fills occur; process counts reconcile |
| `repeat` | two runs on fresh exchanges give the same plan digest, response digest and counts |
| `overload` | the exchange is paused with SIGSTOP for 1.5 s; failed sends, timeouts, late responses and late sends are all nonzero, and the accounting still reconciles |

## 7. Limits

- **Response order with two clients.** The exchange polls the two routes in
  turn, so the interleaving of client 1 and client 2 commands, and hence fills
  and rejects, can vary between runs. The plan is identical; exact response
  repeatability is claimed only for `clients=1`.
- **Coordinated omission.** A blocked send delays the sends behind it; their
  delay is recorded as lateness against the schedule, not hidden. Response
  times are measured from the actual send, so they exclude that queueing;
  read them together with lateness. No percentiles are reported.
- **One thread, one exchange.** Rates above what one loop can send show up as
  growing lateness and `unsent` commands, not as offered load.
- **Clocks.** All times come from the trader's steady clock; nothing is
  compared across hosts.
- **No ReplaceOrder** in the mix yet; the generator emits NewOrder and
  CancelOrder only.
