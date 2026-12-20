# Evidence-based bottleneck diagnosis (issue #35)

This optional extension tags a run with the bottleneck its measurements point
to. Each diagnosis cites the measured evidence behind it. Where an allowlisted
setting might help, the diagnosis proposes a change, and the existing paired
runner tests that proposal. Rules are explicit and deterministic, and their
thresholds were calibrated on a training split. They were frozen before a
separate held-out split was run.

**The initial evaluation used `uncontrolled-release` on one shared laptop (WSL2, no
isolation, pinning or frequency control). No result is a performance claim.**
Latencies on this host varied by more than 10x between runs of the same
spec, and the WSL2 VM was paused once mid-trial (see Results).

Code: `optimizer/diagnosis.py` (trials, records, submission, guard) and
`optimizer/rules.py` (the frozen rules and thresholds). Fixtures:
`tests/fixtures/diagnosis/`. Tests: `tests/test_diagnosis.py` (unit) and the
`diagnosis_smoke` CTest (integration). There is no new dependency: everything
uses the Python 3 standard library and reuses `optimizer/experiment.py`.

## Why rules and not an LLM

The rules are reproducible bit for bit and unit-testable at their exact
thresholds. They run offline and need no network access or API keys. Every
label traces back to named metric keys and values, and a frozen file hash
proves the held-out split could not have shaped them. An LLM stays optional
and out of scope. At most, it could later rephrase a record's explanation. It
would never choose a label or a setting.

## Evidence per trial

A diagnostic trial is one `scripts/local_workload.sh <build> diagnostic <dir>`
launch. It reconciles processes, invariants and histograms like `baseline`
does, but it records send failures and timeouts instead of failing on them. Each
trial has a private `HFT_METRICS_DIR` on `/dev/shm`. Afterwards,
`metrics_export` saves the #27 counters as `<trial>.prom`. Evidence comes from
`first-metadata.txt` (#23) and those counters:

- **Latency (ns):** `latency.service.all.p50`, `latency.service.all.p99`,
  `latency.sendLag.p99`, `latency.offer.p99` and `latency.response.all.p99`.
- **Accounting:** `measurement.{sent,lateSends,sendFailed,sendTimeouts,unsent,timedOut}`,
  `offeredRate` and `achievedAnswerRate`.
- **Settings and spec:** `client.idle`, `client.drainCap`, `spec.lateThresholdUs`
  and `runClass`.
- **#27 counters:** `counter.backpressure.workload_trader` (trader command
  offers that were backpressured) and `counter.backpressure.local_exchange`
  (exchange event offers that were backpressured, because the trader was not
  reading).

Comparison runs (`experiment.py`) still clear `HFT_METRICS_DIR`, as before.

## Scenarios

The table lists training (T) and held-out (H) values. Each split has a control
spec run at yield/64 (the control) and at spin/64 (the spin reference). The
splits use only allowlisted settings and validated spec keys.

| Scenario | Ground truth | Induced by | T | H |
| --- | --- | --- | --- | --- |
| S0 | no-bottleneck | control spec, yield/64 | 500/s | 400/s |
| S1 | client-loop-saturation | steady rate above what one loop sends on time, yield/64 | 100k/s | 110k/s |
| S2 | drain-starvation | steady rate with a small drain cap, yield | 35k/s, drainCap 1 | 30k/s, drainCap 2 |
| S3 | transport-backpressure | burst profile over a 500/s or 400/s base, yield/64 | 5 ms at 1M/s every 1 s | 8 ms at 500k/s every 800 ms |
| S4 | idle-wakeup | low steady rate, yield/64 | 100/s | 50/s |

All specs use a 1 s warm-up, 4 s of measurement, 2 s of drain and a 500 ms
response timeout. The high-volume S1–S3 specs use `sendTimeoutMs=500`, because
at 50 ms an end-of-run cleanup cancel burst sometimes failed a send.

Seeds are 41–43 for training and 51–53 for held-out. Neither overlaps the
runner's 22–27. Templates carry `seed=22` as a placeholder that `diagnosis.py`
replaces, as `experiment.py` does.

Ground truth is the condition induced by construction. A scenario whose
inducement does not actually produce the bottleneck counts as a miss. This
happened to held-out S3.

