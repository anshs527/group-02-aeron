"""Bounded single-guest demo. Use the CLI for process control."""
import argparse
import contextlib
import fcntl
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import tempfile
import threading
import time

import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from optimizer import experiment
import replay_live

ROOT = Path(__file__).resolve().parents[1]
VM = ROOT / 'infra/vagrant'
SESSIONS = ROOT / 'build/sessions'
ACTIVE = SESSIONS / 'active'


def save(path, value):
    tmp = path.with_suffix('.new')
    tmp.write_text(json.dumps(value, indent=2) + '\n')
    tmp.replace(path)


def stream(process, destination, receive):
    with destination.open('x') as output:
        for line in process.stdout:
            json.loads(line)
            output.write(line)
            output.flush()
            receive(line.rstrip())


def saved_runs():
    runs = []
    for path in sorted(SESSIONS.glob("hft-*/session.json"),
                       key=lambda candidate: candidate.parent.name):
        if path.is_symlink() or path.parent.is_symlink():
            continue
        try:
            state = json.loads(path.read_text())
        except (ValueError, OSError):
            continue
        if (isinstance(state, dict) and state.get("state") == "completed" and
                isinstance(state.get("summary"), dict) and state.get("run") == path.parent.name and
                (state.get("startMs") is None or isinstance(state["startMs"], int))):
            summary = state["summary"]
            run = {key: state.get(key) for key in ("run", "topology", "workload", "startMs")}
            run["summary"] = {key: summary.get(key) for key in
                              ("planDigest", "offeredRate", "achievedAnswerRate", "client.idle", "client.drainCap",
                               "latency.ack.accepted.count", "latency.ack.accepted.p99")}
            runs.append(run)
    runs.sort(key=lambda state: state["startMs"] or 0, reverse=True)
    return runs[:30]


def ack_distribution(run):
    if not re.fullmatch(r"hft-[a-z0-9_]{8}", run):
        return None
    path = (SESSIONS / run / "trial/first-results/histograms.txt").resolve()
    if not path.is_relative_to(SESSIONS.resolve()):
        return None
    counts = {}
    try:
        with path.open() as histogram:
            for line in histogram:
                if line.startswith("histogram=ack.accepted "):
                    break
            else:
                return None
            for line in histogram:
                if line.strip() == "end":
                    return [[1 << band, 1 << (band + 1), count]
                            for band, count in sorted(counts.items())]
                lower, count = map(int, line.split())
                band = max(0, lower.bit_length() - 1)
                counts[band] = counts.get(band, 0) + count
    except (OSError, ValueError):
        return None
    return None


def transport_positions(host, guest):
    if not host or not guest or abs(host["receivedMs"] - guest["receivedMs"]) > 1200:
        return []
    links = []
    for sender, receiver in ((host, guest), (guest, host)):
        for send in sender.get("positions", []):
            if send["kind"] != 2:
                continue
            identity = ("endpoint", "stream", "session")
            matches = [recv for recv in receiver.get("positions", []) if recv["kind"] == 5
                       and all(recv[key] == send[key] for key in identity)]
            duplicates = sum(item["kind"] == 2 and
                             all(item[key] == send[key] for key in identity)
                             for item in sender["positions"])
            if len(matches) == duplicates == 1:
                receive = matches[0]
                delta = send["position"] - receive["position"]
                links.append(dict(stream=send["stream"], endpoint=send["endpoint"],
                                  session=send["session"], sent=send["position"],
                                  received=receive["position"], sampledMs=max(
                                      host["receivedMs"], guest["receivedMs"]),
                                  backlogBytes=delta if delta >= 0 else None))
    return links


