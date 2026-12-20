# Low-latency trading infrastructure optimizer

**UIUC IE 421 · Group 02** — Ansh Shah, Bhanu Kunam, Keshav Varma and William Hubbe

[Technical report (PDF)](report/final-report.pdf) · [Read online](report/final-report.md) · [Study data and figures](research/study/report.md) · [Documentation](docs/README.md)

Two deployments answered 500 commands per second. The trader waited **13.52 µs** at the 99th percentile in one deployment and **2.52 ms** in the other, measured as medians across five runs each. This testbed lets you replay an order, change how messages travel, and measure where the trader spends time.

A C++20 exchange matches orders for two logical clients on one instrument. Aeron carries SBE messages over shared memory or UDP. A Python controller compares settings under matched workloads, checks every command and restores the reference configuration when a candidate fails.

## Watch a trade

Open [viewer/index.html](viewer/index.html) from a local checkout, click **Play example order**, then step through the recording. A seller posts ten units. A buyer takes four. The seller cancels the remaining six. Look for two execution reports and one trade. The [offline demo](docs/operations/replay-demo.md) needs only a browser.

```mermaid
flowchart LR
  C[Python controller] -. workload .-> T[Trader A and B]
  T -->|Aeron commands| G[Gateway sessions]
  G --> B[Single order book]
  B -->|Private replies| T
  B -->|Levels and snapshots| S[Market data subscriber]
  T -. timing evidence .-> C
```

## Build and run

Start with [Ubuntu setup and pinned dependencies](docs/development/dependencies.md). Use Linux x86-64, CMake 3.30+, Ninja, Java 17+, Python 3 and a C++20 toolchain. The native driver needs socket access even for IPC.

```bash
cmake --preset release
cmake --build --preset release
ctest --preset release --output-on-failure
bash scripts/local_trading.sh build/release
python3 optimizer/experiment.py --output build/comparison --idle-strategy spin --drain-cap 32 --dry-run
```

Remove the last flag to run a comparison in a fresh output directory. See [acceptance and rollback](docs/experiments/optimization.md) and the [verification record](docs/development/verification.md).

## Findings from the December study

| Question | Observation on shared hardware |
|---|---|
| Did placement matter? | Local IPC and guest UDP differed by about 187× in median p99. The layouts also changed drivers and scheduling. |
| Did spinning help? | Median paired p99 fell 14.9% at 5,000/s and rose at 500/s and 1,000/s. |
| Should we pin all roles? | Confirmation runs overlapped. The evidence did not justify switching. |
| Did recovery restore missed deadlines? | Backlog returned to its threshold within 5.21 ms of resume. Each pause still cost 725–728 timeouts. |

The controller kept yield with a drain cap of 64. The measured deployments shared one physical host. Agent-guided experiments, multi-zone hosting and cost optimization remain future work.

## Repository map

| Location | Contents |
|---|---|
| [cpp](cpp), [schemas](schemas), [configs](configs) | Matching, gateways, trader, codecs and runtime inputs |
| [optimizer](optimizer), [research](research) | Bounded search, diagnostic rules, experiments and published evidence |
| [viewer](viewer), [monitoring](monitoring) | Replay, live inspection and optional dashboards |
| [scripts](scripts), [tests](tests), [cmake](cmake) | Launchers, verification and build support |
| [Guest demo](docs/operations/host-guest.md), [Vagrant](infra/vagrant), [Terraform](infra/terraform) | Local VM testbed and undeployed Compute Engine design |

See [contributing](CONTRIBUTING.md) for development checks.
