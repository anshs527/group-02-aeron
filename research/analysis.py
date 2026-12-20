"""Validate frozen IPC campaigns and export deterministic research tables."""
import argparse
import csv
from collections import Counter
import json
from pathlib import Path
from statistics import median

# Allow direct execution from a checkout without installing the package.
if __package__ in (None, ""):
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from optimizer import experiment
from optimizer.experiment import require
from research.campaign import expected, validate_environment
from research.evidence import inspect
from research.manifest import atomic_json, digest, load, relative_file
from research.figures import render
from research.transport import deltas, positions, udp_observations
from research.recovery import read_timeline

PERCENTILES = ("p50", "p95", "p99", "p999")
FIELDS = ("campaign", "runId", "cell", "state", "manifestFormat", "scope", "transport",
          "label", "seed", "rate", "workloadName", "profile", "cancelPercent", "unknownCancelPercent",
          "idle", "drainCap", "affinity", "pairedCondition", "planDigest", "responses", "achievedAnswerRate",
          "measurementWallNs", "completedToOfferedRatio", "rejected", "sendFailed", "unsent", "timedOut",
          "response_p50_ns", "response_p95_ns", "response_p99_ns", "response_p999_ns",
          "service_p99_ns", "sendLag_p99_ns", "traderCpuCores", "telemetryReason",
          "evidence", "manifestSha256", "reason")


def verify_run(campaign, directory, plan, record):
    require(record["campaignPlanSha256"] == digest(campaign / "plan.json"), "plan binding mismatch")
    cell = next((cell for cell in plan["trials"] if cell["cell"] == record.get("cell")), None)
    require(cell and all(record.get(key) == value for key, value in cell.items()),
            "run conditions differ from plan")
    if record["state"] != "complete":
        return {}
    require(record.get("exit") == 0 and record.get("cleanup") == "launcher exited",
            "cleanup or launcher outcome absent")
    require(relative_file(directory, "workload.spec").read_text() == cell["spec"],
            "workload contents differ from frozen plan")
    attempt = json.loads(relative_file(directory, "trial.json").read_text())
    require(attempt.get("exit") == 0, "trial record not successful")
    data = experiment.read_metadata(relative_file(directory, "trial/first-metadata.txt"))
    experiment.validate(data, cell["settings"], expected(cell))
    require(data.get("spec.seed") == str(cell["seed"]), "effective seed mismatch")
    for line in cell["spec"].splitlines():
        key, value = line.split("=", 1)
        require(data.get(f"spec.{key}") == value, f"effective workload mismatch: {key}")
    require(inspect(directory / "trial") == record.get("outcome"), "validation outcome changed")
    validate_environment(directory, cell, plan, data)
    if plan.get("timeline"):
        last = read_timeline(relative_file(directory, "trial/first-results/timeline.csv"))[-1]
        require(last[1] <= int(data["warmup.scheduled"]) + int(data["measurement.scheduled"]),
                "timeline offered count exceeds workload phases")
    return data


