#!/usr/bin/env python3
"""Exchange replay trace contract, format version 1 (issue #64, docs/architecture/replay-format.md).

The Python twin of viewer/replay_contract.js, for producers. Python standard
library only. Both validators check in the same order and return the same
error code and line for every case in tests/fixtures/replay/conformance.json.

  python3 scripts/replay_contract.py TRACE [--no-header]
      Prints REPLAY CONTRACT OK, or REPLAY CONTRACT INVALID with the first
      problem, and exits 1.

As a module:
  validate(text, require_header=True) -> {"ok": True, "header", "items", "runs", "events"}
                                       | {"ok": False, "error": {"code", "line", "message"}}
  derive(text) -> {"connections": [...], "correlation": {...} or None}
      The header facts a producer must write, computed from a trace whose
      header has "connections": [] and no "correlation". correlation is None
      unless the trace has exactly one run and one observer.
"""
import json
import re
import sys

FORMAT = "hft-exchange-replay"
FORMAT_VERSION = 1  # exchange traces: what producers of order flow write
MD_FORMAT_VERSION = 2  # adds market-data lines (section 11); a reader accepts both
SUPPORTED_VERSIONS = (FORMAT_VERSION, MD_FORMAT_VERSION)
MAX_SAFE = 2**53 - 1  # identifiers, prices and quantities: exact in every JSON reader
MAX_U64 = 2**64 - 1  # epoch and timeNs
ID32_MAX = 4294967294

ENUMS = {
    "Side": ["Buy", "Sell"],
    "RequestType": ["NewOrder", "CancelOrder", "ReplaceOrder"],
    "RejectReason": ["MalformedMessage", "UnsupportedVersion", "UnknownClient", "UnknownSymbol", "InvalidSide",
                     "InvalidPrice", "InvalidQuantity", "DuplicateClientOrderId", "UnknownOrder", "OrderAlreadyDone",
                     "Throttled", "InternalError"],
    "Liquidity": ["Maker", "Taker"],
    "QueuePriority": ["Retained", "Lost"],
}
# (field, type, optional). Types: id32, id64, price, qty, qty0, or an ENUMS name.
COMMANDS = {
    "NewOrder": [("clientId", "id32"), ("clientOrderId", "id64"), ("symbolId", "id32"), ("side", "Side"),
                 ("priceTicks", "price"), ("quantity", "qty")],
    "CancelOrder": [("clientId", "id32"), ("clientOrderId", "id64"), ("origClientOrderId", "id64"), ("symbolId", "id32")],
    "ReplaceOrder": [("clientId", "id32"), ("clientOrderId", "id64"), ("origClientOrderId", "id64"), ("symbolId", "id32"),
                     ("priceTicks", "price"), ("quantity", "qty")],
    "InvalidCommand": [],
}
REPLIES = {
    "OrderAccepted": [("clientId", "id32"), ("clientOrderId", "id64"), ("orderId", "id64"), ("symbolId", "id32"),
                      ("side", "Side"), ("priceTicks", "price"), ("quantity", "qty")],
    "OrderRejected": [("clientId", "id32"), ("clientOrderId", "id64"), ("symbolId", "id32", True),
                      ("requestType", "RequestType"), ("rejectReason", "RejectReason")],
    "OrderCancelled": [("clientId", "id32"), ("cancelClientOrderId", "id64"), ("origClientOrderId", "id64"),
                       ("orderId", "id64"), ("symbolId", "id32"), ("cancelledQuantity", "qty")],
    "OrderExecuted": [("clientId", "id32"), ("clientOrderId", "id64"), ("orderId", "id64"), ("symbolId", "id32"),
                      ("side", "Side"), ("tradeId", "id64"), ("fillPriceTicks", "price"), ("fillQuantity", "qty"),
                      ("leavesQuantity", "qty0"), ("liquidity", "Liquidity")],
    "OrderReplaced": [("clientId", "id32"), ("replaceClientOrderId", "id64"), ("origClientOrderId", "id64"),
                      ("orderId", "id64"), ("symbolId", "id32"), ("side", "Side"), ("priceTicks", "price"),
                      ("quantity", "qty"), ("leavesQuantity", "qty0"), ("priority", "QueuePriority")],
}
RANGES = {"id32": (1, ID32_MAX), "id64": (1, MAX_SAFE), "price": (1, MAX_SAFE), "qty": (1, MAX_SAFE),
          "qty0": (0, MAX_SAFE), "u64": (0, MAX_U64)}