def serve(state, hub, port=8072):
    class Handler(replay_live.handler_for(hub, 1, 5)):
        def do_GET(self):
            if self.path == '/session':
                snapshot = state.copy()
                snapshot["transport"] = transport_positions(snapshot.get("host"), snapshot.get("guest"))
                self.send_body(200, json.dumps(snapshot).encode(), 'application/json')
            elif self.path == '/runs':
                self.send_body(200, json.dumps(saved_runs()).encode(), 'application/json')
            elif self.path.startswith('/distribution/'):
                bins = ack_distribution(self.path.removeprefix('/distribution/'))
                self.send_body(404 if bins is None else 200, json.dumps(bins).encode(),
                               'application/json')
            else:
                super().do_GET()

    server = replay_live.Server(('127.0.0.1', port), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def route(command, peer, local):
    words = subprocess.check_output(command + ['ip', '-4', 'route', 'get', peer],
                                    text=True, timeout=6).split()
    interface = words[words.index('dev') + 1]
    if words[words.index('src') + 1] != local or not re.fullmatch('[a-zA-Z0-9_.-]+', interface):
        raise ValueError('Unexpected private route')
    return interface


def terminate(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(4)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def run(directory, state, hub, stop):
    name = directory.name
    config = directory / 'ssh'
    config.write_bytes(subprocess.check_output(['vagrant', 'ssh-config', 'exchange'],
                                               cwd=VM, timeout=15))
    ssh = ['ssh', '-T', '-F', str(config), '-oBatchMode=yes', '-oConnectTimeout=5',
           '-oStrictHostKeyChecking=yes', f'-oUserKnownHostsFile={VM}/.vagrant/known_hosts',
           'exchange']
    host, guest = '192.168.249.1', '192.168.249.11'
    interfaces = {'host': route([], guest, host), 'guest': route(ssh, host, guest)}
    state['interfaces'] = interfaces
    state['state'] = 'vm ready'
    state['workload'] = 'steady · seed 22 · 500 commands/s'
    state['units'] = dict(latency='ns', memory='KiB', cpu='%', time='ms UTC')
    state['commit'] = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=ROOT,
                                              text=True).strip()
    metrics = '/dev/shm/' + name
    with contextlib.ExitStack() as stack:
        Path(metrics).mkdir(mode=0o700)
        stack.callback(Path(metrics).rmdir)
        stack.callback((Path(metrics) / 'driver.path').unlink, missing_ok=True)
        stack.callback((Path(metrics) / 'service.pid').unlink, missing_ok=True)
        stack.callback((Path(metrics) / 'workload_trader.v1').unlink, missing_ok=True)

        def launch(command, log, **kwargs):
            errors = stack.enter_context((directory / log).open('x'))
            process = subprocess.Popen(command, stdin=subprocess.DEVNULL, stderr=errors,
                                       cwd=ROOT, text=True, **kwargs)
            return process

        def observe(command, role, receive):
            process = launch(command, role + '.err', stdout=subprocess.PIPE)
            thread = threading.Thread(target=stream, args=(process, directory / (role + '.jsonl'),
                                                           receive), daemon=True)
            thread.start()
            stack.callback(thread.join, 2)
            stack.callback(terminate, process)

        def update(role, line):
            data = json.loads(line)
            data['receivedMs'] = round(time.time() * 1000)
            data['run'] = name
            state[role] = data
            history = role + 'History'
            state[history] = (state.get(history, []) + [data])[-30:]
            if data['service']:
                state[role + 'Active'] = data

        for role, interface in interfaces.items():
            sample = ['python3', 'scripts/session_sample.py', interface, metrics]
            command = sample if role == 'host' else ssh + ['cd /opt/hft && timeout 55s', *sample]
            observe(command, role, lambda line, role=role: update(role, line))
        observe(ssh + ['cd /opt/hft && timeout 55s build/release/bin/event_tap_reader',
                       '--open-timeout-ms', '25000', '--tap', metrics + '/exchange.tap'],
                'events', hub.publish)
        env = dict(os.environ, HFT_TOPOLOGY='host-guest', HFT_VIEW_SESSION=name,
                   HFT_METRICS_DIR=metrics, HFT_BASELINE_SPEC=str(ROOT / 'configs/baseline.spec'))
        command = ['bash', 'scripts/local_workload.sh', 'build/release', 'baseline',
                   str(directory / 'trial'), '--idle-strategy', 'yield', '--drain-cap', '64']
        log = stack.enter_context((directory / 'launcher.log').open('x'))
        trial = launch(command, 'launcher.err', env=env, stdout=log)
        stack.callback(terminate, trial)
        state['launcherPid'] = trial.pid
        state['state'] = 'starting'
        while trial.poll() is None:
            if stop.wait(.2) or (directory / 'stop').exists():
                state['state'] = 'stopped'
                return
            exchange_log = directory / 'trial/first-exchange.log'
            if exchange_log.exists():
                lines = exchange_log.read_text()
                if 'DRIVER READY' in lines:
                    state['state'] = 'driver ready'
                if 'EXCHANGE READY' in lines:
                    state['state'] = 'exchange ready'
            ready = directory / 'trial/first-trader.log'
            if ready.exists() and 'WORKLOAD READY' in ready.read_text():
                state['state'] = 'running'
            save(directory / 'session.json', state)
        state['exit'] = trial.returncode
        if trial.returncode:
            raise RuntimeError('See launcher.err')
        data = experiment.read_metadata(directory / 'trial/first-metadata.txt')
        summary = experiment.validate(data, experiment.BASELINE)
        exchange = (directory / 'trial/first-exchange.log').read_text()
        stages = re.findall(r'^STAGE (\w+) count=(\d+) p99Ns=(\d+)$', exchange, re.MULTILINE)
        stage_summary = {label: dict(count=int(count), p99Ns=int(ns))
                         for label, count, ns in stages}
        if not all(key in state for key in ('hostActive', 'guestActive')):
            raise RuntimeError('Missing service telemetry. Check host.err and guest.err')
        if (set(stage_summary) != {'matching', 'dispatch', 'publish'} or
                stage_summary['publish']['count'] != int(data['events']) or
                not (directory / 'events.jsonl').exists() or hub.next_id <= 3):
            raise RuntimeError('Guest stages or replay unavailable')
    state.update(summary=summary, stages=stage_summary, state='completed')
    save(directory / 'session.json', state)
    stop.wait(1.5)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['start', 'stop', 'status', 'view'])
    parser.add_argument('session', nargs='?')
    args = parser.parse_args()
    SESSIONS.mkdir(parents=True, exist_ok=True)
    hub = replay_live.Hub(30000, 30000, None)
    if args.action != 'start':
        if not args.session and not ACTIVE.exists():
            print('stopped')
            return
        name = args.session or ACTIVE.read_text()
        if not re.fullmatch('hft-[a-z0-9_]{8}', name):
            parser.error('Invalid session')
        directory = SESSIONS / name
        state = json.loads((directory / 'session.json').read_text())
        if state['state'] not in ('stopped', 'failed', 'completed'):
            with (SESSIONS / 'lock').open('a') as lock:
                try:
                    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    state['state'] = 'interrupted'
                except BlockingIOError:
                    if ACTIVE.read_text() != name:
                        state['state'] = 'interrupted'
        if args.action == 'status':
            print(name, state['state'])
        elif args.action == 'stop':
            (directory / 'stop').touch()
        else:
            events = directory / 'events.jsonl'
            if events.exists():
                with events.open() as lines:
                    for line in lines:
                        hub.publish(line.strip())
            with serve(state, hub):
                print('http://127.0.0.1:8072/', flush=True)
                try:
                    signal.pause()
                except KeyboardInterrupt:
                    pass
        return
    with (SESSIONS / 'lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        directory = Path(tempfile.mkdtemp(prefix='hft-', dir=SESSIONS))
        state = dict(schema=1, run=directory.name, topology='host-guest', state='preflight',
                     startMs=round(time.time() * 1000))
        save(directory / 'session.json', state)
        ACTIVE.write_text(directory.name)
        stop = threading.Event()
        for sig in (signal.SIGINT, signal.SIGTERM):
            signal.signal(sig, lambda *_: stop.set())
        try:
            with serve(state, hub) as server:
                print(directory.name, 'http://127.0.0.1:8072/', flush=True)
                run(directory, state, hub, stop)
        except Exception:
            state['state'] = 'failed'
            raise
        finally:
            state['endMs'] = round(time.time() * 1000)
            save(directory / 'session.json', state)
            print(directory.name, state['state'], flush=True)


if __name__ == '__main__':
    main()
