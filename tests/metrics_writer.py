"""Scrape healthy roles during creation, failure, and competing writer startup."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from contextlib import contextmanager

peer, exporter = sys.argv[1:]


@contextmanager
def writer(directory, role):
    process = subprocess.Popen(
        [peer, role + ".v1"], env={**os.environ, "HFT_METRICS_DIR": str(directory)},
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True,
    )
    try:
        yield process
    finally:
        process.stdin.close()
        process.wait(timeout=5)
        process.stdout.close()
    assert process.returncode == 0


def expect(process, state):
    assert process.stdout.readline().strip() == state, state


def release(process, instruction):
    print(instruction, file=process.stdin, flush=True)


with tempfile.TemporaryDirectory(dir="/dev/shm") as tmp:
    directory = Path(tmp)

    def scrape():
        result = subprocess.check_output([exporter, tmp], text=True)
        assert 'hft_starts_total{service="local_exchange"} 1\n' in result
        return result

    with writer(directory, "local_exchange") as healthy:
        expect(healthy, "allocating")
        release(healthy, "allocate")
        expect(healthy, "active")
        with writer(directory, "local_exchange") as contender:
            expect(contender, "inactive")
            scrape()
        for outcome in ("fail", "allocate"):
            with writer(directory, "scripted_trader") as starting:
                expect(starting, "allocating")
                assert not (directory / "scripted_trader.v1").exists()
                assert 'service="scripted_trader"' not in scrape()
                if outcome == "fail":
                    release(starting, "fail")
                    expect(starting, "inactive")
                    assert not (directory / "scripted_trader.v1").exists()
                    assert 'service="scripted_trader"' not in scrape()
                else:
                    # Both creators opened private inodes before either linked its role.
                    with writer(directory, "scripted_trader") as racing:
                        expect(racing, "allocating")
                        release(starting, "allocate")
                        expect(starting, "active")
                        release(racing, "allocate")
                        expect(racing, "inactive")
                    assert 'hft_starts_total{service="scripted_trader"} 1\n' in scrape()