## Rules (rulesVersion 1)

Each case is compared with references from the same split and session. The
references are the per-key median (`median_low`, an observed value) of the
split's control trials and of its spin-reference trials. A single noisy control
had decided one training ratio, which is why the median is used.

| Rule | Label | Fires when all hold | Proposal |
| --- | --- | --- | --- |
| R-BP | transport-backpressure | service p50 ≥ 10 × control p50, and `counter.backpressure.workload_trader` > 0 | none (rejected-unsupported): no allowlisted setting changes term length or exchange capacity |
| R-GEN | client-loop-saturation | lateSends/sent ≥ 3/100, and sendLag p99 ≥ 5 × lateThresholdUs | yield → spin; if already spin, halve drainCap; at spin/1, none |
| R-DRAIN | drain-starvation | drainCap ≤ 4, service p99 ≥ 5 × control p99, and `counter.backpressure.local_exchange` > 0 | drainCap → 64 |
| R-IDLE | idle-wakeup | idle = yield, offeredRate ≤ 200, and service p50 ≥ 3/2 × spin-reference p50 | yield → spin |

Outcomes:

- **One rule fires:** its label.
- **R-BP or R-DRAIN fires together with R-GEN:** R-BP or R-DRAIN wins. A
  blocked send or a blocked exchange also delays the schedule, so R-GEN is
  explained.
- **Any other combination fires:** `inconclusive` (conflict).
- **No rule fires and the healthy gates hold:** `no-bottleneck`. The gates are
  zero sendFailed, unsent and timedOut, and an answer rate of at least
  99/100 of the offered rate.
- **No rule fires and a gate fails:** `inconclusive`.
- **Missing or non-positive evidence, a failed launch, or no usable control:**
  `inconclusive`.

Ratios are exact fractions. Calibration findings, all from training:

- Offer p99 could not show backpressure. It measured 20–60 µs at 100–500/s and
  0.4–2.0 µs in the 35k–100k/s and burst runs, and backpressured offers were
  under 1% of sends. The rules therefore read the #27 counters.
- Healthy 500/s runs reached 1.15% late sends and 1.17 ms sendLag p99, so R-GEN
  requires both tests to hold, with a margin.
- At 20k/s, drainCap=1 looked healthy. At 50k/s, it sometimes timed out or
  failed cleanup. 35k/s was stable on all three seeds.

## Record format

`records.jsonl` holds one JSON object per case, with these keys:

- **Identity:** `id`, `rulesVersion`, `rulesSha256`, `split`, `scenario`, `seed`
  and `truth`.
- **Runs:** `runIds`, `controlRunIds`, `spinReferenceRunIds`, `runClass` and
  `runLabel`.
- **Diagnosis:** `settings`, `label`, `ruleFired`, `rulesFired`, `reason` and
  `evidence`.
- **Outcome:** `proposal`, `status`, `statusReason` and `comparisonDir`.

Each `evidence` entry is
`{rule, test, cited: {case|control|spinReference: {key: value}}, value, comparator, threshold, holds}`.
Every test of every rule and gate is cited, whether or not it held.

| Status | Meaning |
| --- | --- |
| `submitted` | written before the comparison runs, then replaced by its outcome |
| `accepted` | the #24 rule held: every candidate response p99 was below every baseline response p99, and the median service p99 did not rise |
| `rolled-back` | the comparison was invalid or not better, and #31 `restore()` ran; the reason names each health trial and its exit |
| `rejected-unsupported` | no allowlisted change exists, or the workload cannot be compared (burst) |
| `inconclusive` | as above |
| `no-action` | no-bottleneck; nothing to propose |
| `not-submitted` | a valid proposal from a `functional-validation` run (Debug, ASan or CI), offline reanalysis, or an evaluation with `--no-submit` |

## Submission (no bypass)

`validate_proposal` accepts only keys and values in `experiment.ALLOWED`
(`idle` yield|spin, `drainCap` 1..64), and only when they change the current
setting. It also requires a steady workload. `ALLOWED` drives `experiment.py`'s
argparse. A unit test checks that `cpp/tools/local_trading/options.hpp`
enforces the same values. `local_workload.sh` checks flag names only, as before.

