# Measurement discipline

The current smoke test is functional validation. Ping timestamps immediately
before its offer attempts and immediately after validating the matching Pong,
using `std::chrono::steady_clock`. RTT includes offer retries/backpressure,
transport, pong scheduling and processing, response polling and decoding. Request
encoding happens before the start timestamp. Warm-up exercises the identical
path but does not enter reported count/min/mean/max. Values are nanoseconds as
reported by the monotonic clock, not a claim of nanosecond timer accuracy.

RTT is **not one-way latency**, and dividing by two does not establish one-way
latency when paths or service times differ. Separate machines' steady clocks
have unrelated epochs; wall clocks can jump or drift. NTP/PTP synchronization
must be measured with uncertainty and drift before any cross-host timestamp
subtraction. Prefer same-client RTT initially. Future one-way work must record
synchronization method, offset bounds, timestamp point and clock source.

This closed-loop test keeps one message outstanding. A stall stops new requests,
so requests that would have arrived during the stall are absent: **coordinated
omission**. This biases latency distributions under load. It is not solved by
collecting more samples of this loop. The workload trader uses an **open-loop** workload
with scheduled send times, an independent arrival schedule, bounded outstanding
requests, explicit overload behavior, and both scheduled-to-response and
send-to-response latency. Never silently drop late commands or exclude errors
from the denominator. If histogram correction is used, explain its assumptions
and preserve the uncorrected distribution too.

Every later experiment must record:

- Git commit and dirty-tree status/diff identity; dependency-manifest, compiler,
  CMake, JRE and OS/kernel versions; build type and sanitizer status.
- Hardware/CPU architecture, model, cores, topology, RAM, NIC, storage, VM type;
  CPU affinity, frequency/governor, power settings, NUMA and competing load.
- Exact effective client/driver/controller configuration, environment, stream IDs,
  channel URIs, timeouts, term sizes, idle strategy and threading mode.
- Workload version and fixed random seed, symbols, size/price distribution,
  arrival process, target offered load, duration, warm-up and measurement window.
- Actual attempted/sent/completed counts, achieved throughput over measured wall
  time, outstanding count, backpressure/retry counts, rejects, timeouts, malformed
  responses, disconnects, missing responses and exit statuses.
- Repeated trials with order randomized where appropriate, baseline and candidate
  runs, per-run results and uncertainty. Keep failed trials and their reasons.
- Histogram range, resolution/significant digits, overflow/underflow counts,
  sample count, aggregation method and units. No unobserved percentile values.

