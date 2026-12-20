# Open-loop workload (issue #22)

`workload_trader` drives the real trading loop (`local_exchange` over Aeron)
with a seeded, open-loop command plan. Commands are sent at their scheduled
times whatever the responses do, and every planned command is accounted for.
This is roadmap task 6's workload part. Issue #23 adds latency histograms
(pinned HdrHistogram_c) for the measurement phase; see [section 8](#8-latency-histograms-issue-23).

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

One thread drains each route up to the configured cap (default 64 events per route)
(`cpp/trader/include/hft/workload.hpp`), applies timeouts, then sends at most one
due command. One command can produce several events (OrderAccepted plus fills),
so reading only one per route per iteration would let a backlog build after a
stall and timestamp answers late; the cap keeps a flood of events from stopping
sends. The route read first alternates on each iteration, as in the exchange,
so neither client's answers are always read after the other's backlog. A command is due once its scheduled time has
passed. A command whose time has passed is sent late, never skipped, and its
lateness (actual minus scheduled send time) is recorded. The actual send time
is taken when `send_command` returns, after Aeron accepted the frame. The time
the command was found due, read before the send call, is kept as the send
*attempt* time for the latency histograms (section 8).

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

`--metadata-out <file>` writes `key=value` lines: `format=2` (format 1 plus the
latency and environment fields of section 8.4), the canonical spec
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
  --results-dir "$PWD/build/debug/logs/manual-steady" \
  --commit "$(git describe --always --dirty --abbrev=40)"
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

Every scenario also checks the section 8 outputs:
- All thirteen histograms exist and have no overflow.
- The raw headers match the metadata counts.
- Histogram counts reconcile with `measurement.responses` and `measurement.sent`.
- p50 ≤ p95 ≤ p99 ≤ max.

Scenario-specific checks:
- `steady` and `burst`: every scheduled measurement command is a sample.
- `repeat`: both runs have the same per-outcome sample counts and histogram settings.
- `overload`: there are fewer `service` samples than sends, because timeouts are excluded; `sendLag.max` is at least 1 ms; and each `p99.all` is `unobserved` or within the timeout (and so within the censoring bound, which never exceeds it).

## 7. Limits

- **Response order with two clients.** The exchange polls the two routes in
  turn, so the interleaving of client 1 and client 2 commands, and hence fills
  and rejects, can vary between runs. The plan is identical; exact response
  repeatability is claimed only for `clients=1`.
- **Coordinated omission.** A blocked send delays the sends behind it; their
  delay is recorded as lateness against the schedule, not hidden. Section 8.6
  explains how the histograms handle it.
- **One thread, one exchange.** Rates above what one loop can send show up as
  growing lateness and `unsent` commands, not as offered load.
- **Clocks.** All times come from the trader's steady clock; nothing is
  compared across hosts.
- **No ReplaceOrder** in the mix yet; the generator emits NewOrder and
  CancelOrder only.

## 8. Latency histograms (issue #23)

Results from these runs are **functional validation, not benchmarks**. Debug,
ASan and CI runs check that measurement and accounting are correct. Release
runs on an uncontrolled machine also make no performance claim. Every metadata
file says which kind of run it is (`runClass`, section 8.4).

### 8.1 What is measured

There is one clock, the trader's `std::chrono::steady_clock` (`hft::Clock`;
CLOCK_MONOTONIC on Linux). Every value is an integer number of **nanoseconds**
between two readings of that clock, both taken in the trader. Nanosecond units
do not imply nanosecond timer accuracy. Nothing is compared across hosts.
This is round-trip time (RTT), not one-way latency.

Each command has four points:

| Point | Taken |
| --- | --- |
| scheduled | the plan's offset from the run start (section 2) |
| attempt | `Clock::now()` read by the loop just before it checks `due()` and calls `send_command` |
| published | `Clock::now()` after `send_command` returns (Aeron accepted the frame); the response timeout runs from here |
| answer | `Clock::now()` when the terminal event is read in `drain_route` |

**A sample is completed by** the command's terminal answer (protocol.md D-4):
OrderAccepted or OrderRejected for a NewOrder, and OrderCancelled or
OrderRejected for a CancelOrder. The answer must arrive within
`responseTimeoutMs` of `published` and before the drain end, which is the same
rule that counts it as `accepted`, `cancelled` or `rejected`. OrderExecuted
fills never complete a sample. The workload sends no ReplaceOrder.

Histograms cover the **measurement phase only**, chosen by scheduled time.
Warm-up and cleanup are never recorded.

| Histogram | Interval | Samples |
| --- | --- | --- |
| `response.<outcome>` | scheduled → answer | one per on-time answer |
| `service.<outcome>` | published → answer | one per on-time answer |
| `sendLag` | scheduled → attempt | one per published send |
| `offer` | attempt → published (encode plus Aeron offer, including backpressure retries) | one per published send |