PARTICIPANT_KINDS = ["client", "exchange", "gateway", "matching-engine", "subscriber"]
V2_KINDS = ["subscriber"]
# Version 2: market-data frames (schemas/market_data.xml) as a subscriber received them.
MD_MESSAGES = {
    "LevelUpdate": ("incremental", [("sessionId", "id64"), ("symbolId", "id32"), ("sequence", "id64"),
                                    ("updateIndex", "qty0"), ("updateCount", "qty"), ("side", "Side"),
                                    ("priceTicks", "price"), ("quantity", "qty0")]),
    "SnapshotBegin": ("snapshot", [("sessionId", "id64"), ("symbolId", "id32"), ("snapshotId", "id64"),
                                   ("sequence", "qty0"), ("levelCount", "qty0")]),
    "SnapshotLevel": ("snapshot", [("sessionId", "id64"), ("symbolId", "id32"), ("snapshotId", "id64"),
                                   ("levelIndex", "qty0"), ("side", "Side"), ("priceTicks", "price"), ("quantity", "qty")]),
    "SnapshotEnd": ("snapshot", [("sessionId", "id64"), ("symbolId", "id32"), ("snapshotId", "id64"),
                                 ("sequence", "qty0"), ("levelCount", "qty0")]),
}
BOOK_STATES = ["published", "synchronized", "stale", "recovering"]
SUBSCRIPTION_STATES = ["joined", "left"]
V2_LINE_TYPES = ["md", "book", "subscription"]
RUN_ORIGINS = ["captured", "synthetic"]
STATUS_STATES = ["open", "closed", "exited", "replaced", "waiting", "relay-input-ended"]
ID_PATTERN = re.compile(r"[A-Za-z0-9][A-Za-z0-9:._-]*")
UTC_PATTERN = re.compile(r"[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z")
RESTING_FIELDS = [("side", "Side"), ("priceTicks", "price"), ("orderId", "id64"), ("clientId", "id32"),
                  ("clientOrderId", "id64"), ("leavesQuantity", "qty")]


class ContractError(Exception):
    def __init__(self, code, line, message):
        super().__init__(f"line {line}: {message} [{code}]")
        self.code, self.line, self.detail = code, line, message


def fail(code, line, message):
    raise ContractError(code, line, message)


MISSING = object()


def show(value):
    return "nothing" if value is MISSING else json.dumps(value)


def is_object(value):
    return isinstance(value, dict)


def is_integer(value):
    return type(value) is int  # not bool, not float


def integer(value, kind, line, where):
    lo, hi = RANGES[kind]
    if not is_integer(value):
        fail("wrong-type", line, f"{where} must be an integer, got {show(value)}")
    if value < lo or value > hi:
        fail("out-of-range", line, f"{where} must be from {lo} to {hi}, got {value}")


def field(item, name, kind, line, where, optional=False):
    value = item.get(name, MISSING)
    if value is MISSING:
        if optional:
            return
        fail("missing-field", line, f"{where} is missing {name}")
    if kind in ENUMS:
        if not isinstance(value, str):
            fail("wrong-type", line, f"{where}.{name} must be a string")
        if value not in ENUMS[kind]:
            fail("unknown-value", line, f"{where}.{name} {show(value)} is not one of {', '.join(ENUMS[kind])}")
    elif kind == "string":
        if not isinstance(value, str) or value == "":
            fail("wrong-type", line, f"{where}.{name} must be a non-empty string")
    elif kind == "array":
        if not isinstance(value, list):
            fail("wrong-type", line, f"{where}.{name} must be an array")
    elif kind == "object":
        if not is_object(value):
            fail("wrong-type", line, f"{where}.{name} must be an object")
    else:
        integer(value, kind, line, f"{where}.{name}")


def one_of(value, allowed, line, where):
    if value is MISSING or value not in allowed or not isinstance(value, str):
        fail("unknown-value", line, f"{where} {show(value)} is not one of {', '.join(allowed)}")


def unique_ids(entries, line, where):
    ids = {}
    for i, entry in enumerate(entries):
        at = f"{where}[{i}]"
        if not is_object(entry):
            fail("wrong-type", line, f"{at} must be an object")
        field(entry, "id", "string", line, at)
        if not ID_PATTERN.fullmatch(entry["id"]):
            fail("unknown-value", line, f"{at}.id {show(entry['id'])} has characters outside A-Z a-z 0-9 : . _ -")
        if entry["id"] in ids:
            fail("duplicate-id", line, f"{where} has two entries with id {show(entry['id'])}")
        ids[entry["id"]] = entry
    return ids


def reference(ids, value, line, where):
    if value is MISSING:
        fail("missing-field", line, f"{where} is missing")
    if not isinstance(value, str):
        fail("wrong-type", line, f"{where} must be a string id")
    if value not in ids:
        fail("unknown-reference", line, f"{where} {show(value)} is not declared in the header")
    return ids[value]


# ---- Header -----------------------------------------------------------------