def campaign_rows(campaign):
    plan = json.loads(relative_file(campaign, "plan.json").read_text())
    require(plan.get("format") == 1, "unsupported campaign format")
    require(relative_file(campaign, "plan.sha256").read_text().strip() ==
            digest(campaign / "plan.json"), "campaign plan checksum changed")
    planned = {cell["cell"]: cell for cell in plan["trials"]}
    require(len(planned) == len(plan["trials"]), "duplicate planned cell")
    completed = {}
    rows = []
    for directory in sorted(path for path in campaign.iterdir() if path.is_dir()):
        require(not directory.is_symlink(), "symlinked run directory")
        record = load(directory)
        data = verify_run(campaign, directory, plan, record)
        row = {
            **base_row(campaign, plan, record),
            "runId": record["runId"], "state": record["state"], "manifestFormat": record["format"],
            "evidence": f"{campaign.name}/{directory.name}/manifest.json",
            "manifestSha256": digest(directory / "manifest.json"),
            "reason": record.get("error", "no completion manifest" if not data else ""),
        }
        telemetry = directory / "trial/first-resources.jsonl"
        if telemetry.is_file() and record["state"] != "incomplete":
            with telemetry.open() as source:
                samples = [json.loads(line) for line in source]
            if samples:
                last = samples[0]["monotonicNs"]
                weighted = elapsed = 0
                for sample in samples[1:]:
                    now = sample["monotonicNs"]
                    delta = now - last
                    require(delta > 0, "resource clock did not advance")
                    cores = sample.get("interval", {}).get("trader", {}).get("cpuCores")
                    if cores is not None:
                        weighted += cores * delta
                        elapsed += delta
                    last = now
                if elapsed:
                    row["traderCpuCores"] = weighted / elapsed
        if "traderCpuCores" not in row:
            row["telemetryReason"] = "no usable trader CPU interval"
        if data:
            require(record["cell"] not in completed, "duplicate completed cell")
            completed[record["cell"]] = row
            row.update({
                "planDigest": data["planDigest"],
                "responses": int(data["measurement.responses"]),
                "completedToOfferedRatio": int(data["achievedAnswerRate"]) / row["rate"],
                "rejected": int(data["measurement.rejected"]),
                **{key: int(data[key]) for key in ("achievedAnswerRate", "measurementWallNs")},
                **{key: int(data[f"total.{key}"]) for key in ("sendFailed", "unsent", "timedOut")},
                **{f"response_{quantile}_ns": int(data[f"latency.response.all.{quantile}"])
                   for quantile in PERCENTILES},
                "service_p99_ns": int(data["latency.service.all.p99"]),
                "sendLag_p99_ns": int(data["latency.sendLag.p99"]),
            })
        rows.append(row)
    attempted = {row["cell"] for row in rows}
    for cell_id, cell in planned.items():
        if cell_id not in attempted:
            rows.append({**base_row(campaign, plan, cell), "state": "not-run",
                         "reason": "no trial directory"})
    return rows


def base_row(campaign, plan, record):
    idle, drain = record["settings"]
    spec = dict(line.split("=", 1) for line in record["spec"].splitlines())
    return {"campaign": campaign.name, "cell": record["cell"], "scope": plan["scope"],
            "transport": {"ipc": "same-host IPC", "udp-loopback": "same-host loopback UDP"}
            .get(record.get("transport"), plan["transport"]), "label": record["label"], "seed": record["seed"],
            "rate": record["rate"], "idle": idle, "drainCap": drain,
            "workloadName": spec["name"], "profile": spec["profile"],
            "cancelPercent": int(spec["cancelPercent"]),
            "unknownCancelPercent": int(spec["unknownCancelPercent"]),
            "affinity": json.dumps(record["affinity"], sort_keys=True),
            "pairedCondition": record["label"] != "checkpoint" and any(cell["rate"] == record["rate"] and
                                   cell["label"] == "candidate" for cell in plan["trials"])}


def summarize(rows):
    groups = {}
    pairs = {}
    exclusions = {}
    for row in rows:
        if row.get("pairedCondition"):
            pairs.setdefault((row["campaign"], row["rate"], row["seed"]), {})
        if row["state"] != "complete":
            label = row["state"]
            exclusions[label] = exclusions.get(label, 0) + 1
            continue
        groups.setdefault((row["campaign"], row["rate"], row["label"]), []).append(row)
        if row.get("pairedCondition"):
            pair = pairs[(row["campaign"], row["rate"], row["seed"])]
            require(row["label"] not in pair, "duplicate pair condition")
            pair[row["label"]] = row
    results = []
    for (campaign, rate, label), trials in sorted(groups.items()):
        results.append({
            "campaign": campaign, "offeredRate": rate, "condition": label,
            "scope": trials[0]["scope"], "count": len(trials),
            "runs": [row["evidence"] for row in trials],
            "smallP999Tail": any(row["responses"] < 10_000 for row in trials),
            "metrics": {key: distribution([row[key] for row in trials]) for key in
                        (*[f"response_{p}_ns" for p in PERCENTILES], "achievedAnswerRate",
                         "service_p99_ns", "sendLag_p99_ns")},
        })
    matched = []
    missing = 0
    for key, pair in sorted(pairs.items()):
        if pair.keys() != {"baseline", "candidate"}:
            missing += 1
            continue
        baseline, candidate = (pair[label] for label in ("baseline", "candidate"))
        require(baseline["planDigest"] == candidate["planDigest"], "paired workload digest differs")
        reference = baseline["response_p99_ns"]
        delta = candidate["response_p99_ns"] - reference
        matched.append({"campaign": key[0], "rate": key[1], "seed": key[2], "deltaNs": delta,
                        "deltaFraction": delta / reference if reference else None,
                        "rejectCountDiffers": baseline["rejected"] != candidate["rejected"],
                        "reference": baseline["evidence"], "candidate": candidate["evidence"]})
    return {"definitions": {"deltaNs": "candidate minus baseline; negative favors candidate",
                            "summary": "between-trial median and range of individual metrics",
                            "pooledHistogram": None},
            "conditions": results, "pairs": matched, "cellsWithoutBothLabels": missing,
            "exclusions": exclusions}


