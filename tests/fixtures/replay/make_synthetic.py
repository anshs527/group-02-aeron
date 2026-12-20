#!/usr/bin/env python3
"""Writes the SYNTHETIC replay traces in this directory (docs/architecture/replay-format.md section 10).

Nothing here was observed: identifiers follow the acceptance fixtures, and the
timestamps are small made-up numbers. Header connections and correlation come
from scripts/replay_contract.py's derive(), never typed by hand. The first
trace is also written as viewer/recordings/synthetic_partial_fill_then_cancel.js,
so the viewer can open it from file:// (?demo=synthetic_partial_fill_then_cancel).

  python3 tests/fixtures/replay/make_synthetic.py           rewrite the files
  python3 tests/fixtures/replay/make_synthetic.py --check   exit 1 if any is stale
"""
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "..", "scripts"))
import replay_contract  # noqa: E402
from replay_package import js_wrapper  # noqa: E402

VIEWER_RECORDINGS = os.path.join(HERE, "..", "..", "..", "viewer", "recordings")
# Also bundled with the viewer (demo buttons).
BUNDLED = ["synthetic_partial_fill_then_cancel", "synthetic_gateway_hops", "synthetic_replace_and_rejects",
           "synthetic_md_gap_recovery"]

EPOCH = 1
FIRMS = [{"id": "client-1", "kind": "client", "route": 1, "clientId": 1, "name": "Firm A"},
         {"id": "client-2", "kind": "client", "route": 2, "clientId": 2, "name": "Firm B"}]
EXCHANGE = {"id": "exchange", "kind": "exchange", "name": "Exchange"}
CLOCK = {"id": "exchange-clock", "at": "exchange", "source": "synthetic (made-up values, no real clock)", "unit": "ns"}


def header(scenario, description, participants, observers, clocks=(CLOCK,), version=replay_contract.FORMAT_VERSION):
    return {"type": "header", "format": replay_contract.FORMAT, "formatVersion": version,
            "run": {"scenario": scenario, "origin": "synthetic", "description": "SYNTHETIC development fixture "
                    "for the replay contract (issue #64). Hand-written, not captured: " + description},
            "participants": participants, "clocks": list(clocks), "observers": observers, "connections": []}


def event(seq, time, **fields):
    route = {"from": fields.pop("source")} if "source" in fields else {"to": fields.pop("dest")}
    return dict({"seq": seq, "epoch": EPOCH, "timeNs": time}, **route, **fields)


def resting(side, price, order, client, client_order, leaves):
    return {"side": side, "priceTicks": price, "orderId": order, "clientId": client,
            "clientOrderId": client_order, "leavesQuantity": leaves}


def checkpoint(step, after, orders, source, **extra):
    return dict({"type": "checkpoint", "step": step, "afterSeq": after, "symbolId": 1, "resting": orders,
                 "source": source}, **extra)


def text(lines):
    return "".join(json.dumps(line, separators=(",", ":")) + "\n" for line in lines)


def finish(lines):
    """Fills in the derived header facts, then checks the whole trace."""
    facts = replay_contract.derive(text(lines))
    lines[0]["connections"] = facts["connections"]
    if facts["correlation"] is not None:
        lines[0]["correlation"] = facts["correlation"]
    out = text(lines)
    result = replay_contract.validate(out)
    if not result["ok"]:
        raise SystemExit(f"generated trace is invalid: {result['error']['message']}")
    return out


