# December 19 research handoff

This is the historical record for the December 19 research checkout. Paths
under `build/research-12-19` refer to local artifacts from that campaign.

The local Release research path can freeze a workload, run fresh Aeron
sessions, reconcile every scheduled command, verify raw histograms and
export repeatable evidence. Experiments ran on a native, uncontrolled
host. Two load sweeps matched their offered rates through 10,000 commands/s.
There was no established saturation point or confirmed configuration
winner. The independent all-role placement run missed the existing
acceptance gate. The bounded search retained yield/64 and verified both
rollback health runs.

## Checkout and environment

The current baseline is `main` at `ffacf5a`, with local research changes
and the three pre-existing infrastructure edits preserved. The task files
and prior runbook remain as supplied. The local branch graph is
`ffacf5a → working diff` for this delivery, with the separate December 18
worktree ending at `7948f35`. Research changes remain local and uncommitted
in the existing worktree. The per-campaign source identifiers and binary
hashes record the actual run identity. No remote writes, host resource
configuration, guest provisioning or cloud actions were performed.

The host was Ubuntu 26.04.1 LTS on x86-64, Intel Core Ultra 9 185H, with
22 allowed logical CPUs and the powersave policy observed by preflight.
No finite cgroup v2 CPU quota was readable. Affinity constrained placement
candidates without reserving cores. Loopback UDP and a shared-memory write
probe passed. The environment budget was six hours and at most 5 GiB of
raw evidence, with one trial at a time and a 65 s controller deadline
per trial. Measurement lengths and exact per-plan budget are in
`plan.json`. Initial and final preflight records are in
`build/research-12-19/preflight*.json`.

In IPC, the workload trader and local exchange share one native driver.
The exchange hosts gateway and matching. The loopback UDP path adds a
separate trader driver while keeping both roles on the same Linux kernel.
The client monotonic clock times scheduled arrivals, attempts, publication
and correlated terminal answers. Optional service stages use exchange-local
time. Metrics and Aeron command-and-control samples are out of process.
Market-data capture and browser replay are outside measured workload trials.

The existing Ubuntu guest was reachable through strict SSH and the private
`192.168.249.0/24` data interface, with separate driver directories. Its
source marker was `7948f357b00be0688fa78b0d74e53e5bd9c1cf10`. Guest happy,
disconnect-after-command and slow-consumer passed from the prior worktree.
The happy fixture recorded three commands and five events, with zero resting
orders. This is real host-to-guest correctness evidence for the prior
source revision. A separate matched-source guest benchmark was completed
in the backlog follow-up below. An independent physical host remains
unverified. No one-way latency claim is available.

## Task status

The evidence paths below are relative to `build/research-12-19` unless
otherwise stated. The original local execution ledger records
implementation checkpoints, commands, failures and remediation.

