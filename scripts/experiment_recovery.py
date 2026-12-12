"""Persistent recovery for the experiment runner's private process groups."""
import json
import os
from pathlib import Path
import signal
import subprocess
import time


def process_start(pid):
    try:
        stat = Path(f"/proc/{pid}/stat").read_text()
    except (FileNotFoundError, ProcessLookupError):
        return None
    return stat.rsplit(")", 1)[1].split()[19]


class Recovery:
    def __init__(self, output):
        self.path = output / "recovery.json"
        self.boot = Path("/proc/sys/kernel/random/boot_id").read_text().strip()

    def read(self):
        return json.loads(self.path.read_text()) if self.path.exists() else None

    def save(self, state):
        temporary = self.path.with_suffix(".tmp")
        with temporary.open("w") as stream:
            json.dump(state, stream)
            stream.flush()
            os.fsync(stream.fileno())
        temporary.replace(self.path)
        fd = os.open(self.path.parent, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)

    def begin(self, baseline, candidate):
        self.save({"baseline": baseline, "candidate": candidate, "pid": None, "boot": self.boot})

    def stop(self, state):
        pid = state["pid"]
        if pid is None or state["boot"] != self.boot or process_start(pid) != state["start"]:
            return
        try:
            os.killpg(pid, signal.SIGTERM)
            deadline = time.monotonic() + 3
            while process_start(pid) == state["start"] and time.monotonic() < deadline:
                time.sleep(0.05)
            # The group belongs to the gated launcher. It may still contain
            # children after its leader exits.
            os.killpg(pid, signal.SIGKILL)
        except ProcessLookupError:
            pass

    def launch(self, command, cwd, env, log, timeout=65):
        state = self.read()
        env = {**env, "HFT_EXPERIMENT_PROCESS_GROUP": "1"}
        gate = ["bash", "-c", 'read -r start && [[ $start == run ]] && exec "$@"', "trial"]
        with subprocess.Popen(gate + command, cwd=cwd, env=env, stdin=subprocess.PIPE,
                              stdout=log, stderr=subprocess.STDOUT,
                              start_new_session=True, text=True) as process:
            state.update(pid=process.pid, start=process_start(process.pid))
            try:
                self.save(state)
                process.stdin.write("run\n")
                process.stdin.close()
                status = process.wait(timeout=timeout)
            except BaseException:
                self.stop(state)
                process.wait(timeout=5)
                state["pid"] = None
                self.save(state)
                raise
            state["pid"] = None
            self.save(state)
            return status

    def clear(self):
        self.path.unlink(missing_ok=True)
