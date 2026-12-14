# Experiment controller

The Python control plane lives in `scripts/`. It stays outside the
latency-sensitive trading processes.

- `experiment.py` runs paired baseline/candidate comparisons (#30) under the
  #24 acceptance rule. Its allowlist is `ALLOWED` (#29).
- `experiment_recovery.py` handles rollback and `--recover` (#31).
- `experiment_search.py` runs a bounded grid search with confirmation (#32).
- `diagnosis.py` and `diagnosis_rules.py` implement evidence-based bottleneck
  diagnosis (#35). Their proposals go through `experiment.py`.

See [docs/experiments.md](../docs/experiments.md) and
[docs/diagnosis.md](../docs/diagnosis.md). Results are uncontrolled local runs,
not performance claims.
