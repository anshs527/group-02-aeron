"""Analyze opt-in client-clock timelines without estimating unobserved samples."""
import argparse
import csv
import json
from pathlib import Path

# Allow direct execution from a checkout without installing the package.
if __package__ in (None, ""):
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from optimizer.experiment import require
from research.manifest import digest, load

FIELDS = ("elapsedNs", "offered", "sent", "responses", "outstanding", "sendFailed",
          "unsent", "timedOut", "lateResponses")
MAX_GAP_NS = 2_500_000


def read_timeline(path):
    with path.open(newline="") as stream:
        reader = csv.DictReader(stream)
        require(tuple(reader.fieldnames or ()) == FIELDS, "unexpected timeline columns")
        rows = [tuple(int(row[key]) for key in FIELDS) for row in reader]
    require(rows and rows[0][0] == 0, "timeline is missing its time origin")
    previous = None
    for row in rows:
        elapsed, offered, sent, replies, outstanding, failed, unsent, timed_out, late = row
        require(min(row) >= 0 and sent + failed + unsent <= offered and
                replies + outstanding + timed_out == sent and late <= timed_out,
                "timeline counters do not reconcile")
        if previous is not None:
            require(elapsed > previous[0] and all(row[i] >= previous[i] for i in
                    (1, 2, 3, 5, 6, 7, 8)), "timeline time or counters moved backwards")
        previous = row
    return rows


def backlog(row):
    """Scheduled unresolved, split into pending publish and awaiting reply."""
    return row[1] - row[2] - row[5] - row[6] + row[4]


def recovery(rows, start, end, limit, threshold):
    during = [row for row in rows if start <= row[0] < end]
    peak = max(map(backlog, during), default=None)
    result = {"peakSampledUnresolved": peak}
    if peak is None:
        return {**result, "status": "unavailable"}
    if peak <= threshold:
        times = [start, *(row[0] for row in during), end]
        covered = all(b - a <= MAX_GAP_NS for a, b in zip(times, times[1:]))
        return {**result, "status": "no-observed-excursion" if covered else "unavailable"}
    previous = None
    for row in rows:
        if not end <= row[0] < limit:
            continue
        if backlog(row) <= threshold:
            if previous is not None and row[0] - previous <= MAX_GAP_NS:
                return {**result, "status": "sampled-recovery", "recoveryNs": row[0] - end}
            previous = row[0]
        else:
            previous = None
    return {**result, "status": "censored", "observedUntilNs": min(rows[-1][0], limit)}


def load_campaign(root):
    # Imported at runtime to allow the campaign validator to use read_timeline.
    from research.analysis import campaign_rows

    result = {}
    for row in campaign_rows(root):
        if row["state"] != "complete":
            continue
        require(row["seed"] not in result, "expected one timeline per seed")
        directory = root / row["runId"]
        manifest = load(directory)
        path = directory / "trial/first-results/timeline.csv"
        require(manifest["artifacts"].get("trial/first-results/timeline.csv") == digest(path),
                "timeline checksum mismatch")
        result[row["seed"]] = (row["evidence"], manifest, read_timeline(path))
    return result


def compare(control, treatment):
    require(control.keys() == treatment.keys() and control, "control and burst seeds differ")
    results = []
    for seed, (evidence, manifest, rows) in sorted(treatment.items()):
        ref, reference, control_rows = control[seed]
        spec = dict(line.split("=", 1) for line in manifest["spec"].splitlines())
        ref_spec = dict(line.split("=", 1) for line in reference["spec"].splitlines())
        demand = {"name", "profile", "rate", "burstRate", "burstPeriodMs", "burstLengthMs", "maxCommands"}
        require(ref_spec["profile"] == "steady" and spec["profile"] == "burst"
                and {k: v for k, v in spec.items() if k not in demand} ==
                {k: v for k, v in ref_spec.items() if k not in demand}
                and manifest["settings"] == reference["settings"]
                and manifest["affinity"] == reference["affinity"]
                and manifest.get("transport", "ipc") == reference.get("transport", "ipc")
                and manifest["rate"] == reference["rate"], "incompatible control conditions")
        warmup = int(spec["warmupMs"]) * 10**6
        end_of_measurement = warmup + int(spec["measureMs"]) * 10**6
        threshold = max(backlog(row) for row in control_rows if warmup <= row[0] < end_of_measurement)
        markers = [(warmup + start * 10**6, warmup + end * 10**6)
                   for start, end in manifest["burst"]["markersMsFromMeasurementStart"]]
        bursts = []
        for index, (start, end) in enumerate(markers):
            limit = markers[index + 1][0] if index + 1 < len(markers) else end_of_measurement
            segment = [row for row in rows if start <= row[0] < end]
            rate = None
            if len(segment) >= 2:
                first, last = segment[0], segment[-1]
                rate = (last[3] - first[3]) * 10**9 / (last[0] - first[0])
            bursts.append({"startNs": start, "endNs": end, "sampleSpanAnswerRate": rate,
                           **recovery(rows, start, end, limit, threshold)})
        results.append({"seed": seed, "control": ref, "burst": evidence,
                        "thresholdSampledUnresolved": threshold, "bursts": bursts})
    return results


