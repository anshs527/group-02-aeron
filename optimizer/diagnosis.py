"""Evidence-based bottleneck diagnosis (issue #35, docs/experiments/diagnosis.md).

Runs measured bottleneck scenarios, applies the deterministic rules in
rules.py, and submits allowlisted proposals through the existing
paired runner (optimizer.search.evaluate -> experiment.run), whose #24 gate
accepts a proposal or whose #31 rollback restores the prior setting.

  collect   run a split's diagnostic trials and save their evidence
  diagnose  classify saved evidence (no trials) and report accuracy
  freeze    record rulesSha256 and the held-out specs before any held-out run
  evaluate  collect, diagnose, submit proposals and report, for one split
  smoke     a bounded correctness check for CI: one healthy case, no submission
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import signal
from statistics import median_low
import subprocess
import sys
import tempfile
import time

# Allow direct execution from a checkout without installing the package.
if __package__ in (None, ""):
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from optimizer.experiment import ALLOWED, BASELINE, ROOT, expectations, read_metadata, require
from optimizer import rules

FIXTURES = ROOT / "tests/fixtures/diagnosis"
MANIFEST = FIXTURES / "manifest.json"
RULES_FILE = Path(rules.__file__).resolve()
DEFAULT_FREEZE = ROOT / "build/release/diagnosis/freeze.json"
SPIN_REFERENCE = ("spin", BASELINE[1])
RUN_LABEL = ("uncontrolled-release: single shared WSL2 laptop, no isolation or pinning; "
             "no performance claim")
STATUSES = ("submitted", "rejected-unsupported", "inconclusive", "accepted", "rolled-back",
            "no-action", "not-submitted")
RECORD_FIELDS = ("id", "rulesVersion", "rulesSha256", "split", "scenario", "seed", "truth",
                 "runIds", "controlRunIds", "spinReferenceRunIds", "runClass", "runLabel",
                 "settings", "label", "ruleFired", "rulesFired", "reason", "evidence",
                 "proposal", "status", "statusReason", "comparisonDir")
TRIAL_TIMEOUT_S = 65


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def rules_sha():
    return sha256(RULES_FILE)


def load_manifest(path=None):
    manifest = json.loads(Path(path or MANIFEST).read_text())
    require(manifest.get("version") == 1, "unsupported manifest version")
    return manifest


# ---- allowlist ---------------------------------------------------------------

def validate_proposal(current, candidate, workload=None):
    """Raise ValueError unless candidate is an allowlisted change of current.

    workload, when given, must be a spec the #24 runner can compare (steady).
    """
    require(isinstance(candidate, (tuple, list)) and len(candidate) == 2,
            "a proposal is exactly (idle, drainCap)")
    idle, drain = candidate
    require(idle in ALLOWED["idle"], f"idle {idle!r} is not allowlisted")
    low, high = ALLOWED["drainCap"]
    require(isinstance(drain, int) and not isinstance(drain, bool) and low <= drain <= high,
            f"drainCap {drain!r} is outside {low}..{high}")
    require(tuple(candidate) != tuple(current), "the proposal does not change any setting")
    if workload is not None:
        expectations(workload)
    return (idle, drain)


# ---- trials and evidence -----------------------------------------------------

def parse_prom(text):
    counters = {}
    for line in text.splitlines():
        if line.startswith("hft_backpressure_total{service=\""):
            name, _, value = line.partition(" ")
            service = name.split('"')[1]
            if value.isdigit():
                counters[f"counter.backpressure.{service}"] = int(value)
    return counters


def extract(metadata, prom_text):
    """The evidence a rule may cite: integers, or strings for settings."""
    evidence = {}
    for key in rules.CASE_KEYS + ("latency.response.all.p99", "latency.offer.p99",
                                  "measurement.sendTimeouts", "measurement.scheduled",
                                  "measurement.responses", "spec.rate", "spec.profile",
                                  "planDigest", "runClass", "result", "invariants"):
        if key.startswith("counter."):
            continue
        value = metadata.get(key)
        if value is None:
            continue
        evidence[key] = int(value) if value.isascii() and value.isdigit() else value
    evidence.update(parse_prom(prom_text))
    return evidence


def run_trial(build, directory, spec, settings):
    """One diagnostic launch with a private #27 metrics directory. Never raises
    for a failed run: the exit status and whatever evidence exists are kept."""
    idle, drain = settings
    directory = Path(directory).resolve()
    metrics = tempfile.mkdtemp(prefix="hft-diagnosis.", dir="/dev/shm")
    env = os.environ.copy()
    env.update(HFT_BASELINE_SPEC=str(spec), HFT_METRICS_DIR=metrics,
               PYTHONDONTWRITEBYTECODE="1")
    command = ["bash", "scripts/local_workload.sh", str(build), "diagnostic", str(directory),
               "--idle-strategy", idle, "--drain-cap", str(drain)]
    started = time.monotonic()
    try:
        with directory.with_suffix(".log").open("w") as log:
            process = subprocess.Popen(command, cwd=ROOT, env=env, stdout=log,
                                       stderr=subprocess.STDOUT, start_new_session=True)
            try:
                status = process.wait(timeout=TRIAL_TIMEOUT_S)
            except subprocess.TimeoutExpired:
                os.killpg(process.pid, signal.SIGKILL)
                process.wait()
                status = "timeout"
        export = subprocess.run([str(build / "bin/metrics_export"), metrics],
                                capture_output=True, text=True, check=False)
        prom = export.stdout if export.returncode == 0 else ""
    finally:
        shutil.rmtree(metrics, ignore_errors=True)
    directory.with_suffix(".prom").write_text(prom)
    path = directory / "first-metadata.txt"
    metadata = read_metadata(path) if path.exists() else {}
    record = {"id": directory.name, "dir": str(directory), "spec": str(spec),
              "settings": [idle, drain], "exit": status,
              "seconds": round(time.monotonic() - started, 1),
              "evidence": extract(metadata, prom)}
    directory.with_suffix(".json").write_text(json.dumps(record, indent=2) + "\n")
    return record


def seeded(template, seed, destination):
    text = Path(template).read_text()
    require("seed=22\n" in text, f"{template}: the seed placeholder must be seed=22")
    destination.write_text(text.replace("seed=22\n", f"seed={seed}\n", 1))
    return destination


def collect(build, output, split, manifest):
    """Run every trial of a split. Per seed: control, spin reference, then cases."""
    plan = manifest["splits"][split]
    (output / "specs").mkdir(parents=True)
    (output / "trials").mkdir()
    trials = []
    for seed in plan["seeds"]:
        control = seeded(FIXTURES / plan["control"], seed,
                         output / "specs" / f"control-{seed}.spec")
        jobs = [("control", control, BASELINE), ("spin-reference", control, SPIN_REFERENCE)]
        for case in plan["cases"]:
            spec = seeded(FIXTURES / case["spec"], seed,
                          output / "specs" / f"{case['scenario']}-{seed}.spec")
            jobs.append((case["scenario"], spec, (case["idle"], case["drainCap"])))
        for name, spec, settings in jobs:
            directory = output / "trials" / f"{name}-{seed}"
            print(f"trial {directory.name} {settings[0]}/{settings[1]}", flush=True)
            result = run_trial(build, directory, spec, settings)
            result.update(seed=seed, role=name)
            trials.append(result)
            print(f"  exit={result['exit']} {result['seconds']}s", flush=True)
    (output / "evidence.json").write_text(json.dumps(trials, indent=2) + "\n")
    return trials


def usable(trial):
    evidence = trial["evidence"]
    return (trial["exit"] == 0 and evidence.get("result") == "ok"
            and evidence.get("invariants") == "ok")


def reference(trials, role):
    """Per-key median (an observed value) over a split's usable trials of one role.

    Rules compare a case with the median healthy control of its split, not one
    trial: a single noisy control would otherwise decide the ratio.
    """
    chosen = [t for t in trials if t["role"] == role and usable(t)]
    ids = [t["id"] for t in trials if t["role"] == role]
    evidence = {"result": "ok" if chosen else "missing", "invariants": "ok"}
    for key in sorted({key for t in chosen for key in t["evidence"]}):
        values = [t["evidence"].get(key) for t in chosen]
        if all(isinstance(v, int) for v in values):
            evidence[key] = median_low(values)
    return {"id": f"median of {len(chosen)}/{len(ids)} {role} trials", "ids": ids,
            "used": [t["id"] for t in chosen], "exit": 0 if chosen else "missing",
            "evidence": evidence}


# ---- diagnosis records -------------------------------------------------------

def diagnose_case(split, case, trial, control, spin):
    settings = (case["idle"], case["drainCap"])
    unusable = [t["id"] for t in (trial, control, spin) if not usable(t)]
    if unusable:
        result = {"label": "inconclusive", "rule": None, "rulesFired": [], "evidence": [],
                  "reason": "launcher or run failure in " + ", ".join(unusable)}
    else:
        result = rules.classify(trial["evidence"], control["evidence"], spin["evidence"])
    candidate, why = rules.propose(result["label"], settings)
    record = {
        "id": f"{split}-{case['scenario']}-{trial['seed']}", "rulesVersion": rules.RULES_VERSION,
        "rulesSha256": rules_sha(), "split": split, "scenario": case["scenario"],
        "seed": trial["seed"], "truth": case["truth"], "runIds": [trial["id"]],
        "controlRunIds": control["used"], "spinReferenceRunIds": spin["used"],
        "runClass": trial["evidence"].get("runClass", "unknown"), "runLabel": RUN_LABEL,
        "settings": {"idle": settings[0], "drainCap": settings[1]},
        "label": result["label"], "ruleFired": result["rule"],
        "rulesFired": result["rulesFired"], "reason": result["reason"],
        "evidence": result["evidence"], "proposal": None, "status": None,
        "statusReason": why, "comparisonDir": None,
    }
    if result["label"] == "inconclusive":
        record["status"] = "inconclusive"
    elif candidate is None:
        record["status"] = "no-action" if result["label"] == "no-bottleneck" \
            else "rejected-unsupported"
    else:
        workload = (FIXTURES / case["spec"]).read_text()
        try:
            validate_proposal(settings, candidate, workload)
        except ValueError as error:
            record.update(status="rejected-unsupported", statusReason=str(error))
        else:
            record["proposal"] = {"from": {"idle": settings[0], "drainCap": settings[1]},
                                  "to": {"idle": candidate[0], "drainCap": candidate[1]},
                                  "why": why, "spec": case["spec"]}
            if record["runClass"] != "uncontrolled-release":
                record.update(status="not-submitted",
                              statusReason=f"runClass {record['runClass']} is never submitted")
            else:
                record["status"] = "submitted"
    return record


def diagnose(split, manifest, trials):
    by_id = {(t["role"], t["seed"]): t for t in trials}
    control, spin = reference(trials, "control"), reference(trials, "spin-reference")
    records = []
    for seed in manifest["splits"][split]["seeds"]:
        for case in manifest["splits"][split]["cases"]:
            records.append(diagnose_case(split, case, by_id[(case["scenario"], seed)],
                                         control, spin))
    return records


def write_records(path, records):
    temporary = path.with_suffix(".tmp")
    temporary.write_text("".join(json.dumps(r, sort_keys=True) + "\n" for r in records))
    temporary.replace(path)


def check_record(record):
    require(tuple(sorted(record)) == tuple(sorted(RECORD_FIELDS)), "record fields differ")
    require(record["status"] in STATUSES, f"unknown status {record['status']}")
    require(record["label"] in rules.LABELS, f"unknown label {record['label']}")
    for entry in record["evidence"]:
        require({"rule", "test", "cited", "value", "comparator", "threshold", "holds"}
                == set(entry), "evidence entry fields differ")
    if record["proposal"]:
        to = record["proposal"]["to"]
        validate_proposal((record["settings"]["idle"], record["settings"]["drainCap"]),
                          (to["idle"], to["drainCap"]))


# ---- submission through the existing runner -----------------------------------

def rollback_evidence(directory):
    """What #31 restore left in a comparison: each health trial and its exit."""
    found = []
    for health in sorted(Path(directory).glob("rollback-*/health.json")):
        result = json.loads(health.read_text())
        found.append({"dir": health.parent.name, "exit": result.get("exit"),
                      "error": result.get("error")})
    return found


