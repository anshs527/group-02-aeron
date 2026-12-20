"""Collect Linux resource counters outside the trading processes."""
import argparse
import json
import os
from pathlib import Path
import signal
import subprocess
import time


def process(pid, proc=Path("/proc"), *, migration=False):
    directory = proc / str(pid)
    try:
        fields = (directory / "stat").read_text().rsplit(")", 1)[1].split()
        status = dict(line.split(":", 1) for line in (directory / "status").read_text().splitlines()
                      if ":" in line)
        migration_count = scheduler_migrations(directory / "sched") if migration else None
        if (directory / "stat").read_text().rsplit(")", 1)[1].split()[19] != fields[19]:
            return {"pid": pid, "unavailable": "process identity changed during sampling"}
        return {
            "pid": pid, "startTicks": int(fields[19]), "cpuTicks": int(fields[11]) + int(fields[12]),
            "rssKiB": int(status["VmRSS"].split()[0]) if "VmRSS" in status else None,
            "voluntarySwitches": int(status["voluntary_ctxt_switches"]),
            "involuntarySwitches": int(status["nonvoluntary_ctxt_switches"]),
            "allowedCpus": status["Cpus_allowed_list"].strip(),
            **({"mainThreadMigrations": migration_count} if migration else {}),
        }
    except (OSError, IndexError, KeyError, ValueError):
        return {"pid": pid, "unavailable": "process exited or procfs data unavailable"}


def scheduler_migrations(path):
    try:
        for line in path.read_text().splitlines():
            name, _, value = line.partition(":")
            if name.strip() == "se.nr_migrations":
                count = int(value)
                if count >= 0:
                    return {"value": count}
    except (OSError, ValueError):
        pass
    return {"value": None, "reason": "scheduler migration counter unavailable"}


def interval(previous, current, elapsed_ns, ticks_per_second):
    if elapsed_ns <= 0:
        return {"unavailable": "nonpositive sample interval"}
    if "startTicks" not in previous or "startTicks" not in current or (
            previous["pid"], previous["startTicks"]) != (current["pid"], current["startTicks"]):
        return {"unavailable": "process identity changed or was unavailable"}
    keys = ("cpuTicks", "voluntarySwitches", "involuntarySwitches")
    differences = {key: current[key] - previous[key] for key in keys}
    if min(differences.values()) < 0:
        return {"unavailable": "process counter reset"}
    return {"cpuCores": differences["cpuTicks"] * 10**9 / (elapsed_ns * ticks_per_second),
            "voluntarySwitches": differences["voluntarySwitches"],
            "involuntarySwitches": differences["involuntarySwitches"]}


def host(proc=Path("/proc")):
    try:
        lines = (proc / "stat").read_text().splitlines()
        ticks = list(map(int, lines[0].split()[1:9]))
        if len(ticks) != 8:
            raise ValueError("missing aggregate counters")
        queued = next(int(line.split()[1]) for line in lines if line.startswith("procs_running "))
        return {"aggregateCpuTicks": ticks, "runnableTasks": queued}
    except (OSError, ValueError, IndexError, StopIteration):
        return {"unavailable": "aggregate procfs counters unavailable"}


def host_interval(previous, current):
    if "aggregateCpuTicks" not in previous or "aggregateCpuTicks" not in current:
        return {"unavailable": "aggregate counters unavailable"}
    ticks = [b - a for a, b in zip(previous["aggregateCpuTicks"], current["aggregateCpuTicks"])]
    if min(ticks) < 0 or not sum(ticks):
        return {"unavailable": "aggregate counters reset or did not advance"}
    return {"busyFraction": (sum(ticks) - ticks[3] - ticks[4] - ticks[7]) / sum(ticks),
            "stealFraction": ticks[7] / sum(ticks)}


