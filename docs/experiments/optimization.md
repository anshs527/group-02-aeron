# Paired local experiments

Use a Git checkout for live comparisons. The controller records HEAD and the source diff. From an extracted ZIP, add `--dry-run` to the Python command to preview the comparison without a build.

Configure the [Release preset](../development/build.md), then run the comparison.

```bash
cmake --build --preset release -j4
python3 optimizer/experiment.py --output build/comparison --idle-strategy spin --drain-cap 32
```

Pass `--dry-run` to print the plan without launching processes or creating
the output directory. Use a fresh output directory for every comparison.
The baseline uses `yield` with a drain cap of 64. Each side uses each of the
three seeds with the same 2 s warm-up and 10 s measurement window at 500
commands/s. Every trial starts a fresh trading loop and runs the same
post-measurement accounting and histogram checks as the baseline scenario.

A comparison is valid when both sides of every pair use the same workload
plan, all 5,000 measurement commands are sent and answered in each trial,
there are zero failed sends, unsent commands, timeouts, and outstanding
commands, and every trial sustains at least 495 responses/s. Matching and
response accounting must pass the workload launcher's checks. Latencies are
in nanoseconds. A candidate improves under this gate if every candidate
response p99 is lower than every baseline response p99 and its median
service p99 is at most the baseline median.

The output retains each trial's workload spec, resolved settings, metadata,
histograms, launcher log, and exit result. `summary.json` records the comparison.
Exit 0 denotes a valid comparison, and `improved` records the latency decision.
Results on a shared host reflect scheduling and machine load.

## Recovery

Each trial runs in its own process group. A journal under the output directory
records the baseline and candidate settings before the process can start.
A rejected comparison, failed trial, or handled interruption runs the reference
workload with the baseline settings before clearing the journal. The baseline
health trial and its metadata are retained under `rollback-*`.

After an unhandled controller exit, run
`python3 optimizer/experiment.py --output build/comparison --recover` with the
same build. The controller checks the recorded boot and process start identity
before signaling its process group, then runs the baseline health check.
Keep the output directory until recovery succeeds. A failing health check
retains the journal for another attempt.

## Bounded search

Run `python3 optimizer/search.py --output build/search`. The fixed
grid compares the manual choice `spin/32` and the alternative `yield/32`
against the default `yield/64`. `--budget 1` evaluates only the manual
choice and records the unevaluated setting. Each comparison uses three
paired trials with the same workload and seeds. The best eligible candidate
by median response p99 must pass a second comparison with seeds 25, 26, and
27 before it is selected. A rejected or failed comparison invokes rollback.
If no candidate passes discovery or confirmation, the selected setting is
the default. Each comparison's raw histogram, metadata, and settings evidence
is retained alongside `search.json`.

## Other workloads and the allowlist

`experiment.ALLOWED` is the single allowlist: `idle` yield|spin and `drainCap`
1..64. The argparse choices use it, and `tests/test_diagnosis.py` checks that
`workload_trader` (`cpp/tools/local_trading/options.hpp`) enforces the same
values. `run()` and `optimizer.search.evaluate()` also accept
`workload=<steady spec text>` and `baseline=(idle, drainCap)`. The measurement
counts, offered rate and 99% throughput floor then follow from the spec. The
`seed=22` line is replaced per seed, as before. With the default arguments, the
comparison is exactly the one above. `compare()` and `restore()` are
unchanged. The bottleneck diagnosis ([diagnosis.md](diagnosis.md)) submits its
proposals this way.

## Tests

CTest runs `python_experiment`, `python_experiment_search` and
`python_diagnosis` as `unit` tests. `python_experiment_recovery` and
`diagnosis_smoke` start processes, so they run as `integration` tests with
bounded timeouts. Directly: `cd tests && python3 -m unittest test_experiment
test_experiment_search test_experiment_recovery test_diagnosis`.
