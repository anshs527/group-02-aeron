# Study evidence and reproduction

The [final report](../../report/final-report.md) interprets the December measurements. This guide maps each figure to its inputs. See the [study inventory](../README.md) for hardware, source revisions and the limits of the published extracts.

| Figure | Input | What to check |
|---|---|---|
| [1 · Load](load.png) | [Trials](data/trials.csv) · `load` and `load-interleaved-rerun` | Compare medians of five completed trials per rate within each sweep. Exclude the interrupted campaign. |
| [2 · Deployment](topology.png) | [Trials](data/trials.csv) · `topology` and [guest summaries](data/supplement.json) | Keep loopback and guest comparisons separate. Both guest endpoints shared a physical host. |
| [3 · Tuning](tuning.png) | [Trials](data/trials.csv) · `idle` | Match workload digest and seed at each rate before comparing spin with yield. |
| [4 · Recovery](recovery.png) | [First pause trace](data/pause.csv) and [pause summaries](data/supplement.json) | Time zero marks resume. Backlog recovery and missed deadlines measure different outcomes. |

## Verify the published evidence

From the project root, run `python3 report/verify.py`. The [verifier](../../report/verify.py) checks cohort statistics, supplemental observations and the four plots stored in the [executed notebook](analysis.ipynb). To regenerate the plots, run the notebook with Python 3, IPython and Matplotlib from this directory.

The historical campaign validator checked 210 planned cells. Two interrupted attempts and one successful retry explain why the CSV contains 211 rows. There were 192 completed trials, two incomplete attempts and 17 unstarted cells. Completed runs recorded **1,594,640 on-time answers**, including 350,828 business rejects, and zero unsent, failed or timed-out measurement commands. Rejects count toward answered traffic. Fills and accepted orders have separate meanings.

The CSV includes references to raw manifests outside the submission. Rechecking those hashes requires the original research archive. The included extracts suffice for the summary checks.

## Run a new study

Use a clean Git checkout on Linux and follow the [research workflow](../../docs/experiments/research.md). After a Release build, preview the baseline with `python3 research/study/study.py baseline`. The [launcher](study.py) uses fresh seeds and durations. It requires `--execute` to collect data. Keep new outputs separate from the historical extracts.
