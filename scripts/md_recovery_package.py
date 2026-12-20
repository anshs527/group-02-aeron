#!/usr/bin/env python3
"""Market-data recovery recordings (issue #71, docs/operations/replay-demo.md "Market-data recovery").

  capture  Run md_recovery_capture over a real Aeron IPC driver
           (scripts/market_data_ipc.sh) and package what it recorded.
  package  Add the version 2 header (docs/architecture/replay-format.md section 11) to a
           capture's body: participants, clocks, observers, provenance, the
           derived connections, and the recovery facts checked below.
  verify   Check a packaged recording: the replay contract, then the recovery
           evidence itself, then that the header's claims are exactly those facts.

The recovery facts are computed from the captured consumer states and the
exchange's published books, never assumed:
  - the subscriber left the feed, the exchange published sequences while it was
    away, and the subscriber never received those updates (a real gap);
  - its next update jumped past them and the consumer marked the book stale
    with "sequence gap", keeping the old book;
  - a snapshot arrived, and the consumer was synchronized again at the received
    sequence, with a book equal to the one the exchange published there;
  - every synchronized subscriber book equals the exchange's published book at
    its sequence, and the last one is at the exchange's last sequence.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import replay_contract  # noqa: E402
from replay_package import (Invalid, contract_check, js_wrapper, lines_text, load_jsonl, provenance,  # noqa: E402
                            require, write)

ROOT = os.path.realpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
SCENARIO = "md_gap_recovery"
EXCHANGE = {"id": "exchange", "kind": "exchange", "name": "Exchange"}
SUBSCRIBER = {"id": "subscriber-1", "kind": "subscriber", "name": "Subscriber"}
CLOCKS = [
    {"id": "exchange-realtime", "at": "exchange", "unit": "ns",
     "source": "CLOCK_REALTIME, read when the exchange published; for display only"},
    {"id": "subscriber-realtime", "at": "subscriber-1", "unit": "ns",
     "source": "CLOCK_REALTIME, read when the subscriber received a frame; the same host and process as the "
               "exchange in this capture; for display only"},
]
OBSERVERS = [
    {"id": "exchange-publisher", "at": "exchange", "clock": "exchange-realtime",
     "description": "the engine's aggregate book after each command, at the publisher's sequence"},
    {"id": "subscriber-tap", "at": "subscriber-1", "clock": "subscriber-realtime",
     "description": "every frame the subscriber's real Aeron subscriptions delivered, and hft::md::Consumer's "
                    "state, sequence, book and counters after it when they changed"},
]
NOT_OBSERVED = [
    "frames the subscriber did not receive (it was not subscribed); the exchange's published books show them",
    "Aeron transport internals and timing",
    "order flow: the scenario drives the engine directly, without clients",
]
LOG_PATTERN = r"RECOVERY CAPTURE OK sequence=\d+ gaps=\d+ recoveries=\d+ book=\[.*\]"


def recovery_facts(body):
    """The recovery, as the evidence shows it. Raises Invalid if any step is missing or wrong."""
    published = {}  # sequence -> levels
    published_order = []
    received = []  # LevelUpdate sequences the subscriber received
    subscriber_books = []  # (index, book line, md line before it)
    away = []  # (left index, joined index)
    left_at = None
    last_md = None
    snapshots = []  # (begin index, SnapshotBegin)
    for index, item in enumerate(body):
        kind = item.get("type")
        if kind == "book" and item["observer"] == "exchange-publisher":
            published[item["sequence"]] = item["levels"]
            published_order.append((index, item["sequence"]))
        elif kind == "book":
            subscriber_books.append((index, item, last_md))
        elif kind == "md":
            last_md = item
            if item["msg"] == "LevelUpdate":
                received.append(item["sequence"])
            elif item["msg"] == "SnapshotBegin":
                snapshots.append((index, item))
        elif kind == "subscription":
            if item["state"] == "left":
                left_at = index
            elif left_at is not None:
                away.append((left_at, index))
                left_at = None
    require(subscriber_books, "no subscriber book evidence")
    require(len(away) == 1, f"expected the subscriber to leave and rejoin once, found {len(away)}")
    left, joined = away[0]
    missed = [seq for index, seq in published_order if left < index < joined]
    require(missed, "the exchange published nothing while the subscriber was away")
    require(not set(missed) & set(received), f"the subscriber received {sorted(set(missed) & set(received))} after all")

    stale = [(i, b, md) for i, b, md in subscriber_books if b["state"] == "stale"]
    require(len(stale) == 1, f"expected one stale book, found {len(stale)}")
    stale_index, stale_book, gap_md = stale[0]
    require(stale_book.get("failure") == "sequence gap", f"stale because {stale_book.get('failure')!r}, not a sequence gap")
    require(gap_md is not None and gap_md["msg"] == "LevelUpdate", "the stale book does not follow an update")
    expected, got = stale_book["sequence"] + 1, gap_md["sequence"]
    require(got > expected, f"update {got} after {stale_book['sequence']} is not a gap")
    observed_missing = {seq for seq in missed if expected <= seq < got}
    require(len(observed_missing) == got - expected, "the gap is not the sequences published while away")
    before = [b for i, b, _ in subscriber_books if i < stale_index]
    require(before and before[-1]["state"] == "synchronized" and before[-1]["levels"] == stale_book["levels"],
            "the stale book is not the last synchronized one")

    after = [(i, b) for i, b, _ in subscriber_books if i > stale_index]
    require(after and after[0][1]["state"] == "synchronized", "the book was not synchronized again after the gap")
    recovered_index, recovered = after[0]
    used = [s for i, s in snapshots if stale_index < i < recovered_index]
    require(len(used) == 1, f"expected one snapshot between the gap and the recovery, found {len(used)}")
    snapshot = used[0]
    require(snapshot["sequence"] < got <= recovered["sequence"], "the snapshot plus buffered updates do not cover the gap")

    verified = 0
    for _, book, _ in subscriber_books:
        if book["state"] == "synchronized":
            require(book["sequence"] in published, f"no published book at md seq {book['sequence']}")
            require(book["levels"] == published[book["sequence"]],
                    f"subscriber book at md seq {book['sequence']} differs from the exchange's")
            verified += 1
    final = subscriber_books[-1][1]
    last_published = published_order[-1][1]
    require(final["state"] == "synchronized" and final["sequence"] == last_published,
            f"the subscriber ends at md seq {final['sequence']} ({final['state']}), the exchange at {last_published}")
    require(final.get("gaps") == 1, f"the consumer counted {final.get('gaps')} gaps")
    return {"published": [seq for _, seq in published_order], "receivedUpdates": received, "missedWhileAway": missed,
            "gap": {"held": stale_book["sequence"], "expected": expected, "received": got},
            "snapshot": {"snapshotId": snapshot["snapshotId"], "sequence": snapshot["sequence"],
                         "levelCount": snapshot["levelCount"]},
            "recoveredAt": recovered["sequence"], "recoveredBook": recovered["levels"],
            "finalSequence": final["sequence"], "finalBook": final["levels"], "verifiedBooks": verified,
            "gaps": final["gaps"], "recoveries": final.get("recoveries")}


def header_for(facts, log, origin_provenance, captured_at):
    run = {"scenario": SCENARIO, "origin": "captured", "capturedAt": captured_at,
           "description": "A market-data subscriber misses updates while away from the feed, detects the sequence gap, "
                          "and recovers from a snapshot plus its buffered updates (issue #71). Real engine, publisher, "
                          "Aeron IPC transport and consumer.",
           "capturedWith": "md_recovery_capture under scripts/market_data_ipc.sh (a real Aeron media driver)",
           "provenance": origin_provenance, "logs": {"capture": log}}
    return {"type": "header", "format": replay_contract.FORMAT, "formatVersion": replay_contract.MD_FORMAT_VERSION,
            "run": run, "participants": [EXCHANGE, SUBSCRIBER], "clocks": CLOCKS, "observers": OBSERVERS,
            "connections": [], "notObserved": NOT_OBSERVED, "verification": facts}


def build(body, log, origin_provenance, captured_at):
    require(body and body[0].get("type") != "header", "capture already has a header")
    require(re.fullmatch(LOG_PATTERN, log), f"capture log line {log!r} is not a RECOVERY CAPTURE OK line")
    facts = recovery_facts(body)
    header = header_for(facts, log, origin_provenance, captured_at)
    header["connections"] = replay_contract.derive(lines_text([header] + body))["connections"]
    text = lines_text([header] + body)
    contract_check(text, "the packaged recording")
    return text


def package(args):
    body = load_jsonl(args.capture)
    with open(args.log, encoding="utf-8", errors="replace") as file:
        logs = [line.strip() for line in file if re.fullmatch(LOG_PATTERN, line.strip())]
    require(len(logs) == 1, f"{args.log}: expected one RECOVERY CAPTURE OK line, found {len(logs)}")
    import datetime
    captured_at = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    text = build(body, logs[0], provenance(args), captured_at)
    write(args.out, text)
    if args.js:
        write(args.js, js_wrapper(SCENARIO, text))
    print(f"REPLAY PACKAGED {args.out}")


def verify(args):
    with open(args.recording, encoding="utf-8") as file:
        text = file.read()
    items = contract_check(text, args.recording)
    header, body = items[0], items[1:]
    run = header["run"]
    require(header["formatVersion"] == replay_contract.MD_FORMAT_VERSION, "not a version 2 trace")
    require(run["origin"] == "captured" and run["scenario"] == SCENARIO, f"recording is {run['origin']} {run['scenario']}")
    require(header["participants"] == [EXCHANGE, SUBSCRIBER] and header["clocks"] == CLOCKS
            and header["observers"] == OBSERVERS and header.get("notObserved") == NOT_OBSERVED,
            "participants, clocks, observers or notObserved differ from the capture's")
    facts = recovery_facts(body)
    require(header.get("verification") == facts, "header verification claims differ from the recording")
    log = run["logs"]["capture"]
    require(re.fullmatch(LOG_PATTERN, log), "capture log line missing")
    book = ",".join(f'{{"side":"{l["side"]}","priceTicks":{l["priceTicks"]},"quantity":{l["quantity"]}}}' for l in facts["finalBook"])
    require(log == f"RECOVERY CAPTURE OK sequence={facts['finalSequence']} gaps={facts['gaps']} "
                   f"recoveries={facts['recoveries']} book=[{book}]", "the capture's own log disagrees with the recording")
    if args.js:
        with open(args.js, encoding="utf-8") as file:
            require(file.read() == js_wrapper(SCENARIO, text), f"{args.js} is not generated from {args.recording}")
    gap = facts["gap"]
    print(f"MD RECOVERY VERIFIED published={facts['published']} missed={facts['missedWhileAway']} "
          f"gap expected {gap['expected']} received {gap['received']}; snapshot at {facts['snapshot']['sequence']}; "
          f"recovered at {facts['recoveredAt']}; final {facts['finalSequence']}; {facts['verifiedBooks']} books match the exchange")


def capture(args):
    build_dir = os.path.realpath(args.build)
    with tempfile.TemporaryDirectory(prefix="hft-md-capture-") as work:
        body, log = os.path.join(work, "body.jsonl"), os.path.join(work, "capture.log")
        with open(log, "w", encoding="utf-8") as out:
            result = subprocess.run(["bash", os.path.join(ROOT, "scripts", "market_data_ipc.sh"), build_dir,
                                     "md_recovery_capture", "--output", body], stdout=out, stderr=subprocess.STDOUT)
        if result.returncode != 0:
            with open(log, encoding="utf-8", errors="replace") as file:
                sys.stderr.write(file.read())
            raise Invalid(f"md_recovery_capture failed with exit {result.returncode}")
        package(argparse.Namespace(capture=body, log=log, out=args.out, js=args.js,
                                   source_root=args.source_root, build=build_dir))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    c = sub.add_parser("capture")
    c.add_argument("--build", required=True)
    c.add_argument("--out", required=True)
    c.add_argument("--js")
    c.add_argument("--source-root", default=ROOT)
    p = sub.add_parser("package")
    p.add_argument("--capture", required=True)
    p.add_argument("--log", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--js")
    p.add_argument("--source-root", default=ROOT)
    p.add_argument("--build")
    v = sub.add_parser("verify")
    v.add_argument("recording")
    v.add_argument("--js")
    args = parser.parse_args()
    try:
        {"capture": capture, "package": package, "verify": verify}[args.command](args)
    except Invalid as error:
        print(f"MD RECOVERY INVALID: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
