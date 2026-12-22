# Low-latency trading infrastructure optimizer

**UIUC IE 421 · Group 02** — Ansh Shah, Bhanu Kunam, Keshav Varma and William Hubbe

[Final report (PDF)](report/final-report.pdf) · [Report with source links](report/final-report.md) · [Offline demo](viewer/index.html) · [Architecture](docs/architecture/overview.md) · [Evidence](research/study/report.md)

Two deployments answered 500 commands per second. The trader waited **13.52 µs** at the 99th percentile in one deployment and **2.52 ms** in the other, measured as medians across five runs each. This testbed lets you replay an order, change how messages travel, and measure where the trader spends time.

A C++20 exchange matches orders for two logical clients on one instrument. Aeron carries SBE messages over shared memory or UDP. A Python controller compares settings under matched workloads, checks every command and restores the reference configuration when a candidate fails.

## Watch a trade

Extract the ZIP, open [viewer/index.html](viewer/index.html) in a browser, click **Play example order**, then step through the recording. A seller posts ten units. A buyer takes four. The seller cancels the remaining six. Look for two execution reports and one trade. The [offline demo](docs/operations/replay-demo.md) needs only a browser.

## How the system works

The [architecture guide](docs/architecture/overview.md) traces an order from the trader through validation and matching to the private reply and public market data. The controller runs outside the exchange.

```mermaid
flowchart LR
  C[Python controller] -. workload .-> T[Trader A and B]
  T -->|Aeron commands| G[Gateway sessions]
  G --> B[Single order book]
  G -->|Rejects| R[Reply routing]
  B --> R
  R -->|Private replies| T
  B --> P[Market data publisher]
  P -->|Levels and snapshots| S[Market data subscriber]
  T -. timing evidence .-> C
```

## Findings from the December study

| Question | Observation on shared hardware |
|---|---|
| Did placement matter? | Local IPC and guest UDP differed by about 187× in median p99. The layouts also changed drivers and scheduling. |
| Did spinning help? | Median paired p99 fell 14.9% at 5,000/s and rose at 500/s and 1,000/s. |
| Should we pin all roles? | Confirmation runs overlapped. The evidence did not justify switching. |
| Did recovery restore missed deadlines? | Backlog returned to its threshold within 5.21 ms of resume. Each pause still cost 725–728 timeouts. |

The controller kept yield with a drain cap of 64. The measured deployments shared one physical host. Agent-guided experiments, multi-zone hosting and cost optimization remain future work.

## Check the evidence and run the project

From the project root, check the [published data and four figures](research/study/report.md) with Python 3. This works offline without compiling the exchange.

```bash
python3 report/verify.py
```

### Run the exchange

Start with [Ubuntu setup and pinned dependencies](docs/development/dependencies.md). Use Linux x86-64, CMake 3.30+, Ninja, Java 17+, Python 3 and a C++20 toolchain. The native driver needs socket access even for IPC.

```bash
cmake --preset release
cmake --build --preset release
ctest --preset release --output-on-failure
bash scripts/local_trading.sh build/release
python3 optimizer/experiment.py --output build/comparison --idle-strategy spin --drain-cap 32 --dry-run
```

The last command previews the baseline, candidate and seeds. To run a comparison, use a Git checkout so the optimizer can record its source revision and diff. Choose a fresh output directory and omit `--dry-run`. New [research campaigns](docs/experiments/research.md) require a clean checkout.

See [acceptance and rollback](docs/experiments/optimization.md), [verification results](docs/development/verification.md) and the [documentation index](docs/README.md).

## Repository map

| Location | Contents |
|---|---|
| [report](report), [docs](docs/README.md) | Final report, architecture, setup and operating guides |
| [cpp](cpp), [schemas](schemas), [configs](configs) | Matching, gateways, trader, codecs and runtime inputs |
| [optimizer](optimizer), [research](research) | Bounded search, diagnostic rules, experiments and published evidence |
| [viewer](viewer), [monitoring](monitoring) | Replay, live inspection and optional dashboards |
| [scripts](scripts/README.md), [tests](tests), [cmake](cmake), [docker](docker) | Launchers, verification and build support |
| Optional deployments · [Guest demo](docs/operations/host-guest.md), [Vagrant](infra/vagrant), [Terraform](infra/terraform) | Local VM testbed and undeployed Compute Engine design |
