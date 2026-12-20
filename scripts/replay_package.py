#!/usr/bin/env python3
"""Packages and verifies exchange replay recordings (issue #70, docs/operations/replay-demo.md).

Python standard library only. No exchange, network or cloud access is needed to
verify a recording: everything is checked against the acceptance fixture.

  package --fixture F --capture JSONL --exchange-log L --trader-log L --out OUT
          [--js OUT.js] [--source-root DIR] [--build DIR] [--command TEXT]
      Verifies a capture from event_tap_reader against the fixture and the
      exchange/trader logs, then writes the recording: a provenance header,
      the captured lines unchanged, and one book checkpoint per fixture step.
  verify RECORDING --fixture F [--js RECORDING.js]
      Re-verifies a recording offline, including the header's claims.
  compare A B
      Two recordings show the same run: equal records and checkpoints,
      ignoring capture times, process IDs and tap epochs.

A recording is a replay trace, format version 1 (docs/architecture/replay-format.md,
issue #64): every line satisfies the contract in scripts/replay_contract.py.
Besides the reader's record, gap and status lines (docs/operations/live-replay.md), it has:
  {"type":"header",...}   first line: run metadata (scenario, capture time,
      provenance, logs), participants, the exchange clock and tap observer, and
      the observed "connections" and order and trade "correlation", both
      computed from the records alone by the contract module; plus this
      packager's "notObserved" list and "verification" facts
  {"type":"checkpoint","step":k,"afterSeq":n,"symbolId":s,"resting":[...],"source":...,
   "provenance":{...}}
      the book after fixture step k, placed after that step's last reply.
      The resting orders are the fixture's book: lines, and local_exchange
      --fixture compared its live book with exactly those lines after the step's
      command (EXCHANGE BOOK OK). They are confirmed, not derived by the viewer.
      "provenance" names the fixture lines, the confirming log line and the
      command after which the exchange checked its book.
"""
import argparse
import datetime
import hashlib
import json
import os
import platform
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python3 -I
import replay_contract  # noqa: E402

CHECKPOINT_SOURCE = "fixture book lines confirmed by local_exchange --fixture (EXCHANGE BOOK OK)"
# Differ between runs of the same scenario: the writer epoch (on statuses and,
# from the reader since PR #75, on records and gaps) and the writer pid.
INTEGER_FIELDS = {
    "clientId", "clientOrderId", "origClientOrderId", "cancelClientOrderId", "replaceClientOrderId",
    "orderId", "symbolId", "priceTicks", "quantity", "tradeId", "fillPriceTicks", "fillQuantity",
    "leavesQuantity", "cancelledQuantity", "newPriceTicks", "newQuantity",
}


class Invalid(Exception):
    pass


def require(condition, message):
    if not condition:
        raise Invalid(message)


def parse_fixture(path):
    """{"name", "symbolId", "participants", "steps": [{"n", "cmd", "expects", "resting"}]}"""
    scenario, steps, names = None, [], {}
    with open(path, encoding="utf-8") as file:
        for line_number, raw in enumerate(file, 1):
            text = raw.strip()
            if text.startswith("#"):  # "Client 1 (A)" in the description names the firms
                for route, letter in re.findall(r"\bclient (\d+) \(([A-Z])\)", text, re.IGNORECASE):
                    names[int(route)] = "Firm " + letter
            if not text or text.startswith("#"):
                continue
            kind, _, rest = text.partition(":")
            fields = dict(item.split("=", 1) for item in rest.split())
            for reserved in ("ref", "pending"):
                fields.pop(reserved, None)
            if kind == "scenario":
                scenario = fields
            elif kind == "step":
                steps.append({"n": int(fields["n"]), "cmd": None, "expects": [], "resting": [],
                              "bookLine": None, "restingLines": []})
            elif kind == "cmd":
                steps[-1]["cmd"] = fields
            elif kind == "expect":
                steps[-1]["expects"].append(fields)
            elif kind == "book":
                steps[-1]["book"] = int(fields["resting"])
                steps[-1]["bookLine"] = line_number
            elif kind == "resting":
                steps[-1]["resting"].append({k: v if k == "side" else int(v) for k, v in fields.items()})
                steps[-1]["restingLines"].append(line_number)
    require(scenario is not None and steps, f"{path}: not an acceptance fixture")
    for step in steps:
        require(step["book"] == len(step["resting"]), f"fixture step {step['n']}: resting count")
    routes = sorted({int(s["cmd"]["from"]) for s in steps} | {int(e["to"]) for s in steps for e in s["expects"]})
    participants = [{"route": r, "clientId": r, "name": names.get(r, f"Client {r}")} for r in routes]
    return {"name": scenario["name"], "symbolId": int(scenario["symbolId"]), "steps": steps, "participants": participants}


