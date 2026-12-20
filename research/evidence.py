"""Verify and inspect legacy local workload evidence without mutating it."""
import argparse
from collections import Counter
import json
from pathlib import Path

# Allow direct execution from a checkout without installing the package.
if __package__ in (None, ""):
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from optimizer.experiment import read_metadata, require

MAX_NS = 3_600_000_000_000
OUTCOMES = ("accepted", "cancelled", "rejected")
KINDS = ("response", "service")
NAMES = {f"{kind}.{outcome}" for kind in KINDS for outcome in (*OUTCOMES, "all")}
NAMES.update(("sendLag", "offer"))
LIFECYCLE_NAMES = {"ack.accepted", "fill.partial", "fill.final"}
QUANTILES = {"p50": 50_000, "p95": 95_000, "p99": 99_000, "p999": 99_900}


def integer(value, name):
    require(isinstance(value, str) and len(value) <= 20 and value.isascii() and
            value.isdecimal(), f"missing or invalid unsigned integer: {name}")
    result = int(value)
    require(result < 2**64, f"integer out of range: {name}")
    return result


def bucket_width(low):
    # Format 2 uses lowest discernible value 1 and 3 significant digits.
    # Its first bucket has 2048 sub-buckets, then precision halves each octave.
    return 1 << max(0, low.bit_length() - 11)


def parse_histograms(lines):
    result = {}
    name = None
    for line in lines:
        tokens = line.split()
        if not tokens or tokens[0].startswith("#"):
            continue
        if name is None:
            require(len(tokens) == 8 and all("=" in token for token in tokens),
                    "invalid histogram header")
            header = dict(token.split("=", 1) for token in tokens)
            name = header.get("histogram")
            require(name in NAMES | LIFECYCLE_NAMES and name not in result and header.get("unit") == "ns" and
                    header.get("lowest") == "1" and header.get("highest") == str(MAX_NS) and
                    header.get("significantDigits") == "3", "unknown histogram contract")
            count = integer(header.get("totalCount"), "totalCount")
            require(header.get("overflow") == "0" and header.get("overflowMaxNs") == "0",
                    f"{name}: overflow")
            buckets = Counter()
            previous = -1
        elif tokens == ["end"]:
            require(sum(buckets.values()) == count, f"{name}: raw bucket count mismatch")
            result[name] = buckets
            name = None
        else:
            require(len(tokens) == 2, f"{name}: malformed bucket")
            low, frequency = (integer(token, name) for token in tokens)
            require(previous < low <= MAX_NS and frequency > 0 and low % bucket_width(low) == 0,
                    f"{name}: invalid, duplicate or unordered bucket")
            buckets[low] = frequency
            previous = low
    require(name is None and result.keys() in (NAMES, NAMES | LIFECYCLE_NAMES), "missing or truncated histogram block")
    return result


def percentile(buckets, quantile, count):
    rank = max(1, (count * quantile + 99_999) // 100_000)
    for low, frequency in buckets.items():
        if rank <= frequency:
            return str(low + bucket_width(low) - 1)
        rank -= frequency
    return "none"


def validate_histograms(data, histograms):
    require(data.get("format") == "2" and data.get("latency.unit") == "ns" and
            data.get("latency.phase") == "measurement", "unsupported metadata histogram contract")
    for kind in KINDS:
        combined = sum((histograms[f"{kind}.{outcome}"] for outcome in OUTCOMES), Counter())
        require(combined == histograms[f"{kind}.all"], f"{kind}: combined histogram mismatch")
    for name, buckets in histograms.items():
        key = f"latency.{name}"
        count = sum(buckets.values())
        cohort = name.split(".")[-1] if "." in name else "sent"
        if cohort == "all":
            cohort = "responses"
        if name not in LIFECYCLE_NAMES:
            require(count == integer(data.get(f"measurement.{cohort}"), cohort),
                    f"{name}: measurement cohort mismatch")
        require(str(count) == data.get(f"{key}.count"), f"{name}: metadata count mismatch")
        require(data.get(f"{key}.overflow") == data.get(f"{key}.overflowMaxNs") == "0",
                f"{name}: metadata overflow")
        for label, quantile in QUANTILES.items():
            expected = percentile(buckets, quantile, count)
            require(data.get(f"{key}.{label}") == expected, f"{name}: {label} mismatch")


def validate_accounting(data, exchange_lines):
    def number(key):
        return integer(data.get(key), key)

    require(data.get("result") == data.get("invariants") == "ok", "workload invariant failure")
    phases = ("warmup", "measurement", "cleanup")
    fields = ("scheduled", "sent", "sendFailed", "unsent", "sendTimeouts", "responses",
              "timedOut", "lateResponses", "outstanding", "accepted", "cancelled", "rejected",
              "fills")
    for phase in (*phases, "total"):
        counts = {key: number(f"{phase}.{key}") for key in fields}
        require(counts["scheduled"] == counts["sent"] + counts["sendFailed"] + counts["unsent"],
                f"{phase}: scheduled accounting mismatch")
        require(counts["sent"] == counts["responses"] + counts["timedOut"] +
                counts["outstanding"], f"{phase}: terminal accounting mismatch")
        require(counts["outstanding"] == 0 and counts["lateResponses"] <= counts["timedOut"] and
                counts["sendTimeouts"] <= counts["sendFailed"], f"{phase}: invalid failure counts")
        require(counts["responses"] == sum(counts[outcome] for outcome in OUTCOMES),
                f"{phase}: response outcome accounting mismatch")
        if phase != "total":
            prefix = f"{phase}.rejected."
            reasons = sum(number(key) for key in data if key.startswith(prefix))
            require(reasons == counts["rejected"], f"{phase}: reject reason mismatch")
    for key in fields:
        require(number(f"total.{key}") == sum(number(f"{phase}.{key}") for phase in phases),
                f"{key}: phase total mismatch")
    ns = number("measurementWallNs")
    responses = number("measurement.responses")
    require(ns > 0 or responses <= 1, "missing achieved rate denominator")
    require(number("achievedAnswerRate") == (responses * 10**9 // ns if ns else 0),
            "achieved answer rate mismatch")
    duration = number("spec.measureMs")
    require(duration > 0 and number("offeredRate") == number("measurement.scheduled") * 1000 //
            duration, "offered rate mismatch")
    expected = f"EXCHANGE STOP commands={number('total.sent')} events={number('events')} resting=0"
    require([line for line in exchange_lines if line.startswith("EXCHANGE STOP")] == [expected],
            "exchange exit accounting mismatch")
    return {key: number(f"total.{key}") for key in ("unsent", "sendFailed", "timedOut")}


def inspect(directory):
    metadata = directory / "first-metadata.txt"
    results = directory / "first-results"
    require(metadata.read_bytes() == (results / "metadata.txt").read_bytes(), "metadata differs")
    data = read_metadata(metadata)
    with (results / "histograms.txt").open() as raw:
        validate_histograms(data, parse_histograms(raw))
    with (directory / "first-exchange.log").open() as exchange:
        failures = validate_accounting(data, exchange.read().splitlines())
    return {"evidence": "legacy-no-manifest", "scope": data["runClass"],
            "measurementResponses": int(data["measurement.responses"]),
            "scheduledResponseP99Ns": data["latency.response.all.p99"], "failures": failures}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    args = parser.parse_args()
    try:
        print(json.dumps(inspect(args.directory), indent=2))
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f"invalid evidence: {error}\n")


if __name__ == "__main__":
    main()