def partial_fill_then_cancel():
    """tests/fixtures/acceptance/partial_fill_then_cancel.txt, as the exchange tap would see it."""
    src = "synthetic: hand-written to match tests/fixtures/acceptance/partial_fill_then_cancel.txt; not observed"
    return finish([
        header("synthetic_partial_fill_then_cancel",
               "timestamps are made up, and the 2nd execution report shares its timeNs with the 1st on purpose.",
               FIRMS + [EXCHANGE], [{"id": "exchange-tap", "at": "exchange", "clock": "exchange-clock"}]),
        {"type": "status", "state": "open", "epoch": EPOCH},
        event(1, 1000, source=1, msg="NewOrder", clientId=1, clientOrderId=101, symbolId=1, side="Sell",
              priceTicks=100, quantity=10, resting=1),
        event(2, 1100, dest=1, msg="OrderAccepted", clientId=1, clientOrderId=101, orderId=1, symbolId=1, side="Sell",
              priceTicks=100, quantity=10),
        checkpoint(1, 2, [resting("Sell", 100, 1, 1, 101, 10)], src),
        event(3, 2000, source=2, msg="NewOrder", clientId=2, clientOrderId=201, symbolId=1, side="Buy",
              priceTicks=100, quantity=4, resting=1),
        event(4, 2100, dest=2, msg="OrderAccepted", clientId=2, clientOrderId=201, orderId=2, symbolId=1, side="Buy",
              priceTicks=100, quantity=4),
        event(5, 2200, dest=1, msg="OrderExecuted", clientId=1, clientOrderId=101, orderId=1, symbolId=1, side="Sell",
              tradeId=1, fillPriceTicks=100, fillQuantity=4, leavesQuantity=6, liquidity="Maker"),
        event(6, 2200, dest=2, msg="OrderExecuted", clientId=2, clientOrderId=201, orderId=2, symbolId=1, side="Buy",
              tradeId=1, fillPriceTicks=100, fillQuantity=4, leavesQuantity=0, liquidity="Taker"),
        checkpoint(2, 6, [resting("Sell", 100, 1, 1, 101, 6)], src),
        event(7, 3000, source=1, msg="CancelOrder", clientId=1, clientOrderId=102, origClientOrderId=101, symbolId=1,
              resting=0),
        event(8, 3100, dest=1, msg="OrderCancelled", clientId=1, cancelClientOrderId=102, origClientOrderId=101,
              orderId=1, symbolId=1, cancelledQuantity=6),
        checkpoint(3, 8, [], src),
        {"type": "status", "state": "closed", "epoch": EPOCH},
    ])