def same_value(actual, expected):
    return str(actual) == expected


def check_record(record, fields, route, where):
    for key, value in fields.items():
        actual = record.get(route) if key in ("from", "to") else record.get(key)
        require(key not in ("from", "to") or key == route, f"{where}: fixture route {key}, expected {route}")
        require(same_value(actual, value), f"{where}: {key}={actual} expected {value}")
        if key in INTEGER_FIELDS:
            require(isinstance(actual, int), f"{where}: {key} is not an integer")


def split_lines(items):
    header = [item for item in items if item.get("type") == "header"]
    body = [item for item in items if item.get("type") != "header"]
    return header, body


def verify_body(fixture, body, with_checkpoints):
    """Checks one complete run against the fixture. Returns the verification facts."""
    statuses = [item for item in body if item.get("type") == "status"]
    gaps = [item for item in body if item.get("type") == "gap"]
    records = [item for item in body if "seq" in item and item.get("type") is None]
    checkpoints = [item for item in body if item.get("type") == "checkpoint"]
    unknown = [item for item in body if item.get("type") not in ("status", "gap", "checkpoint")
               and not (item.get("type") is None and "seq" in item)]
    require(not unknown, f"unknown line type {unknown[:1]}")
    require(not gaps, f"capture is incomplete: {len(gaps)} gap(s), {sum(g['missed'] for g in gaps)} records missed")
    require(len(statuses) == 2 and body[0] is statuses[0] and body[-1] is statuses[1],
            "expected exactly one run: an open status first and a final status last")
    require(statuses[0]["state"] == "open", f"first status is {statuses[0]['state']}, expected open")
    require(statuses[1]["state"] == "closed",
            f"run ends {statuses[1]['state']}, expected closed (exchange shut down cleanly)")
    require(statuses[1]["last"] == len(records), f"closed status last={statuses[1]['last']}, have {len(records)} records")
    require(statuses[0]["epoch"] == statuses[1]["epoch"], "open and closed statuses are from different exchange runs")
    # Readers since PR #75 also put the epoch on records and gaps (older captures don't).
    for item in body:
        if "epoch" in item:
            require(item["epoch"] == statuses[0]["epoch"], f"line {item} is from another exchange run")

    flat = []
    for step in fixture["steps"]:
        flat.append(("from", step["cmd"], step))
        flat.extend(("to", expect, None) for expect in step["expects"])
    require(len(records) == len(flat), f"{len(records)} records, fixture has {len(flat)}")
    for index, (record, (route, fields, step)) in enumerate(zip(records, flat)):
        where = f"seq {record.get('seq')} {record.get('msg')}"
        require(record["seq"] == index + 1, f"record {index + 1} has seq {record['seq']}")
        require(isinstance(record.get("timeNs"), int), f"{where}: timeNs is not an integer")
        other_route = "to" if route == "from" else "from"
        require(other_route not in record, f"{where}: unexpected route {other_route}")
        check_record(record, fields, route, where)
        if step is not None:
            require(record.get("resting") == step["book"], f"{where}: resting={record.get('resting')} expected {step['book']}")
    times = [record["timeNs"] for record in records]
    require(times == sorted(times), "capture timestamps go backwards")

    # Trades: both execution reports of each trade, with equal price and quantity.
    trades = {}
    for record in records:
        if record["msg"] == "OrderExecuted":
            trades.setdefault(record["tradeId"], []).append(record)
    trade_facts = []
    for trade_id, reports in sorted(trades.items()):
        require(len(reports) == 2, f"trade {trade_id}: {len(reports)} execution reports, expected 2")
        require(len({r["fillQuantity"] for r in reports}) == 1, f"trade {trade_id}: fill quantities differ")
        require(len({r["fillPriceTicks"] for r in reports}) == 1, f"trade {trade_id}: fill prices differ")
        require(sorted(r["liquidity"] for r in reports) == ["Maker", "Taker"], f"trade {trade_id}: not one maker and one taker")
        require(sorted(r["side"] for r in reports) == ["Buy", "Sell"], f"trade {trade_id}: not one buy and one sell")
        trade_facts.append({"tradeId": trade_id, "priceTicks": reports[0]["fillPriceTicks"],
                            "quantity": reports[0]["fillQuantity"]})

    levels = []
    if with_checkpoints:
        require(len(checkpoints) == len(fixture["steps"]), f"{len(checkpoints)} checkpoints, fixture has {len(fixture['steps'])} steps")
        position = {id(item): i for i, item in enumerate(body)}
        seq_index = {item["seq"]: position[id(item)] for item in records}
        for step, checkpoint in zip(fixture["steps"], checkpoints):
            where = f"checkpoint step {step['n']}"
            step_end = sum(1 + len(s["expects"]) for s in fixture["steps"] if s["n"] <= step["n"])
            require(checkpoint["step"] == step["n"], f"{where}: step={checkpoint['step']}")
            require(checkpoint["afterSeq"] == step_end,
                    f"{where}: afterSeq={checkpoint['afterSeq']}, step ends at seq {step_end}")
            require(position[id(checkpoint)] == seq_index[step_end] + 1, f"{where}: not placed right after seq {step_end}")
            require(checkpoint["symbolId"] == fixture["symbolId"], f"{where}: symbolId")
            require(checkpoint["resting"] == step["resting"], f"{where}: book differs from the fixture")
            require(checkpoint["source"] == CHECKPOINT_SOURCE, f"{where}: unexpected source")
        # Cross-check the confirmed book against the replies that changed it.
        for step, checkpoint in zip(fixture["steps"], checkpoints):
            step_records = [r for r in records if r["seq"] <= checkpoint["afterSeq"]]
            for order in checkpoint["resting"]:
                latest = [r for r in step_records if r.get("orderId") == order["orderId"] and "to" in r]
                require(latest, f"checkpoint step {step['n']}: order {order['orderId']} never acknowledged")
                last = latest[-1]
                leaves = last["quantity"] if last["msg"] == "OrderAccepted" else last.get("leavesQuantity")
                require(leaves == order["leavesQuantity"],
                        f"checkpoint step {step['n']}: order {order['orderId']} leaves {order['leavesQuantity']}, replies say {leaves}")
            # And every acknowledged order missing from the book was filled or cancelled.
            resting_ids = {order["orderId"] for order in checkpoint["resting"]}
            for order_id in {r["orderId"] for r in step_records if r["msg"] == "OrderAccepted"} - resting_ids:
                last = [r for r in step_records if r.get("orderId") == order_id and "to" in r][-1]
                done = last["msg"] == "OrderCancelled" or (last["msg"] == "OrderExecuted" and last["leavesQuantity"] == 0)
                require(done, f"checkpoint step {step['n']}: order {order_id} is open per replies but not in the book")
            sides = {}
            for order in checkpoint["resting"]:
                sides.setdefault(order["side"], {}).setdefault(order["priceTicks"], 0)
                sides[order["side"]][order["priceTicks"]] += order["leavesQuantity"]
            levels.append({side: [{"priceTicks": p, "quantity": q} for p, q in sorted(prices.items())]
                           for side, prices in sorted(sides.items())})
    else:
        require(not checkpoints, "capture already has checkpoints")

    commands = sum(1 for r in records if "from" in r)
    return {
        "result": "verified",
        "commands": commands,
        "replies": len(records) - commands,
        "replyCounts": {msg: sum(1 for r in records if "to" in r and r["msg"] == msg)
                        for msg in sorted({r["msg"] for r in records if "to" in r})},
        "trades": trade_facts,
        "bookAfterEachStep": levels,
        "gaps": 0,
        "writerEnd": statuses[1]["state"],
    }