def submit(build, output, records, seeds, execute=None):
    """One comparison per distinct (scenario, from, to); outcome copied to its records."""
    if execute is None:
        from optimizer.search import evaluate as execute
    groups = {}
    for record in records:
        if record["status"] == "submitted":
            p = record["proposal"]
            key = (record["scenario"], p["from"]["idle"], p["from"]["drainCap"],
                   p["to"]["idle"], p["to"]["drainCap"])
            groups.setdefault(key, []).append(record)
    (output / "comparisons").mkdir(exist_ok=True)
    outcomes = []
    for key, members in groups.items():
        scenario, old_idle, old_drain, new_idle, new_drain = key
        directory = output / "comparisons" / f"{scenario}-{new_idle}-{new_drain}"
        workload = (FIXTURES / members[0]["proposal"]["spec"]).read_text()
        print(f"comparison {directory.name}: {old_idle}/{old_drain} -> {new_idle}/{new_drain}",
              flush=True)
        try:
            summary = execute(build, directory, (new_idle, new_drain), tuple(seeds),
                              workload=workload, baseline=(old_idle, old_drain))
        except (OSError, ValueError) as error:
            summary = {"error": str(error)}
        rollback = rollback_evidence(directory)
        if summary.get("improved"):
            status, reason = "accepted", "passed the #24 paired acceptance rule"
        else:
            status = "rolled-back"
            reason = summary.get("error") or "latency improvement gate failed (#24)"
            reason += "; " + (", ".join(f"#31 restore health trial {r['dir']} exit {r['exit']}"
                                        for r in rollback)
                              or "#31 restore had no pending journal (prior setting ran last)")
        pending = (directory / "recovery.json").exists()
        if pending:
            reason += (f"; the #31 journal was retained: run optimizer/experiment.py --output "
                       f"{directory} --recover")
        for record in members:
            record.update(status=status, statusReason=reason,
                          comparisonDir=str(directory.relative_to(output)))
        outcomes.append({"comparison": directory.name, "scenario": scenario, "rollback": rollback,
                         "journalPending": pending,
                         "from": [old_idle, old_drain], "to": [new_idle, new_drain],
                         "records": [r["id"] for r in members], "status": status,
                         "reason": reason, "summary": summary})
        print(f"  {status}: {reason}", flush=True)
    return outcomes