def replace_and_rejects():
    """Replaces (one keeps priority, one ends the order), rejects linked to an
    order and not, and an undecodable command. Exercises every correlation path."""
    src = "synthetic: hand-written; replace semantics follow tests/fixtures/acceptance/replace_priority_and_fills.txt"
    a = dict(clientId=1, symbolId=1)
    b = dict(clientId=2, symbolId=1)
    return finish([
        header("synthetic_replace_and_rejects", "made-up timestamps; replies follow the version 2 acceptance fixtures.",
               FIRMS + [EXCHANGE], [{"id": "exchange-tap", "at": "exchange", "clock": "exchange-clock"}]),
        {"type": "status", "state": "open", "epoch": EPOCH},
        event(1, 1000, source=1, msg="NewOrder", clientOrderId=101, side="Sell", priceTicks=100, quantity=10, resting=1, **a),
        event(2, 1100, dest=1, msg="OrderAccepted", clientOrderId=101, orderId=1, side="Sell", priceTicks=100, quantity=10, **a),
        checkpoint(1, 2, [resting("Sell", 100, 1, 1, 101, 10)], src),
        event(3, 2000, source=1, msg="ReplaceOrder", clientOrderId=102, origClientOrderId=101, priceTicks=100, quantity=5,
              resting=1, **a),
        event(4, 2100, dest=1, msg="OrderReplaced", replaceClientOrderId=102, origClientOrderId=101, orderId=1, side="Sell",
              priceTicks=100, quantity=5, leavesQuantity=5, priority="Retained", **a),
        checkpoint(2, 4, [resting("Sell", 100, 1, 1, 101, 5)], src),
        event(5, 3000, source=2, msg="NewOrder", clientId=2, clientOrderId=201, symbolId=9, side="Buy", priceTicks=100,
              quantity=1, resting=1),
        event(6, 3100, dest=2, msg="OrderRejected", clientId=2, clientOrderId=201, symbolId=9, requestType="NewOrder",
              rejectReason="UnknownSymbol"),
        event(7, 4000, source=2, msg="NewOrder", clientOrderId=202, side="Buy", priceTicks=100, quantity=3, resting=1, **b),
        event(8, 4100, dest=2, msg="OrderAccepted", clientOrderId=202, orderId=2, side="Buy", priceTicks=100, quantity=3, **b),
        event(9, 4200, dest=1, msg="OrderExecuted", clientOrderId=101, orderId=1, side="Sell", tradeId=1,
              fillPriceTicks=100, fillQuantity=3, leavesQuantity=2, liquidity="Maker", **a),
        event(10, 4300, dest=2, msg="OrderExecuted", clientOrderId=202, orderId=2, side="Buy", tradeId=1,
              fillPriceTicks=100, fillQuantity=3, leavesQuantity=0, liquidity="Taker", **b),
        checkpoint(3, 10, [resting("Sell", 100, 1, 1, 101, 2)], src),
        # A replace to the filled quantity ends the order (OrderReplaced, leaves 0).
        event(11, 5000, source=1, msg="ReplaceOrder", clientOrderId=103, origClientOrderId=101, priceTicks=100,
              quantity=3, resting=0, **a),
        event(12, 5100, dest=1, msg="OrderReplaced", replaceClientOrderId=103, origClientOrderId=101, orderId=1,
              side="Sell", priceTicks=100, quantity=3, leavesQuantity=0, priority="Lost", **a),
        checkpoint(4, 12, [], src),
        # Rejected: aimed at order 1 (linked to it), and at an unknown order (linked to none).
        event(13, 6000, source=1, msg="CancelOrder", clientOrderId=104, origClientOrderId=101, resting=0, **a),
        event(14, 6100, dest=1, msg="OrderRejected", clientOrderId=104, requestType="CancelOrder",
              rejectReason="OrderAlreadyDone", **a),
        event(15, 7000, source=2, msg="CancelOrder", clientOrderId=203, origClientOrderId=999, resting=0, **b),
        event(16, 7100, dest=2, msg="OrderRejected", clientOrderId=203, requestType="CancelOrder",
              rejectReason="UnknownOrder", **b),
        event(17, 8000, source=2, msg="InvalidCommand", resting=0),
        {"type": "status", "state": "closed", "epoch": EPOCH},
    ])