NOT_OBSERVED = [
    "client send and receive times",
    "gateway and matching-engine hops inside the exchange",
    "network or IPC transit",
]


EXCHANGE = "exchange"
CLOCK = {"id": "exchange-realtime", "at": EXCHANGE, "unit": "ns",
         "source": "CLOCK_REALTIME on the exchange host, read when the tap records the event; for display only"}
# The v1 observer description is serialized verbatim in archived recordings.
OBSERVER = {"id": "exchange-tap", "at": EXCHANGE, "clock": CLOCK["id"],
            "description": "opt-in event tap (docs/live-replay.md): a command once the exchange has processed it, "
                           "a reply once the exchange has published it; seq is the exchange's processing order"}


def participants(fixture):
    clients = [{"id": f"client-{p['route']}", "kind": "client", "route": p["route"], "clientId": p["clientId"],
                "name": p["name"]} for p in fixture["participants"]]
    return clients + [{"id": EXCHANGE, "kind": "exchange", "name": "Exchange"}]


def contract_check(text, where):
    result = replay_contract.validate(text)
    if not result["ok"]:
        raise Invalid(f"{where} breaks the replay contract [{result['error']['code']}]: {result['error']['message']}")
    return result["items"]


def checkpoint_provenance(fixture_path, step, exchange_book, command_seq):
    return {"fixture": fixture_path, "bookLine": step["bookLine"], "restingLines": step["restingLines"],
            "confirmedBy": "local_exchange --fixture compared its live book with these lines",
            "checkedAfterCommandSeq": command_seq, "evidence": exchange_book}


