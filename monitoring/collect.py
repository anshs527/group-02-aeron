"""Publish trading counters and writer liveness for the textfile collector."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile
import time

ROLES = ("local_exchange", "scripted_trader", "workload_trader")


def active(directory, role, locks):
    try:
        info = (directory / (role + ".v1")).stat()
    except FileNotFoundError:
        return 0
    return int((os.major(info.st_dev), os.minor(info.st_dev), info.st_ino) in locks)


def writer_locks():
    locks = set()
    for line in Path("/proc/locks").read_text().splitlines():
        fields = line.split()
        if fields[1:4] == ["FLOCK", "ADVISORY", "WRITE"]:
            major, minor, inode = fields[5].split(":")
            locks.add((int(major, 16), int(minor, 16), int(inode)))
    return locks


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exporter", type=Path)
    parser.add_argument("directory", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    while True:
        try:
            counters = subprocess.check_output(
                [args.exporter.resolve(), args.directory], timeout=1, text=True
            )
            locks = writer_locks()
            status = "# TYPE hft_service_active gauge\n" + "".join(
                f'hft_service_active{{service="{role}"}} {active(args.directory, role, locks)}\n'
                for role in ROLES
            )
            with tempfile.NamedTemporaryFile(
                mode="w", dir=args.output.parent, delete=False
            ) as snapshot:
                temporary = Path(snapshot.name)
                try:
                    snapshot.write(counters + status)
                    snapshot.close()
                    temporary.chmod(0o644)
                    temporary.replace(args.output)
                finally:
                    temporary.unlink(missing_ok=True)
        except (OSError, subprocess.SubprocessError) as error:
            print(error, flush=True)
        time.sleep(1)


if __name__ == "__main__":
    main()
