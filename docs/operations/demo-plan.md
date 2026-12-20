# Final demonstration plan (issue #36) — DRAFT for team review

Status: proposal only. Nothing here has been run as a demo, and no results are
claimed. It reuses existing scripts; it adds no code. Owner of #36: Ansh.

## Goal

Show, from a clean checkout, that the exchange is correct, that measurements
are reproducible, and that the controller keeps or rolls back a setting based
on evidence. Issue #36 asks for five flows plus a results summary.

## Segments

| # | Shows | Command (existing) | Evidence kept |
|---|---|---|---|
| 0 | Clean build and tests | `cmake --preset release && cmake --build --preset release && ctest --preset release` | CTest log, commit SHA |
| 1 | Correctness: partial fill then cancel | `bash scripts/local_trading.sh build/release`; then the offline replay in `viewer/index.html` (docs/operations/replay-demo.md) | Launcher log, `viewer/recordings/partial_fill_then_cancel.jsonl` |
| 2 | Market-data gap and snapshot recovery | `ctest --preset release -R md_recovery_capture` (fresh Aeron IPC capture compared with the bundled one; does not overwrite it), then the **Market-data recovery** viewer demo (docs/operations/replay-demo.md §"Market-data recovery") | CTest log |
| 3 | Baseline trials (5 × open-loop workload) | `bash scripts/run_baseline.sh` | `build/release/baselines/run.*` (histograms, CPU, load, patch) |
| 4 | Manual vs automatic setting | `python3 optimizer/search.py --output build/search` | `search.json`, per-comparison histograms and metadata |
| 5 | Rollback | A rejected comparison from segment 4, or `python3 optimizer/experiment.py --output build/comparison ...` interrupted with Ctrl-C, then `--recover` (docs/experiments/optimization.md §Recovery) | `rollback-*` health trial and journal |
| 6 | Diagnosis (optional) | `python3 optimizer/diagnosis.py smoke --build build/release`; report the frozen held-out score (11/15, burst missed) as-is | Diagnosis records |

Monitoring (monitoring/README.md) can run beside segments 3–4 if Docker is
available; it is not required for any result.

## Results summary to produce

For default (`yield/64`), manual (`spin/32`) and automatic (search winner):
response and service latency p50/p99/p99.9 with censoring bounds, achieved vs
offered throughput, send failures and timeouts, spread across the five trials
or three paired trials, and metadata (commit, diff hash, CPU, virtualization,
dependency pins). All from raw files in segments 3–4; label it uncontrolled
unless run on dedicated hardware.

## Open questions for the team

1. **Hardware.** Dedicated machine or a laptop? Without dedicated hardware the
   summary must say results are uncontrolled (docs/experiments/measurement.md).
2. **Rollback trigger.** There is no fault-injection flag in
   `optimizer/experiment.py`. Is a rejected comparison or a Ctrl-C interruption
   acceptable, or should an injection option be added (new code, separate
   issue)?
3. **GCP.** Include the GCP run (#34) as optional, or state it was not run?
   Any run needs explicit authorization and the cost review in
   infra/terraform/README.md.
4. **Time budget.** Segments 3–4 run many trials; decide whether to run them
   live or present recorded results and only replay them.
5. **Fresh environment.** Which clean machine (native Ubuntu 24.04 is the
   reference) records the final verification entry?