def write_backlog_svg(path, seed, control, burst, markers, start, stop):
    def selected(rows):
        window = [row for row in rows if start <= row[0] <= stop]
        # Retain the largest actual sample in every 10 ms display bin.
        bins = {}
        for row in window:
            index = (row[0] - start) // 10_000_000
            if index not in bins or backlog(row) > backlog(bins[index]):
                bins[index] = row
        return list(bins.values())

    control = selected(control)
    burst = selected(burst)
    require(control and burst and stop > start, "no timeline points to plot")
    upper = max(1, *map(backlog, control), *map(backlog, burst))

    def x(ns):
        return 75 + (ns - start) * 700 / (stop - start)

    def y(value):
        return 325 - value * 245 / upper

    svg = ['<svg xmlns="http://www.w3.org/2000/svg" width="900" height="410">',
           '<rect width="900" height="410" fill="white"/>',
           '<g font-family="sans-serif" font-size="13" fill="#1e293b">',
           f'<text x="75" y="28">Sampled unresolved commands, seed {seed}</text>',
           '<text x="75" y="49">Native IPC, uncontrolled host · largest sample per 10 ms display bin</text>']
    for begin, end in markers:
        svg.append(f'<rect x="{x(begin):.2f}" y="80" width="{x(end)-x(begin):.2f}" '
                   'height="245" fill="#eadabb"/>')
    for tick in range(5):
        value = upper * tick / 4
        svg.append(f'<path d="M75 {y(value):.2f}H775" stroke="#d8e0e8"/>')
        svg.append(f'<text x="65" y="{y(value)+4:.2f}" text-anchor="end">{value:.2g}</text>')
        offset = (stop - start) * tick / 4
        svg.append(f'<text x="{x(start + offset):.2f}" y="346" text-anchor="middle">'
                   f'{offset / 1e6:.0f}</text>')
    for rows, color in ((control, "#12618c"), (burst, "#a23934")):
        for row in rows:
            svg.append(f'<circle cx="{x(row[0]):.2f}" cy="{y(backlog(row)):.2f}" r="2.5" fill="{color}"/>')
    svg.extend(['<text x="425" y="374" text-anchor="middle">Time since measurement start (ms)</text>',
                '<text x="785" y="100" fill="#12618c">Steady</text>',
                '<text x="785" y="123" fill="#a23934">Burst</text>',
                '<text x="785" y="146">Shaded: burst</text>', '</g>', '</svg>'])
    path.write_text("\n".join(svg) + "\n")


def analyze_pause(directory):
    from research.evidence import inspect

    results = directory / "first-results"
    clock = results / "timeline-origin-ns.txt"
    timeline = results / "timeline.csv"
    signals = directory / "first-pause.log"
    origin = int(clock.read_text())
    rows = read_timeline(timeline)
    events = [json.loads(line) for line in signals.read_text().splitlines()]
    require([event["signal"] for event in events] == ["STOP", "CONT"], "invalid fault markers")
    stop, resume = events
    require(origin < stop["beforeNs"] <= stop["afterNs"] < resume["beforeNs"] <= resume["afterNs"],
            "invalid fault timing bounds")
    start = stop["afterNs"] - origin
    end = resume["afterNs"] - origin
    steady = [backlog(row) for row in rows if row[0] < stop["beforeNs"] - origin]
    require(steady and rows[-1][0] > end, "trace did not bracket the fault")
    threshold = max(steady)
    detected = next((row[0] for row in rows if start <= row[0] < resume["beforeNs"] - origin
                     and backlog(row) > threshold), None)
    return {"evidence": inspect(directory), "clock": "same Linux host monotonic clock",
            "sourceSha256": {path.name: digest(path) for path in (clock, timeline, signals)},
            "signalBounds": events, "thresholdSampledUnresolved": threshold,
            "detectionAfterStopNs": None if detected is None else detected - start,
            **recovery(rows, start, end, rows[-1][0] + 1, threshold)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("control", type=Path, nargs="?")
    parser.add_argument("burst", type=Path, nargs="?")
    parser.add_argument("--pause", type=Path, help="local pause workload output directory")
    parser.add_argument("--plot", type=Path, help="SVG output for the first matched seed")
    args = parser.parse_args()
    if args.pause and not args.control and not args.burst and not args.plot:
        result = analyze_pause(args.pause)
    elif not args.pause and args.control and args.burst:
        control, burst = load_campaign(args.control), load_campaign(args.burst)
        result = compare(control, burst)
        if args.plot:
            first = result[0]
            seed = first["seed"]
            manifest = burst[seed][1]
            spec = dict(line.split("=", 1) for line in manifest["spec"].splitlines())
            start = int(spec["warmupMs"]) * 10**6
            stop = start + int(spec["measureMs"]) * 10**6
            markers = [(row["startNs"], row["endNs"]) for row in first["bursts"]]
            require(not args.plot.exists(), "plot output already exists")
            write_backlog_svg(args.plot, seed, control[seed][2], burst[seed][2], markers, start, stop)
            first["backlogFigure"] = {"file": args.plot.name, "sha256": digest(args.plot)}
    else:
        parser.error("provide steady/burst campaigns or --pause, separately")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
