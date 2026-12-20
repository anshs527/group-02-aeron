#!/usr/bin/env python3
"""Local live replay relay (issue #72, docs/operations/live-replay.md). Python stdlib only.

Reads replay JSON lines on stdin, normally from
    event_tap_reader --tap /dev/shm/... --follow | python3 -I scripts/replay_live.py
and serves the viewer and a Server-Sent Events stream on a loopback address.

* Never feeds back into trading: it only reads the reader's output. If it dies,
  the reader exits on a closed pipe and the exchange is unaffected.
* Bounded: the relay keeps the newest --buffer lines; each browser connection
  has a queue of at most --client-queue lines. A connection that falls behind
  is closed rather than allowed to block the relay; the browser reconnects with
  Last-Event-ID and is told exactly which lines it missed (a relay gap).
  Socket writes are bounded too (--write-timeout-ms): a connection that stops
  reading is closed even before its queue fills.
* --record FILE appends every line it receives, unchanged: the stored replay
  file the viewer opens offline, in the same format the live stream carries.
"""
import argparse
import collections
import http.server
import ipaddress
import json
import os
import queue
import signal
import socket
import socketserver
import sys
import threading
from pathlib import Path

VIEWER = Path(__file__).resolve().parent.parent / "viewer"
STATIC = {
    "/": ("index.html", "text/html; charset=utf-8"),
    "/index.html": ("index.html", "text/html; charset=utf-8"),
    "/replay_view.js": ("replay_view.js", "text/javascript; charset=utf-8"),
    "/replay_contract.js": ("replay_contract.js", "text/javascript; charset=utf-8"),  # issue #64
    "/replay_playback.js": ("replay_playback.js", "text/javascript; charset=utf-8"),  # issue #66
    "/replay_flow.js": ("replay_flow.js", "text/javascript; charset=utf-8"),  # issue #67
    "/replay_inspect.js": ("replay_inspect.js", "text/javascript; charset=utf-8"),  # issue #69
    "/replay_md.js": ("replay_md.js", "text/javascript; charset=utf-8"),  # issue #71
}


class Hub:
    """Bounded history plus bounded per-connection queues. publish() never blocks."""

    def __init__(self, buffer, client_queue, record):
        self.lock = threading.Lock()
        self.history = collections.deque(maxlen=buffer)
        self.next_id = 1
        self.client_queue = client_queue
        self.subscribers = set()
        self.record = record
        self.closed_slow = 0
        self.closed_stalled = 0
        self.input_done = False

    def publish(self, line, record=True):
        with self.lock:
            entry = (self.next_id, line)
            self.next_id += 1
            self.history.append(entry)
            if record and self.record:
                self.record.write(line + "\n")
                self.record.flush()
            for subscriber in list(self.subscribers):
                try:
                    subscriber.put_nowait(entry)
                except queue.Full:
                    # Too slow: drop the connection, never wait for it.
                    self.subscribers.discard(subscriber)
                    self.closed_slow += 1
                    subscriber.slow = True

    def subscribe(self, last_id):
        """Queue for a connection resuming after last_id, primed with the
        retained history. If anything after last_id can't be delivered,
        because the history no longer has it or the queue can't hold the whole
        backlog, one relay gap covers exactly the lines skipped: from
        last_id + 1 to the line before the first one delivered."""
        subscriber = queue.Queue(maxsize=self.client_queue)
        subscriber.slow = False
        with self.lock:
            if last_id >= self.next_id:
                last_id = 0  # Cursor from an earlier relay process.
            backlog = [entry for entry in self.history if entry[0] > last_id]
            first = backlog[0][0] if backlog else self.next_id
            trimmed = first > last_id + 1
            if trimmed or len(backlog) > self.client_queue:
                # The gap takes one queue slot; keep the newest lines that fit.
                keep = self.client_queue - 1
                backlog = backlog[-keep:] if keep else []
                to_id = backlog[0][0] - 1 if backlog else self.next_id - 1
                gap = {"type": "gap", "source": "relay", "fromId": last_id + 1,
                       "toId": to_id, "missed": to_id - last_id}
                backlog = [(None, json.dumps(gap, separators=(",", ":")))] + backlog
            for entry in backlog:
                subscriber.put_nowait(entry)
            self.subscribers.add(subscriber)
        return subscriber

    def unsubscribe(self, subscriber, stalled=False):
        with self.lock:
            self.subscribers.discard(subscriber)
            if stalled:
                self.closed_stalled += 1

    def status(self):
        with self.lock:
            return {
                "lastId": self.next_id - 1,
                "oldestId": self.history[0][0] if self.history else None,
                "buffered": len(self.history),
                "bufferCapacity": self.history.maxlen,
                "connections": len(self.subscribers),
                "closedSlowConnections": self.closed_slow,
                "closedStalledConnections": self.closed_stalled,
                "inputDone": self.input_done,
            }