def load_jsonl(path):
    items = []
    with open(path, encoding="utf-8") as file:
        for number, text in enumerate(file, 1):
            if text.strip():
                try:
                    item = json.loads(text)
                except json.JSONDecodeError as error:
                    raise Invalid(f"{path}:{number}: not JSON ({error.msg})")
                require(isinstance(item, dict), f"{path}:{number}: not a JSON object")
                items.append(item)
    return items


def sha256(path):
    with open(path, "rb") as file:
        return hashlib.sha256(file.read()).hexdigest()


def log_line(path, pattern):
    with open(path, encoding="utf-8", errors="replace") as file:
        found = [line.rstrip("\n") for line in file if re.fullmatch(pattern, line.rstrip("\n"))]
    require(len(found) == 1, f"{path}: expected one line matching {pattern!r}, found {len(found)}")
    return found[0]


def git(root, *args):
    try:
        return subprocess.run(["git", "-C", root, *args], check=True, capture_output=True, text=True).stdout
    except (OSError, subprocess.CalledProcessError):
        return None


def provenance(args):
    root = os.path.realpath(args.source_root)
    commit = git(root, "rev-parse", "HEAD")
    status = git(root, "status", "--porcelain", "--untracked-files=all")
    source = {"commit": commit.strip() if commit else None,
              "changedPaths": sorted(line[3:] for line in status.splitlines()) if status is not None else None}
    if commit is None:
        source["note"] = "not a git checkout; commit unknown"
    build = {"directory": os.path.basename(os.path.realpath(args.build))} if args.build else {}
    cache = os.path.join(args.build, "CMakeCache.txt") if args.build else None
    if cache and os.path.exists(cache):
        with open(cache, encoding="utf-8", errors="replace") as file:
            for line in file:
                for key, name in (("CMAKE_BUILD_TYPE", "buildType"), ("CMAKE_CXX_COMPILER", "compiler")):
                    if line.startswith(key + ":"):
                        build[name] = line.split("=", 1)[1].strip()
        if build.get("compiler"):
            version = subprocess.run([build["compiler"], "--version"], capture_output=True, text=True).stdout
            build["compilerVersion"] = version.splitlines()[0] if version else None
    host = {"system": platform.system(), "release": platform.release(), "machine": platform.machine()}
    try:
        with open("/etc/os-release", encoding="utf-8") as file:
            pretty = [line.split("=", 1)[1].strip().strip('"') for line in file if line.startswith("PRETTY_NAME=")]
            if pretty:
                host["os"] = pretty[0]
    except OSError:
        pass
    return {"source": source, "build": build, "host": host}


