"""Validate and summarize matched host-to-guest topology evidence."""
import argparse
from io import TextIOWrapper
import json
from pathlib import Path
from statistics import median
import tarfile

# Allow direct execution from a checkout without installing the package.
if __package__ in (None, ""):
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from optimizer.experiment import BASELINE, LATENCY_KEYS, read_metadata, require, validate
from research.evidence import inspect, parse_histograms, validate_accounting, validate_histograms
from research.manifest import digest


def compare(root, seeds):
    results = []
    for seed in seeds:
        directory = root / f"seed-{seed}"
        local = directory / "ipc"
        guest = directory / "guest"
        ipc_data = validate(read_metadata(local / "first-metadata.txt"), BASELINE)
        udp_data = validate(read_metadata(guest / "metadata.txt"), BASELINE)
        require(ipc_data["spec.seed"] == udp_data["spec.seed"] == str(seed),
                f"seed {seed}: effective seed mismatch")
        require(ipc_data["planDigest"] == udp_data["planDigest"],
                f"seed {seed}: workload digests differ")
        expected_status = "scenario=workload exchange=0 trader=0 stop=0"
        require((guest / "status.log").read_text().strip() == expected_status,
                f"seed {seed}: guest workload did not shut down cleanly")
        for route, command_port, event_port in (("a", 18001, 18002), ("b", 18003, 18004)):
            for kind, endpoint in (("command", f"192.168.249.11:{command_port}"),
                                   ("event", f"192.168.249.1:{event_port}")):
                field = f"client.{route}.{kind}Channel"
                require(ipc_data[field] == "aeron:ipc" and
                        udp_data[field] == f"aeron:udp?endpoint={endpoint}|interface=192.168.249.1",
                        f"seed {seed}: {field} differs from the expected topology route")
        inspect(local)
        require(not any(validate_accounting(udp_data, (guest / "exchange.log").read_text().splitlines()).values()),
                f"seed {seed}: guest run contains command failures")
        archive = guest / "workload.tar"
        with tarfile.open(archive) as bundle:
            member = bundle.getmember("results/histograms.txt")
            require(member.isfile() and member.size < 16 * 1024**2, "invalid guest histogram member")
            with TextIOWrapper(bundle.extractfile(member)) as raw:
                validate_histograms(udp_data, parse_histograms(raw))
        sources = [local / "first-metadata.txt", local / "first-resources.jsonl",
                   local / "first-exchange.log", local / "first-results/histograms.txt",
                   guest / "metadata.txt", guest / "status.log", guest / "exchange.log", archive,
                   guest / "exchange-resources.jsonl", guest / "trader-resources.jsonl"]
        for path in sources:
            require(path.stat().st_size > 0, f"empty required evidence: {path.name}")
        results.append({"seed": seed, "workloadDigest": ipc_data["planDigest"],
                        "ipc": {k: int(ipc_data[k]) for k in (*LATENCY_KEYS, "achievedAnswerRate")},
                        "hostGuestUdp": {k: int(udp_data[k]) for k in (*LATENCY_KEYS, "achievedAnswerRate")},
                        "artifacts": {str(path.relative_to(root)): digest(path) for path in sources}})
    return {"scope": "same physical host; native IPC versus host-to-guest UDP",
            "hostGuestClockUse": "client RTT only; no cross-machine subtraction",
            "trials": results,
            "medianScheduledP99Ns": {role: median(row[role][LATENCY_KEYS[0]] for row in results)
                                     for role in ("ipc", "hostGuestUdp")}}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--seeds", type=int, nargs="+", default=[22, 23, 24, 25, 26])
    args = parser.parse_args()
    if len(set(args.seeds)) != len(args.seeds):
        parser.error("duplicate seed")
    try:
        print(json.dumps(compare(args.directory, args.seeds), indent=2))
    except (OSError, KeyError, ValueError, tarfile.TarError) as error:
        parser.exit(1, f"topology evidence invalid: {error}\n")


if __name__ == "__main__":
    main()