# ---- report ------------------------------------------------------------------

def report(records, outcomes):
    scenarios = {}
    confusion = {}
    for record in records:
        entry = scenarios.setdefault(record["scenario"],
                                     {"truth": record["truth"], "correct": 0, "total": 0})
        entry["total"] += 1
        entry["correct"] += record["label"] == record["truth"]
        pair = f"{record['truth']} -> {record['label']}"
        confusion[pair] = confusion.get(pair, 0) + 1
    correct = sum(s["correct"] for s in scenarios.values())
    return {
        "runLabel": RUN_LABEL,
        "accuracy": {"correct": correct, "total": len(records)},
        "scenarios": scenarios,
        "confusion": dict(sorted(confusion.items())),
        "mismatches": [{"id": r["id"], "truth": r["truth"], "label": r["label"],
                        "reason": r["reason"]} for r in records if r["label"] != r["truth"]],
        "statuses": {s: sum(r["status"] == s for r in records) for s in STATUSES},
        "proposals": [{k: o[k] for k in ("comparison", "scenario", "from", "to", "records",
                                         "status", "reason", "rollback", "journalPending")}
                      for o in outcomes],
    }


# ---- freeze and held-out guard -----------------------------------------------

def freeze_record():
    manifest_path = MANIFEST
    manifest = load_manifest(manifest_path)
    heldout = manifest["splits"]["heldout"]
    specs = sorted({heldout["control"], *(c["spec"] for c in heldout["cases"])})
    return {"rulesVersion": rules.RULES_VERSION, "rulesFile": str(RULES_FILE.relative_to(ROOT)),
            "rulesSha256": rules_sha(), "manifestSha256": sha256(manifest_path),
            "heldoutSpecs": {spec: sha256(FIXTURES / spec) for spec in specs},
            "thresholds": {k: str(v) for k, v in rules.THRESHOLDS.items()}}