def package(args):
    fixture = parse_fixture(args.fixture)
    items = load_jsonl(args.capture)
    header, body = split_lines(items)
    require(not header, "capture already has a header")
    facts = verify_body(fixture, body, with_checkpoints=False)
    logs = {
        "exchangeStop": log_line(args.exchange_log, r"EXCHANGE STOP commands=\d+ events=\d+ resting=0"),
        "exchangeBook": log_line(args.exchange_log, rf"EXCHANGE BOOK OK steps={len(fixture['steps'])}"),
        "exchangeTap": log_line(args.exchange_log, r"EXCHANGE EVENT TAP path=\S+ capacity=\d+"),
        "trader": log_line(args.trader_log, r"TRADER OK commands=\d+ events=\d+"),
    }
    stop = f"EXCHANGE STOP commands={facts['commands']} events={facts['replies']} resting=0"
    require(logs["exchangeStop"] == stop, f"exchange log says {logs['exchangeStop']!r}, capture says {stop!r}")
    trader = f"TRADER OK commands={facts['commands']} events={facts['replies']}"
    require(logs["trader"] == trader, f"trader log says {logs['trader']!r}, capture says {trader!r}")

    # Checkpoint k goes right after step k's last reply.
    fixture_path = os.path.relpath(os.path.realpath(args.fixture), os.path.realpath(args.source_root))
    out, steps = [], iter(fixture["steps"])
    step = next(steps, None)
    step_end = 1 + len(step["expects"])
    for item in body:
        out.append(item)
        if item.get("seq") == step_end and step is not None:
            command_seq = step_end - len(step["expects"])
            out.append({"type": "checkpoint", "step": step["n"], "afterSeq": step_end,
                        "symbolId": fixture["symbolId"], "resting": step["resting"], "source": CHECKPOINT_SOURCE,
                        "provenance": checkpoint_provenance(fixture_path, step, logs["exchangeBook"], command_seq)})
            step = next(steps, None)
            if step is not None:
                step_end += 1 + len(step["expects"])
    facts = verify_body(fixture, out, with_checkpoints=True)
    run = {"scenario": fixture["name"], "origin": "captured",
           "capturedAt": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
           "fixture": {"path": fixture_path, "sha256": sha256(args.fixture)},
           "provenance": provenance(args), "logs": logs}
    if args.command:
        run["capturedWith"] = args.command
    record = {
        "type": "header",
        "format": replay_contract.FORMAT,
        "formatVersion": replay_contract.FORMAT_VERSION,
        "run": run,
        "participants": participants(fixture),
        "clocks": [CLOCK],
        "observers": [OBSERVER],
        "connections": [],
        "notObserved": NOT_OBSERVED,
        "verification": facts,
    }
    # Observed connections and correlation: derived from the records by the
    # contract module, exactly as every reader re-derives them.
    derived = replay_contract.derive(lines_text([record] + out))
    record["connections"] = derived["connections"]
    record["correlation"] = derived["correlation"]
    text = lines_text([record] + out)
    contract_check(text, "the packaged recording")
    write(args.out, text)
    if args.js:
        write(args.js, js_wrapper(fixture["name"], text))
    print(f"REPLAY PACKAGED {args.out} commands={facts['commands']} replies={facts['replies']} "
          f"trades={len(facts['trades'])} checkpoints={len(fixture['steps'])} "
          f"connections={len(record['connections'])} orders={len(record['correlation']['orders'])}")


def lines_text(items):
    return "".join(json.dumps(item, separators=(",", ":")) + "\n" for item in items)


def js_wrapper(name, text):
    """The same recording as a script, so the viewer can load it from file:// (no fetch)."""
    return ("// Generated by scripts/replay_package.py from " + name + ".jsonl; do not edit.\n"
            "(window.HFT_RECORDINGS = window.HFT_RECORDINGS || {})[" + json.dumps(name) + "] = "
            + json.dumps(text) + ";\n")


def write(path, text):
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    temporary = path + ".tmp"
    with open(temporary, "w", encoding="utf-8", newline="\n") as file:
        file.write(text)
    os.replace(temporary, path)


