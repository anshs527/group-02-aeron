# Exchange performance under load

**December 19 study · IE421 · Historical Release measurements on a shared Linux host**

The exchange kept up with **10,000 commands per second** in ten five-second IPC trials. At that rate the two sweeps produced median scheduled-response p99 values of **8.131 µs and 3.975 µs**. Throughput reproduced more closely than latency. That difference is why this study uses repeated, paired trials before recommending a runtime change.

**Decision.** Keep the trader at `yield` with a drain cap of 64. Spin showed a promising result at 5,000/s, but none of the three tested rates met the project's adoption rule. The next performance experiment should extend the load sweep and repeat the tuning comparison near the highest verified passing rate.

[Executed analysis notebook](analysis.ipynb) · [Trial data](data/trials.csv) · [Supplemental observations](data/supplement.json) · [New study procedure](#run-a-new-study)

## 1. Where did the exchange keep up?

The trader generated commands on a fixed schedule independent of replies. Every point below represents a fresh run. The left panel shows achieved on-time answers per second. The right panel shows the 99th percentile from scheduled arrival to the observed answer, including any delay before the trader could publish. Lines connect the medians of five run-level p99s per rate.

![Two sweeps match offered throughput at four rates while the scheduled p99 varies between sweeps.](load.png)

| Offered/s | Completed/s in both sweeps | Blocked p99, median [range] µs | Interleaved p99, median [range] µs |
|---:|---:|---:|---:|
| 500 | 500 | 30.063 [20.895–32.479] | 13.359 [11.751–16.159] |
| 1,000 | 1,000 | 18.191 [17.599–23.439] | 8.303 [7.411–11.703] |
| 5,000 | 5,000 | 8.047 [6.583–8.871] | 3.769 [3.515–6.995] |
| 10,000 | 10,000 | 8.131 [5.839–14.647] | 3.975 [3.777–6.443] |

The first sweep ran rates in blocks. The repeat randomized the rate order for each seed. Seed sets and time of day also differed. The data cannot isolate which factor shifted latency. At 500/s a five-second trial has only 2,500 answers, so the extreme tail is particularly uncertain. The highest tested rate is a short-window lower bound on demonstrated throughput. Saturation remains open.

## 2. Would spinning improve the trader?

Each line joins runs with the same workload digest and seed at drain cap 64. Blue indicates lower p99 with spin. Orange indicates higher p99. The panels have separate vertical scales.

![Paired scheduled p99 for five yield and spin runs per rate.](tuning.png)

| Commands/s | Yield median µs | Spin median µs | Median within-pair change |
|---:|---:|---:|---:|
| 500 | 23.087 | 25.135 | +8.9% |
| 1,000 | 18.463 | 21.775 | +18.3% |
| 5,000 | 7.659 | 6.243 | −14.9% |

The controller requires the slowest candidate p99 to beat the fastest baseline p99 and the median publication-to-answer p99 to stay at or below baseline. All three comparisons missed that gate. The negative change at 5,000/s warrants a targeted follow-up. Its size is the median of five paired percentage changes, which can differ from the percentage change between column medians.

## 3. How much did deployment matter?

![IPC and UDP p99 for five loopback pairs and five guest pairs on a logarithmic scale.](topology.png)

Five matched pairs at 1,000/s produced median p99 of **10.631 µs for IPC and 981.503 µs for loopback UDP**. A separate five-pair comparison at 500/s produced **13.519 µs for IPC and 2,523.135 µs for guest UDP**. Both layouts in each comparison sustained the offered rate. For this testbed, equivalent throughput hid substantial differences in how long clients waited.

These are whole-deployment comparisons. Driver count, kernel routing, guest scheduling, and runtime differences can all affect the result. The guest shared physical hardware with the host. Client-clock round trips cannot establish one-way network delay. The two panels use different offered loads.

## 4. What happened when the exchange stopped responding?

![Unresolved commands during a deliberate exchange pause and immediately after resume.](recovery.png)

In three deliberate 1.5-second pauses, unresolved commands peaked during the pause at 2,244, 2,242 and 2,280. After resume the sampled backlog returned to its pre-pause threshold in **5.21, 4.53 and 4.38 ms**. Recovery required two consecutive samples at or below that threshold within 2.5 ms of one another. The first trace is available as [relative time and unresolved work](data/pause.csv).

Each pause also produced 58–59 failed sends and 725–728 timed-out commands. Clearing the backlog quickly still left clients with missed deadlines. These injected failures sit outside the healthy campaign totals.

- Five burst runs with 5,000/s peaks produced 60 observed 20 ms windows. None crossed the matched steady control's sampled backlog maximum. Recovery duration is unavailable. Brief excursions between samples could have gone unseen.
- All three market-data gap captures ended synchronized at sequence 4 with bids of 2 at 99 and 1 at 98, and an ask of 3 at 101. This demonstrates reconstruction after the fixture's missing update.

## Evidence and reproducibility

The historical campaign validator checked 210 planned cells. Two interrupted attempts and one successful retry explain why the CSV contains 211 rows. There were 192 completed trials, two incomplete attempts and 17 unstarted cells. Completed runs recorded **1,594,640 on-time answers**, including 350,828 business rejects, and zero unsent, failed or timed-out measurement commands. Rejects count toward answered traffic. Fills and accepted orders have separate meanings.

The trial CSV comes from the December 19 versioned campaign list. Its evidence paths are relative to the original research archive and include manifest hashes. The notebook selects `load`, `load-interleaved-rerun`, `idle` and `topology` by name. The supplemental JSON contains the revalidated matched guest summaries, burst comparisons, pause summaries and book checkpoints extracted from the three recovery traces. The [study inventory](../README.md) records the hardware, revisions and archive locations. The original raw archive is required to repeat manifest validation.

Open the notebook with Python 3, IPython and Matplotlib. Run all cells from the repository root or this directory. The included data regenerates all four figures offline. Keep fresh exports separate. The study used the December 19 research checkout based on ffacf5a with local changes. The following protocol is pending on merged main.

## Run a new study

Start in a clean checkout with this study available. Record the commit, build and dependency hashes, OS, CPU topology, power policy, process placement and background activity. Use a quiet dedicated Linux host if available. Keep the viewer and dashboards off and run one campaign at a time.

```bash
cmake --preset release
cmake --build --preset release
python3 research/preflight.py
python3 research/study/study.py baseline
python3 research/study/study.py baseline --execute
```

The study launcher previews by default. Add `--execute` to run a phase after acceptance. Fresh results go under `build/measurement-study/fresh` with separate campaigns and analysis folders. Use a new `--output` for retries. Retain all failed manifests. The follow-up protocol is separate from the historical results above.

| Phase argument | Decision and next action |
|---|---|
| `baseline` | Five seeds at 500 and 1,000/s. Require full accounting, zero failed sends, unsent, timed-out or outstanding work, and at least 99% of offered throughput in every run. |
| `sweep` | Five seeds per rate for 30 seconds from 1,000 to 100,000/s. Stop at the first failure. Investigate correctness, setup and evidence errors separately from capacity. |
| `failure --rate R` | After a genuine performance failure, run two independent attempts. Require two failures in three attempts to confirm the upper bound. Otherwise report mixed results. |
| `refine --rate R` | Test the midpoint rounded to 1,000/s. Repeat for at most three refinements or until the gap is 1,000/s. Apply the same failure rule. |
| `verify --rate R` | Use five new seeds at the highest passing rate. If all rates pass, report the confirmed lower bound. |
| `discovery --rate R` | Compare spin and yield at 500/s and at the verified rate separately. Five pairs and six fixed-seed checkpoints per rate. Investigate any drift stop exceeding 50% before a new campaign. |
| `confirmation --rate R` | Only after discovery passes, repeat with five held-out seeds and the same adoption rule. |
| `cpu --rate R` | Three instrumented pairs at each tuning rate. Compare role CPU and latency within this collection mode. |
| `transport` | Five IPC and loopback UDP pairs at 1,000/s with resource collection. |
| `burst` | Alternate five seeded pairs. Compare 500/s with 5,000/s peaks for 20 ms every 200 ms against steady 950/s. Save paired timelines and backlog plots. |

For the guest extension, follow the [testbed guide](../../infra/vagrant/README.md) and [research workflow](../../docs/experiments/research.md). Check matching source revisions and UDP acceptance before alternating five IPC and guest pairs at 500/s. Repeat the overload fixture with timeline collection and the market-data recovery fixture three times each. Review fault accounting separately from clean trials.

For a short demonstration, show the partial-fill and cancellation replay, then the load and tuning plots. Finish with the pause trace and the distinction between clearing a backlog and meeting a client's deadline.
