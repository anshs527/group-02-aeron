"""Check the published statistics against trial extracts and saved notebook plots."""
import base64
import csv
import json
from pathlib import Path
from statistics import median

STUDY = Path(__file__).resolve().parents[1] / "research" / "study"


def check(actual, expected):
    if actual != expected:
        raise ValueError(f"Expected {expected}, found {actual}")


def main():
    with (STUDY / "data/trials.csv").open() as stream:
        rows = [row for row in csv.DictReader(stream) if row["state"] == "complete"]

    def cohort(name, rate, label, count):
        selected = [r for r in rows if r["campaign"] == name and r["label"] == label
                    and int(r["rate"]) == rate]
        check(len(selected), count)
        values = {(r["seed"], r["planDigest"]): int(r["response_p99_ns"]) for r in selected}
        check(len(values), count)
        return values

    for name, expected in [("load", [30063, 18191, 8047, 8131]),
                           ("load-interleaved-rerun", [13359, 8303, 3769, 3975])]:
        check([median(cohort(name, rate, "baseline", 5).values())
               for rate in (500, 1000, 5000, 10000)], expected)

    for name, rate, count, baseline, candidate, delta in [
        ("idle", 500, 5, 23087, 25135, 8.9),
        ("idle", 1000, 5, 18463, 21775, 18.3),
        ("idle", 5000, 5, 7659, 6243, -14.9),
        ("placement-all", 1000, 3, 27727, 21439, None),
        ("placement-all-confirm", 1000, 5, 29023, 26239, None),
        ("placement-all-expanded", 500, 3, 18703, 20495, None),
        ("placement-all-expanded", 5000, 3, 5363, 5615, None),
        ("topology", 1000, 5, 10631, 981503, None),
    ]:
        left = cohort(name, rate, "baseline", count)
        right = cohort(name, rate, "candidate", count)
        check(left.keys(), right.keys())
        check((median(left.values()), median(right.values())), (baseline, candidate))
        if delta is not None:
            check(round(median(100 * (right[k] / left[k] - 1) for k in left), 1), delta)

    data = json.loads((STUDY / "data/supplement.json").read_text())
    pairs = data["guest"]["trials"]
    check(len(pairs), 5)
    for layout, p99 in [("ipc", 13519), ("hostGuestUdp", 2523135)]:
        check(median(t[layout]["latency.response.all.p99"] for t in pairs), p99)
        check({t[layout]["achievedAnswerRate"] for t in pairs}, {500})
    pauses = data["pauses"]
    check([round(p["recoveryNs"] / 1e6, 2) for p in pauses], [5.21, 4.53, 4.38])
    check([p["evidence"]["failures"]["timedOut"] for p in pauses], [725, 728, 728])
    bursts = [b for run in data["bursts"] for b in run["bursts"]]
    check([b["status"] for b in bursts], ["no-observed-excursion"] * 60)
    check(len(data["books"]), 3)
    for book in data["books"]:
        check(book[-1]["state"], "synchronized")
        check(book[-1]["levels"], book[-2]["levels"])

    notebook = json.loads((STUDY / "analysis.ipynb").read_text())
    images = [base64.b64decode(output["data"]["image/png"]) for cell in notebook["cells"]
              for output in cell.get("outputs", []) if "image/png" in output.get("data", {})]
    check(len(images), 4)
    for path in STUDY.glob("*.png"):
        if path.read_bytes() not in images:
            raise ValueError(f"Plot differs from notebook output: {path}")
        images.remove(path.read_bytes())
    check(len(images), 0)
    print("Verified load, tuning, placement, topology, recovery and four stored figures.")


if __name__ == "__main__":
    main()
