"""Render deterministic SVG scatter plots and retain per-figure provenance."""
from collections import Counter
from html import escape
from math import log10
from pathlib import Path


def chart(title, x_label, y_label, points, *, identity=False, rate_axis=False, log_y=False):
    width, height = 900, 480
    left, right, top, bottom = 100, 680, 80, 395
    xs = [x for x, _, _ in points]
    ys = [y for _, y, _ in points]
    xmin, xmax = min(xs), max(xs)
    if identity:
        xmin, xmax = min(0, *xs, *ys), max(*xs, *ys)
    ymin, ymax = (xmin, xmax) if identity else (min(0, min(ys)), max(0, max(ys)))
    xmax, ymax = max(xmax, xmin + 1), max(ymax, ymin + 1)
    if len(set(xs)) == 1 and not identity:
        xmin -= 0.5
        xmax = xs[0] + 0.5

    log_x = rate_axis and not identity and len(set(xs)) > 1 and xmin > 0
    if log_x:
        x_label += " (log scale)"
    log_y = log_y and min(ys) > 0
    if log_y:
        ymin, ymax = min(ys), max(ys) * 1.01
        y_label += " (log scale)"

    def fraction(value, low, high, logarithmic):
        if logarithmic:
            value, low, high = log10(value), log10(low), log10(high)
        return (value - low) / (high - low)

    def x_coord(value):
        return left + fraction(value, xmin, xmax, log_x) * (right - left)

    def y_coord(value):
        return bottom - fraction(value, ymin, ymax, log_y) * (bottom - top)

    def label(x, y, value, anchor="start"):
        return f'<text x="{x:.2f}" y="{y:.2f}" text-anchor="{anchor}">{escape(str(value))}</text>'

    svg = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}">',
           f"<title>{escape(title)}</title>",
           '<rect width="100%" height="100%" fill="white"/>',
           '<g font-family="sans-serif" font-size="13" fill="#172231">',
           label(left, 36, title), label((left + right) / 2, 452, x_label, "middle"),
           label(left, 61, y_label)]
    for tick in range(6):
        value = (ymin * (ymax / ymin) ** (tick / 5) if log_y else
                 ymin + (ymax - ymin) * tick / 5)
        y = y_coord(value)
        svg.append(f'<path d="M{left} {y:.2f}H{right}" stroke="#d7dee7"/>')
        svg.append(label(left - 8, y + 4, f"{value:,.3g}", "end"))
    x_ticks = ([xmin + (xmax - xmin) * tick / 5 for tick in range(6)]
               if identity else sorted(set(xs)))
    for value in x_ticks:
        x = x_coord(value)
        svg.append(label(x, bottom + 23, f"{value:,.0f}" if rate_axis else value, "middle"))
    svg.append(f'<path d="M{left} {top}V{bottom}H{right}" fill="none" stroke="#172231"/>')
    if identity:
        svg.append(f'<path d="M{left} {bottom}L{right} {top}" stroke="#666" stroke-dasharray="5 4"/>')
    colors = ("#12618c", "#a23934", "#087760", "#6b52a4", "#9b5900", "#287776")
    series = sorted({group for _, _, group in points})
    palette = dict(zip(series, (colors[index % len(colors)] for index in range(len(series)))))
    for index, group in enumerate(series):
        y = top + 20 * index
        svg.append(f'<circle cx="{right + 20}" cy="{y}" r="4" fill="{palette[group]}"/>')
        svg.append(label(right + 29, y + 4, group))
    for x, y, group in points:
        svg.append(f'<circle cx="{x_coord(x):.2f}" cy="{y_coord(y):.2f}" r="4" '
                   f'fill="{palette[group]}" fill-opacity="0.65"><title>'
                   f'{escape(group)} ({x}, {y})</title></circle>')
    return "\n".join([*svg, "</g>", "</svg>", ""])