def check_header(h, line):
    if h.get("format", MISSING) != FORMAT:
        fail("unsupported-format", line, f"format is {show(h.get('format', MISSING))}, expected {show(FORMAT)}")
    version = h.get("formatVersion", MISSING)
    if not is_integer(version):
        fail("wrong-type", line, "formatVersion must be an integer")
    if version not in SUPPORTED_VERSIONS:
        fail("unsupported-version", line, f"formatVersion {version} is not supported; this reader supports "
                                          f"{' and '.join(map(str, SUPPORTED_VERSIONS))}")
    field(h, "run", "object", line, "header")
    run = h["run"]
    field(run, "scenario", "string", line, "run")
    field(run, "origin", "string", line, "run")
    one_of(run["origin"], RUN_ORIGINS, line, "run.origin")
    captured = run.get("capturedAt", MISSING)
    if captured is not MISSING and (not isinstance(captured, str) or not UTC_PATTERN.fullmatch(captured)):
        fail("wrong-type", line, "run.capturedAt must be a UTC time like 2026-01-31T12:00:00Z")

    field(h, "participants", "array", line, "header")
    if not h["participants"]:
        fail("missing-field", line, "participants is empty")
    participants = unique_ids(h["participants"], line, "participants")
    routes = {}
    exchanges = 0
    for i, p in enumerate(h["participants"]):
        at = f"participants[{i}]"
        field(p, "kind", "string", line, at)
        one_of(p["kind"], PARTICIPANT_KINDS, line, f"{at}.kind")
        if p["kind"] in V2_KINDS and version < MD_FORMAT_VERSION:
            fail("unknown-value", line, f"{at}.kind {show(p['kind'])} needs formatVersion {MD_FORMAT_VERSION}")
        field(p, "name", "string", line, at)
        if p["kind"] == "exchange":
            exchanges += 1
        if p["kind"] == "client":
            field(p, "route", "id32", line, at)
            field(p, "clientId", "id32", line, at)
            if p["route"] in routes:
                fail("duplicate-id", line, f"two clients use route {p['route']}")
            routes[p["route"]] = p
        if "within" in p:
            if p["kind"] not in ("gateway", "matching-engine"):
                fail("header-rule", line, f"{at}: only a gateway or matching engine can be within another participant")
            if reference(participants, p["within"], line, f"{at}.within")["kind"] != "exchange":
                fail("header-rule", line, f"{at}.within must name the exchange")
    if exchanges != 1:
        fail("header-rule", line, f"participants must include exactly one exchange, found {exchanges}")

    field(h, "clocks", "array", line, "header")
    if not h["clocks"]:
        fail("missing-field", line, "clocks is empty")
    clocks = unique_ids(h["clocks"], line, "clocks")
    for i, c in enumerate(h["clocks"]):
        at = f"clocks[{i}]"
        reference(participants, c.get("at", MISSING), line, f"{at}.at")
        field(c, "source", "string", line, at)
        one_of(c.get("unit", MISSING), ["ns"], line, f"{at}.unit")

    field(h, "observers", "array", line, "header")
    if not h["observers"]:
        fail("missing-field", line, "observers is empty")
    observers = unique_ids(h["observers"], line, "observers")
    for i, o in enumerate(h["observers"]):
        at = f"observers[{i}]"
        place = reference(participants, o.get("at", MISSING), line, f"{at}.at")
        clock = reference(clocks, o.get("clock", MISSING), line, f"{at}.clock")
        if clock["at"] != o["at"] and clock["at"] != place.get("within"):
            fail("header-rule", line, f"{at}: clock {o['clock']} is on {clock['at']}, not on the observer's host {o['at']}")

    field(h, "connections", "array", line, "header")
    for i, c in enumerate(h["connections"]):
        if not is_object(c):
            fail("wrong-type", line, f"connections[{i}] must be an object")
    if "correlation" in h:
        field(h, "correlation", "object", line, "header")
    return {"participants": participants, "routes": routes, "clocks": clocks, "observers": observers, "version": version}


# ---- Body lines -------------------------------------------------------------

