"""Checks used by scripts/event_tap.sh (issue #72). Python stdlib only.

  acceptance FIXTURE JSONL [--runs N]   tap capture matches the fixture, per run
  accounting JSONL --total N            records and gaps cover 1..N exactly once
  same STREAMED RECORDED                SSE data lines equal the stored replay
  sse HOST PORT OUT [--last-id N] [--until-closed K] [--timeout S]
                                        read SSE until K "closed" statuses; write
                                        "id<TAB>json" lines; print the last id
"""
import argparse
import json
import socket
import sys
import time


def fail(message):
    print("CHECK FAILED: " + message, file=sys.stderr)
    sys.exit(1)


def load(path):
    with open(path, encoding="utf-8") as file:
        return [json.loads(text) for text in file if text.strip()]


def fixture_steps(path):
    """[(command fields, resting, [expect fields])] in fixture order."""
    steps = []
    with open(path, encoding="utf-8") as file:
        for raw in file:
            text = raw.strip()
            if not text or text.startswith("#") or ":" not in text:
                continue
            kind, rest = text.split(":", 1)
            fields = dict(item.split("=", 1) for item in rest.split() if "=" in item)
            for ignored in ("ref", "pending"):
                fields.pop(ignored, None)
            if kind == "cmd":
                steps.append([fields, None, []])
            elif kind == "expect":
                steps[-1][2].append(fields)
            elif kind == "book":
                steps[-1][1] = fields["resting"]
    return steps


def runs(items):
    """Splits a capture at each "open" status; each run must end with "closed"."""
    out = []
    for item in items:
        if item.get("type") == "status" and item["state"] == "open":
            out.append({"open": item, "records": [], "end": None, "gaps": 0})
        elif not out:
            continue  # e.g. "waiting" before the first writer
        elif item.get("type") == "status":
            out[-1]["end"] = item
        elif item.get("type") == "gap":
            out[-1]["gaps"] += 1
        else:
            out[-1]["records"].append(item)
    return out


def matches(record, expected, route_key):
    for key, value in expected.items():
        actual = record.get(route_key if key in ("from", "to") else key)
        if key in ("from", "to") and key != route_key:
            return f"route {route_key} expected, fixture has {key}"
        if str(actual) != value:
            return f"{key}={actual} expected {value}"
    return None


def acceptance(args):
    steps = fixture_steps(args.fixture)
    captured = runs(load(args.jsonl))
    if len(captured) != args.runs:
        fail(f"{len(captured)} runs captured, expected {args.runs}")
    epochs = {run["open"]["epoch"] for run in captured}
    if len(epochs) != len(captured):
        fail("a restarted exchange reused an epoch")
    for number, run in enumerate(captured, 1):
        where = f"run {number}"
        if run["gaps"]:
            fail(f"{where}: unexpected gap")
        if not run["end"] or run["end"]["state"] != "closed":
            fail(f"{where}: ends with {run['end']}, expected a closed status")
        records = run["records"]
        flat = []
        for cmd, resting, expects in steps:
            flat.append(("from", cmd, resting))
            flat.extend(("to", e, None) for e in expects)
        if len(records) != len(flat):
            fail(f"{where}: {len(records)} records, fixture has {len(flat)}")
        for index, (record, (route, fields, resting)) in enumerate(zip(records, flat)):
            if record["seq"] != index + 1:
                fail(f"{where}: record {index + 1} has seq {record['seq']}")
            problem = matches(record, fields, route)
            if problem is None and resting is not None and str(record.get("resting")) != resting:
                problem = f"resting={record.get('resting')} expected {resting}"
            if problem:
                fail(f"{where} seq {record['seq']} {record.get('msg')}: {problem}")
        times = [record["timeNs"] for record in records]
        if times != sorted(times):
            fail(f"{where}: timestamps go backwards")
        if run["end"]["last"] != len(records):
            fail(f"{where}: closed status last={run['end']['last']}, read {len(records)}")
    commands = len(steps)
    events = sum(len(expects) for _, _, expects in steps)
    print(f"CHECK OK acceptance runs={len(captured)} commands={commands} events={events}")