def handler_for(hub, heartbeat, write_timeout):
    class Handler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        # Socket timeout for every read and write on the connection: a send to
        # a client that stopped reading fails after this long instead of
        # blocking its thread (and holding its subscription) forever.
        timeout = write_timeout

        def log_message(self, *args):
            pass

        def send_body(self, status, body, content_type):
            self.send_response(status)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            path = self.path.split("?", 1)[0]
            if path in STATIC:
                name, content_type = STATIC[path]
                self.send_body(200, (VIEWER / name).read_bytes(), content_type)
            elif path == "/status":
                self.send_body(200, json.dumps(hub.status()).encode(), "application/json")
            elif path == "/events":
                self.stream()
            else:
                self.send_body(404, b"not found\n", "text/plain")

        def stream(self):
            try:
                last_id = int(self.headers.get("Last-Event-ID") or 0)
            except ValueError:
                last_id = 0
            subscriber = hub.subscribe(max(last_id, 0))
            self.close_connection = True
            stalled = False
            try:
                # Header writes can fail or stall too, so they are inside the
                # cleanup path: the subscription is always removed.
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(b"retry: 1000\n\n")
                self.wfile.flush()
                while not subscriber.slow:
                    try:
                        entry_id, line = subscriber.get(timeout=heartbeat)
                    except queue.Empty:
                        # Comment line: keeps proxies and the browser's
                        # disconnect detection honest while nothing happens.
                        self.wfile.write(b": heartbeat\n\n")
                        self.wfile.flush()
                        continue
                    message = (f"id: {entry_id}\n" if entry_id is not None else "")
                    self.wfile.write((message + f"data: {line}\n\n").encode())
                    self.wfile.flush()
            except TimeoutError:
                stalled = True  # a bounded write did not complete
            except OSError:
                pass  # disconnected
            finally:
                hub.unsubscribe(subscriber, stalled=stalled)

    return Handler


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


class IPv6Server(Server):
    address_family = socket.AF_INET6


def loopback(host):
    if host == "localhost":
        return True
    try:
        return ipaddress.ip_address(host).is_loopback
    except ValueError:
        return False


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8072)
    parser.add_argument("--buffer", type=int, default=10000, help="lines kept for resume")
    parser.add_argument("--client-queue", type=int, default=2000,
                        help="lines queued per connection before it is dropped")
    parser.add_argument("--heartbeat-ms", type=int, default=1000)
    parser.add_argument("--write-timeout-ms", type=int, default=5000,
                        help="close a connection whose socket write takes longer")
    parser.add_argument("--record", help="append every received line to this file")
    args = parser.parse_args()
    if not loopback(args.host):
        parser.error("--host must be a loopback address; the relay is local only")
    for name in ("buffer", "client_queue", "heartbeat_ms", "write_timeout_ms"):
        if getattr(args, name) < 1:
            parser.error(f"--{name.replace('_', '-')} must be positive")

    record = open(args.record, "a", encoding="utf-8") if args.record else None
    hub = Hub(args.buffer, args.client_queue, record)
    server_type = IPv6Server if ":" in args.host else Server
    handler = handler_for(hub, args.heartbeat_ms / 1000, args.write_timeout_ms / 1000)
    server = server_type((args.host, args.port), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    host, port = server.server_address[:2]
    url_host = f"[{host}]" if server.address_family == socket.AF_INET6 else host
    print(f"RELAY READY url=http://{url_host}:{port}/", flush=True)

    stop = threading.Event()
    signal.signal(signal.SIGTERM, lambda *_: stop.set())
    signal.signal(signal.SIGINT, lambda *_: stop.set())

    def read_input():
        for raw in sys.stdin:
            line = raw.strip()
            if not line:
                continue
            try:
                json.loads(line)
            except ValueError:
                print(f"RELAY SKIPPED non-JSON line: {line[:80]}", file=sys.stderr, flush=True)
                continue
            hub.publish(line)
        hub.input_done = True
        # Relay-side status: streamed to viewers, never written to --record.
        hub.publish(json.dumps({"type": "status", "state": "relay-input-ended"},
                               separators=(",", ":")), record=False)

    threading.Thread(target=read_input, daemon=True).start()
    while not stop.is_set():
        stop.wait(0.2)
    server.shutdown()
    if record:
        record.close()
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except BrokenPipeError:
        sys.exit(1)
    finally:
        try:
            sys.stdout.flush()
        except BrokenPipeError:
            os._exit(1)