def host_environment(cpu, proc=Path("/proc"), sysfs=Path("/sys")):
    def sample(path, decode):
        try:
            return {"value": decode(path.read_text().strip())}
        except (OSError, ValueError, IndexError):
            return {"value": None, "reason": "missing, unreadable or invalid"}

    def pressure_totals(text):
        totals = {}
        for line in text.splitlines():
            cohort, *fields = line.split()
            totals[cohort] = int(next((field[6:] for field in fields
                                       if field.startswith("total=")), ""))
        if set(totals) != {"some", "full"} or min(totals.values()) < 0:
            raise ValueError("invalid memory pressure")
        return totals

    def temperature(text):
        value = int(text)
        if value < -273_150:
            raise ValueError("temperature below absolute zero")
        return value

    thermal = sysfs / "class/thermal/thermal_zone0/temp"
    frequency = sysfs / f"devices/system/cpu/cpu{cpu}/cpufreq/scaling_cur_freq"
    return {
        "memoryPressureTotalUs": sample(proc / "pressure/memory", pressure_totals),
        "thermalZone0MilliC": sample(thermal, temperature),
        "observedCpu": cpu,
        "observedCpuFrequencyKHz": sample(frequency, int),
    }


def loopback_counters(sysfs=Path("/sys")):
    result = {}
    directory = sysfs / "class/net/lo/statistics"
    for key in ("rx_bytes", "tx_bytes", "rx_packets", "tx_packets", "rx_dropped", "tx_dropped"):
        try:
            result[key] = int((directory / key).read_text())
        except (OSError, ValueError):
            result[key] = None
    return {"scope": "host loopback interface, all traffic", "counters": result}


def aeron_snapshot(reader, bind_directory):
    try:
        completed = subprocess.run([reader, bind_directory], capture_output=True, text=True,
                                   timeout=0.5, check=False)
    except (OSError, subprocess.TimeoutExpired):
        return {"unavailable": "Aeron counter reader unavailable"}
    if completed.returncode:
        return {"unavailable": f"Aeron counter reader exit {completed.returncode}"}
    return {"rows": completed.stdout.splitlines()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("driver", type=int)
    parser.add_argument("exchange", type=int)
    parser.add_argument("trader", type=int)
    parser.add_argument("--aeron-reader", type=Path)
    parser.add_argument("--aeron-dir", type=Path)
    parser.add_argument("--trader-driver", type=int)
    parser.add_argument("--trader-aeron-dir", type=Path)
    parser.add_argument("--host-environment", action="store_true")
    args = parser.parse_args()
    if (args.aeron_reader is None) != (args.aeron_dir is None):
        parser.error("Aeron reader and directory must be provided together")
    if (args.trader_driver is None) != (args.trader_aeron_dir is None):
        parser.error("trader driver PID and Aeron directory must be supplied together")
    roles = {role: getattr(args, role) for role in ("driver", "exchange", "trader")}
    if args.trader_driver is not None:
        roles["traderDriver"] = args.trader_driver
    ticks_per_second = os.sysconf("SC_CLK_TCK")
    observed_cpu = min(os.sched_getaffinity(0)) if args.host_environment else None
    stopping = False

    def request_stop(_signal, _frame):
        nonlocal stopping
        stopping = True

    signal.signal(signal.SIGTERM, request_stop)
    previous = None
    for sequence in range(60):
        if stopping:
            break
        now = time.monotonic_ns()
        current = {role: process(pid, migration=args.host_environment) for role, pid in roles.items()}
        system = host()
        record = {"format": 1, "source": "local-linux-procfs", "sequence": sequence,
                  "monotonicNs": now, "periodNs": 10**9, "host": system, "processes": current}
        if observed_cpu is not None:
            record["hostEnvironment"] = host_environment(observed_cpu)
        if args.host_environment and args.trader_driver is not None:
            record["loopbackInterface"] = loopback_counters()
        if previous:
            then, samples, old_host = previous
            record["interval"] = {
                role: interval(samples[role], sample, now - then, ticks_per_second)
                for role, sample in current.items()
            }
            record["hostInterval"] = host_interval(old_host, system)
        if args.aeron_reader:
            record["aeron"] = aeron_snapshot(args.aeron_reader, args.aeron_dir)
            if args.trader_aeron_dir:
                record["traderAeron"] = aeron_snapshot(args.aeron_reader, args.trader_aeron_dir)
        print(json.dumps(record), flush=True)
        if stopping or "unavailable" in current["trader"]:
            break
        previous = now, current, system
        time.sleep(1)


if __name__ == "__main__":
    main()