The Ping/Pong smoke test still reports only count and basic RTT statistics. The
open-loop workload trader (issue #23, [workload.md section 8](workload.md#8-latency-histograms-issue-23))
records HdrHistogram distributions from the schedule and from the actual send,
saves raw histograms, censored percentiles, error accounting and most of the
metadata above (commit and diff identity, dependency pins, build type, client
configuration, host CPU/memory/kernel). It records the environment but does not
control it. Repeated controlled trials, NIC/NUMA/power details and baseline
comparisons remain experiment-runner work (roadmap task 9). Its results so far
are functional validation, not benchmarks. The driver uses shared threads and
small terms to keep the correctness test lightweight. Ping/pong yield when idle,
and the transport adapter checks an error mutex. These are functional choices,
not a tuned trading hot path. HdrHistogram is integrated for the workload trader,
and tests prove that values outside its range are counted as overflow and fail
the run instead of disappearing.

Shared GitHub Actions runners verify builds, memory safety in our code, protocol
correctness and functional IPC. They do not establish performance claims. There
are no latency gates. Compare infrastructure changes on controlled hardware only
after a reproducible workload and measurement protocol exist. The future
controller must reject incomplete/error-filled runs and preserve the prior
configuration when evidence is insufficient.

## Local Release baseline

Run `./scripts/run_baseline.sh` from the repository root. Allow five fresh IPC
trials to finish. Seed 22 drives two clients at 500 commands/s after a 2 s
warm-up, with 10 s of measurement per trial. The printed directory contains
the spec, source patch, build and driver configuration, trial logs, raw
histograms, and report.csv. summary.txt gives the median and observed range
across passing trials. Inspect failed rows and logs even when a summary exists.

All five trials must pass the launcher's exchange and histogram reconciliation,
with no outstanding work, resting orders, send failures, unsent commands,
timeouts or histogram overflow. Require 5,000 on-time answers and at least
495 completed commands/s in every trial. Business rejections are completed
answers and reported by reason. Offered rate divides scheduled commands by
10 s. Send rate divides send intervals by elapsed send time. Completed rate
divides on-time answers by first measurement send to last on-time answer.

See workload.md section 8 for nanosecond timing points and censoring. Compare
interleaved baseline and candidate trials on the same controlled host with
matching CPU placement, power policy, competing load, dependency pins,
build flags, workload digest and transport configuration except the setting
under test. Keep the individual percentiles. Shared CI runs correctness only.

### Local reference run

Evidence directory: `build/release/baselines/run.vCZLewt0`. All five trials passed on an uncontrolled host. The sandbox initially denied the Aeron UDP socket probe (EPERM), so the measured batch ran outside it. Each trial offered and completed 500 commands/s with 5,000 responses and zero send failures, unsent commands or timeouts. Response latency is scheduled arrival to observed answer, in nanoseconds.

| Trial | Business rejects | p50 | p95 | p99 | p99.9 | Max |
|---:|---:|---:|---:|---:|---:|---:|
| 1 | 1102 | 1863 | 4095 | 9215 | 30335 | 147199 |
| 2 | 1102 | 1929 | 4291 | 8719 | 43199 | 196735 |
| 3 | 1102 | 1812 | 3873 | 9055 | 68671 | 145663 |
| 4 | 1102 | 2247 | 4251 | 9103 | 22687 | 184063 |
| 5 | 1102 | 2377 | 5011 | 10839 | 70655 | 190079 |

Across trials, response p99 had a median of 9,103 ns and ranged from 8,719 to 10,839 ns. The reported integer completed rate was 500 commands/s in every trial.

## Host-to-guest timing contract (v1)

```text
trader steady clock    schedule → attempt → published ───────→ correlated answer
guest steady clock                           receive → match → publish
```

Primary latency.ack.accepted is the host interval in ns from successful
publication to an on-time OrderAccepted. Include publications in
[warmup end, measurement end), including delayed warmup sends. Drain
through the configured deadline. Each run owns its correlation table,
keyed by client and command identity. Count once per accepted new order.
The existing service.accepted uses scheduled phase. response.accepted
also includes generator lag and offer retries. The service and response
cancelled/rejected series each count their own terminal answers.
OrderExecuted contributes to fills, never acknowledgements. Multiple
partial fills can refer to one order. fill.partial and fill.final measure publication to each validated
OrderExecuted in the send cohort, partitioned by whether quantity remains.
Resting time is included. A fill never replaces a terminal answer. No estimate
is available for causal market-data delay or one-way transport.

In demo mode HFT_STAGE_TIMING enables three guest steady-clock histograms
covering the full session including warmup and cleanup. Dispatch spans
successful frame poll to matching sink entry for forwarded commands.
Matching spans the book call. Publish spans each successful event send,
including retries. Gateway rejections bypass matching. Raw ns buckets and
p99 appear in first-exchange.log after shutdown. Each distribution has its
own sample count and the percentiles cannot be added to recover RTT.

Use raw compatible HdrHistogram buckets for merging. Report ns count,
overflow, min, max, mean and p50/95/99/99.9 for observed samples only.
Empty quantiles are none. At 5,000 samples the top 0.1% represents only
about five observations. Report outstanding, timeouts, late replies,
send failures and overflow alongside results. Reject invalid trials.
Use workload.md section 8 for scheduled-cohort denominators and censoring.
Never combine timestamps across machines. A host and guest share hardware.

## Local workload metric dictionary

All four workload timestamps use the trader's monotonic clock. The sample
cohort follows scheduled phase, including an on-time answer received during
drain for a measurement-phase command.

```text
scheduled arrival → pre-send attempt → successful publication → terminal answer
|← sendLag       →|← offer          →|← service             →|
|← response                                                 →|
```

| Metric | Source and denominator | Interpretation |
|---|---|---|
| `latency.response.*`, ns | One sample per on-time correlated answer, grouped by accepted, cancelled and rejected and merged as `all` | Includes workload scheduling lag and offer time. Fills are separate events. |
| `latency.service.*`, ns | Same answer cohort, timed from successful publication as observed by the trader | Includes transport after publication, exchange processing and trader polling. It is a client-observed interval. |
| `latency.sendLag` and `latency.offer`, ns | One sample per successful measurement send in each histogram | Lag ends before command encoding. Offer includes encoding and retries. |
| `offeredRate`, commands/s | Scheduled measurement commands divided by planned measurement duration, integer quotient | For a burst, this is the measurement-wide rate. |
| `achievedSendRate`, commands/s | Successful measurement send intervals divided by elapsed time from first to last measurement send | A single send provides no interval. |
| `achievedAnswerRate`, commands/s | On-time measurement answers divided by `measurementWallNs` from first measurement send to last on-time measurement answer | Rejects count as completed answers. Use this exact denominator for reconciliation. |
| Market-data gap and recovery | Sequenced consumer events and recovery capture | This checkout has no correlated measurement-workload market-data latency histogram. |
| Exchange stage timing | Optional exchange-local dispatch, matching and publish histograms | Enable with `HFT_STAGE_TIMING=1`. Samples use the exchange clock and whole-session scope. See [the research workflow](research.md) for exact boundaries. |

Raw percentile values use the upper edge of the ranked HdrHistogram bucket.
Empty histograms print `none`. Censored percentiles can be `unobserved`.
The `latency.*.p99.all` fields use workload denominators, while
`latency.*.p99` uses observed samples. A low p99.9 sample count limits tail
interpretation even when no samples were lost. Business rejection reasons,
late replies, timeouts, cleanup and fills remain distinct counters.