def check_event(item, line, context):
    """Checks one event line. Returns (observer id, hop) -- ("", None) without a header."""
    integer(item.get("seq", MISSING), "id64", line, "seq")
    if not isinstance(item.get("msg"), str):
        fail("missing-field", line, "event is missing msg")
    msg = item["msg"]
    command, reply = COMMANDS.get(msg), REPLIES.get(msg)
    if command is None and reply is None:
        fail("unknown-message", line, f"msg {show(msg)} is not a known message")
    has_from, has_to = "from" in item, "to" in item
    if has_from == has_to:
        fail("direction", line, f"{msg} must have exactly one of from (a command) or to (a reply)")
    if command is not None and not has_from:
        fail("direction", line, f"{msg} is a command, so it needs from, not to")
    if reply is not None and not has_to:
        fail("direction", line, f"{msg} is a reply, so it needs to, not from")
    route = item["from"] if has_from else item["to"]
    integer(route, "id32", line, f"{msg}.{'from' if has_from else 'to'}")
    for spec in command if command is not None else reply:
        field(item, spec[0], spec[1], line, msg, len(spec) > 2)
    if "epoch" in item:
        integer(item["epoch"], "u64", line, f"{msg}.epoch")
    if "timeNs" in item:
        integer(item["timeNs"], "u64", line, f"{msg}.timeNs")
    if "resting" in item:
        if command is None:
            fail("direction", line, f"{msg}.resting is recorded only on commands")
        integer(item["resting"], "qty0", line, f"{msg}.resting")
    header = context["header"]
    if header is None:
        return "", None
    client = header["routes"].get(route)
    if client is None:
        fail("unknown-reference", line, f"{msg} route {route} is not a client in the header")
    if "clientId" in item and item["clientId"] != client["clientId"]:
        fail("correlation", line, f"{msg}.clientId {item['clientId']} is not route {route}'s client {client['clientId']}")
    observer = observer_of(item, line, context, msg)
    hop = {"from": client["id"], "to": observer["at"]} if has_from else {"from": observer["at"], "to": client["id"]}
    if "hop" in item:
        if not is_object(item["hop"]):
            fail("wrong-type", line, f"{msg}.hop must be an object")
        reference(header["participants"], item["hop"].get("from", MISSING), line, f"{msg}.hop.from")
        reference(header["participants"], item["hop"].get("to", MISSING), line, f"{msg}.hop.to")
        if item["hop"]["from"] == item["hop"]["to"]:
            fail("header-rule", line, f"{msg}.hop goes from {item['hop']['from']} to itself")
        hop = {"from": item["hop"]["from"], "to": item["hop"]["to"]}
    # An observer records what arrives at or leaves its own participant.
    if has_from and hop["to"] != observer["at"]:
        fail("direction", line, f"{msg} is a command observed at {observer['at']}, so its hop must arrive there")
    if has_to and hop["from"] != observer["at"]:
        fail("direction", line, f"{msg} is a reply observed at {observer['at']}, so its hop must leave there")
    return observer["id"], hop


def check_md(item, line, context):
    """Checks one market-data frame line (version 2). Returns (observer id, hop, observedAs)."""
    integer(item.get("seq", MISSING), "id64", line, "md.seq")
    msg = item.get("msg", MISSING)
    if not isinstance(msg, str):
        fail("missing-field", line, "md is missing msg")
    if msg not in MD_MESSAGES:
        fail("unknown-message", line, f"md msg {show(msg)} is not a market-data message")
    stream, specs = MD_MESSAGES[msg]
    field(item, "stream", "string", line, msg)
    if item["stream"] != stream:
        fail("unknown-value", line, f"{msg}.stream must be {show(stream)}")
    for name, kind in specs:
        field(item, name, kind, line, msg)
    if msg == "LevelUpdate" and item["updateIndex"] >= item["updateCount"]:
        fail("out-of-range", line, "LevelUpdate.updateIndex must be below updateCount")
    for key in ("epoch", "timeNs"):
        if key in item:
            integer(item[key], "u64", line, f"{msg}.{key}")
    header = context["header"]
    field(item, "hop", "object", line, msg)
    source = reference(header["participants"], item["hop"].get("from", MISSING), line, f"{msg}.hop.from")
    target = reference(header["participants"], item["hop"].get("to", MISSING), line, f"{msg}.hop.to")
    if source["kind"] != "exchange" or target["kind"] != "subscriber":
        fail("direction", line, f"{msg}.hop must go from the exchange to a subscriber")
    observer = observer_of(item, line, context, msg)
    if observer["at"] not in (source["id"], target["id"]):
        fail("direction", line, f"{msg} is observed at {observer['at']}, which is neither end of its hop")
    hop = {"from": source["id"], "to": target["id"]}
    return observer["id"], hop, "received" if observer["at"] == target["id"] else "sent"


def check_levels(levels, line, where):
    """An aggregate book: bids best (highest) first, then asks best (lowest) first, uncrossed."""
    best_bid = None
    previous = None
    for i, level in enumerate(levels):
        at = f"{where}.levels[{i}]"
        if not is_object(level):
            fail("wrong-type", line, f"{at} must be an object")
        field(level, "side", "Side", line, at)
        field(level, "priceTicks", "price", line, at)
        field(level, "quantity", "qty", line, at)
        if previous is not None:
            if previous["side"] == "Sell" and level["side"] == "Buy":
                fail("book", line, f"{where}: bids come before asks")
            if previous["side"] == level["side"]:
                better = level["priceTicks"] < previous["priceTicks"] if level["side"] == "Buy" \
                    else level["priceTicks"] > previous["priceTicks"]
                if not better:
                    fail("book", line, f"{where}: {level['side']} levels must be best price first, each price once")
        if level["side"] == "Buy":
            best_bid = level["priceTicks"] if best_bid is None else best_bid
        elif best_bid is not None and previous["side"] == "Buy" and level["priceTicks"] <= best_bid:
            fail("book", line, f"{where}: the book is crossed ({best_bid} bid, {level['priceTicks']} ask)")
        previous = level


