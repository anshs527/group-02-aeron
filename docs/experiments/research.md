# Local Aeron research workflow

Start from a clean Git checkout on Linux with the pinned toolchain and dependencies from
[Dependencies](../development/dependencies.md). Use Release for experiments. The default
preflight classifies a native host as uncontrolled unless separate evidence
establishes isolation. Keep comparison workloads fixed. Run one trial at a
time and keep the replay relay and event tap outside measured runs.

```bash
cmake --preset release
cmake --build --preset release
python3 research/preflight.py
ctest --preset release -R '^(ipc_happy|local_trading_happy|md_recovery_capture)$'
```

The trader and local exchange use the same private native Aeron media driver
over IPC. The gateway and matcher run in the exchange process. The workload
trader timestamps its own schedule, send attempts, publishes and terminal
answers. The resource collector observes Linux procfs and reads Aeron
command-and-control counters from a separate process. Exchange stage timing
is separately enabled with `HFT_STAGE_TIMING=1` and covers the whole exchange
session. Its samples cannot be added to or subtracted from client percentiles.

```text
workload_trader ←→ native Aeron IPC driver ←→ local_exchange [gateway + matcher]
       |                    |                          |
       | own steady clock   | read-only CnC counters   | optional local stages
       +--------------------+--------------------------+
                             trial evidence
```

## Functional demonstration

Use a fresh output path. This quick comparison uses one paired seed and 1,500
scheduled measurement commands per side. Its configuration remains ephemeral.

```bash
python3 research/campaign.py --output build/demo-ipc --seeds 22 \
  --candidate-idle spin --warmup-ms 1000 --measure-ms 3000 --dry-run
python3 research/campaign.py --output build/demo-ipc --seeds 22 \
  --candidate-idle spin --warmup-ms 1000 --measure-ms 3000
python3 research/analysis.py --output build/demo-ipc-analysis build/demo-ipc
cat build/demo-ipc/campaign-summary.json
```

- Minute 0–1. Show preflight classification, CPU affinity and shared memory.
- Minute 1–2. Show the Release acceptance output and the partial fill/cancel
  case. See [Local trading](../operations/local-trading.md) for the fixture and command path.
- Minute 2–4. Show scheduled counts, matched workload digests, rejected orders
  by reason and exchange shutdown totals. Explain the client monotonic clock.
- Minute 4–6. Open the analysis SVG and per-run CSV. Show baseline/candidate
  outcomes and all exclusions. One pair leaves the acceptance field null.
  If the candidate is slower, report the observed direction and keep baseline.
- Minute 6–8. Use the existing [recorded replay](../operations/replay-demo.md) separately and
  identify its provenance. Finish with the experimental limitations and lead
  the reviewer to the manifest and raw data.

Ctrl+C interrupts an owned campaign and leaves its evidence. Use the same
command and output with `--resume` to continue an interrupted plan on the
same boot and build before its original deadline. Failed cells stop scheduling
within their campaign. Start a fresh named plan after resolving a failure,
preserving the original evidence. No guest is required for this IPC path.

## Research mode

Example five-repeat 500 and 1,000 commands/s sweep with independent seeds.
Freeze the plan before measurement and use a fresh directory per campaign.

```bash
python3 research/campaign.py --output build/research-local \
  --rates 500 1000 --seeds 201 202 203 204 205 --warmup-ms 1000 \
  --measure-ms 5000 --wall-budget 750 --dry-run
python3 research/campaign.py --output build/research-local \
  --rates 500 1000 --seeds 201 202 203 204 205 --warmup-ms 1000 \
  --measure-ms 5000 --wall-budget 750
python3 research/analysis.py --output build/research-local-analysis build/research-local
```

Client settings are idle `yield|spin` and drain cap 1–64. Baseline is yield/64.
A placement candidate uses unchanged client settings and optional role pins
for the exchange, driver, or all three trading roles. CPU readback is mandatory
and core selection filters SMT siblings using sysfs. Pinning constrains
affinity without reserving CPUs exclusively. A burst run supplies
`--burst PEAK PERIOD_MS LENGTH_MS` with one or more base rates. Burst and steady
cells are separate workloads. The plan stores computed schedule markers.
The current sampler has no per-window completion histogram or observable
burst-recovery criterion, so recovery time remains unavailable.

The campaign stores a frozen `plan.json` and its SHA-256, preflight, deadline,
and per-attempt `manifest.json` with a checksummed inventory. The original
format-2 workload metadata and HdrHistogram distribution are retained within
each trial directory. The validator verifies actual metadata settings, counts,
bucket-derived quantiles, plan binding and exchange exit reconciliation.
Failed/incomplete/not-run entries appear in the export when present.
The CSV's `measurementWallNs` explains achieved answer rate. `telemetry.jsonl`
contains sampled session scope and monotonic timestamps. Each generated SVG
has a hash and manifest references in `figure-manifest.json`.
The SVGs show individual trials, and summary statistics preserve their
observed variation. For a tuning comparison, the local plan applies the
legacy latency criterion to three or more pairs and never applies a persistent
configuration. Use the established [controller and rollback](optimization.md)
for independent selection and recovery checks.

