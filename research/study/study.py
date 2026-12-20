"""Preview or execute one named phase of the Release study."""
import argparse
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
SWEEP = [1000, 5000, 10000, 15000, 20000, 30000, 45000, 65000, 100000]


def campaigns(phase, rate):
    if phase == "baseline":
        yield "baseline", [500, 1000], range(201, 206), []
    elif phase == "sweep":
        for load in SWEEP:
            yield f"sweep-{load}", [load], range(301, 306), []
    elif phase in ("refine", "verify"):
        first = 301 if phase == "refine" else 311
        yield f"{phase}-{rate}", [rate], range(first, first + 5), []
    elif phase == "failure":
        for seed in (306, 307):
            yield f"failure-{rate}-{seed}", [rate], [seed], []
    elif phase in ("discovery", "confirmation", "cpu"):
        first = {"discovery": 401, "confirmation": 411, "cpu": 421}[phase]
        flags = ["--candidate-idle", "spin", "--candidate-drain", 64]
        if phase == "discovery":
            flags += ["--checkpoint-seed", 400, "--checkpoint-drift-percent", 50,
                      "--confirmation-seeds", *range(411, 416)]
        count = 3 if phase == "cpu" else 5
        yield f"{phase}-{rate}", [rate], range(first, first + count), flags
    elif phase == "transport":
        yield "transport", [1000], range(501, 506), ["--compare-transport"]
    elif phase == "burst":
        for seed in range(601, 606):
            pair = [(f"control-{seed}", [950], [seed], ["--timeline"]),
                    (f"burst-{seed}", [500], [seed], ["--timeline", "--burst", 5000, 200, 20])]
            yield from pair if seed % 2 else reversed(pair)


def run(*command, **kwargs):
    return subprocess.run(list(map(str, command)), cwd=ROOT, check=True, **kwargs)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("phase", choices=["baseline", "sweep", "refine", "verify", "failure",
                                          "discovery", "confirmation", "cpu", "transport", "burst"])
    parser.add_argument("--rate", type=int)
    parser.add_argument("--execute", action="store_true", help="run after preflight and acceptance")
    parser.add_argument("--output", type=Path, default=ROOT / "build/measurement-study/fresh")
    args = parser.parse_args()
    if (args.phase in ("refine", "verify", "failure", "discovery", "confirmation", "cpu")) != (args.rate is not None):
        parser.error("supply --rate only for a boundary or tuning phase")
    if not (ROOT / "build/release/dependency-manifest.txt").is_file():
        parser.error("build first with cmake --preset release && cmake --build --preset release")
    output = args.output.resolve()
    if args.execute:
        if not (ROOT / ".git").exists():
            parser.error("execution requires a clean Git checkout for source provenance")
        if run("git", "status", "--porcelain", "-uno", capture_output=True).stdout:
            parser.error("use a clean study checkout")
        run("ctest", "--preset", "release", "--no-tests=error", "-R",
            "^(ipc_happy|local_trading_happy|md_recovery_capture)$")
    failed = False
    for name, rates, seeds, flags in campaigns(args.phase, args.rate):
        path = output / "campaigns" / name
        analysis = output / "analysis" / name
        duration = 30000 if args.phase in ("sweep", "refine", "failure", "verify") else 10000
        collection = "resources" if args.phase in ("cpu", "transport") else "minimal"
        command = [sys.executable, "-B", "research/campaign.py", "--output", path,
                   "--rates", *rates, "--seeds", *seeds, "--warmup-ms", 2000,
                   "--measure-ms", duration, "--collection", collection, "--wall-budget", 1200, *flags]
        try:
            plan = json.loads(run(*command, "--dry-run", capture_output=True).stdout)
        except subprocess.CalledProcessError as error:
            parser.error(error.stderr.decode(errors="replace").strip() or "campaign preview failed")
        print(name, len(plan["trials"]), "trials", duration, "ms", collection, flush=True)
        if not args.execute:
            continue
        if analysis.exists() or path.exists():
            parser.error(f"existing evidence for {name}, use a fresh --output")
        try:
            run(*command)
        except subprocess.CalledProcessError as error:
            if args.phase != "failure" or error.returncode != 1 or not (path / "plan.json").exists():
                raise
            failed = True
            continue
        analysis.parent.mkdir(parents=True, exist_ok=True)
        run(sys.executable, "-B", "research/analysis.py", "--output", analysis, path)
        if name.startswith("burst-") or name.startswith("control-"):
            seed = seeds[0]
            control = path.parent / f"control-{seed}"
            burst = path.parent / f"burst-{seed}"
            if all((folder / "campaign-summary.json").exists() for folder in (control, burst)):
                with (analysis / "recovery.json").open("x") as stream:
                    run(sys.executable, "-B", "research/recovery.py", control, burst,
                        "--plot", analysis / "backlog.svg", stdout=stream)
    if failed:
        sys.exit("Boundary attempts failed. Inspect the manifests before classifying the rate.")


if __name__ == "__main__":
    main()