def freeze(path):
    require(not path.exists(), f"{path} exists: the rules were already frozen")
    record = freeze_record()
    commit = subprocess.run(["git", "describe", "--always", "--dirty", "--abbrev=40"], cwd=ROOT,
                            capture_output=True, text=True, check=False).stdout.strip()
    record.update(commit=commit or "unknown", frozenAtUnix=int(time.time()))
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(record, indent=2) + "\n")
    return record


def guard(freeze_path, expected_sha):
    """Refuse held-out work unless the rules and held-out specs are still frozen."""
    require(freeze_path.exists(), f"no freeze record at {freeze_path}: run freeze first")
    frozen = json.loads(freeze_path.read_text())
    current = freeze_record()
    require(expected_sha == frozen["rulesSha256"], "--rules-sha does not match the freeze record")
    for key in ("rulesSha256", "manifestSha256", "heldoutSpecs", "thresholds"):
        require(current[key] == frozen[key], f"{key} changed since the rules were frozen")
    return frozen


# ---- commands ----------------------------------------------------------------

def check_evidence_freeze(record, frozen):
    for key in ("rulesSha256", "manifestSha256", "heldoutSpecs"):
        require(record.get(key) == frozen[key], f"held-out evidence {key} does not match the freeze record")


def new_output(base, split, frozen=None):
    stamp = time.strftime("%Y%m%dT%H%M%SZ", time.gmtime())
    output = base / f"{split}-{stamp}"
    output.mkdir(parents=True)
    commit = subprocess.run(["git", "describe", "--always", "--dirty", "--abbrev=40"], cwd=ROOT,
                            capture_output=True, text=True, check=False).stdout.strip()
    (output / "source.patch").write_bytes(subprocess.run(
        ["git", "diff", "--binary", "HEAD"], cwd=ROOT, capture_output=True, check=False).stdout)
    record = {
        "split": split, "commit": commit or "unknown", "rulesSha256": rules_sha(),
        "rulesVersion": rules.RULES_VERSION, "manifestSha256": sha256(MANIFEST),
        "platform": platform.uname()._asdict(), "runLabel": RUN_LABEL,
    }
    if frozen is not None:
        record["heldoutSpecs"] = frozen["heldoutSpecs"]
    (output / "run.json").write_text(json.dumps(record, indent=2) + "\n")
    return output


