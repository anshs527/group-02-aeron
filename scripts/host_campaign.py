"""Interleave IPC and guest trials, retaining failed validation and raw evidence."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time

import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from optimizer import experiment


def main():
    root = experiment.ROOT
    build = root / "build/release"
    output = Path(tempfile.mkdtemp(prefix="campaign-", dir=build))
    print(output, flush=True)
    base = (root / "configs/baseline.spec").read_text()
    revision = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=root, text=True).strip()
    failures = 0
    with (output / "results.jsonl").open("x") as report:
        for index, rate in enumerate([500] * 5 + [100, 1000] * 3):
            topologies = ["ipc", "host-guest"] if rate == 500 else ["host-guest"]
            if index % 2:
                topologies.reverse()
            for topology in topologies:
                os.environ["HFT_TOPOLOGY"] = topology
                name = f"{index}-{topology}-{rate}"
                spec = output / (name + ".spec")
                text = base.replace("rate=500", f"rate={rate}")
                if rate == 1000:
                    text = text.replace("maxCommands=10000", "maxCommands=20000")
                spec.write_text(text)
                result = dict(schema=1, name=name, topology=topology, rate=rate,
                              start=time.time(), commit=revision, unit="ns",
                              sha256=hashlib.sha256(spec.read_bytes()).hexdigest())
                try:
                    data = experiment.trial(build, output / name, spec, experiment.BASELINE,
                                            plan=experiment.expectations(text))
                    result.update({k: v for k, v in data.items() if k.startswith("latency.ack.")
                                   or k in ("achievedAnswerRate", "planDigest", "measurement.responses")})
                    result["valid"] = True
                except ValueError as error:
                    failures += 1
                    result.update(valid=False, error=str(error))
                result["end"] = time.time()
                print(json.dumps(result), file=report, flush=True)
                print(name, result["valid"], flush=True)
                time.sleep(1)
    return int(failures != 0)


if __name__ == "__main__":
    raise SystemExit(main())
