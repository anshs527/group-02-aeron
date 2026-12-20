"""Search a fixed grid and independently confirm a selected trading setting."""
import argparse
import fcntl
import json
from pathlib import Path
import signal
from statistics import median

# Allow direct execution from a checkout without installing the package.
if __package__ in (None, ""):
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from optimizer.experiment import BASELINE, LATENCY_KEYS, ROOT, SEEDS, restore, run
from optimizer.recovery import Recovery

GRID = (("spin", 32), ("yield", 32))
CONFIRM_SEEDS = (25, 26, 27)


def evaluate(build, directory, settings, seeds, **options):
    """One locked comparison; options (workload, baseline) pass through to run()."""
    directory.mkdir()
    recovery = Recovery(directory)
    with (directory / "controller.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        try:
            run(build, directory, settings, recovery, seeds=seeds, **options)
        except KeyboardInterrupt:
            restore(build, directory, recovery)
            raise
    return json.loads((directory / "summary.json").read_text())


def search(build, output, budget, execute=evaluate):
    if not 1 <= budget <= len(GRID):
        raise ValueError("budget outside fixed grid")
    results = []
    eligible = []
    for index, settings in enumerate(GRID[:budget], start=1):
        directory = output / f"candidate-{index}"
        result = execute(build, directory, settings, SEEDS)
        reason = result.get("error")
        if result.get("improved"):
            score = median(result["samples"][LATENCY_KEYS[0]]["candidate"])
            eligible.append((score, index, settings))
            reason = "passed discovery gates"
        elif reason is None:
            reason = "latency improvement gate failed"
        results.append({"settings": settings, "evidence": directory.name,
                        "label": "manual" if index == 1 else "grid", "decision": reason})
    selected = BASELINE
    confirmation = None
    if eligible:
        _, _, settings = min(eligible)
        directory = output / "confirmation"
        result = execute(build, directory, settings, CONFIRM_SEEDS)
        confirmation = {"settings": settings, "evidence": directory.name,
                        "result": result.get("error") or (
                            "confirmed" if result.get("improved") else "latency improvement gate failed")}
        if result.get("improved"):
            selected = settings
    report = {"selected": selected, "baseline": BASELINE, "confirmation": confirmation,
              "evaluated": results, "budget": budget, "remaining_grid": GRID[budget:]}
    (output / "search.json").write_text(json.dumps(report, indent=2) + "\n")
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=ROOT / "build/release")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--budget", type=int, choices=range(1, len(GRID) + 1), default=len(GRID))
    parser.add_argument("--dry-run", action="store_true")
    args = parser.parse_args()
    if args.dry_run:
        print(json.dumps({"baseline": BASELINE, "grid": GRID[:args.budget],
                          "seeds": SEEDS, "confirmation_seeds": CONFIRM_SEEDS}))
        return 0
    output = args.output.resolve()
    output.mkdir(parents=True)
    signal.signal(signal.SIGTERM, lambda *_: signal.raise_signal(signal.SIGINT))
    try:
        print(json.dumps(search(args.build.resolve(), output, args.budget), indent=2))
    except KeyboardInterrupt:
        return 130
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
