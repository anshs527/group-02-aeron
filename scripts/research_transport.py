"""Interpret native Aeron positions while preserving counter identity."""
from collections import defaultdict


def positions(rows):
    matched = defaultdict(lambda: defaultdict(list))
    for row in rows:
        fields = row.split("\t")
        if len(fields) != 7 or fields[0] not in ("4", "12"):
            continue
        kind, slot, registration, session, stream, position, channel = fields
        try:
            record = (int(slot), int(registration), int(position))
            stream_key = (channel, int(stream), int(session))
        except ValueError:
            continue
        if record[2] >= 0:
            matched[stream_key][kind].append(record)
    result = []
    for (channel, stream, session), group in sorted(matched.items()):
        if len(group["12"]) != 1 or len(group["4"]) != 1:
            continue
        publication, subscription = group["12"][0], group["4"][0]
        if publication[2] < subscription[2]:
            continue
        result.append({"channel": channel, "stream": stream, "session": session,
                       "publisherSlot": publication[0], "publisherRegistration": publication[1],
                       "subscriberSlot": subscription[0], "subscriberRegistration": subscription[1],
                       "publisherPositionBytes": publication[2],
                       "subscriberPositionBytes": subscription[2],
                       "sampledPositionGapBytes": publication[2] - subscription[2]})
    return result


def deltas(before, after):
    """Return position changes only for the same process and stream identities."""
    if after["monotonicNs"] <= before["monotonicNs"]:
        return {"unavailable": "non-increasing sample time"}

    def driver(record):
        process = record["processes"]["driver"]
        return process["pid"], process.get("startTicks")

    if driver(before) != driver(after) or driver(after)[1] is None:
        return {"unavailable": "driver identity changed or unavailable"}

    def key(row):
        return tuple(row[field] for field in ("channel", "stream", "session", "publisherSlot",
                                              "publisherRegistration", "subscriberSlot",
                                              "subscriberRegistration"))

    previous = {key(row): row for row in positions(before.get("aeron", {}).get("rows", []))}
    changes = []
    for current in positions(after.get("aeron", {}).get("rows", [])):
        old = previous.get(key(current))
        if old is None:
            continue
        publication = current["publisherPositionBytes"] - old["publisherPositionBytes"]
        subscription = current["subscriberPositionBytes"] - old["subscriberPositionBytes"]
        if publication >= 0 and subscription >= 0:
            changes.append({**current, "publisherDeltaBytes": publication,
                            "subscriberDeltaBytes": subscription})
    return {"changes": changes} if changes else {"unavailable": "no comparable position series"}


def udp_observations(exchange_rows, trader_rows):
    """Match same-sample UDP observations by endpoint, stream and session."""
    sides = {}
    for role, rows in (("exchange", exchange_rows), ("trader", trader_rows)):
        counters = defaultdict(list)
        for row in rows:
            fields = row.split("\t")
            if len(fields) != 7 or fields[0] not in ("2", "4"):
                continue
            kind, slot, registration, session, stream, position, channel = fields
            if not channel.startswith("aeron:udp?"):
                continue
            params = channel.partition("?")[2].split("|")
            endpoints = [p[9:] for p in params if p.startswith("endpoint=")]
            if len(endpoints) != 1 or not endpoints[0]:
                continue
            try:
                key = (kind, endpoints[0], int(stream), int(session))
                counter = {"slot": int(slot), "registration": int(registration),
                           "positionBytes": int(position)}
            except ValueError:
                continue
            if counter["positionBytes"] >= 0:
                counters[key].append(counter)
        sides[role] = counters
    result = []
    for sender, receiver in (("exchange", "trader"), ("trader", "exchange")):
        for (kind, endpoint, stream, session), entries in sorted(sides[sender].items()):
            if kind != "2" or len(entries) != 1:
                continue
            subscribers = sides[receiver].get(("4", endpoint, stream, session), [])
            if len(subscribers) != 1:
                continue
            sent, consumed = entries[0], subscribers[0]
            result.append({"sender": sender, "subscriber": receiver, "endpoint": endpoint,
                           "stream": stream, "session": session, "senderCounter": sent,
                           "subscriberCounter": consumed, "asynchronousPositionDeltaBytes":
                               sent["positionBytes"] - consumed["positionBytes"]})
    return result
