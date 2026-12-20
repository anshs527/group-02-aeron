"""Freeze and execute bounded, sequential Release IPC workload campaigns."""
import argparse
import fcntl
from hashlib import sha256
import json
import os
from pathlib import Path
import random
import signal
import subprocess
import time

# Allow direct execution from a checkout without installing the package.
if __package__ in (None, ""):
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from optimizer import experiment
from optimizer.experiment import require
from optimizer.recovery import Recovery
from research.evidence import inspect
from research.burst import exposure
from research.manifest import atomic_json, begin, digest, finish, load
from research.preflight import collect

ROLES = ("driver", "exchange", "trader")
TRIAL_SECONDS = 65
TRIAL_BYTES = 16 * 1024**2


def pins(profile, environment):
    if profile == "inherit":
        return {}
    require(environment["tools"]["taskset"], "taskset unavailable")
    cores = {}
    for cpu, topology in environment["cpuTopology"].items():
        identity = tuple(topology[key]["value"] for key in ("physical_package_id", "core_id"))
        if None not in identity:
            cores.setdefault(identity, int(cpu))
    roles = ROLES if profile == "all" else (profile,)
    require(len(cores) >= len(roles) and all(role in ROLES for role in roles),
            f"placement unavailable: {profile}")
    return dict(zip(roles, cores.values()))


