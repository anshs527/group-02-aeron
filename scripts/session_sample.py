"""Once-per-second Linux telemetry. Runs locally or under SSH."""
import json
from pathlib import Path
import subprocess
import sys
import time


def positions(metrics):
    try:
        driver = (metrics / "driver.path").read_text().strip()
        text = subprocess.check_output(["build/release/bin/aeron_positions", driver],
                                       text=True, timeout=1)
    except (OSError, subprocess.SubprocessError):
        return []
    records = []
    for line in text.splitlines():
        fields = line.split("\t")
        if len(fields) != 7 or fields[0] not in ("2", "5"):
            continue
        kind, counter, registration, session, stream_id, position, channel = fields
        if not channel.startswith("aeron:udp?"):
            continue
        parts = dict(option.split("=", 1) for option in channel[10:].split("|") if "=" in option)
        if "endpoint" in parts:
            records.append(dict(kind=int(kind), counter=int(counter), registration=registration,
                                session=session, stream=int(stream_id), position=int(position),
                                endpoint=parts["endpoint"]))
    return records


def sample(interface, metrics):
    cpu = list(map(int, Path('/proc/stat').read_text().splitlines()[0].split()[1:9]))
    available = next(line for line in Path('/proc/meminfo').read_text().splitlines()
                     if line.startswith('MemAvailable:'))
    counters = {}
    if metrics.is_dir():
        text = subprocess.check_output(['build/release/bin/metrics_export', metrics],
                                       text=True, timeout=2)
        for line in text.splitlines():
            if line.startswith('hft_'):
                counters[line.split('{')[0]] = int(line.split()[-1])
    nic = Path('/sys/class/net') / interface / 'statistics'
    network = {key: int((nic / key).read_text()) for key in
               ('rx_bytes', 'tx_bytes', 'rx_packets', 'tx_packets',
                'rx_dropped', 'tx_dropped', 'rx_errors', 'tx_errors')}
    service = {}
    try:
        pid = int((metrics / 'service.pid').read_text())
        status = Path(f'/proc/{pid}/status').read_text()
        for line in status.splitlines():
            field, _, value = line.partition(':')
            if field in ('VmRSS', 'voluntary_ctxt_switches', 'nonvoluntary_ctxt_switches'):
                service[field] = int(value.split()[0])
    except (FileNotFoundError, ProcessLookupError, ValueError):
        pass
    sensors = {}
    for key, path in [('frequencyKHz', '/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq'),
                      ('zone0MilliC', '/sys/class/thermal/thermal_zone0/temp')]:
        try:
            sensors[key] = int(Path(path).read_text())
        except (OSError, ValueError):
            pass
    return dict(positions=positions(metrics), sensors=sensors, service=service, cpu=cpu, availableKiB=int(available.split()[1]), network=network,
                counters=counters, monotonic=time.monotonic())


def interval(previous, current):
    if not previous:
        return {}
    ticks = [b - a for a, b in zip(previous['cpu'], current['cpu'])]
    elapsed = current['monotonic'] - previous['monotonic']
    if elapsed <= 0 or min(ticks) < 0 or not sum(ticks):
        return {}
    result = dict(cpuPct=100 * (sum(ticks) - ticks[3] - ticks[4]) / sum(ticks),
                  stealPct=100 * ticks[7] / sum(ticks))
    for group in ('network', 'counters'):
        for name, value in current[group].items():
            before = previous[group].get(name)
            if before is not None and value >= before:
                result[name + 'PerSecond'] = (value - before) / elapsed
    return result


if __name__ == '__main__':
    previous = None
    for seq in range(60):
        current = sample(sys.argv[1], Path(sys.argv[2]))
        print(json.dumps(dict(schema=1, seq=seq, **current, **interval(previous, current))),
              flush=True)
        previous = current
        time.sleep(1)
