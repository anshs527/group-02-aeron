"""Summarize the five bounded workload launches, including failed attempts."""
import csv
import sys
from pathlib import Path
from statistics import median


def report(directory):
    groups = ("response.all", "service.all", "sendLag", "offer")
    metrics = ["offeredRate", "achievedSendRate", "achievedAnswerRate", "measurementWallNs"]
    metrics += [f"latency.{group}.{q}" for group in groups
                for q in ("p50", "p95", "p99", "p999", "max")]
    rows = []
    for trial in range(1, 6):
        path = directory / str(trial)
        metadata = path / "first-metadata.txt"
        data = dict(line.split("=", 1) for line in metadata.read_text().splitlines()
                    if "=" in line) if metadata.exists() else {}
        status = (directory / f"{trial}.status").read_text().strip()
        errors = []
        results = path / "first-results"
        histogram_files = ["histograms.txt", "sendLag.hgrm", "offer.hgrm"]
        histogram_files.extend(f"{kind}.{outcome}.hgrm"
                               for kind in ("response", "service")
                               for outcome in ("all", "accepted", "cancelled", "rejected"))
        for name in histogram_files:
            artifact = results / name
            if not artifact.is_file() or not artifact.stat().st_size:
                errors.append(f"missing {name}")
        for key in metrics:
            if not data.get(key, "").isdigit():
                errors.append(f"missing or invalid {key}")
        if status != "0":
            errors.append(f"launcher exit {status} (see {trial}.log)")
        for key in ("scheduled", "sent", "responses"):
            if data.get(f"measurement.{key}") != "5000":
                errors.append(key)
        if data.get("runClass") != "uncontrolled-release":
            errors.append("runClass")
        if data.get("achievedAnswerRate", "").isdigit() and int(data["achievedAnswerRate"]) < 495:
            errors.append("completed rate below 495/s")
        row = {"trial": trial, "result": ", ".join(errors) or "pass"}
        row.update({k: data.get(k, "unavailable") for k in metrics})
        row.update({k: v for k, v in data.items() if k.startswith("measurement.")})
        rows.append(row)
    with (directory / "report.csv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, dict.fromkeys(k for row in rows for k in row),
                                restval="unavailable")
        writer.writeheader()
        writer.writerows(rows)
    valid = [r for r in rows if r["result"] == "pass"]
    lines = [f"{len(valid)}/5 valid trials"]
    for key in ["achievedAnswerRate"] + [f"latency.{g}.p99" for g in groups]:
        values = [int(r[key]) for r in valid]
        if values:
            lines.append(f"{key} median={median(values)} range={min(values)}..{max(values)}")
    summary = "\n".join(lines)
    (directory / "summary.txt").write_text(summary + "\n")
    print(summary)
    return len(valid) == 5


if __name__ == "__main__":
    sys.exit(0 if report(Path(sys.argv[1])) else 1)
