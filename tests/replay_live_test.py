"""Relay checks for issue #72 (scripts/replay_live.py). Python stdlib only.

Run as: python3 -I tests/replay_live_test.py
"""
import http.client
import json
import os
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

RELAY = Path(__file__).resolve().parent.parent / "scripts" / "replay_live.py"


def line(seq):
    return json.dumps({"seq": seq, "timeNs": seq, "from": 1, "msg": "NewOrder"},
                      separators=(",", ":"))


class Relay:
    def __init__(self, *args, record=None):
        command = [sys.executable, "-I", str(RELAY), "--port", "0", "--heartbeat-ms", "100", *args]
        if record:
            command += ["--record", record]
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE, text=True)
        ready = self.process.stdout.readline()
        if not ready.startswith("RELAY READY url=http://"):
            raise RuntimeError("relay did not start: " + ready + self.process.stderr.read())
        host_port = ready.split("http://", 1)[1].strip().rstrip("/")
        self.host, port = host_port.rsplit(":", 1)
        self.host = self.host.strip("[]")
        self.port = int(port)

    def send(self, *lines):
        for text in lines:
            self.process.stdin.write(text + "\n")
        self.process.stdin.flush()

    def status(self):
        connection = http.client.HTTPConnection(self.host, self.port, timeout=5)
        connection.request("GET", "/status")
        body = json.loads(connection.getresponse().read())
        connection.close()
        return body

    def wait_for(self, predicate, timeout=5):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            status = self.status()
            if predicate(status):
                return status
            time.sleep(0.02)
        raise AssertionError("relay status never matched: " + json.dumps(self.status()))

    def events(self, count, last_id=None, timeout=5):
        """Reads `count` SSE messages; returns [(id or None, parsed data)]."""
        sock = socket.create_connection((self.host, self.port), timeout=timeout)
        request = f"GET /events HTTP/1.1\r\nHost: {self.host}\r\n"
        if last_id is not None:
            request += f"Last-Event-ID: {last_id}\r\n"
        sock.sendall((request + "\r\n").encode())
        stream = sock.makefile("r", encoding="utf-8", newline="\n")
        while stream.readline() not in ("\r\n", "\n", ""):
            pass  # response headers
        out, current_id, deadline = [], None, time.monotonic() + timeout
        while len(out) < count and time.monotonic() < deadline:
            text = stream.readline()
            if text == "":
                break
            text = text.rstrip("\n")
            if text.startswith("id: "):
                current_id = int(text[4:])
            elif text.startswith("data: "):
                out.append((current_id, json.loads(text[6:])))
                current_id = None
        sock.close()
        return out

    def close(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        for pipe in (self.process.stdin, self.process.stdout, self.process.stderr):
            try:
                pipe.close()
            except (BrokenPipeError, OSError):
                pass


class RelayTest(unittest.TestCase):
    def setUp(self):
        self.relays = []
        self.directory = tempfile.TemporaryDirectory()

    def tearDown(self):
        for relay in self.relays:
            relay.close()
        self.directory.cleanup()

    def relay(self, *args, record=None):
        relay = Relay(*args, record=record)
        self.relays.append(relay)
        return relay

    def test_future_cursor_replays_available_history(self):
        relay = self.relay()
        relay.send(line(1), line(2))
        relay.wait_for(lambda status: status["lastId"] == 2)
        self.assertEqual([event_id for event_id, _ in relay.events(2, last_id=100)], [1, 2])

    def test_ipv6_loopback(self):
        try:
            with socket.socket(socket.AF_INET6) as sock:
                sock.bind(("::1", 0))
        except OSError as error:
            self.skipTest(f"IPv6 loopback unavailable: {error}")
        relay = self.relay("--host", "::1")
        self.assertEqual(relay.host, "::1")
        self.assertEqual(relay.status()["lastId"], 0)

    def test_resume_after_disconnect_has_no_duplicates_or_losses(self):
        relay = self.relay("--buffer", "100")
        relay.send(*(line(n) for n in range(1, 6)))
        relay.wait_for(lambda s: s["lastId"] == 5)
        first = relay.events(3)
        self.assertEqual([data["seq"] for _, data in first], [1, 2, 3])
        relay.send(*(line(n) for n in range(6, 9)))
        relay.wait_for(lambda s: s["lastId"] == 8)
        resumed = relay.events(5, last_id=first[-1][0])
        self.assertEqual([data["seq"] for _, data in resumed], [4, 5, 6, 7, 8])
        self.assertEqual([i for i, _ in resumed], [4, 5, 6, 7, 8])

    def test_resume_past_the_bounded_buffer_reports_a_relay_gap(self):
        relay = self.relay("--buffer", "4")
        relay.send(*(line(n) for n in range(1, 11)))
        status = relay.wait_for(lambda s: s["lastId"] == 10)
        self.assertEqual(status["buffered"], 4)
        self.assertEqual(status["oldestId"], 7)
        got = relay.events(5, last_id=2)
        self.assertEqual(got[0][0], None, "the gap itself has no id")
        self.assertEqual(got[0][1], {"type": "gap", "source": "relay", "fromId": 3, "toId": 6,
                                     "missed": 4})
        self.assertEqual([data["seq"] for _, data in got[1:]], [7, 8, 9, 10])

    def test_stalled_browser_is_dropped_without_blocking_others(self):
        relay = self.relay("--buffer", "100000", "--client-queue", "5")
        stalled = socket.create_connection((relay.host, relay.port))
        stalled.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
        stalled.sendall(f"GET /events HTTP/1.1\r\nHost: {relay.host}\r\n\r\n".encode())
        relay.wait_for(lambda s: s["connections"] == 1)
        # Big lines fill the stalled connection's socket buffers, then its queue.
        padding = "x" * 2000
        relay.send(*(json.dumps({"seq": n, "msg": "NewOrder", "pad": padding}) for n in range(1, 2001)))
        status = relay.wait_for(lambda s: s["lastId"] == 2000 and s["closedSlowConnections"] >= 1,
                                timeout=20)
        self.assertEqual(status["connections"], 0)
        # Another browser still connects and resumes. Its backlog is capped at
        # its queue size too: what it cannot take is reported as a relay gap.
        got = relay.events(5, last_id=0, timeout=20)
        self.assertEqual(got[0][1], {"type": "gap", "source": "relay", "fromId": 1,
                                     "toId": 1996, "missed": 1996})
        self.assertEqual([data["seq"] for _, data in got[1:]], [1997, 1998, 1999, 2000])
        relay.send(line(2001))
        self.assertEqual(relay.events(1, last_id=2000)[0][1]["seq"], 2001)
        stalled.close()

    def test_history_and_queue_truncation_give_one_exact_gap(self):
        relay = self.relay("--buffer", "10", "--client-queue", "4")
        relay.send(*(line(n) for n in range(1, 21)))
        relay.wait_for(lambda s: s["lastId"] == 20)
        # History holds 11-20 and the queue only 4 (gap + 3 lines): one gap 1-17.
        got = relay.events(4, last_id=0)
        self.assertEqual(got[0], (None, {"type": "gap", "source": "relay", "fromId": 1,
                                         "toId": 17, "missed": 17}))
        self.assertEqual([i for i, _ in got[1:]], [18, 19, 20])
        self.assertEqual([data["seq"] for _, data in got[1:]], [18, 19, 20])
        # Only the queue truncates: still one exact gap.
        got = relay.events(4, last_id=12)
        self.assertEqual(got[0][1], {"type": "gap", "source": "relay", "fromId": 13,
                                     "toId": 17, "missed": 5})
        self.assertEqual([i for i, _ in got[1:]], [18, 19, 20])
        # A backlog that fits the queue exactly needs no gap.
        got = relay.events(4, last_id=16)
        self.assertEqual([i for i, _ in got], [17, 18, 19, 20])

    def test_stalled_connection_write_times_out_and_others_keep_receiving(self):
        # Queues big enough that only the bounded socket write can end the
        # stalled connection.
        relay = self.relay("--buffer", "100000", "--client-queue", "100000",
                           "--write-timeout-ms", "300")
        stalled = socket.create_connection((relay.host, relay.port))
        stalled.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
        stalled.sendall(f"GET /events HTTP/1.1\r\nHost: {relay.host}\r\n\r\n".encode())
        relay.wait_for(lambda s: s["connections"] == 1)
        received = []
        reader = threading.Thread(target=lambda: received.extend(relay.events(2000, timeout=30)))
        reader.start()
        relay.wait_for(lambda s: s["connections"] == 2)
        padding = "x" * 2000
        relay.send(*(json.dumps({"seq": n, "msg": "NewOrder", "pad": padding}) for n in range(1, 2001)))
        status = relay.wait_for(lambda s: s["closedStalledConnections"] == 1, timeout=20)
        self.assertEqual(status["closedSlowConnections"], 0, "ended by the write bound, not the queue")
        reader.join(timeout=30)
        self.assertEqual([data["seq"] for _, data in received], list(range(1, 2001)))
        self.assertEqual([i for i, _ in received], list(range(1, 2001)))
        relay.wait_for(lambda s: s["connections"] == 0)
        relay.send(line(2001))
        self.assertEqual(relay.events(1, last_id=2000)[0][1]["seq"], 2001)
        stalled.close()

    def test_record_file_is_the_stored_replay_of_what_was_streamed(self):
        record = os.path.join(self.directory.name, "replay.jsonl")
        relay = self.relay(record=record)
        lines = [json.dumps({"type": "status", "state": "open", "epoch": 1}, separators=(",", ":")),
                 line(1), "", "not json", line(2)]
        relay.send(*lines)
        relay.wait_for(lambda s: s["lastId"] == 3)
        streamed = relay.events(3)
        relay.process.stdin.close()  # input ends: relay-only status, not recorded
        relay.wait_for(lambda s: s["inputDone"])
        tail = relay.events(1, last_id=3)
        self.assertEqual(tail[0][1], {"type": "status", "state": "relay-input-ended"})
        recorded = Path(record).read_text().splitlines()
        self.assertEqual(recorded, [lines[0], lines[1], lines[4]])
        self.assertEqual([json.loads(text) for text in recorded], [data for _, data in streamed])
        relay.process.terminate()
        relay.process.wait(timeout=5)
        errors = relay.process.stderr.read()
        self.assertIn("RELAY SKIPPED non-JSON line", errors)

    def test_serves_the_viewer_and_refuses_non_loopback(self):
        relay = self.relay()
        connection = http.client.HTTPConnection(relay.host, relay.port, timeout=5)
        for path, marker in (("/", b"<title>Exchange replay viewer</title>"),
                             ("/replay_view.js", b"class ReplayModel"),
                             ("/replay_contract.js", b"function validate("),
                             ("/replay_playback.js", b"class PlaybackController")):
            connection.request("GET", path)
            response = connection.getresponse()
            self.assertEqual(response.status, 200)
            self.assertIn(marker, response.read())
        # Every script the page loads is served, so live viewing never lacks one.
        with open(RELAY.parent.parent / "viewer" / "index.html", encoding="utf-8") as file:
            scripts = re.findall(r'<script src="([^"]+)"', file.read())
        self.assertIn("replay_playback.js", scripts)
        for script in scripts:
            connection.request("GET", "/" + script)
            response = connection.getresponse()
            response.read()
            self.assertEqual(response.status, 200, script)
        connection.request("GET", "/../README.md")
        response = connection.getresponse()
        self.assertEqual(response.status, 404)
        response.read()
        connection.close()
        refused = subprocess.run([sys.executable, "-I", str(RELAY), "--host", "0.0.0.0"],
                                 stdin=subprocess.DEVNULL, capture_output=True, text=True,
                                 timeout=10)
        self.assertEqual(refused.returncode, 2)
        self.assertIn("loopback", refused.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