def gateway_hops():
    """How a trace with finer hops would look: observers at the gateway and at
    the matching engine, inside the exchange, on the exchange host's clock. Each
    message is observed twice, once per observer, with its own seq. No producer
    emits this yet; the exchange tap sees the exchange as one participant."""
    src = "synthetic: hand-written; the engine's book after the step"
    gateway = {"id": "gateway", "kind": "gateway", "name": "Gateway", "within": "exchange"}
    engine = {"id": "matching-engine", "kind": "matching-engine", "name": "Matching engine", "within": "exchange"}
    gw, me = "gateway-tap", "engine-tap"
    to_engine = {"from": "gateway", "to": "matching-engine"}
    to_gateway = {"from": "matching-engine", "to": "gateway"}
    sell = dict(clientId=1, clientOrderId=101, symbolId=1, side="Sell", priceTicks=100)
    buy = dict(clientId=2, clientOrderId=201, symbolId=1, side="Buy", priceTicks=100)
    maker = dict(msg="OrderExecuted", clientId=1, clientOrderId=101, orderId=1, symbolId=1, side="Sell", tradeId=1,
                 fillPriceTicks=100, fillQuantity=4, leavesQuantity=6, liquidity="Maker")
    taker = dict(msg="OrderExecuted", clientId=2, clientOrderId=201, orderId=2, symbolId=1, side="Buy", tradeId=1,
                 fillPriceTicks=100, fillQuantity=4, leavesQuantity=0, liquidity="Taker")
    return finish([
        header("synthetic_gateway_hops", "made-up timestamps; one clock domain (the exchange host) for both observers.",
               FIRMS + [EXCHANGE, gateway, engine],
               [{"id": gw, "at": "gateway", "clock": "exchange-clock"},
                {"id": me, "at": "matching-engine", "clock": "exchange-clock"}]),
        {"type": "status", "state": "open", "epoch": EPOCH},
        event(1, 1000, source=1, observer=gw, msg="NewOrder", quantity=10, **sell),
        event(1, 1010, source=1, observer=me, hop=to_engine, msg="NewOrder", quantity=10, resting=1, **sell),
        event(2, 1020, dest=1, observer=me, hop=to_gateway, msg="OrderAccepted", orderId=1, quantity=10, **sell),
        checkpoint(1, 2, [resting("Sell", 100, 1, 1, 101, 10)], src, observer=me),
        event(2, 1030, dest=1, observer=gw, msg="OrderAccepted", orderId=1, quantity=10, **sell),
        event(3, 2000, source=2, observer=gw, msg="NewOrder", quantity=4, **buy),
        event(3, 2010, source=2, observer=me, hop=to_engine, msg="NewOrder", quantity=4, resting=1, **buy),
        event(4, 2020, dest=2, observer=me, hop=to_gateway, msg="OrderAccepted", orderId=2, quantity=4, **buy),
        event(5, 2020, dest=1, observer=me, hop=to_gateway, **maker),
        event(6, 2020, dest=2, observer=me, hop=to_gateway, **taker),
        checkpoint(2, 6, [resting("Sell", 100, 1, 1, 101, 6)], src, observer=me),
        event(4, 2030, dest=2, observer=gw, msg="OrderAccepted", orderId=2, quantity=4, **buy),
        event(5, 2040, dest=1, observer=gw, **maker),
        event(6, 2040, dest=2, observer=gw, **taker),
        {"type": "status", "state": "closed", "epoch": EPOCH},
    ])