For topology-specific commands see the [Vagrant guide](../../infra/vagrant/README.md)
and check the source and build identity on both sides before comparing.
Host-to-guest and two-guest UDP are different topology classes. The current
campaign adapter targets same-host IPC. The UDP data path and independent
clocks require topology-specific verification before any distributed claims.

Aeron telemetry is observational. Counter rows preserve counter type, slot,
registration, publication session, stream and channel for stream positions.
Types 4 and 12 identify subscriber position and sampled publisher position,
respectively. Positions count bytes and are sampled asynchronously. A missing
or mismatched session cannot establish a lag measurement. Raw type-0 system
counter rows retain both slot and system counter ID. In Aeron 1.48.0, IDs 5
and 6 count NAKs, 11 counts retransmits sent, and 15 counts driver errors.
They reset with a new driver. Aeron traffic and app command accounting have
different denominators.

Exchange-local `dispatch` measures from a received frame to entry into the
matching sink, for commands that reach that sink. `matching` measures the
sink's book operation. `publish` covers successful event sends, including
offer retries. Each histogram uses the exchange clock and whole-session
cohort. No cross-process clock subtraction is used.

For a same-host topology comparison, use two loopback drivers against the
one-driver IPC baseline. The fixture harness and workload launcher share
the loopback-only channel setup. The trial validator requires all four UDP
routes and a separate trader-driver counter sample.

```bash
python3 research/campaign.py --output build/topology-local \
  --compare-transport --rates 1000 --seeds 281 282 283 284 285 \
  --warmup-ms 1000 --measure-ms 3000
python3 research/analysis.py --output build/topology-local-analysis build/topology-local
```

Treat this as a comparison of whole layouts, including the extra driver.
It uses one physical host and establishes neither inter-host transport
cost nor one-way latency.

For a future recovery-series run, use measurement-local markers and define
recovery from each burst end to the first two consecutive complete windows
whose outstanding command counts are within the matched steady window
range. Distinguish scheduled-but-unpublished commands from published
commands awaiting terminal answers. If no qualifying windows occur before
drain ends, retain a right-censored observation. This rule requires an
aligned, verified window stream before a recovery duration can be reported.

The Python research tools use Python 3.11 or later. Loopback UDP uses a
65,536-byte network term, a 16,384-byte initial receiver window and disabled
spy connection simulation. The driver count and collection scope differ
between the two topology cells, and both are part of the documented layout.

For a functional resource smoke, the local workload launcher can opt into
host pressure, thermal zone 0 and one allowed CPU's frequency with
`HFT_RESEARCH_RESOURCES=1 HFT_RESEARCH_HOST_ENVIRONMENT=1`. Unsupported or
invalid readings are reported as unavailable. Frozen research campaigns
keep this additional sampler disabled so its overhead does not change the
historical measurement mode.

## Baseline checkpoints and recovery timelines

On a steady campaign, pass both checkpoint options shown below to bracket
each discovery seed block with the same fixed-seed baseline. The controller
compares scheduled-response p99 against the first checkpoint at that rate.
Exceeding the frozen tolerance records the observation in campaign-drift.json
and exits 3. Resume retains that decision. Confirmation seeds must be disjoint
from the discovery and checkpoint seeds and are reserved for a separate run.

```bash
python3 research/campaign.py --output build/checked-plan --dry-run \
  --candidate-drain 16 --seeds 920 --confirmation-seeds 921 922 923 \
  --checkpoint-seed 919 --checkpoint-drift-percent 75
python3 research/recovery.py path/to/steady path/to/burst --plot build/backlog.svg
python3 research/recovery.py --pause path/to/local-overload-output
python3 research/topology.py path/to/matched-guest-evidence
```

Pass the timeline flag to the campaign to record actual client-clock
observations of scheduled arrivals, sends, answers and outstanding commands
at a nominal 1 ms cadence. The series is preallocated and written after
trading. Two observed stable samples with at most 2.5 ms between them are
required to report sampled recovery. Sparse records without an observed
excursion remain unavailable. The topology validator uses client RTT
without subtracting host and guest timestamps.

## Limits on interpretation

Check the source revision at both endpoints before comparing a guest deployment with local IPC. A change in driver placement or scheduling can change latency even when the workload is identical. The historical measurements used a shared host.

The process and Aeron counter samples cannot resolve recovery within a 20 ms burst. Use the [pause trace](../../research/study/data/pause.csv) for the longer interruption experiment. A finer burst study would need shorter sampling windows and a separate measurement of collection overhead.