Proposals with the same scenario, setting change and split are submitted once,
through `optimizer.search.evaluate` → `experiment.run(..., workload=spec,
baseline=current)`. The #30 runner applies the #24 acceptance criteria. The
#31 recovery health trial uses the workload saved in the comparison's
`run.json` and the baseline settings in the journal. Default comparisons
continue to use `baseline.spec`. When the health trial fails, the journal
stays pending, and the record says to run `--recover`.

## Split and guard

1. All calibration used training seeds 41–43 and training specs only. The
   evidence is in `build/release/diagnosis/calibration/`.
2. The held-out specs were written after calibration and before the freeze. No
   held-out trial ran before the freeze.
3. `python3 optimizer/diagnosis.py freeze` wrote
   `build/release/diagnosis/freeze.json`. It holds `rulesSha256`, the manifest
   SHA-256, each held-out spec's SHA-256 and the thresholds. It refuses to
   overwrite an existing record.
4. `evaluate`, `collect` and `diagnose` refuse the held-out split unless
   `--rules-sha` equals the frozen hash and the rules file, manifest, held-out
   specs and thresholds still match the record. Held-out collection stamps
   its `run.json` with the rules, manifest and spec hashes. Reclassification
   checks those hashes against the freeze record. Older held-out evidence
   that lacks these hashes requires a fresh collection.

Frozen `rulesSha256`:
`0d3a4684155433e756ad08fcc0c4e4c7865e755cb4d70c7a5369e2731a0679f2`
(manifest `e91f44df…6b41`). No rule or threshold changed after the freeze.

## Running

```bash
cmake --build --preset release
python3 optimizer/diagnosis.py evaluate --split training            # trials, records, proposals
python3 optimizer/diagnosis.py freeze                               # once, before held-out
python3 optimizer/diagnosis.py evaluate --split heldout --rules-sha <rulesSha256>
python3 optimizer/diagnosis.py diagnose --evidence <dir> --rules-sha <rulesSha256>  # reclassify held-out evidence
python3 optimizer/diagnosis.py smoke --build build/debug            # what CTest runs
```

Pass `--no-submit` to skip the comparisons. On this host a split took about
2 min of trials (monotonic). Each comparison took about 1 min, plus about
15 s for a rollback health trial, so a full split took about 5–12 min of wall
time. The S1 comparison at 100k/s took longer. Outputs go to `build/release/diagnosis/<split>-<UTC>/`:

- `run.json`, `source.patch`, `specs/` and `trials/` (launcher directories,
  logs, `.prom` files and `.json` files);
- `evidence.json`, `records.jsonl` and `report.json`;
- `comparisons/<scenario>-<idle>-<drainCap>/`, the full experiment.py output
  including `rollback-*`.

## Results (2026-12-13, uncontrolled-release, single shared WSL2 laptop)

The host was Ubuntu 24.04.1 LTS on WSL2 (kernel 5.15.167.4), 22 logical CPUs,
GCC 13.3.0 and Release builds at commit f2481bd plus uncommitted changes. All
runs used rules hash `0d3a4684…79f2`.

### Diagnosis accuracy

| Scenario | Training | Held-out run 1 | Held-out run 2 |
| --- | --- | --- | --- |
| S0 healthy | 3/3 | 3/3 | 3/3 |
| S1 saturation | 3/3 | 2/3 | 3/3 |
| S2 drain | 3/3 | 3/3 | 3/3 |
| S3 backpressure | 3/3 | 0/3 | 0/3 |
| S4 idle | 3/3 | 3/3 | 2/3 |
| **All** | **15/15** | **11/15** | **11/15** |

The training figures come from re-running training under the frozen rules
(`training-20261213T195051Z`). An identical result before the freeze differed
only in two comment lines of the rules file. The held-out runs are
`heldout-20261213T200414Z` and `heldout-20261213T202338Z`.

Held-out confusion:

| Truth → label | Run 1 | Run 2 |
| --- | --- | --- |
| transport-backpressure → no-bottleneck | 3 | 3 |
| client-loop-saturation → inconclusive | 1 | 0 |
| idle-wakeup → no-bottleneck | 0 | 1 |
| all other cases correct | 11 | 11 |

