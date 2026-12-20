#!/usr/bin/env python3
"""Inventory local Linux capabilities without changing host configuration."""
import argparse
import json
import os
from pathlib import Path
import platform
import shutil
import socket
import subprocess
import tempfile


def read(path):
    try:
        return {"value": path.read_text().strip()}
    except OSError as error:
        return {"value": None, "reason": error.strerror}


def cgroup_paths(proc, cgroup):
    membership = read(proc / "self/cgroup")
    for line in (membership["value"] or "").splitlines():
        if line.startswith("0::/"):
            relative = Path(line[4:])
            if relative.is_absolute() or ".." in relative.parts:
                break
            current = cgroup / relative
            yield current
            while current != cgroup:
                current = current.parent
                yield current
            break


def cpu_quota(proc=Path("/proc"), cgroup=Path("/sys/fs/cgroup")):
    limits = []
    for current in cgroup_paths(proc, cgroup):
        fields = (read(current / "cpu.max")["value"] or "").split()
        if len(fields) == 2 and all(field.isdecimal() for field in fields) and int(fields[1]):
            limits.append(int(fields[0]) / int(fields[1]))
    return {"value": min(limits)} if limits else {
        "value": None, "reason": "no finite readable cgroup v2 CPU quota"
    }


def memory_headroom(proc=Path("/proc"), cgroup=Path("/sys/fs/cgroup")):
    limits = []
    for current in cgroup_paths(proc, cgroup):
        maximum = read(current / "memory.max")["value"] or ""
        used = read(current / "memory.current")["value"] or ""
        if maximum.isdecimal() and used.isdecimal():
            limits.append(max(0, int(maximum) - int(used)))
    return {"value": min(limits)} if limits else {
        "value": None, "reason": "no finite readable cgroup v2 memory headroom"
    }


def probe(operation, dry_run):
    if dry_run:
        return {"value": None, "reason": "dry run"}
    try:
        operation()
        return {"value": True}
    except OSError as error:
        return {"value": False, "reason": error.strerror}


def bind_loopback():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind(("127.0.0.1", 0))


def write_shm():
    with tempfile.TemporaryFile(dir="/dev/shm") as handle:
        handle.write(b"preflight")
        handle.flush()


def storage_directory(path):
    current = path.resolve()
    while not current.is_dir():
        current = current.parent
    return current


def collect(build, dry_run=False, *, output=None):
    proc = Path("/proc")
    sys_cpu = Path("/sys/devices/system/cpu")
    cpus = sorted(os.sched_getaffinity(0))
    virtualization = "unknown"
    if shutil.which("systemd-detect-virt"):
        try:
            result = subprocess.run(["systemd-detect-virt"], capture_output=True,
                                    text=True, timeout=3, check=False)
            virtualization = result.stdout.strip() or "unknown"
        except (OSError, subprocess.TimeoutExpired):
            pass
    if "microsoft" in platform.release().lower() or virtualization == "wsl":
        classification = "wsl2-or-wsl"
    elif os.environ.get("CI"):
        classification = "shared-runner"
    elif virtualization == "none":
        classification = "native-uncontrolled"
    else:
        classification = "virtual-or-unknown"
    memory = read(proc / "meminfo")
    available = None
    for line in (memory["value"] or "").splitlines():
        if line.startswith("MemAvailable:"):
            available = int(line.split()[1]) * 1024
    disk = shutil.disk_usage(storage_directory(output if output is not None else build)).free
    kvm = Path("/dev/kvm")
    quota = cpu_quota()
    return {
        "format": 1,
        "classification": classification,
        "qualification": "No dedicated-host isolation or thermal stability asserted",
        "virtualization": virtualization,
        "topology": "local Linux instance; no guest relationship inferred",
        "kernel": platform.release(),
        "architecture": platform.machine(),
        "os": platform.freedesktop_os_release().get("PRETTY_NAME"),
        "cpuAffinity": cpus,
        "cpuTopology": {
            cpu: {key: read(sys_cpu / f"cpu{cpu}/topology" / key)
                  for key in ("physical_package_id", "core_id", "thread_siblings_list")}
            for cpu in cpus
        },
        "cpuQuotaCores": quota,
        "loadAverage": os.getloadavg(),
        "governor": read(sys_cpu / f"cpu{cpus[0]}/cpufreq/scaling_governor"),
        "thermalMilliC": [read(path) for path in sorted(
            Path("/sys/class/thermal").glob("thermal_zone*/temp"))],
        "availableMemoryBytes": available,
        "cgroupMemoryHeadroomBytes": memory_headroom(),
        "freeDiskBytes": disk,
        "shmFreeBytes": shutil.disk_usage("/dev/shm").free if Path("/dev/shm").is_dir() else None,
        "evidenceBudgetBytes": min(5 * 1024**3, disk // 10),
        "wallBudgetSeconds": 6 * 3600,
        "tools": {name: bool(shutil.which(name)) for name in
                  ("cmake", "ninja", "c++", "java", "virsh", "vagrant", "taskset")},
        "python": platform.python_version(),
        "releaseDriver": os.access(build / "bin/aeronmd_s", os.X_OK),
        "kvmAccessible": os.access(kvm, os.R_OK | os.W_OK),
        "loopbackUdp": probe(bind_loopback, dry_run),
        "sharedMemoryWrite": probe(write_shm, dry_run),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=Path("build/release"))
    parser.add_argument("--output", type=Path, help="prospective evidence directory")
    parser.add_argument("--dry-run", action="store_true")
    args = parser.parse_args()
    print(json.dumps(collect(args.build, args.dry_run, output=args.output), indent=2, sort_keys=True))


if __name__ == "__main__":
    main()