def check_book(item, line, context, previous_md):
    """A book as an observer held it (version 2)."""
    observer = observer_of(item, line, context, "book")
    place = context["header"]["participants"][observer["at"]]
    field(item, "state", "string", line, "book")
    one_of(item["state"], BOOK_STATES, line, "book.state")
    if (item["state"] == "published") != (place["kind"] == "exchange"):
        fail("book", line, "a published book is recorded at the exchange; a subscriber's is synchronized, "
                           "stale or recovering")
    if place["kind"] not in ("exchange", "subscriber"):
        fail("book", line, f"book observer {observer['id']} is at a {place['kind']}")
    field(item, "sequence", "qty0", line, "book")
    field(item, "levels", "array", line, "book")
    check_levels(item["levels"], line, "book")
    if item["state"] == "recovering" and item["levels"]:
        fail("book", line, "a recovering subscriber has no book yet; with an older book it is stale")
    for key in ("gaps", "recoveries", "timeNs"):
        if key in item:
            integer(item[key], "u64", line, f"book.{key}")
    if "failure" in item:
        field(item, "failure", "string", line, "book")
    if "afterSeq" in item:
        field(item, "afterSeq", "id64", line, "book")
        if previous_md != (item["afterSeq"], observer["id"]):
            fail("book", line, f"book afterSeq {item['afterSeq']} must directly follow the md line with that seq, "
                               "from the same observer")


def check_subscription(item, line, context):
    observer = observer_of(item, line, context, "subscription")
    if context["header"]["participants"][observer["at"]]["kind"] != "subscriber":
        fail("direction", line, "subscription is recorded at a subscriber")
    field(item, "state", "string", line, "subscription")
    one_of(item["state"], SUBSCRIPTION_STATES, line, "subscription.state")
    if "timeNs" in item:
        integer(item["timeNs"], "u64", line, "subscription.timeNs")


def observer_of(item, line, context, where):
    observers = context["header"]["observers"]
    if "observer" not in item:
        if len(observers) > 1:
            fail("missing-field", line, f"{where} needs observer: the header declares {len(observers)}")
        return next(iter(observers.values()))
    return reference(observers, item["observer"], line, f"{where}.observer")


def check_resting(orders, line):
    ids = set()
    last = {"Buy": None, "Sell": None}
    for i, order in enumerate(orders):
        at = f"resting[{i}]"
        if not is_object(order):
            fail("wrong-type", line, f"{at} must be an object")
        for name, kind in RESTING_FIELDS:
            field(order, name, kind, line, at)
        if order["orderId"] in ids:
            fail("checkpoint", line, f"order {order['orderId']} rests twice")
        ids.add(order["orderId"])
        previous = last[order["side"]]
        if previous is not None:
            better = previous < order["priceTicks"] if order["side"] == "Buy" else previous > order["priceTicks"]
            if better:
                fail("checkpoint", line, f"{order['side']} orders are not in priority order (best price first)")
        last[order["side"]] = order["priceTicks"]


# ---- Runs, sequence and correlation -----------------------------------------
# A run is one exchange process's tap: it starts at an "open" status or at a
# line whose epoch differs from the current run's. seq restarts per run.

class Run:
    def __init__(self, epoch):
        self.epoch = epoch
        self.last_seq = {}  # observer -> last seq (or gap end)
        self.gap = False
        self.end = None
        self.views = {}  # observer -> what it has seen, for correlation
        self.events = []  # (item, observer, hop)

    def view(self, observer):
        """Each observer sees each message once, so identifiers are unique per
        observer: the gateway and the engine may both record one OrderAccepted."""
        return self.views.setdefault(observer, View())


class View:
    def __init__(self):
        self.accepted = {}  # orderId -> clientId
        self.client_keys = set()  # (clientId, clientOrderId) of accepted orders
        self.trades = {}  # tradeId -> {"tradeId", "line", "reports": {liquidity: item}}


def finish_run(run):
    if run is None or run.end != "closed" or run.gap:
        return
    for view in run.views.values():
        for trade in view.trades.values():
            if len(trade["reports"]) == 1:
                role = next(iter(trade["reports"]))
                fail("correlation", trade["line"],
                     f"trade {trade['tradeId']} has only its {role} report, but the run closed without a gap")