def accounting_chart(campaign, scope, rows):
    groups = {}
    for row in rows:
        groups.setdefault((row["rate"], row["label"]), []).append(row)
    height = 135 + 27 * len(groups)
    svg = [f'<svg xmlns="http://www.w3.org/2000/svg" width="1060" height="{height}">',
           '<rect width="100%" height="100%" fill="white"/>',
           '<g font-family="sans-serif" font-size="13" fill="#172231">',
           f'<text x="24" y="29">{escape(campaign)} ({escape(scope)})</text>',
           '<text x="24" y="52">Run dispositions and observed command accounting</text>']
    columns = (24, 120, 218, 308, 397, 486, 570, 680, 784, 887)
    headings = ("Offered/s", "Condition", "Complete", "Failed", "Incomplete", "Not run",
                "Responses", "Send failed", "Unsent", "Timed out")

    def line(values, y):
        return [f'<text x="{x}" y="{y}">{escape(str(value))}</text>'
                for x, value in zip(columns, values)]

    svg.extend(line(headings, 86))
    for index, ((rate, label), trials) in enumerate(sorted(groups.items())):
        y = 113 + 27 * index
        counts = Counter(row["state"] for row in trials)
        observed = [row for row in trials if row["state"] == "complete"]
        totals = [f"{sum(row[key] for row in observed):,}" if observed and
                  all(key in row for row in observed) else "—"
                  for key in ("responses", "sendFailed", "unsent", "timedOut")]
        svg.append(f'<path d="M24 {y - 18}H1036" stroke="#d7dee7"/>')
        svg.extend(line((f"{rate:,}", label, counts["complete"],
                         counts["failed"] + counts["stress"], counts["incomplete"],
                         counts["not-run"], *totals), y))
    svg.append(f'<text x="24" y="{height - 7}">Command totals cover validated completed runs. '
               'Failed includes stress. — means unavailable.</text>')
    return "\n".join([*svg, "</g>", "</svg>", ""])


def render(output: Path, rows, summary):
    figures = []
    for campaign in sorted({row["campaign"] for row in rows}):
        entries = [row for row in rows if row["campaign"] == campaign]
        filename = f"{campaign}-accounting.svg"
        (output / filename).write_text(accounting_chart(campaign, entries[0]["scope"], entries))
        figures.append({"file": filename, "scope": entries[0]["scope"], "units": "runs and commands",
                        "filter": "all dispositions; commands from validated completed runs",
                        "campaign": campaign, "runs": [
                            {"path": row["evidence"], "sha256": row["manifestSha256"]}
                            for row in entries if "manifestSha256" in row]})
    for campaign in sorted({row["campaign"] for row in rows if row["state"] == "complete"}):
        trials = [row for row in rows if row["campaign"] == campaign and row["state"] == "complete"]
        reference = [row for row in trials if row["label"] == "baseline"]
        scope = trials[0]["scope"]
        plots = [
            ("latency", "Scheduled-response latency (µs)", "Scheduled offered rate (commands/s)",
             reference,
             [(row["rate"], row[f"response_{key}_ns"] / 1000, display)
              for row in reference for key, display in (("p50", "p50"), ("p95", "p95"),
                                                       ("p99", "p99"), ("p999", "p99.9"))],
             False),
            ("throughput", "Completed rate (commands/s)", "Scheduled offered rate (commands/s)",
             trials,
             [(row["rate"], row["achievedAnswerRate"], row["label"]) for row in trials], True),
        ]
        pairs = [pair for pair in summary["pairs"] if pair["campaign"] == campaign]
        if pairs:
            plots.append(("paired", "Candidate minus baseline p99 (µs)",
                          "Scheduled offered rate (commands/s)", trials,
                          [(pair["rate"], pair["deltaNs"] / 1000, "paired delta") for pair in pairs],
                          False))
        cpu = [row for row in trials if "traderCpuCores" in row]
        if pairs and cpu:
            plots.append(("cpu", "Trader CPU cores, sampled session intervals",
                          "Scheduled offered rate (commands/s)", cpu,
                          [(row["rate"], row["traderCpuCores"], row["label"]) for row in cpu],
                          False))
        for suffix, y_label, x_label, source_rows, points, identity in plots:
            if not points:
                continue
            path = output / f"{campaign}-{suffix}.svg"
            path.write_text(chart(f"{campaign} ({scope})", x_label, y_label, points,
                                  identity=identity, rate_axis=True, log_y=suffix == "latency"))
            figures.append({"file": path.name, "x": x_label, "y": y_label, "scope": scope,
                            "xScale": "log" if not identity and len({p[0] for p in points}) > 1 else "linear",
                            "yScale": "log" if suffix == "latency" and all(p[1] > 0 for p in points)
                            else "linear",
                            "filter": "complete and validated", "runs": [
                                {"path": row["evidence"], "sha256": row["manifestSha256"]}
                                for row in source_rows]})
    return figures