| ID | Prerequisites | Status | Evidence and remaining work |
| --- | --- | --- | --- |
| R01 | — | PASS | Repository, prior deployment, timing and dependency inventory. Original proposal PDF absent from the local project tree. |
| R02 | R01 | PASS | Preflight JSON, dry run and cgroup/probe tests. Host qualified as native uncontrolled. |
| R03 | R01, R02 | PASS | Real native IPC, partial-fill/cancel and market-data capture. Base Release 77/77 and base Debug/ASan unit 28/28 each. |
| R04 | R01–R03 | PASS | Two fresh starts, missing-driver exit, real SIGTERM, process-group disappearance and resume. No fixed-port collision injection. |
| R05 | R01–R04 | PASS | Matched-source native exchange and host trader passed happy, slow-consumer and expected disconnect over private UDP. |
| R06 | R01, R03 | PASS | [Metric dictionary](measurement.md#local-workload-metric-dictionary) verified against source and raw exports. |
| R07 | R03, R06 | PASS | HdrHistogram tests and independent bucket/count/quantile reconstructions on actual IPC. |
| R08 | R06, R07 | PASS | Opt-in dispatch, matching and publication. Stage smoke reconciled 677 matched commands and 1,307 publications. Market-data stage unavailable. |
| R09 | R03, R06, R07 | PASS | Phase, denominator, reject-reason and exchange stop checks, applied before marking research trials complete. |
| R10 | R02, R06 | PASS | Local environmental and main-thread migration samples plus distinct host/guest role traces. Missing sensors stay unavailable. |
| R11 | R03, R06, R09 | PASS | Raw driver positions, application backpressure, matched same-host UDP counter observations, and per-interface host/guest NIC counters. |
| R12 | R07, R09–R11; R08 when enabled | PASS | Nine interleaved trials in `overhead-retry/`. No clear overhead signal, resources/Aeron frozen for the measured local set. |
| R13 | R01, R02, R06, R09 | PASS | Versioned plan-bound manifests, atomic completion, inventory hashes, incomplete and legacy handling. |
| R14 | R01–R03, R06 | PASS | Effective yield/spin and drain cap with existing controller validation and unchanged defaults. |
| R15 | R02, R04, R14 | PASS | Distinct physical-core role placement, taskset launch and actual mask readback. |
| R16 | R03, R04, R11, R14 | PASS | Pinned native Aeron SHARED mode and 65,536-byte terms for the supported test path. Other driver modes not exposed. |
| R17 | R02, R13–R15 | PASS | Frozen plans with disjoint reserved confirmation seeds, fixed-seed baseline checkpoints, drift exit and resume verification. |
| R18 | R04, R07, R09, R13, R14, R17 | PASS | Sequential bounded local adapter, one real incomplete attempt and successful resume, verified clean shutdown. Guest adapter is separate. |
| R19 | R04, R14, R18 | PASS | Both search candidates rejected, two real baseline health trials passed and journals cleared. |
| R20 | R09, R13, R18 | PASS | Plan membership, settings, exact seed/spec, hashes, accounting and shutdown checks. Corrupt raw evidence and missing manifest both exited 1 in disposable copies. |
| R21 | R03, R12, R17, R18, R20 | PASS | Reference and three ascending pilots validated. No saturation claim. |
| R22 | R21 | PASS | Four rates × five compliant trials in both the initial sweep and independent interleaved repeat. |
| R23 | R15, R21, R22 | PASS | Three placement profiles at 500, 1,000 and 5,000/s, three pairs per cell. Five fresh all-role confirmation pairs at 1,000/s failed acceptance. |
| R24 | R14, R21, R22 | PASS | Three rates × five yield/spin pairs. No rate met acceptance with spin. |
| R25 | R16, R21, R22 | PASS | Three paired trials for cap 16 versus 64 at 1,000/s, no winner. |
| R26 | R09, R17, R21 | PASS | Three bounded open-loop profiles and exact planned markers/counts checked against real workload metadata. |
| R27 | R11, R18, R20, R26 | PASS | Five timeline-enabled bursts and five matched steady controls. Sixty observed burst windows did not exceed their paired control thresholds. Window latency percentiles unavailable. |
| R28 | R05, R18, R20, R21 | PASS | Five matched-source IPC/host-to-guest pairs with channel, counter and raw histogram validation. |
| R29 | R04, R11, R19, R21 | PASS | Three instrumented exchange pauses and three real market-data gap recoveries. Timing, backlog, failure accounting and recovered book verified. |
| R30 | R19, R22–R24; R25 used | PASS | Two candidates, six discovery pairs and two successful health trials. Neither candidate eligible for confirmation. |
| R31 | R13, R20 and available runs | PASS | Deterministic trial CSV, telemetry JSONL, disposition table and evidence index for frozen plans. Legacy results retain separate provenance. |
| R32 | R31 | PASS | Individual quantiles, medians/ranges, signed paired deltas and exclusion reasons. No pooled percentile inference. |
| R33 | R31, R32 | PASS | Provenance-linked load, throughput, CPU, paired and per-condition accounting figures. Time-resolved burst plots require the missing R27 telemetry. |
| R34 | R31–R33 and available campaigns | PASS | Generated findings JSON from actual validated evidence. Figures and evidence index link underlying manifests. |
| R35 | R03, R04, R07, R18, R20 | PASS | CLI quick pair and research analysis. Capture sequence in [research workflow](research.md#functional-demonstration). Replay separate. |
| R36 | R18, R20, R31, R33, R35 | PASS | Offline clean Release snapshot and full Debug/ASan each 78/78. Focused clean check passed for the final Python refinements and analysis replay was byte-identical. |
| R37 | R34–R36 | PASS | README, metric dictionary, researcher commands, demo and limitations updated. |
| R38 | All feasible tasks | PASS | Final artifact reconciliation, review, regression and architecture handoff complete. |

## Measured results and dispositions

The versioned plans cover 210 distinct cells. Of those, 193 started and
192 eventually passed accounting and raw-evidence validation. There were
194 attempts, including two interrupted attempts and one successful retry
within the same cell. Seventeen planned cells never started. One belongs
to the initial disk-reservation failure and 16 to the interrupted interleaved
sweep. No completed trial in the versioned set was excluded for errors.
The validated trials produced 1,594,640 on-time measurement answers with
zero unsent, failed or timed-out commands. Completed launcher intervals
totaled 18.76 minutes and the evidence root used about 68 MiB excluding
the clean-build snapshot. Legacy stress, overhead and search evidence below
are outside these totals.

| Campaign folders | Seeds and measurement | Completed | Outcome |
| --- | --- | ---: | --- |
| `paired`, `pilot-baseline-v2`, `pilot-rates` | 22, 121. Smoke/pilot 3 s, reference 10 s | 6 | Reference at 500/s and pilots through 10,000/s passed. |
| `pilot-baseline` | 121, intended 10 s at 500/s | 0 | Exit 2 before launch. Retained as not-run. |
| `load` | 201–205, 5 s per cell | 20 | Four tested offered rates matched completed rates. |
| `load-interleaved` | 301–305, planned 5 s per cell | 3 | Exit 143 interrupted one attempt. Sixteen cells never started. |
| `load-interleaved-rerun` | 301–305, 5 s per cell | 20 | Interleaved each seed's rate order. All four rates matched completed rates. |
| `placement-*` | 211–213, 251–255, 261–263, 3 s per cell | 64 | One discovery pass at 1,000/s did not confirm. |
| `idle`, `drain` | 221–225 and 231–233, 3 s | 36 | Fifteen idle pairs and three drain pairs, all rejected by latency gate. |
| `burst*` | 241–245, 271–275, 3 or 5 s | 30 | Three separate matched-rate arrival-profile comparisons. |
| `topology-smoke`, `topology` | 280–285, 3 s | 12 | Same-host IPC and two-driver loopback UDP both reconciled. |
| `interrupted` | 777, 5 s on successful attempt | 1 | First process group stopped on SIGTERM, second attempt completed. |

| Offered commands/s | Load sweep p99 median (ns) | Range (ns) | Repeats |
| ---: | ---: | ---: | ---: |
| 500 | 30,063 | 20,895–32,479 | 5 |
| 1,000 | 18,191 | 17,599–23,439 | 5 |
| 5,000 | 8,047 | 6,583–8,871 | 5 |
| 10,000 | 8,131 | 5,839–14,647 | 5 |

Under the original documented 2 s warm-up and 10 s measurement at 500/s,
the fresh seed-22 reference had 5,000 responses, 1,102 business rejects and
scheduled p99 of 21,439 ns. The five-repeat, shorter-window sweep is a separate
campaign. Its load conditions ran in rate blocks. The independent interleaved
repeat ran one randomized rate set per seed. At 500, 1,000, 5,000 and
10,000/s its p99 medians were 13,359, 8,303, 3,769 and 3,975 ns. Completed rates
matched offered rates in all 20 repeat cells. The two sets differ in
absolute latency and were collected at different times on an uncontrolled
host. Low-rate p99.9 estimates have few tail observations.

All-role placement at 1,000/s changed median scheduled p99 from 27,727 to
21,439 ns in discovery. Confirmation medians were 29,023 and 26,239 ns with
overlapping ranges, so the criterion failed. Idle spin at 5,000/s had a lower
median than yield while missing the all-sample acceptance gate. Smaller
drain cap also missed it. Five same-host topology pairs at 1,000/s yielded
a 10,631 ns IPC median and a 981,503 ns UDP median. Both sides measured
1,000 answers/s. The extra driver, Linux loopback routing and execution
scheduling are all part of this observed layout difference.

| Peak burst offered/s | Mean offered/s | Steady p99 median (ns) | Burst p99 median (ns) |
| ---: | ---: | ---: | ---: |
| 1,000 | 264 | 22,799 | 21,135 |
| 2,500 | 384 | 34,591 | 20,655 |
| 5,000 | 584 | 27,711 | 24,959 |

Burst profiles used 200 commands/s between 20 ms peaks every 250 ms,
with five repeats and an equal whole-window rate control at each
condition. These are arrival-profile comparisons. Planned peaks and
whole-run accounting are known. Actual peak completions, subsecond backlog
and recovery duration cannot be recovered from the current telemetry.

The legacy overhead set has nine valid short runs in `overhead-retry`.
An earlier batch had three complete runs, one failed launcher and five not
run. It was preserved and excluded after an in-flight script edit caused a
syntax error. Resource/Aeron and optional-stage p99 ranges overlapped
the minimal-mode range. The full recorded analysis uses resource/Aeron
collection with stages and replay disabled.

The legacy bounded search ran 12 discovery trials and two clean reference
health trials. Neither spin/32 nor yield/32 passed. No candidate was eligible
for the confirmation branch. `legacy-search/search.json` and both
`rollback-*` directories show the outcome. The real IPC overload stress
trial under `build/release/logs/local-workload.NaRQDRUX` retained 58
failed sends, 675 timeouts and 675 late responses. It is separate from
valid comparisons. No broader workload cap or benchmark claim follows
from these runs.

## Evidence, analysis and demo

- `build/research-12-19/final-analysis-v2/` contains trial CSV, disposition
  counts, telemetry JSONL, comparison summary, findings, evidence index
  and SHA-256-linked SVGs. Optional raster PDF/PNG copies and renderer
  provenance are in `final-exports-v2/`. The vector originals are canonical.
- `build/research-12-19/final-campaign-inputs-v2.txt` lists all frozen-plan
  inputs. The analysis replay generated byte-identical CSV, JSON, JSONL
  and SVG outputs in a fresh directory.
- `run-campaigns.sh`, `run-followup.sh` and `run-expanded.sh` in the same
  evidence root retain executed campaign commands. See individual plan
  checksums, attempt manifests, resolved metadata, raw buckets and logs
  before quoting a claim.

Rebuild the analysis in a new directory from the repository root.

```bash
mapfile -t plans < build/research-12-19/final-campaign-inputs-v2.txt
python3 scripts/research_analysis.py --output build/research-12-19/reproduced-analysis "${plans[@]}"
diff -qr build/research-12-19/final-analysis-v2 build/research-12-19/reproduced-analysis
```

Use the [technical capture checklist](research.md#functional-demonstration).
Show the Release partial-fill/cancel check, run the fast pair, and show the
validated CSV and the retained load and placement figures. Read the latency
decision before making any optimization statement. For this run, say the
apparent placement gain failed confirmation and the search retained
yield/64. Identify recorded replay explicitly and keep it outside the
workload timing window.

## Regression and review

The initial checkout passed 77/77 Release tests, focused IPC and native
trading acceptance, plus 28/28 unit tests on both Debug and ASan. The final
clean Release source snapshot with the research overlay passed 78/78,
with both codec targets generated and the formatter passing. The snapshot
used an archive of the base and the intended research diff, excluding
unrelated local files, plus verified cached dependency sources. Commands
and exits are retained in `check-clean.sh`, `final-clean-release.log`
and `preset-status.txt`. Final Debug and ASan each passed 78/78 as well.
The final Python refinements passed 23/23 direct unit tests and a focused
`python_research` rerun in the otherwise unchanged offline snapshot.
`finalize-evidence.log` records the deterministic export comparison,
focused snapshot check and final formatting command. Final local process
inventory contained no Aeron driver, exchange or workload trader.

The review corrected budget reservation for one-cell plans, cleaned up only
current shell jobs, bounded collector termination, made interleaved load
ordering deterministic and added validation of effective transport routes.
The interrupted campaign showed an owned process group gone before resume.
The retry after the early in-flight script edit used a separate frozen
matrix. Exact malformed artifact, path, timeout and PID-reuse checks are in
the research tests and ledger.

The runtime, workload measurement and local runner gates have real evidence.
Research conclusions remain qualified by host control, short measurement
windows, the available configurations and missing high-resolution
telemetry. The completed local plans are a tested subset of the nominal
matrix. Controlled-host qualification, general buffer tuning and
window latency percentiles remain separate work. See the [architecture proposals](research-extensions.md).

The guest remains running in its existing state. Before external or cloud
work, authorize the infrastructure changes, align the revisions and
reproduce trading correctness on the target topology. Independent
validation, autonomous diagnosis/optimization, the final video and the class
report remain follow-up work.

## Serial review continuation

The continuation reviewed R01 through R38 in order and recorded the outcome
of each review in the execution ledger. This verifies the work retrospectively.
The initial execution sequence did not have a separately recorded review
gate before every task transition.

Repairs covered output-filesystem preflight, early launcher cleanup, optional
host metrics, manifest type and symlink checks, drain-only campaign settings,
and per-condition accounting figures. The new native two-run pair was a
functional check separate from the 192 completed measurements above.
The refreshed Release suite passed 78/78. Earlier Debug and ASan results
are for the pre-continuation snapshot.

The following evidence paths refer to the original local run artifacts under the ignored `build/` directory.

The updated figure manifest (`build/research-12-19/review/reviewed-export/figure-manifest.json`)
links 97 figures to original evidence. The disposition example (`build/research-12-19/review/reviewed-export/load-interleaved-accounting.svg`)
shows the incomplete and unstarted cells beside observed command totals.
The fresh serial review artifacts are under `build/research-12-19/review/`.

## Backlog closure

The seven previously partial tasks are now complete within the verified
testbed scope. These are additional measurements. The original 192-run
dataset and its evidence remain intact.

- Matched-source topology summary (`build/research-12-19/review/matched-guest.zJ1d7JuJ/topology-summary.json`).
  Both endpoints used matching project sources and pinned dependencies.
  The guest was built in a new private directory. Happy, slow-consumer and
  disconnect acceptance passed. Five interleaved 500 commands/s pairs passed
  on each layout. Median scheduled p99 was 13,519 ns for IPC and 2,523,135 ns
  for host-to-guest UDP. This compares whole layouts including driver count,
  guest scheduling, compiler/runtime differences and telemetry overhead.
- Burst recovery results (`build/research-12-19/review/burst-timeline.tnFep2vf/recovery-with-figure.json`)
  and backlog figure (`build/research-12-19/review/burst-timeline.tnFep2vf/backlog.svg`).
  Five steady controls and five peak-5,000/s burst repetitions yielded
  validated timelines. None of the 60 observed 20 ms burst windows exceeded
  its matched steady reference's sampled unresolved-work maximum. Shorter
  excursions may have gone unseen. No recovery duration was assigned to
  those windows. Rolling latency distributions were unavailable.
- Pause run example (`build/research-12-19/review/fault-recovery.unGgRD2x/pause-1.json`)
  and market-data capture example (`build/research-12-19/review/fault-recovery.unGgRD2x/md-1.jsonl`).
  Three deliberate exchange pauses yielded sampled recovery 4.38–5.21 ms
  after resume against the corresponding pre-pause threshold. Three separate
  market-data captures detected the intentional sequence gap, synchronized
  after delivery of the snapshot and recovered the correct book. Snapshot
  timings include harness processing and observation.
- Checkpoint plan (`build/research-12-19/review/checkpoint.eYmXk0zC/live/plan.json`).
  A fresh native comparison bracketed by predeclared checkpoints passed.
  Simulated drift stopped the scheduler both during execution and on resume.
- Loopback telemetry (`build/research-12-19/review/backlog-loopback-export/telemetry.jsonl`).
  Sender and subscriber positions are paired by endpoint, stream and
  session. Signed deltas are asynchronous byte observations. Interface
  counters include all traffic on the interface, and cross-host latency
  is unavailable from these snapshots.

The guest staging and topology commands are retained as
stage-matched-guest.sh and run-matched-topology.sh in the review evidence
directory. Use scripts/research_topology.py to revalidate the output. Staging
requires the existing authorized guest, strict SSH trust and cached pinned
dependencies. It leaves the prior deployment in place. The earlier sections
describe the original campaign, before the guest and timeline follow-ups.

All changes remain local and uncommitted.