def correlate(item, line, view):
    msg = item["msg"]
    owner = view.accepted.get(item["orderId"]) if "orderId" in item else None
    if msg == "OrderAccepted":
        if owner is not None:
            fail("correlation", line, f"orderId {item['orderId']} is accepted twice in one run")
        key = (item["clientId"], item["clientOrderId"])
        if key in view.client_keys:
            fail("correlation", line, f"client {item['clientId']} order {item['clientOrderId']} is accepted twice in one run")
        view.accepted[item["orderId"]] = item["clientId"]
        view.client_keys.add(key)
    elif owner is not None and owner != item.get("clientId"):
        fail("correlation", line, f"{msg} for order {item['orderId']} goes to client {item.get('clientId')}, but client {owner} owns it")
    if msg != "OrderExecuted":
        return
    trade = view.trades.setdefault(item["tradeId"], {"tradeId": item["tradeId"], "line": line, "reports": {}})
    role = item["liquidity"]
    if role in trade["reports"]:
        fail("correlation", line, f"trade {item['tradeId']} has two {role} reports")
    other = trade["reports"].get("Taker" if role == "Maker" else "Maker")
    if other is not None:
        if other["fillPriceTicks"] != item["fillPriceTicks"] or other["fillQuantity"] != item["fillQuantity"]:
            fail("correlation", line, f"trade {item['tradeId']} reports differ in price or quantity")
        if other["side"] == item["side"]:
            fail("correlation", line, f"trade {item['tradeId']} reports are both {item['side']}")
        if other["orderId"] == item["orderId"]:
            fail("correlation", line, f"trade {item['tradeId']} reports name the same order on both sides")
    trade["reports"][role] = item


# ---- Derived header facts ---------------------------------------------------

def connections(events):
    """Observed connections, in order of first use: one per (hop, observer)."""
    out, index = [], {}
    for item, observer, hop, observed_as in events:
        key = (hop["from"], hop["to"], observer)
        c = index.get(key)
        if c is None:
            c = {"from": hop["from"], "to": hop["to"], "observer": observer,
                 "observedAs": observed_as, "count": 0, "messages": {}}
            index[key] = c
            out.append(c)
        c["count"] += 1
        c["messages"][item["msg"]] = c["messages"].get(item["msg"], 0) + 1
    return out


def correlation(items):
    """One run's order lifecycles and trades, from its events alone."""
    orders, by_order_id, by_client_key, by_command = [], {}, {}, {}
    for e in items:
        if e["msg"] != "OrderAccepted":
            continue
        order = {"orderId": e["orderId"], "clientId": e["clientId"], "clientOrderId": e["clientOrderId"],
                 "side": e["side"], "priceTicks": e["priceTicks"], "quantity": e["quantity"],
                 "seqs": [], "tradeIds": [], "state": "open"}
        orders.append(order)
        by_order_id[e["orderId"]] = order
        by_client_key[(e["clientId"], e["clientOrderId"])] = order
    for e in items:
        order = None
        if "from" in e:
            order = by_client_key.get((e.get("clientId"), e.get("clientOrderId")))
            if order is None and "origClientOrderId" in e:
                order = by_client_key.get((e["clientId"], e["origClientOrderId"]))
                if order is not None:
                    by_command[(e["clientId"], e["clientOrderId"])] = order
        elif "orderId" in e:
            order = by_order_id.get(e["orderId"])
        elif e["msg"] == "OrderRejected":
            order = by_command.get((e["clientId"], e["clientOrderId"]))
        if order is None:
            continue
        order["seqs"].append(e["seq"])
        if e["msg"] == "OrderExecuted":
            order["tradeIds"].append(e["tradeId"])
            if e["leavesQuantity"] == 0:
                order["state"] = "filled"
        elif e["msg"] == "OrderCancelled":
            order["state"] = "cancelled"
        elif e["msg"] == "OrderReplaced" and e["leavesQuantity"] == 0:
            order["state"] = "done"
    trades, by_trade = [], {}
    for e in items:
        if e["msg"] != "OrderExecuted":
            continue
        trade = by_trade.get(e["tradeId"])
        if trade is None:
            trade = {"tradeId": e["tradeId"], "priceTicks": e["fillPriceTicks"], "quantity": e["fillQuantity"]}
            by_trade[e["tradeId"]] = trade
            trades.append(trade)
        trade["maker" if e["liquidity"] == "Maker" else "taker"] = {
            "seq": e["seq"], "clientId": e["clientId"], "orderId": e["orderId"],
            "clientOrderId": e["clientOrderId"], "side": e["side"], "leavesQuantity": e["leavesQuantity"]}
    return {"orders": orders, "trades": trades}