def verify(args):
    fixture = parse_fixture(args.fixture)
    with open(args.recording, encoding="utf-8") as file:
        text = file.read()
    # The contract first: format version, field types and ranges, sequence,
    # checkpoint placement, and that the header's connections and correlation
    # are exactly what the records show, nothing added and nothing missing.
    items = contract_check(text, args.recording)
    header, body = split_lines(items)
    header = header[0]
    run = header["run"]
    require(run["origin"] == "captured", f"recording origin is {run['origin']}, expected captured")
    require(run["scenario"] == fixture["name"], f"recording is {run['scenario']}, fixture is {fixture['name']}")
    require(run["fixture"]["sha256"] == sha256(args.fixture), "fixture changed since the recording was verified")
    require(header["participants"] == participants(fixture), "participants differ from the fixture")
    require(header["clocks"] == [CLOCK] and header["observers"] == [OBSERVER], "clock or observer differs from the exchange tap")
    require(header.get("notObserved") == NOT_OBSERVED, "header notObserved list changed")
    require("correlation" in header, "header has no correlation")
    facts = verify_body(fixture, body, with_checkpoints=True)
    require(header.get("verification") == facts, "header verification claims differ from the recording")
    logs = run["logs"]
    expected_logs = {
        "exchangeStop": f"EXCHANGE STOP commands={facts['commands']} events={facts['replies']} resting=0",
        "exchangeBook": f"EXCHANGE BOOK OK steps={len(fixture['steps'])}",
        "trader": f"TRADER OK commands={facts['commands']} events={facts['replies']}",
    }
    for name, expected in expected_logs.items():
        require(logs.get(name) == expected, f"header log {name} differs from the verified run")
    require(re.fullmatch(r"EXCHANGE EVENT TAP path=\S+ capacity=\d+", logs.get("exchangeTap", "")),
            "header log exchangeTap missing")
    links = header["correlation"]
    expects = [e for step in fixture["steps"] for e in step["expects"]]
    accepted = sorted((int(e["orderId"]), int(e["clientId"]), int(e["clientOrderId"]))
                      for e in expects if e["msg"] == "OrderAccepted")
    require([(o["orderId"], o["clientId"], o["clientOrderId"]) for o in links["orders"]] == accepted,
            "correlated orders differ from the fixture's OrderAccepted identifiers")
    fills = {}
    for e in expects:
        if e["msg"] == "OrderExecuted":
            fills.setdefault(int(e["tradeId"]), {})[e["liquidity"].lower()] = (int(e["clientId"]), int(e["orderId"]))
    require({t["tradeId"]: {role: (t[role]["clientId"], t[role]["orderId"]) for role in ("maker", "taker") if role in t}
             for t in links["trades"]} == fills, "correlated trades differ from the fixture's execution reports")
    checkpoints = [item for item in body if item.get("type") == "checkpoint"]
    for step, checkpoint in zip(fixture["steps"], checkpoints):
        command_seq = checkpoint["afterSeq"] - len(step["expects"])
        require(checkpoint.get("provenance") == checkpoint_provenance(run["fixture"]["path"], step,
                                                                     run["logs"]["exchangeBook"], command_seq),
                f"checkpoint step {step['n']}: provenance differs from the fixture and exchange log")
    if args.js:
        with open(args.js, encoding="utf-8") as file:
            script = file.read()
        require(script == js_wrapper(fixture["name"], text), f"{args.js} is not generated from {args.recording}")
    trades = ", ".join(f"trade {t['tradeId']} {t['quantity']}@{t['priceTicks']}" for t in facts["trades"])
    books = " -> ".join(",".join(f"{side} {l['quantity']}@{l['priceTicks']}" for side, ls in b.items() for l in ls) or "empty"
                        for b in facts["bookAfterEachStep"])
    hops = ", ".join(f"{c['from']}->{c['to']} {c['count']}" for c in header["connections"])
    print(f"REPLAY VERIFIED {run['scenario']} commands={facts['commands']} replies={facts['replies']} "
          f"{trades}; book {books}; connections {hops}")


def comparable(path):
    header, body = split_lines(load_jsonl(path))
    out = []
    for item in body:
        item = dict(item)
        item.pop("timeNs", None)
        item.pop("epoch", None)
        if item.get("type") == "status":
            item.pop("pid", None)
        out.append(item)
    return out


def compare(args):
    a, b = comparable(args.a), comparable(args.b)
    require(len(a) == len(b), f"{len(a)} lines vs {len(b)}")
    for number, (x, y) in enumerate(zip(a, b), 1):
        require(x == y, f"line {number} differs: {x} vs {y}")
    print(f"REPLAY SAME lines={len(a)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("package")
    p.add_argument("--fixture", required=True)
    p.add_argument("--capture", required=True)
    p.add_argument("--exchange-log", required=True)
    p.add_argument("--trader-log", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--js")
    p.add_argument("--source-root", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
    p.add_argument("--build")
    p.add_argument("--command", default=None, help="the command that produced the capture, for provenance")
    p.set_defaults(run=package)
    p = sub.add_parser("verify")
    p.add_argument("recording")
    p.add_argument("--fixture", required=True)
    p.add_argument("--js")
    p.set_defaults(run=verify)
    p = sub.add_parser("compare")
    p.add_argument("a")
    p.add_argument("b")
    p.set_defaults(run=compare)
    args = parser.parse_args()
    try:
        args.run(args)
    except (Invalid, KeyError, OSError, StopIteration, replay_contract.ContractError) as error:
        print(f"REPLAY INVALID: {error}", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
