"""Compare allowed trading settings with paired Release workload trials."""
import argparse
import fcntl
import json
import os
from pathlib import Path
import platform
import signal
from statistics import median
import subprocess
import tempfile

# Allow direct execution from a checkout without installing the package.
if __package__ in (None, ""):
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from optimizer.recovery import Recovery

ROOT = Path(__file__).resolve().parents[1]
SEEDS = (22, 23, 24)
BASELINE = ("yield", 64)
MIN_RATE = 495
LATENCY_KEYS = ("latency.response.all.p99", "latency.service.all.p99")
# The controller allowlist (issue #29). workload_trader enforces the same values
# (cpp/tools/local_trading/options.hpp); tests/test_diagnosis.py checks they agree.
ALLOWED = {"idle": ("yield", "spin"), "drainCap": (1, 64)}
# Expected baseline.spec measurement: 500 commands/s for 10 s.
DEFAULT_EXPECTED = {"offeredRate": 500, "count": 5000, "minRate": MIN_RATE}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_metadata(path):
    data = {}
    for line in path.read_text().splitlines():
        if not line or line.startswith("#"):
            continue
        key, separator, value = line.partition("=")
        require(separator and key and key not in data, f"invalid metadata at {key!r}")
        data[key] = value
    return data


def expectations(spec_text):
    """Measurement counts a steady spec must reach, for a non-default comparison."""
    spec = {}
    for line in spec_text.splitlines():
        if line and not line.startswith("#"):
            key, _, value = line.partition("=")
            spec[key] = value
    require(spec.get("profile") == "steady", "only steady workloads can be compared")
    rate, measure = int(spec["rate"]), int(spec["measureMs"])
    require(rate * measure % 1000 == 0, "rate × measureMs must be a whole number of commands")
    return {"offeredRate": rate, "count": rate * measure // 1000, "minRate": -(-rate * 99 // 100)}


def validate(data, settings, plan=DEFAULT_EXPECTED):
    idle, drain = settings
    count = str(plan["count"])
    expected = {
        "format": "2", "latency.unit": "ns", "runClass": "uncontrolled-release",
        "result": "ok", "invariants": "ok", "offeredRate": str(plan["offeredRate"]),
        "client.idle": idle, "client.drainCap": str(drain), "total.outstanding": "0",
        **{f"measurement.{key}": count for key in ("scheduled", "sent", "responses")},
        **{f"total.{key}": "0" for key in ("sendFailed", "unsent", "timedOut")},
    }
    for key, value in expected.items():
        require(data.get(key) == value, f"{key}: expected {value}, got {data.get(key)}")
    for key in (*LATENCY_KEYS, "achievedAnswerRate", "planDigest"):
        require(data.get(key, "").isascii() and data[key].isdigit() and int(data[key]) > 0,
                f"invalid {key}")
    require(int(data["achievedAnswerRate"]) >= plan["minRate"],
            f"throughput below {plan['minRate']} responses/s")
    return data


def compare(pairs):
    for baseline, candidate in pairs:
        require(baseline["planDigest"] == candidate["planDigest"], "paired workload differs")
    samples = {
        key: {
            label: [int(pair[index][key]) for pair in pairs]
            for index, label in enumerate(("baseline", "candidate"))
        } for key in (*LATENCY_KEYS, "achievedAnswerRate")
    }
    response = samples[LATENCY_KEYS[0]]
    service = samples[LATENCY_KEYS[1]]
    improved = (
        max(response["candidate"]) < min(response["baseline"])
        and median(service["candidate"]) <= median(service["baseline"])
    )
    return {"improved": improved, "samples": samples}


def trial(build, directory, spec, settings, recovery=None, plan=DEFAULT_EXPECTED, *,
          research_env=None):
    idle, drain = settings
    env = os.environ.copy()
    env.pop("HFT_METRICS_DIR", None)
    if research_env is not None:
        env.update(research_env)
    env["HFT_BASELINE_SPEC"] = str(spec)
    command = ["bash", "scripts/local_workload.sh", str(build), "baseline", str(directory),
               "--idle-strategy", idle, "--drain-cap", str(drain)]
    record = {"command": command, "spec": str(spec)}
    try:
        with directory.with_suffix(".log").open("w") as log:
            if recovery:
                status = recovery.launch(command, ROOT, env, log)
            else:
                status = subprocess.run(command, cwd=ROOT, env=env, stdout=log,
                                        stderr=subprocess.STDOUT, timeout=65, check=False).returncode
        record["exit"] = status
        require(status == 0, f"launcher exit {status}")
        return validate(read_metadata(directory / "first-metadata.txt"), settings, plan)
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        record["error"] = str(error)
        raise ValueError(f"{directory.name}: {error}") from error
    finally:
        directory.with_suffix(".json").write_text(json.dumps(record, indent=2) + "\n")


def restore(build, output, recovery):
    state = recovery.read()
    if not state:
        return
    recovery.stop(state)
    run_path = output / "run.json"
    workload = json.loads(run_path.read_text()).get("workload") if run_path.exists() else None
    plan = DEFAULT_EXPECTED if workload is None else expectations(workload)
    recovery.begin(state["baseline"], state["candidate"])
    evidence = Path(tempfile.mkdtemp(prefix="rollback-", dir=output))
    spec = evidence / "baseline.spec"
    if workload is None:
        workload = (ROOT / "configs/baseline.spec").read_text()
    spec.write_text(workload)
    trial(build, evidence / "health", spec, state["baseline"], recovery, plan)
    recovery.clear()


def run(build, output, candidate, recovery, seeds=SEEDS, workload=None, baseline=BASELINE):
    """Paired comparison. With the defaults: baseline.spec against yield/64.

    A caller may pass another steady workload spec (text whose seed line is seed=22) and
    the settings it currently runs; the counts it must reach then follow from
    the spec. Acceptance (compare) and rollback (restore) are the same either way.
    """
    plan = DEFAULT_EXPECTED if workload is None else expectations(workload)
    baseline_spec = (ROOT / "configs/baseline.spec").read_text() if workload is None else workload
    identity = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True)
    (output / "source.patch").write_bytes(
        subprocess.check_output(["git", "diff", "--binary", "HEAD"], cwd=ROOT)
    )
    record = {
        "commit": identity.strip(), "platform": platform.uname()._asdict(),
        "seeds": seeds, "baseline": baseline, "candidate": candidate,
        "min_rate": plan["minRate"],
    }
    if workload is not None:
        record["workload"] = workload
        record["expected"] = plan
    (output / "run.json").write_text(json.dumps(record, indent=2) + "\n")
    pairs = []
    errors = []
    for index, seed in enumerate(seeds):
        spec = output / f"seed-{seed}.spec"
        spec.write_text(baseline_spec.replace("seed=22\n", f"seed={seed}\n", 1))
        settings = [("baseline", baseline), ("candidate", candidate)]
        if index % 2:
            settings.reverse()
        results = {}
        for label, knobs in settings:
            recovery.begin(baseline, candidate)
            try:
                results[label] = trial(build, output / f"{seed}-{label}", spec, knobs, recovery,
                                       plan)
            except ValueError as error:
                errors.append(str(error))
                restore(build, output, recovery)
                break
            if label == "baseline":
                recovery.clear()
        if errors:
            break
        if len(results) == 2:
            pairs.append((results["baseline"], results["candidate"]))
    try:
        require(not errors, "; ".join(errors))
        report = compare(pairs)
    except ValueError as error:
        report = {"error": str(error)}
    if not report.get("improved"):
        restore(build, output, recovery)
    recovery.clear()
    (output / "summary.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))
    return int("error" in report)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=ROOT / "build/release")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--idle-strategy", choices=ALLOWED["idle"], )
    low, high = ALLOWED["drainCap"]
    parser.add_argument("--drain-cap", type=int, choices=range(low, high + 1))
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("--recover", action="store_true")
    args = parser.parse_args()
    if not args.recover and (args.idle_strategy is None or args.drain_cap is None):
        parser.error("--idle-strategy and --drain-cap are required for a comparison")
    candidate = (args.idle_strategy, args.drain_cap)
    if args.dry_run:
        if args.recover:
            print(json.dumps({"pending": Recovery(args.output.resolve()).read()}))
        else:
            print(json.dumps({"baseline": BASELINE, "candidate": candidate, "seeds": SEEDS}))
        return 0
    build, output = args.build.resolve(), args.output.resolve()
    if not args.recover:
        output.mkdir(parents=True)
    recovery = Recovery(output)
    with (output / "controller.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        signal.signal(signal.SIGTERM, lambda *_: signal.raise_signal(signal.SIGINT))
        if args.recover:
            restore(build, output, recovery)
            return 0
        try:
            return run(build, output, candidate, recovery)
        except KeyboardInterrupt:
            restore(build, output, recovery)
            return 130


if __name__ == "__main__":
    raise SystemExit(main())