`<outcome>` is `accepted`, `cancelled` or `rejected`. Rejects are real answers,
so they get their own histogram instead of being dropped or mixed in. They are
also counted by reason as `<phase>.rejected.<reason>`. `response.all` and
`service.all` merge the three outcomes after the run.

### 8.2 Errors, timeouts and late answers

- **Timeouts never become samples.** A timed-out command counts in `timedOut`.
  If its answer arrives later, it also counts in `lateResponses`, but it is
  never recorded in a histogram. Send failures, unsent commands, duplicates and
  answers to unsent commands (which fail the run) are never recorded either.
- **Reconciliation** is checked by `check_invariants()` and by
  `scripts/local_workload.sh`:
  - `response.<o>.count + overflow` and `service.<o>.count + overflow` equal
    the phase's `accepted`, `cancelled` and `rejected`. Summed over the three
    outcomes, they equal `measurement.responses`.
  - `sendLag` and `offer` counts plus overflow equal `measurement.sent`.
- **Overflow.** A value above `histogram.highestNs` is counted as overflow and
  is never dropped or clamped. Any overflow breaks the invariants, so the run
  fails.
- **Percentiles over every command.** `pNN` is computed over on-time answers
  only. `pNN.all` uses as denominator every command that should have been
  answered: `measurement.scheduled` for `response.all` and `measurement.sent`
  for `service.all`. It counts the unanswered commands as slower than every
  sample. It is printed only when it is provably right: the rank must fall among
  the recorded samples, and while some commands are unanswered the HdrHistogram
  bucket's upper bound at that rank must be at most the **censoring bound**
  `latency.<name>.censorBoundNs`. Otherwise it prints `unobserved`. No
  percentile is reported for a value that was not observed. An empty histogram
  reports `none`.
- **Censoring bound.** It is the shortest time any missing answer is known to
  have taken on that clock, so a reported bucket ranks ahead of every missing
  command. A sent command times out at the earlier of its response deadline
  (`published + responseTimeoutMs`) and drain end (`warmupMs + measureMs +
  drainMs`), the thresholds `tick()` and `answer()` apply. Its missing answer
  therefore took at least that deadline minus the published time on the
  `service` clock, or minus the scheduled time on the `response` clock. The
  `Runner` keeps the minimum of these per clock as commands time out
  (`Runner::censoring_bounds()`, two integer `min`s, no allocation). Each bound
  starts at `responseTimeoutMs`, which is still the bound used for send failures
  and unsent commands, so their treatment is unchanged. Example: with
  `responseTimeoutMs=10`, a command sent 1 ms before drain end is timed out
  after 1 ms. Its answer could have taken 2 ms, so a recorded 5 ms answer at the
  `p50.all` rank is reported as `unobserved`, not as 5 ms.

### 8.3 Output files

`--results-dir <absolute dir>` (requires `--workload`) writes the files below
after the run. `scripts/local_workload.sh` points it at
`build/<preset>/logs/local-workload.*/<run>-results/`, inside the gitignored
build tree. Nothing is written into the source tree, and the trader has no
default output path.

| File | Content |
| --- | --- |
| `metadata.txt` | the same `key=value` text as `--metadata-out` (format 2) |
| `histograms.txt` | raw and lossless: for each of the 13 histograms (including fill.partial, fill.final and ack.accepted per measurement.md), a header `histogram=<name> unit=ns lowest=1 highest=3600000000000 significantDigits=3 totalCount=N overflow=O overflowMaxNs=M`, one `<lowestEquivalentValueNs> <count>` line per non-empty bucket, then `end` |
| `<name>.hgrm` | HdrHistogram's classic percentile distribution (`hdr_percentiles_print`, 5 ticks per half distance, scale 1), with values in ns |

Replaying `histograms.txt` with `LatencyHistogram::read_raw` rebuilds
identical counts. `docs/development/dependencies.md` explains why this is a text dump
rather than the compressed `.hlog` format.

### 8.4 Metadata (format 2)

Format 2 adds these fields to the format 1 fields of section 5:

| Group | Keys |
| --- | --- |
| Definition | `latency.unit=ns`, `latency.clock`, `latency.origin=runStart`, `latency.phase=measurement`, `latency.sampleCompletes`, `latency.excluded`, `latency.correction=none` |
| Histogram settings | `histogram.lowestNs=1`, `histogram.highestNs=3600000000000`, `histogram.significantDigits=3` |
| Per histogram | `latency.<name>.{count,overflow,overflowMaxNs,min,mean,p50,p95,p99,p999,max}`; for `response.all` and `service.all` also `.denominator`, `.censorBoundNs` (section 8.2) and `.{p50,p95,p99}.all` |
| Throughput | `offeredRate`, `achievedSendRate`, `measurementWallNs` (first measurement send to last on-time measurement answer), `achievedAnswerRate` |
| Errors | all section 4 counters per phase, and `<phase>.rejected.<reason>` |
| Seed, warm-up, workload | `spec.*` (seed, warmupMs, measureMs, rates, timeouts, ...), `planDigest`, `responseDigest` |
| Run class | `runClass=functional-validation` for Debug, sanitizer or CI (`CI`/`GITHUB_ACTIONS` set) builds; `runClass=uncontrolled-release` otherwise; `runClassNote` |
| Build and dependencies | `build.{type,sanitizers,compiler,cmakeVersion}`, `dependency.{aeron,googletest,hdrHistogram,sbe,java}` from a header CMake generates in the build tree |
| Client configuration | `client.{a,b}.{commandChannel,eventChannel,commandStream,eventStream}`, `client.startupTimeoutMs`, `client.drainCap`, `client.threads=1`, `client.idle` (default `yield`) |
| Commit | `commit` (the launcher passes `git describe --always --dirty --abbrev=40`), `commitDiffSha256` (SHA-256 of `git diff HEAD`, or `clean`; untracked files are not covered). Both are `unknown` when `$root` is not the top of a Git work tree, for example a `git archive` extract; a Git error while reading the diff also gives `unknown` |
| Host | `host`, `os.kernel`, `os.machine`, `os.pretty`, `cpu.model`, `cpu.logical`, `cpu.affinity`, `cpu.governor` (`unavailable` where sysfs lacks it, e.g. WSL2), `mem.total`, `startedAtUnixNs` |

The metadata records the environment but does not control it. Pinning,
isolation, frequency control and competing load (docs/experiments/measurement.md) are
not set by this tool.

### 8.5 Hot path

- All 8 recorded histograms (about 270 KB each) are allocated in the `Runner`
  constructor before `start()`. `LatencyHistogram::record` checks the range
  and increments one counter. It does not allocate, lock, log or make a system
  call.
- Samples are recorded only in `mark_sent` and in the on-time branch of
  `answer`. The attempt time reuses the clock reading the loop already takes.
- Files, percentiles, `/proc` and sysfs reads, and the summary all happen after
  the trailing check.
- The `workload_allocations` test replaces global `operator new` and drives
  warm-up and measurement through `due`, `mark_sent`, `drain_route`/`on_event`,
  `tick`, a fill, a timeout with a late answer, and a send failure. It finds
  **zero allocations**, so no #22 code needed changing. Limits of that proof:
  - It does not intercept `malloc`/`calloc`. HdrHistogram allocates with
    `calloc`, but only in the constructor; its record path was read and does not
    allocate.
  - Existing failure paths still allocate, outside a successful measured path:
    `fail()` builds a diagnostic string, and `step()` builds a `std::string`
    from a send exception. `begin_cleanup` adds index nodes, but cleanup is not
    measured.
  - The transport calls (`send_command`, `poll_event`) are not covered by the
    test. They encode into and decode from fixed `std::array` storage.

### 8.6 Coordinated omission and generator lateness

- `response.*` is measured from the **scheduled** time. When the loop falls
  behind, because a send blocked under backpressure or a backlog of events was
  drained, the delay stays in the samples of the commands that should have gone
  out meanwhile. This is the intended-arrival model, so no
  `hdr_record_corrected_value` correction is applied (`latency.correction=none`).
- `service.*` is measured from the actual send. It excludes the generator's
  queueing and is kept as the uncorrected view. On its own it understates
  latency under load.
- `sendLag` shows how late the generator was against its schedule, and `offer`
  shows how long the transport took to accept each frame. Large `sendLag` with
  small `offer` means the loop could not keep up with the offered rate (one
  thread; see section 7). Large `offer` means backpressure.
- Remaining limits:
  - While a send blocks, the loop does not poll, so answers wait in the Aeron
    subscription and are timestamped late. This delay is part of both RTTs.
  - Timed-out commands are censored rather than sampled. Their true latency is
    known only to be above the time they were watched for (section 8.2), which
    can be less than `responseTimeoutMs` near drain end. This is why `pNN.all`
    can be `unobserved`.
  - Unsent commands and send failures have no latency at all. They appear only
    in the counters and the `pNN.all` denominator.
  - The starting route alternates each iteration. The per-route drain cap defaults to 64 events.

### Comparing trader settings

Use `bash scripts/local_workload.sh build/release repeat` as a smoke test. It
runs the single-client fixture twice on fresh exchanges and checks that the plan
digest, response digest, and counts match.

For a five-trial comparison, run both batches on the same machine under similar
load. Each command launches five Release trials using `configs/baseline.spec`.

```bash
./scripts/run_baseline.sh
./scripts/run_baseline.sh --idle-strategy spin --drain-cap 1
```

The default trader yields when idle and drains up to 64 events per route. The
second command polls again immediately when idle and drains at most one event
per route. In each printed evidence directory, check trials 1 through 5 in
`<trial>/first-metadata.txt`. All ten trials should have the same `planDigest`
and `offeredRate`. The default trials should record `client.idle=yield` and
`client.drainCap=64`, and the tuned trials should record `client.idle=spin` and
`client.drainCap=1`. Each batch's `summary.txt` should report `5/5 valid trials`.