def same(a, b):
    """Equal JSON values, strictly: unlike ==, true is not 1."""
    if isinstance(a, list) or isinstance(b, list):
        return isinstance(a, list) and isinstance(b, list) and len(a) == len(b) and all(map(same, a, b))
    if is_object(a) or is_object(b):
        return is_object(a) and is_object(b) and a.keys() == b.keys() and all(same(a[k], b[k]) for k in a)
    return type(a) is type(b) and a == b


# ---- Entry points -----------------------------------------------------------

class _Fraction:
    pass


def _reject_constant(name):
    raise ValueError(f"{name} is not JSON")


def _has_fraction(value):
    if isinstance(value, _Fraction):
        return True
    if isinstance(value, dict):
        return any(_has_fraction(v) for v in value.values())
    if isinstance(value, list):
        return any(_has_fraction(v) for v in value)
    return False


def parse_line(raw, line):
    try:
        item = json.loads(raw, parse_float=lambda text: _Fraction(), parse_constant=_reject_constant)
    except ValueError:
        fail("not-json", line, "not valid JSON")
    if _has_fraction(item):
        fail("non-integer-number", line, "numbers must be integers (no fraction or exponent)")
    if not is_object(item):
        fail("not-object", line, "each line must be a JSON object")
    return item


def _scan(text, require_header, check_derived):
    items, runs = [], []
    header, header_line = None, 0
    context = {"header": None}
    state = {"run": None}
    event_before = None  # (seq, observer) of the event on the previous line, for checkpoint placement
    md_before = None  # the same for md lines, for book placement

    def enter(epoch, opens):
        run = state["run"]
        differs = epoch is not None and run is not None and run.epoch is not None and epoch != run.epoch
        if run is None or opens or differs:
            finish_run(run)
            state["run"] = Run(epoch)
            runs.append(state["run"])
        elif run.epoch is None:
            run.epoch = epoch

    for i, raw in enumerate(str(text).split("\n")):
        line = i + 1
        raw = raw[:-1] if raw.endswith("\r") else raw
        if not raw.strip():
            continue
        item = parse_line(raw, line)
        first = not items
        items.append(item)
        previous_event, event_before = event_before, None
        previous_md, md_before = md_before, None
        kind = item.get("type", MISSING)
        if kind == "recording":
            fail("unsupported-version", line, f"this is a provisional recording (formatVersion "
                 f"{show(item.get('formatVersion', MISSING))}); re-export it with scripts/replay_package.py")
        if kind == "header":
            if not first:
                fail("misplaced-header", line, "the header must be the first line, and there is only one")
            header, header_line = item, line
            context = {"header": check_header(item, line)}
            continue
        if first and require_header:
            fail("missing-header", line, 'the first line must be the header ({"type":"header",...})')
        run = state["run"]

        if kind is MISSING:
            observer, hop = check_event(item, line, context)
            enter(item.get("epoch"), False)
            run = state["run"]
            last = run.last_seq.get(observer)
            if last is not None and item["seq"] != last + 1:
                tail = " and no gap line explains the jump" if item["seq"] > last else ""
                fail("sequence", line, f"seq {item['seq']} does not follow seq {last}{tail}")
            run.last_seq[observer] = item["seq"]
            correlate(item, line, run.view(observer))
            run.events.append((item, observer, hop, "received" if "from" in item else "sent"))
            event_before = (item["seq"], observer)
        elif kind == "gap" and item.get("source") == "relay":
            for key in ("fromId", "toId", "missed"):
                field(item, key, "id64", line, "relay gap")
            if item["toId"] < item["fromId"] or item["missed"] != item["toId"] - item["fromId"] + 1:
                fail("out-of-range", line, "relay gap missed must be toId - fromId + 1")
            if run is not None:
                run.last_seq.clear()  # lines were lost in transit: continuity is unknown
                run.gap = True
        elif kind == "gap":
            for key in ("fromSeq", "toSeq", "missed"):
                field(item, key, "id64", line, "gap")
            if "epoch" in item:
                integer(item["epoch"], "u64", line, "gap.epoch")
            if item["toSeq"] < item["fromSeq"] or item["missed"] != item["toSeq"] - item["fromSeq"] + 1:
                fail("out-of-range", line, "gap missed must be toSeq - fromSeq + 1")
            observer = observer_of(item, line, context, "gap")["id"] if context["header"] else ""
            enter(item.get("epoch"), False)
            run = state["run"]
            last = run.last_seq.get(observer)
            if last is not None and item["fromSeq"] != last + 1:
                fail("sequence", line, f"gap starts at seq {item['fromSeq']}, but the last seq was {last}")
            run.last_seq[observer] = item["toSeq"]
            run.gap = True
        elif kind == "status":
            field(item, "state", "string", line, "status")
            one_of(item["state"], STATUS_STATES, line, "status.state")
            if item["state"] not in ("waiting", "relay-input-ended"):
                field(item, "epoch", "u64", line, "status")
            for key in ("pid", "capacity", "last"):
                if key in item:
                    integer(item[key], "u64", line, f"status.{key}")
            if "epoch" in item or item["state"] == "open":
                enter(item.get("epoch"), item["state"] == "open")
            if state["run"] is not None and item["state"] in ("closed", "exited", "replaced"):
                state["run"].end = item["state"]
        elif kind == "checkpoint":
            field(item, "afterSeq", "id64", line, "checkpoint")
            field(item, "symbolId", "id32", line, "checkpoint")
            field(item, "resting", "array", line, "checkpoint")
            field(item, "source", "string", line, "checkpoint")
            if "step" in item:
                integer(item["step"], "id64", line, "checkpoint.step")
            observer = observer_of(item, line, context, "checkpoint")["id"] if context["header"] else ""
            check_resting(item["resting"], line)
            # The book as of one event, so it sits on the line right after it.
            if previous_event != (item["afterSeq"], observer):
                fail("checkpoint", line, f"checkpoint afterSeq {item['afterSeq']} must directly follow "
                                         "the event with that seq, from the same observer")
        elif kind in V2_LINE_TYPES and context["header"] and context["header"]["version"] >= MD_FORMAT_VERSION:
            if kind == "md":
                observer, hop, observed_as = check_md(item, line, context)
                enter(item.get("epoch"), False)
                run = state["run"]
                last = run.last_seq.get(observer)
                if last is not None and item["seq"] != last + 1:
                    fail("sequence", line, f"seq {item['seq']} does not follow seq {last}")
                run.last_seq[observer] = item["seq"]
                run.events.append((item, observer, hop, observed_as))
                md_before = (item["seq"], observer)
            elif kind == "book":
                check_book(item, line, context, previous_md)
            else:
                check_subscription(item, line, context)
        else:
            version = context["header"]["version"] if context["header"] else FORMAT_VERSION
            needs = f"; it needs formatVersion {MD_FORMAT_VERSION} and a header" if kind in V2_LINE_TYPES else ""
            fail("unknown-line-type", line, f"line type {show(kind)} is not part of format version {version}{needs}")
    if not items:
        fail("missing-header", 0, "the file is empty")
    finish_run(state["run"])

    events = [event for run in runs for event in run.events]
    # Correlation describes one run as one observer saw it.
    single_view = len(runs) == 1 and (header is None or len(context["header"]["observers"]) == 1)
    derived = {"connections": connections(events) if header else None,
               "correlation": correlation([e[0] for e in runs[0].events if "type" not in e[0]]) if single_view else None}
    if header and check_derived:
        if not same(header["connections"], derived["connections"]):
            fail("derived-mismatch", header_line,
                 f"header connections differ from the events; expected {json.dumps(derived['connections'])}")
        if "correlation" in header:
            if len(runs) != 1:
                fail("correlation", header_line, f"header correlation needs exactly one run, found {len(runs)}")
            if len(context["header"]["observers"]) != 1:
                fail("correlation", header_line,
                     f"header correlation needs exactly one observer, found {len(context['header']['observers'])}")
            if not same(header["correlation"], derived["correlation"]):
                fail("derived-mismatch", header_line,
                     f"header correlation differs from the events; expected {json.dumps(derived['correlation'])}")
    return {"ok": True, "header": header, "items": items, "runs": len(runs), "events": len(events)}, derived