def accounting(args):
    captured = runs(load(args.jsonl))
    if len(captured) != 1:
        fail(f"{len(captured)} runs, expected 1")
    run = captured[0]
    expected_next, records, missed, gaps = 1, 0, 0, 0
    for item in load(args.jsonl):
        if item.get("type") == "gap":
            if item["fromSeq"] != expected_next or item["missed"] != item["toSeq"] - item["fromSeq"] + 1:
                fail(f"gap {item} does not continue from {expected_next}")
            expected_next = item["toSeq"] + 1
            missed += item["missed"]
            gaps += 1
        elif "seq" in item:
            if item["seq"] != expected_next:
                fail(f"seq {item['seq']} expected {expected_next}")
            expected_next += 1
            records += 1
    if expected_next - 1 != args.total:
        fail(f"accounted for {expected_next - 1}, exchange wrote {args.total}")
    if args.expect_gap and gaps == 0:
        fail("no gap reported for a stalled reader")
    if not run["end"] or run["end"]["state"] != "closed" or run["end"]["last"] != args.total:
        fail(f"final status {run['end']}")
    print(f"CHECK OK accounting total={args.total} records={records} missed={missed} gaps={gaps}")


def same(args):
    with open(args.streamed, encoding="utf-8") as file:
        streamed = [json.loads(text.split("\t", 1)[1]) for text in file if text.strip()]
    streamed = [item for item in streamed if item.get("state") != "relay-input-ended"]
    recorded = load(args.recorded)
    if streamed != recorded:
        fail(f"streamed {len(streamed)} lines differ from {len(recorded)} recorded lines")
    print(f"CHECK OK same lines={len(recorded)}")


def sse(args):
    sock = socket.create_connection((args.host, args.port), timeout=args.timeout)
    request = f"GET /events HTTP/1.1\r\nHost: {args.host}\r\n"
    if args.last_id:
        request += f"Last-Event-ID: {args.last_id}\r\n"
    sock.sendall((request + "\r\n").encode())
    stream = sock.makefile("r", encoding="utf-8", newline="\n")
    while stream.readline() not in ("\r\n", "\n", ""):
        pass
    closed, current, last, deadline = 0, None, args.last_id, time.monotonic() + args.timeout
    with open(args.out, "w", encoding="utf-8") as out:
        while closed < args.until_closed:
            if time.monotonic() > deadline:
                fail(f"SSE: saw {closed} closed statuses before the timeout")
            text = stream.readline()
            if text == "":
                fail("SSE: stream ended")
            text = text.rstrip("\n")
            if text.startswith("id: "):
                current = int(text[4:])
            elif text.startswith("data: "):
                item = json.loads(text[6:])
                out.write(f"{current if current is not None else ''}\t{text[6:]}\n")
                if current is not None:
                    last = current
                current = None
                if item.get("type") == "status" and item.get("state") == "closed":
                    closed += 1
    sock.close()
    print(last)


def main():
    parser = argparse.ArgumentParser()
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("acceptance")
    p.add_argument("fixture")
    p.add_argument("jsonl")
    p.add_argument("--runs", type=int, default=1)
    p.set_defaults(run=acceptance)
    p = sub.add_parser("accounting")
    p.add_argument("jsonl")
    p.add_argument("--total", type=int, required=True)
    p.add_argument("--expect-gap", action="store_true")
    p.set_defaults(run=accounting)
    p = sub.add_parser("same")
    p.add_argument("streamed")
    p.add_argument("recorded")
    p.set_defaults(run=same)
    p = sub.add_parser("sse")
    p.add_argument("host")
    p.add_argument("port", type=int)
    p.add_argument("out")
    p.add_argument("--last-id", type=int, default=0)
    p.add_argument("--until-closed", type=int, default=1)
    p.add_argument("--timeout", type=float, default=20)
    p.set_defaults(run=sse)
    args = parser.parse_args()
    args.run(args)


if __name__ == "__main__":
    main()