def finish(output, split, manifest, trials, submit_build=None):
    records = diagnose(split, manifest, trials)
    for record in records:
        if submit_build is None and record["status"] == "submitted":
            record.update(status="not-submitted", statusReason="comparisons disabled for this run")
        check_record(record)
    write_records(output / "records.jsonl", records)
    outcomes = []
    if submit_build is not None:
        outcomes = submit(submit_build, output, records, manifest["splits"][split]["seeds"])
        write_records(output / "records.jsonl", records)
    summary = report(records, outcomes)
    (output / "report.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(json.dumps({k: summary[k] for k in ("accuracy", "scenarios", "confusion",
                                              "statuses", "proposals")}, indent=2))
    return summary


def smoke(build):
    """One short healthy case against its own control; correctness checks only."""
    base = build / "diagnosis"
    base.mkdir(exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix="smoke-", dir=base))
    spec = seeded(FIXTURES / "smoke.spec", 61, output / "smoke.spec")
    trials = []
    for role, settings in (("control", BASELINE), ("spin-reference", SPIN_REFERENCE),
                           ("healthy", BASELINE)):
        trial = run_trial(build, output / role, spec, settings)
        trial.update(seed=61, role=role)
        require(usable(trial), f"{role}: launcher exit {trial['exit']}, see {role}.log")
        prom = (output / f"{role}.prom").read_text()
        for service in ("local_exchange", "workload_trader"):
            require(f'hft_commands_total{{service="{service}"}} ' in prom,
                    f"{role}: no #27 counters for {service}")
        trials.append(trial)
    case = {"scenario": "healthy", "spec": "smoke.spec", "idle": BASELINE[0],
            "drainCap": BASELINE[1], "truth": "no-bottleneck"}
    control, spin = reference(trials[:1], "control"), reference(trials[1:2], "spin-reference")
    record = diagnose_case("smoke", case, trials[2], control, spin)
    check_record(record)
    require(record["status"] in ("no-action", "inconclusive", "not-submitted",
                                 "rejected-unsupported"),
            f"smoke must never submit: status {record['status']}")
    sources = {"case": trials[2], "control": control, "spinReference": spin}
    for entry in record["evidence"]:
        for source, values in entry["cited"].items():
            for key, value in values.items():
                require(sources[source]["evidence"].get(key) == value,
                        f"cited {source} {key}={value} is not the recorded evidence")
    for bad in (("wait", 64), ("yield", 0), ("yield", 65), BASELINE):
        try:
            validate_proposal(BASELINE, bad)
        except ValueError:
            continue
        raise ValueError(f"allowlist accepted {bad}")
    write_records(output / "records.jsonl", [record])
    print(f"DIAGNOSIS SMOKE OK label={record['label']} status={record['status']} "
          f"runClass={record['runClass']} evidence={len(record['evidence'])} output={output}")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("collect", "diagnose", "freeze", "evaluate", "smoke"))
    parser.add_argument("--split", choices=("training", "heldout"))
    parser.add_argument("--build", type=Path, default=ROOT / "build/release")
    parser.add_argument("--output", type=Path, default=ROOT / "build/release/diagnosis")
    parser.add_argument("--evidence", type=Path, help="a collect or evaluate output directory")
    parser.add_argument("--freeze-record", type=Path, default=DEFAULT_FREEZE)
    parser.add_argument("--rules-sha", help="required for the held-out split")
    parser.add_argument("--no-submit", action="store_true")
    args = parser.parse_args()
    build = args.build.resolve()
    if args.command == "smoke":
        return smoke(build)
    if args.command == "freeze":
        print(json.dumps(freeze(args.freeze_record.resolve()), indent=2))
        return 0
    manifest = load_manifest()
    if args.command == "diagnose":
        evidence = args.evidence.resolve()
        record = json.loads((evidence / "run.json").read_text())
        split = record["split"]
        if split == "heldout":
            frozen = guard(args.freeze_record.resolve(), args.rules_sha)
            check_evidence_freeze(record, frozen)
        trials = json.loads((evidence / "evidence.json").read_text())
        output = evidence / f"diagnose-{time.strftime('%Y%m%dT%H%M%SZ', time.gmtime())}"
        output.mkdir()
        finish(output, split, manifest, trials)
        return 0
    if args.split is None:
        parser.error("--split is required")
    frozen = guard(args.freeze_record.resolve(), args.rules_sha) if args.split == "heldout" else None
    output = new_output(args.output.resolve(), args.split, frozen)
    print(f"Diagnosis evidence {output}", flush=True)
    trials = collect(build, output, args.split, manifest)
    if args.command == "evaluate":
        finish(output, args.split, manifest, trials, None if args.no_submit else build)
    return 0


if __name__ == "__main__":
    sys.dont_write_bytecode = True
    raise SystemExit(main())
