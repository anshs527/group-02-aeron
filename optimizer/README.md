# Experiment controller

Run commands from the repository root. The controller uses the Python standard library and stays outside the order path.

- [experiment.py](experiment.py) compares baseline and candidate settings and checks command accounting.
- [search.py](search.py) evaluates a fixed grid and reserves independent confirmation seeds.
- [recovery.py](recovery.py) journals the prior configuration and manages rollback.
- [diagnosis.py](diagnosis.py) applies [frozen rules](rules.py) and submits eligible changes to the same evaluator.

See [comparison procedures](../docs/experiments/optimization.md) and [diagnostic evaluation](../docs/experiments/diagnosis.md).

The original documentation path in the rules module is part of the frozen file hash. Keep the file byte-identical when reproducing the held-out evaluation. The current guide lives under [experiments](../docs/experiments/diagnosis.md).