- **S3, 0/6.** The held-out burst shape (8 ms at 500k/s) did not reproduce the
  training queueing. Service p50 was 0.3–1.5 × the control median, against
  45–134 × in training. The trader's backpressure counter was only 2–13. The healthy
  gates held, so the cases were labelled `no-bottleneck`. The inducement did not
  generalise, and the rule only recognises the queueing the training shape
  produced.
- **S2 (drainCap 2, 30k/s) generalised, 6/6.** Its service p99 was 5.7–19 × the
  control median (28–35 × in training), with exchange-side backpressure counts
  of 1–9.
- **Run-to-run disagreements (2 of 15).**
  - S1 seed 53 in run 1 was a launcher failure (`Aeron client closed`), so it
    was `inconclusive`. Its trial spans a 14.9-minute wall-clock gap (14:05:53
    to 14:20:47) but only 21.8 s of monotonic time, so the VM was paused
    mid-trial. Run 2 labelled it correctly.
  - S4 seed 52 was correct in run 1 (6283/2797 = 2.25 × the spin reference) but
    `no-bottleneck` in run 2 (8303/5607 = 1.48 < 3/2), because the spin
    reference median moved.

### Review run on Ubuntu 26.04.1

A separate local Release evaluation used the same frozen rules and held-out
seeds 51–53 with comparisons disabled. All 21 trials completed. The diagnoses
matched 7 of 15 scenario labels: healthy 3/3, saturation 2/3, drain 0/3,
backpressure 0/3, and idle 2/3. The drain and backpressure cases all reported
`no-bottleneck` on this host. Reanalysis of the saved evidence reproduced
the diagnoses. These results describe sensitivity to the local workload and
host environment. The frozen thresholds were retained.

### Proposal outcomes

| Split | Comparison | Outcome | Reason |
| --- | --- | --- | --- |
| training | S1 yield/64 → spin/64 | rolled-back | all six trials valid; `compare()` on their metadata gives `improved=false`; restore's health trial failed (`MediaDriver keepalive: age=282456ms > timeout=10000ms`), so the journal stayed pending; `experiment.py --recover` then passed its health trial (exit 0) |
| training | S2 yield/1 → yield/64 | rolled-back | #24 latency gate; health trial exit 0 |
| training | S4 yield/64 → spin/64 | rolled-back | #24 latency gate; health trial exit 0 |
| held-out 1 and 2 | S1, S2, S4 as above | rolled-back (6 of 6) | #24 latency gate; every health trial exit 0 |

No proposal was accepted. The three S3 training diagnoses were recorded as
`rejected-unsupported`.

The #24 rule needs every candidate response p99 below every baseline response
p99. In all eight post-freeze comparisons with a summary, the two sets of three
response p99 samples overlapped. That alone fails the rule. The median service
p99 test also failed for S4 in both held-out runs and for S1 in run 1. In these
comparisons, every trial passed the runner's accounting and throughput checks.

In the earlier pre-freeze training evaluation, two comparisons were invalid:
the S2 baseline failed cleanup, and an S4 candidate failed with
`Aeron client closed`. Both were rolled back with health trials that passed.

### Environment notes

`dmesg` showed Hyper-V `TimeSync` events and WSL `drop_caches` events during
the session. Held-out run 1's S1-53 failure coincides with a measured VM pause,
which is the 14.9-minute wall-clock gap above. The 282-second driver keepalive
age in the training S1 health trial, and the pre-freeze `Aeron client closed`,
are consistent with similar pauses, but those two were not traced. Such
failures become `inconclusive` or `rolled-back` and are never counted as
correct.

## Limits

- Three seeds per scenario. Differences of one case are within run-to-run
  variation (two disagreements in fifteen).
- R-DRAIN and R-IDLE read the configured setting (`client.drainCap` or
  `client.idle`) as well as measurements. They recognise a known starving or
  yielding configuration. They do not discover one from latency alone.
- R-BP cannot propose anything: the term length and exchange capacity are not
  on the allowlist.
- References are medians over the same session's control trials, so a session
  whose controls fail is `inconclusive` throughout.
- One host, uncontrolled. The thresholds may not transfer to other hardware
  without recalibrating on a new training split and freezing again.