def spec_for(template, seed, rate, warmup, measure):
    overrides = {"seed": seed, "rate": rate, "warmupMs": warmup, "measureMs": measure,
                 "maxCommands": max(10_000, (warmup + measure) * rate // 1000 + 10_000)}
    lines = []
    for line in template.splitlines():
        key = line.partition("=")[0]
        lines.append(f"{key}={overrides[key]}" if key in overrides else line)
    return "\n".join(lines) + "\n"


def create_plan(environment, rates, seeds, candidate, placement, warmup, measure,
                order_seed, wall_budget, collection, burst=None, compare_transport=False, *,
                confirmation_seeds=(), checkpoint_seed=None, drift_percent=None, timeline=False):
    require(0 <= warmup <= 10_000 and 0 < measure <= 30_000, "invalid phase duration")
    require(rates and len(set(rates)) == len(rates) and all(1 <= r <= 100_000 for r in rates),
            "invalid or duplicate offered rate")
    require(seeds and len(set(seeds)) == len(seeds) and all(0 <= s < 2**32 for s in seeds),
            "invalid or duplicate workload seed")
    require(candidate is None or (candidate[0] in experiment.ALLOWED["idle"] and
            experiment.ALLOWED["drainCap"][0] <= candidate[1] <=
            experiment.ALLOWED["drainCap"][1]), "invalid candidate settings")
    require(placement == "inherit" or (candidate is not None and
            tuple(candidate) == experiment.BASELINE and collection == "resources"),
            "placement comparisons require resource affinity readback and unchanged client tuning")
    require(burst is None or candidate is None, "burst is a separate workload, not a tuning pair")
    if compare_transport:
        require(candidate is None and burst is None and placement == "inherit" and
                collection == "resources", "topology pairs require default settings and both driver samples")
        candidate = experiment.BASELINE
    template = (experiment.ROOT / "configs/baseline.spec").read_text()
    require(not confirmation_seeds or candidate is not None,
            "confirmation seeds require a candidate")
    reserved = list(confirmation_seeds) + ([] if checkpoint_seed is None else [checkpoint_seed])
    require(len(reserved) == len(set(reserved)) and not set(reserved).intersection(seeds) and
            all(0 <= seed < 2**32 for seed in reserved), "reserved seeds must be valid and disjoint")
    require((checkpoint_seed is None) == (drift_percent is None),
            "checkpoint seed and drift percent must be set together")
    if checkpoint_seed is not None:
        require(burst is None and 0 < drift_percent <= 100,
                "checkpoints require steady workload and a positive drift percent")
    randomizer = random.Random(order_seed)
    trials = []
    for seed in seeds:
        ordered_rates = list(rates)
        if len(ordered_rates) > 1:
            randomizer.shuffle(ordered_rates)
        for rate in ordered_rates:
            spec = spec_for(template, seed, rate, warmup, measure)
            burst_evidence = None
            if burst:
                peak, period, length = burst
                burst_evidence = exposure(rate, peak, period, length, warmup, measure)
                spec = spec.replace("name=steady", "name=research-burst").replace(
                    "profile=steady", f"profile=burst\nburstRate={peak}\n"
                    f"burstPeriodMs={period}\nburstLengthMs={length}")
                previous = max(10_000, (warmup + measure) * rate // 1000 + 10_000)
                spec = spec.replace(f"maxCommands={previous}\n",
                                    f"maxCommands={burst_evidence['totalPlanned'] + 10_000}\n")
            else:
                experiment.expectations(spec)
            cells = [("baseline", experiment.BASELINE, {})]
            if candidate is not None:
                cells.append(("candidate", candidate, pins(placement, environment)))
                randomizer.shuffle(cells)
            for label, settings, affinity in cells:
                cell = {"cell": f"{rate}-{seed}-{label}", "label": label,
                        "rate": burst_evidence["offeredRate"] if burst_evidence else rate,
                        "seed": seed, "spec": spec, "settings": list(settings), "affinity": affinity}
                if burst_evidence:
                    cell["burst"] = burst_evidence
                if compare_transport:
                    cell["transport"] = "ipc" if label == "baseline" else "udp-loopback"
                trials.append(cell)
    if checkpoint_seed is not None:
        blocks = []
        for index, seed in enumerate((None, *seeds)):
            if seed is not None:
                blocks.extend(cell for cell in trials if cell["seed"] == seed)
            for rate in rates:
                spec = spec_for(template, checkpoint_seed, rate, warmup, measure)
                blocks.append({"cell": f"{rate}-checkpoint-{index}", "label": "checkpoint",
                               "rate": rate, "seed": checkpoint_seed, "spec": spec,
                               "settings": list(experiment.BASELINE), "affinity": {}})
        trials = blocks
    expected_seconds = len(trials) * (TRIAL_SECONDS + 1)
    expected_bytes = (len(trials) + 1) * TRIAL_BYTES
    require(expected_seconds <= wall_budget <= environment["wallBudgetSeconds"],
            f"wall budget must cover {expected_seconds}s of trial deadlines")
    require(expected_bytes <= environment["evidenceBudgetBytes"], "insufficient evidence budget")
    return {"format": 1, "transport": "same-host IPC and loopback UDP" if compare_transport else
            "same-host IPC", "scope": environment["classification"],
            "clock": "client steady_clock; nanoseconds", "trials": trials, "orderSeed": order_seed,
            "primary": "latency.response.all.p99", "wallBudgetSeconds": wall_budget,
            "diskBudgetBytes": expected_bytes, "collection": collection,
            "driver": {"threadingMode": "SHARED", "ipcTermBytes": 65_536},
            "instrumentation": {"eventTap": False, "exchangeStages": False},
            **({"timeline": "client-clock-1ms"} if timeline else {}),
            **({"confirmationSeeds": list(confirmation_seeds)} if confirmation_seeds else {}),
            **({"checkpointDriftPercent": drift_percent} if drift_percent is not None else {}),
            "acceptance": "experiment.validate and compare plus raw histogram/accounting checks"}


def build_identity(build):
    return {name: digest(build / name) for name in
            ("dependency-manifest.txt", "bin/aeronmd_s", "bin/local_exchange", "bin/workload_trader",
             "bin/aeron_positions")}


def source_identity():
    root = experiment.ROOT
    top = subprocess.run(["git", "rev-parse", "--show-toplevel"], cwd=root, text=True,
                         capture_output=True, check=False)
    identity = {"commit": None, "trackedPatchSha256": None}
    if top.returncode == 0 and Path(top.stdout.strip()).resolve() == root:
        tracked = subprocess.check_output(["git", "diff", "--binary", "HEAD"], cwd=root)
        identity = {
            "commit": subprocess.check_output(["git", "rev-parse", "HEAD"],
                                              cwd=root, text=True).strip(),
            "trackedPatchSha256": sha256(tracked).hexdigest(),
        }
    sources = [root / "CMakeLists.txt", root / "CMakePresets.json"]
    for name in ("cmake", "cpp", "schemas", "scripts", "optimizer", "research", "configs"):
        sources.extend(path for path in (root / name).rglob("*")
                       if path.is_file() and path.suffix in
                       {".cmake", ".cpp", ".hpp", ".in", ".py", ".sh", ".spec", ".xml"})
    tree = sha256()
    for path in sorted(sources):
        tree.update(path.relative_to(root).as_posix().encode() + b"\0")
        tree.update(bytes.fromhex(digest(path)))
    identity["sourceTreeSha256"] = tree.hexdigest()
    return identity


def expected(cell):
    return cell["burst"] if "burst" in cell else experiment.expectations(cell["spec"])


def run_record(output, cell, build, plan, recovery):
    attempt = 1
    while (output / f"{cell['cell']}-{attempt}").exists():
        attempt += 1
    directory = output / f"{cell['cell']}-{attempt}"
    start = time.monotonic_ns()
    record = begin(directory, {**cell, "campaignPlanSha256": digest(output / "plan.json"),
                               "startedMonotonicNs": start, "startedUnixNs": time.time_ns()})
    spec = directory / "workload.spec"
    spec.write_text(cell["spec"])
    env = {"HFT_RESEARCH_TIMELINE": "1" if plan.get("timeline") else "0",
           "HFT_RESEARCH_HOST_ENVIRONMENT": "0", "HFT_STAGE_TIMING": "0", "HFT_RESEARCH_RESOURCES":
           "1" if plan["collection"] == "resources" else "0",
           "HFT_RESEARCH_TRANSPORT": cell.get("transport", "ipc")}
    env.update({f"HFT_RESEARCH_{role.upper()}_CPU": str(cell["affinity"].get(role, ""))
                for role in ROLES})
    settings = tuple(cell["settings"])
    recovery.begin(experiment.BASELINE, settings)
    try:
        data = experiment.trial(build, directory / "trial", spec, settings, recovery,
                                expected(cell), research_env=env)
        result = inspect(directory / "trial")
        validate_environment(directory, cell, plan, data)
        require(data.get("spec.seed") == str(cell["seed"]), "effective seed mismatch")
        recovery.clear()
        finish(directory, record, "complete", exit=0, outcome=result, cleanup="launcher exited",
               endedMonotonicNs=time.monotonic_ns())
        return True
    except (ValueError, OSError) as error:
        state = recovery.read()
        if state:
            recovery.stop(state)
            recovery.clear()
        finish(directory, record, "failed", error=str(error),
               endedMonotonicNs=time.monotonic_ns())
        return False


def validate_environment(directory, cell, plan, data):
    transport = cell.get("transport", "ipc")
    channels = [data.get(f"client.{route}.{kind}Channel")
                for route in ("a", "b") for kind in ("command", "event")]
    if transport == "udp-loopback":
        require(len(set(channels)) == 4 and all(channel and
                channel.startswith("aeron:udp?endpoint=127.0.0.1:") and
                channel.endswith("|interface=127.0.0.1") for channel in channels),
                "effective UDP routes do not match the topology plan")
    else:
        require(channels == ["aeron:ipc"] * 4, "effective IPC routes differ from the plan")
    if plan["collection"] != "resources":
        return
    path = directory / "trial/first-resources.jsonl"
    with path.open() as source:
        records = [json.loads(line) for line in source]
    require(len(records) >= 2 and any(row.get("aeron", {}).get("rows") for row in records),
            "missing resource or Aeron measurements")
    if transport == "udp-loopback":
        require(any(row.get("traderAeron", {}).get("rows") for row in records),
                "separate trader driver counters unavailable")
    for role, cpu in cell["affinity"].items():
        masks = {row["processes"][role]["allowedCpus"] for row in records
                 if "allowedCpus" in row["processes"][role]}
        require(masks == {str(cpu)}, f"{role} affinity readback differs: {masks}")


def comparison(completed):
    pairs = {}
    for row, directory in completed.values():
        if row["label"] == "checkpoint":
            continue
        rate = pairs.setdefault(row["rate"], {})
        data = experiment.read_metadata(directory / "trial/first-metadata.txt")
        rate.setdefault(row["seed"], {})[row["label"]] = data
    reports = {}
    for rate, seeds in pairs.items():
        if not all(pair.keys() == {"baseline", "candidate"} for pair in seeds.values()):
            continue
        report = experiment.compare([(pair["baseline"], pair["candidate"])
                                     for pair in seeds.values()])
        reports[rate] = {"pairCount": len(seeds), "samples": report["samples"],
                         "passedLatencyGate": report["improved"] if len(seeds) >= 3 else None}
    return reports


def checkpoint_drift(completed, limit):
    references = {}
    for cell, (row, directory) in completed.items():
        if row["label"] != "checkpoint":
            continue
        current = int(row["outcome"]["scheduledResponseP99Ns"])
        rate = row["rate"]
        reference = references.setdefault(rate, current)
        if abs(current - reference) * 100 > reference * limit:
            return {"cell": cell, "referenceP99Ns": reference, "observedP99Ns": current,
                    "thresholdPercent": limit}
    return None


def execute(output, plan, build, allow_resume):
    plan_path = output / "plan.json"
    recovery = Recovery(output)
    if allow_resume:
        require(json.loads(plan_path.read_text()) == plan, "resume plan differs")
        require((output / "plan.sha256").read_text().strip() == digest(plan_path),
                "frozen plan checksum differs")
        state = recovery.read()
        if state:
            recovery.stop(state)
            recovery.clear()
        budget = json.loads((output / "budget.json").read_text())
        require(budget["boot"] == recovery.boot, "cannot resume budget across a host reboot")
    else:
        atomic_json(plan_path, plan)
        (output / "plan.sha256").write_text(digest(plan_path) + "\n")
        budget = {"boot": recovery.boot, "startedMonotonicNs": time.monotonic_ns()}
        atomic_json(output / "budget.json", budget)
    deadline = budget["startedMonotonicNs"] + plan["wallBudgetSeconds"] * 10**9
    completed = {}
    expected_cells = {cell["cell"]: cell for cell in plan["trials"]}
    for directory in sorted(output.iterdir()):
        if not directory.is_dir():
            continue
        existing = load(directory)
        require(existing.get("campaignPlanSha256") == digest(plan_path), "run belongs to another plan")
        expected = expected_cells.get(existing.get("cell"))
        require(expected and all(existing.get(key) == value for key, value in expected.items()),
                "trial conditions differ from frozen plan")
        if existing["state"] == "failed":
            return 1
        if existing["state"] == "complete":
            cell = existing["cell"]
            require(cell not in completed, f"duplicate completed cell {cell}")
            completed[cell] = (existing, directory)
    ordered = {}
    for cell in plan["trials"]:
        cell_id = cell["cell"]
        if cell_id in completed:
            ordered[cell_id] = completed[cell_id]
        else:
            used = sum(path.stat().st_size for path in output.rglob("*") if path.is_file())
            if time.monotonic_ns() + TRIAL_SECONDS * 10**9 > deadline or (
                    used + TRIAL_BYTES > plan["diskBudgetBytes"] or
                    os.statvfs(output).f_bavail * os.statvfs(output).f_frsize < TRIAL_BYTES):
                print("Campaign budget exhausted before the next trial")
                return 2
            if not run_record(output, cell, build, plan, recovery):
                return 1
            for directory in output.glob(f"{cell_id}-*"):
                row = load(directory)
                if row["state"] == "complete":
                    ordered[cell_id] = (row, directory)
        if cell["label"] == "checkpoint":
            drift = checkpoint_drift(ordered, plan["checkpointDriftPercent"])
            if drift:
                atomic_json(output / "campaign-drift.json", drift)
                print("Baseline checkpoint drift exceeded the frozen threshold")
                return 3
    for directory in sorted(output.iterdir()):
        if directory.is_dir():
            row = load(directory)
            if row["state"] == "complete":
                completed[row["cell"]] = (row, directory)
    atomic_json(output / "campaign-summary.json", {
        "planned": len(plan["trials"]), "complete": len(completed),
        "scope": plan["scope"], "comparisons": comparison(completed),
        "configurationApplied": False,
    })
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--build", type=Path, default=experiment.ROOT / "build/release")
    parser.add_argument("--rates", nargs="+", type=int, default=[500])
    parser.add_argument("--seeds", nargs="+", type=int, default=[22, 23, 24])
    parser.add_argument("--candidate-idle", choices=experiment.ALLOWED["idle"])
    parser.add_argument("--candidate-drain", type=int)
    parser.add_argument("--placement", choices=("inherit", "driver", "exchange", "all"),
                        default="inherit")
    parser.add_argument("--warmup-ms", type=int, default=2000)
    parser.add_argument("--measure-ms", type=int, default=10000)
    parser.add_argument("--confirmation-seeds", nargs="+", type=int, default=[])
    parser.add_argument("--checkpoint-seed", type=int)
    parser.add_argument("--checkpoint-drift-percent", type=int)
    parser.add_argument("--order-seed", type=int, default=1219)
    parser.add_argument("--wall-budget", type=int, default=900)
    parser.add_argument("--timeline", action="store_true")
    parser.add_argument("--collection", choices=("minimal", "resources"), default="resources")
    parser.add_argument("--burst", nargs=3, type=int, metavar=("PEAK", "PERIOD_MS", "LENGTH_MS"))
    parser.add_argument("--compare-transport", action="store_true",
                        help="pair one-driver IPC with two-driver loopback UDP")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--dry-run", action="store_true")
    mode.add_argument("--resume", action="store_true")
    args = parser.parse_args()
    try:
        build, output = args.build.resolve(), args.output.resolve()
        candidate = None
        if args.candidate_idle is not None or args.candidate_drain is not None:
            idle, drain = experiment.BASELINE
            candidate = (args.candidate_idle or idle,
                         args.candidate_drain if args.candidate_drain is not None else drain)
        environment = collect(build, args.dry_run, output=output)
        plan = create_plan(environment, args.rates, args.seeds, candidate, args.placement,
                           args.warmup_ms, args.measure_ms, args.order_seed, args.wall_budget,
                           args.collection, args.burst, args.compare_transport,
                           confirmation_seeds=args.confirmation_seeds,
                           checkpoint_seed=args.checkpoint_seed,
                           drift_percent=args.checkpoint_drift_percent, timeline=args.timeline)
        plan.update(source=source_identity(), build=build_identity(build))
        if args.dry_run:
            print(json.dumps(plan, indent=2))
            return 0
        require(environment["loopbackUdp"]["value"] and environment["sharedMemoryWrite"]["value"],
                "required local runtime probes failed")
        lock_path = experiment.ROOT / "build/.research-campaign.lock"
        lock_path.parent.mkdir(exist_ok=True)
        with lock_path.open("a") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            if not args.resume:
                output.mkdir(parents=True)
                atomic_json(output / "preflight.json", environment)
            signal.signal(signal.SIGTERM, lambda *_: signal.raise_signal(signal.SIGINT))
            return execute(output, plan, build, args.resume)
    except KeyboardInterrupt:
        return 130
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f"campaign error: {error}\n")


if __name__ == "__main__":
    raise SystemExit(main())
