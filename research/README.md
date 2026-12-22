# Trading infrastructure experiments

Read the [final report](../report/final-report.md), follow the [evidence guide](study/report.md), inspect [trial rows](study/data/trials.csv) and [supplemental observations](study/data/supplement.json), or run the [notebook](study/analysis.ipynb) in the study directory with Python, IPython and Matplotlib. The notebook rebuilds the four study plots. The [campaign guide](../docs/experiments/research.md) explains preflight, planning, evidence checks and analysis. After a Release build, preview a fresh comparison with `python3 research/study/study.py baseline`. Execution with --execute requires a clean Git checkout to record source provenance.

## Provenance

December 19 measurements used Release builds from local research changes based on ffacf5a. The native host ran Ubuntu 26.04.1 LTS on an Intel Core Ultra 9 185H with 22 allowed logical CPUs and the powersave governor. Affinity limited placement without isolating cores. The matched guest experiment used the same project sources at both endpoints and shared the physical host. Separate diagnostic trials used WSL2.

The CSV retains pilot, interrupted and unstarted rows. Use completed rows and select campaign names explicitly. The two load cohorts are load and load-interleaved-rerun. The interrupted load-interleaved campaign is excluded from that comparison. Guest, pause and recovery evidence lives in the supplement. The original build/research-12-19 archive holds raw manifests and histograms excluded from Git. CSV paths and hashes refer to that archive. Recomputing summary statistics requires only the included extracts. Checking every raw manifest requires the original archive.

The study predates the repository reorganization. Fresh trials receive their own source and binary identities. The proposed follow-up sweep in the launcher uses different durations and seeds.