def md_gap_recovery():
    """Market-data recovery (#71, format version 2), shaped like the capture by
    md_recovery_capture: the subscriber synchronizes, misses seq 2 while away,
    sees seq 3 (a gap, stale), recovers from a snapshot at 2 plus the buffered
    seq 3, then applies seq 4. Two observers: the exchange's published book and
    the subscriber's tap, each on its own host's clock."""
    sub = {"id": "subscriber-1", "kind": "subscriber", "name": "Subscriber"}
    clocks = (CLOCK, {"id": "subscriber-clock", "at": "subscriber-1",
                      "source": "synthetic (made-up values, no real clock)", "unit": "ns"})
    observers = [{"id": "exchange-publisher", "at": "exchange", "clock": "exchange-clock"},
                 {"id": "subscriber-tap", "at": "subscriber-1", "clock": "subscriber-clock"}]
    hop = {"from": "exchange", "to": "subscriber-1"}
    ask5, bid99, bid98, ask3 = ({"side": "Sell", "priceTicks": 101, "quantity": 5}, {"side": "Buy", "priceTicks": 99, "quantity": 2},
                                {"side": "Buy", "priceTicks": 98, "quantity": 1}, {"side": "Sell", "priceTicks": 101, "quantity": 3})
    seq = [0]

    def md(time, msg, **fields):
        seq[0] += 1
        stream = "incremental" if msg == "LevelUpdate" else "snapshot"
        return dict({"seq": seq[0], "type": "md", "observer": "subscriber-tap", "hop": hop, "stream": stream, "msg": msg,
                     "sessionId": 71, "symbolId": 1}, **fields, timeNs=time)

    def update(time, sequence, side, price, quantity):
        return md(time, "LevelUpdate", sequence=sequence, updateIndex=0, updateCount=1, side=side, priceTicks=price, quantity=quantity)

    def book(state, sequence, levels, gaps, recoveries, failure=None):
        line = {"type": "book", "observer": "subscriber-tap", "afterSeq": seq[0], "state": state, "sequence": sequence, "levels": levels}
        if failure:
            line["failure"] = failure
        return dict(line, gaps=gaps, recoveries=recoveries)

    def published(time, sequence, levels):
        return {"type": "book", "observer": "exchange-publisher", "state": "published", "sequence": sequence, "levels": levels, "timeNs": time}

    def subscription(time, state):
        return {"type": "subscription", "observer": "subscriber-tap", "state": state, "timeNs": time}

    lines = [header("synthetic_md_gap_recovery", "made-up timestamps; the shape of md_recovery_capture's evidence "
                    "(issue #71).", [EXCHANGE, sub], observers, clocks, version=replay_contract.MD_FORMAT_VERSION),
             {"type": "status", "state": "open", "epoch": 71},
             subscription(1000, "joined"), published(1100, 0, [])]
    lines += [md(1200, "SnapshotBegin", snapshotId=1, sequence=0, levelCount=0), book("recovering", 0, [], 0, 0),
              md(1210, "SnapshotEnd", snapshotId=1, sequence=0, levelCount=0), book("synchronized", 0, [], 0, 1),
              published(2000, 1, [ask5]),
              update(2010, 1, "Sell", 101, 5), book("synchronized", 1, [ask5], 0, 1),
              subscription(3000, "left"), published(3100, 2, [bid99, ask5]), subscription(3500, "joined"),
              published(4000, 3, [bid99, bid98, ask5]),
              update(4010, 3, "Buy", 98, 1), book("stale", 1, [ask5], 1, 1, "sequence gap"),
              md(4100, "SnapshotBegin", snapshotId=2, sequence=2, levelCount=2),
              md(4110, "SnapshotLevel", snapshotId=2, levelIndex=0, side="Buy", priceTicks=99, quantity=2),
              md(4120, "SnapshotLevel", snapshotId=2, levelIndex=1, side="Sell", priceTicks=101, quantity=5),
              md(4130, "SnapshotEnd", snapshotId=2, sequence=2, levelCount=2),
              book("synchronized", 3, [bid99, bid98, ask5], 1, 2, "sequence gap"),
              published(5000, 4, [bid99, bid98, ask3]),
              update(5010, 4, "Sell", 101, 3), book("synchronized", 4, [bid99, bid98, ask3], 1, 2, "sequence gap"),
              {"type": "status", "state": "closed", "epoch": 71}]
    return finish(lines)


FIXTURES = {
    "synthetic_partial_fill_then_cancel.jsonl": partial_fill_then_cancel,
    "synthetic_replace_and_rejects.jsonl": replace_and_rejects,
    "synthetic_gateway_hops.jsonl": gateway_hops,
    "synthetic_md_gap_recovery.jsonl": md_gap_recovery,
}


def outputs():
    """{path: content} for every generated file."""
    files = {}
    for name, build in FIXTURES.items():
        files[os.path.join(HERE, name)] = build()
    for name in BUNDLED:
        bundled = files[os.path.join(HERE, name + ".jsonl")]
        files[os.path.normpath(os.path.join(VIEWER_RECORDINGS, name + ".js"))] = js_wrapper(name, bundled)
    return files


def main(argv):
    stale = []
    for path, content in outputs().items():
        name = os.path.relpath(path, os.path.join(HERE, "..", "..", ".."))
        if "--check" in argv:
            try:
                with open(path, encoding="utf-8") as file:
                    current = file.read()
            except OSError:
                current = None
            if current != content:
                stale.append(name)
        else:
            with open(path, "w", encoding="utf-8", newline="\n") as file:
                file.write(content)
            print(f"wrote {name}")
    if stale:
        print("stale (run tests/fixtures/replay/make_synthetic.py): " + ", ".join(stale), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