def validate(text, require_header=True):
    """The first problem as {"ok": False, "error": {code, line, message}}, or {"ok": True, ...}."""
    try:
        return _scan(text, require_header, check_derived=True)[0]
    except ContractError as error:
        return {"ok": False, "error": {"code": error.code, "line": error.line, "message": str(error)}}


def derive(text):
    """Connections and (for one run) correlation a producer writes into the header.
    Raises ContractError if anything other than those two facts is invalid."""
    return _scan(text, True, check_derived=False)[1]


def main(argv):
    paths = [a for a in argv if not a.startswith("--")]
    if len(paths) != 1:
        print("usage: replay_contract.py TRACE [--no-header]", file=sys.stderr)
        return 2
    try:
        with open(paths[0], encoding="utf-8") as file:
            text = file.read()
    except (OSError, UnicodeDecodeError) as error:
        print(f"REPLAY CONTRACT INVALID {paths[0]}: {error}", file=sys.stderr)
        return 1
    result = validate(text, require_header="--no-header" not in argv)
    if not result["ok"]:
        print(f"REPLAY CONTRACT INVALID {paths[0]}: {result['error']['message']}", file=sys.stderr)
        return 1
    print(f"REPLAY CONTRACT OK {paths[0]} runs={result['runs']} events={result['events']}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