def distribution(values):
    return {"minimum": min(values), "median": median(values), "maximum": max(values)}


def export(output, rows, summary, campaigns):
    output.mkdir()
    with (output / "trials.csv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=FIELDS)
        writer.writeheader()
        writer.writerows(rows)
    with (output / "trial-states.csv").open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(("campaign", "rate", "condition", "state", "count"))
        counts = Counter((row["campaign"], row["rate"], row["label"], row["state"])
                         for row in rows)
        writer.writerows((*key, count) for key, count in sorted(counts.items()))
    export_telemetry(output, rows, campaigns)
    atomic_json(output / "summary.json", summary)
    figures = render(output, rows, summary)
    plans = {path.name: {"path": f"{path.name}/plan.json", "sha256": digest(path / "plan.json")}
             for path in campaigns}
    for figure in figures:
        if "campaign" in figure:
            figure["plan"] = plans[figure["campaign"]]
    atomic_json(output / "figure-manifest.json", [
        {**figure, "sha256": digest(output / figure["file"])} for figure in figures
    ])
    atomic_json(output / "findings.json", {
        "observations": summary["conditions"],
        "comparisons": summary["pairs"],
        "exclusions": summary["exclusions"],
        "qualifications": ["Run medians summarize observed trial percentiles",
                           "No causal claim from uncontrolled runs",
                           "One-way latency and recovery time are unavailable"],
    })
    atomic_json(output / "evidence-index.json", [
        {"path": row["evidence"], "sha256": row["manifestSha256"], "state": row["state"]}
        for row in rows if "evidence" in row
    ])


def export_telemetry(output, rows, campaigns):
    paths = {campaign.name: campaign for campaign in campaigns}
    with (output / "telemetry.jsonl").open("w") as stream:
        for row in rows:
            if row.get("state") == "incomplete" or not row.get("runId"):
                continue
            path = paths[row["campaign"]] / row["runId"] / "trial/first-resources.jsonl"
            if path.is_file():
                with path.open() as source:
                    previous = None
                    for line in source:
                        sample = json.loads(line)
                        record = {"campaign": row["campaign"], "runId": row["runId"],
                                  "evidence": row["evidence"], "sample": sample,
                                  "matchedAeronPositions": positions(
                                      sample.get("aeron", {}).get("rows", []))}
                        if "traderAeron" in sample:
                            record["sameHostUdpPositions"] = udp_observations(
                                sample.get("aeron", {}).get("rows", []), sample["traderAeron"].get("rows", []))
                        if previous:
                            record["aeronPositionInterval"] = deltas(previous, sample)
                        stream.write(json.dumps(record, sort_keys=True) + "\n")
                        previous = sample


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("campaign", nargs="+", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    try:
        campaigns = sorted(args.campaign, key=lambda path: path.name)
        require(len({path.name for path in campaigns}) == len(campaigns), "duplicate campaign name")
        rows = [row for campaign in campaigns for row in campaign_rows(campaign)]
        summary = summarize(rows)
        if args.output:
            export(args.output, rows, summary, campaigns)
        print(json.dumps({"trials": len(rows), "conditions": len(summary["conditions"]),
                          "pairs": len(summary["pairs"]), "exclusions": summary["exclusions"]}))
    except (OSError, ValueError, KeyError, TypeError) as error:
        parser.exit(1, f"invalid campaign evidence: {error}\n")


if __name__ == "__main__":
    main()
