# Exchange replay trace format, versions 1 and 2 (issues #64 and #71)

This is the contract between whatever records exchange activity (the producer)
and the browser replay (the viewer). A trace written to this contract can be
validated, played back and compared without the exchange, the network or GCP.

| Part | File |
| --- | --- |
| This specification | `docs/architecture/replay-format.md` |
| Viewer validator (browser and Node.js, no dependencies) | `viewer/replay_contract.js` |
| Producer validator (Python standard library) | `scripts/replay_contract.py` |
| Synthetic development fixtures, and their generator | `tests/fixtures/replay/synthetic_*.jsonl`, `make_synthetic.py` (section 10) |
| Conformance cases, run against both validators | `tests/fixtures/replay/conformance.json` |
| Real captured trace | `viewer/recordings/partial_fill_then_cancel.jsonl` (docs/operations/replay-demo.md) |
| Real captured market-data recovery (version 2) | `viewer/recordings/md_gap_recovery.jsonl` (section 11) |

The two validators are independent implementations of the same rules. Both
report the **first** problem as `{code, line, message}`. For every conformance
case they must return the same `code` and `line`; `tests/replay_contract_test.py`
and `tests/replay_contract_test.js` enforce this. The message is meant for
people and may differ in wording.

Version 1 replaces the provisional recording format (`hft-exchange-replay-jsonl`,
`0.1-provisional`, issues #70 and #65). The record, gap and status lines are
unchanged: they are exactly what `event_tap_reader` prints
(`docs/operations/live-replay.md`). The header line is new.

## 1. File

- [JSON Lines](https://jsonlines.org/): one JSON object per line, UTF-8.
  Lines end with LF or CRLF. Blank lines are ignored.
- **Line 1 is the header** (section 4), and no other line is a header.
- Every other line is one of: an **event** (no `type`), a `gap`, a `status`
  or a `checkpoint` (section 5). A version 2 trace may also have `md`, `book`
  and `subscription` lines (section 11). Any other `type` is rejected.
- **File order is playback order.** A viewer plays lines in the order they
  appear and never reorders them, by time or otherwise (section 6).

Without its header line, the same lines form a **stream**. Live viewing uses
streams (`event_tap_reader --follow`, `scripts/replay_live.py`), and so do raw
captures and relay recordings. `validate(text, {requireHeader: false})`
(`require_header=False` in Python) checks a stream. It applies every rule
except those that need the header: participant, observer and route
references, and the derived header facts.

## 2. Versioning and compatibility

- `format` is `"hft-exchange-replay"`. `formatVersion` is the integer `1`, or
  `2` for a trace with market data (section 11). A reader rejects any other
  format (`unsupported-format`) or version (`unsupported-version`).
- **Version 2 is a superset of version 1.** Every version 1 rule applies to it,
  and every version 1 trace is still valid and still written as version 1.
  The exchange tap and its packager keep writing version 1. Version 2 lines
  and the `subscriber` participant kind are rejected in a version 1 trace
  (`unknown-line-type` and `unknown-value`) and in a headerless stream. A provisional `0.1` recording (first line
  `{"type":"recording",…}`) is rejected as `unsupported-version`, with a hint
  to re-export it with `scripts/replay_package.py`.
- **Unknown fields are ignored**, at every level. Within version 1, a
  producer may add an optional field that does not change the meaning of any
  existing one; readers that don't know it ignore it.
- Version 2 is needed to add a required field, remove a field, change a
  field's meaning, unit or range, add a line type, add a message, or change an
  ordering or correlation rule. Both validators, the conformance cases and
  this document change together.

## 3. Numbers and units

**Every number is an integer.** A number literal with a fraction or exponent
(`100.0`, `1e2`) fails the line as `non-integer-number`. This is checked in
the source text, because a JavaScript reader cannot tell `100` from `100.0`
once parsed. Prices are integer ticks and quantities are integer instrument
units, as in `schemas/trading.xml`. No value is ever a floating-point price.

| Type | Range | Used for |
| --- | --- | --- |
| `id32` | 1 to 4294967294 | `clientId`, `symbolId`, routes (`from`, `to`) |
| `id64` | 1 to 2^53 − 1 | `clientOrderId` and its variants, `orderId`, `tradeId`, `seq`, `step`, `afterSeq`, gap bounds |
| `price` | 1 to 2^53 − 1 | `priceTicks`, `fillPriceTicks` (ticks) |
| `qty` | 1 to 2^53 − 1 | `quantity`, `fillQuantity`, `cancelledQuantity`, resting `leavesQuantity` (units) |
| `qty0` | 0 to 2^53 − 1 | `leavesQuantity` in reports, a command's `resting` count |
| `u64` | 0 to 2^64 − 1 | `epoch`, `timeNs`, status `pid`, `capacity`, `last` |

The schema allows identifiers up to 2^64 − 2. A trace limits them to
2^53 − 1 because a browser represents JSON numbers as doubles, and any
larger value would silently change. A larger value is rejected
(`out-of-range`), never rounded. `epoch` and `timeNs` (about 1.8 × 10^18 in a
real capture) exceed that limit. A JavaScript reader therefore reads them
approximately, to within 256 ns at that magnitude. They are display-only
values or run identifiers (section 6), so nothing depends on their low bits.
The Python validator checks their range exactly; the JavaScript one cannot.

## 4. Header

```json
{"type":"header","format":"hft-exchange-replay","formatVersion":1,
 "run":{"scenario":"partial_fill_then_cancel","origin":"captured","capturedAt":"2026-12-13T05:27:05Z",…},
 "participants":[{"id":"client-1","kind":"client","route":1,"clientId":1,"name":"Firm A"},
                 {"id":"client-2","kind":"client","route":2,"clientId":2,"name":"Firm B"},
                 {"id":"exchange","kind":"exchange","name":"Exchange"}],
 "clocks":[{"id":"exchange-realtime","at":"exchange","source":"CLOCK_REALTIME on the exchange host, …","unit":"ns"}],
 "observers":[{"id":"exchange-tap","at":"exchange","clock":"exchange-realtime"}],
 "connections":[{"from":"client-1","to":"exchange","observer":"exchange-tap","observedAs":"received","count":2,
                 "messages":{"NewOrder":1,"CancelOrder":1}}, …],
 "correlation":{"orders":[…],"trades":[…]}}
```

| Field | Required | Meaning |
| --- | --- | --- |
| `type`, `format`, `formatVersion` | yes | `"header"`, `"hft-exchange-replay"`, `1` |
| `run.scenario` | yes | Scenario name, for example the acceptance fixture's `name`. |
| `run.origin` | yes | `"captured"`: the events were recorded from a real run. `"synthetic"`: written by hand or generated for development; nothing in it was observed. A viewer must say which it is showing. |
| `run.capturedAt` | no | UTC capture time, `YYYY-MM-DDTHH:MM:SSZ`. |
| `run.*` | no | Producer metadata: `description`, `capturedWith`, `fixture`, `provenance` (source commit, build, host) and `logs`. Readers ignore what they don't use. |
| `participants` | yes, non-empty | Every party a message can come from or go to (below). |
| `clocks` | yes, non-empty | Clock domains (below). |
| `observers` | yes, non-empty | Where events were recorded (below). |
| `connections` | yes | The observed connections, derived from the events (section 8). `[]` only if there are no events. |
| `correlation` | no | Order lifecycles and trades, derived from the events (section 8). Allowed only in a trace with exactly one run and one observer. |

Other header fields are producer extensions. `scripts/replay_package.py`
writes `notObserved` (what the capture cannot see) and `verification` (facts
checked against the acceptance fixture when packaging).

**Participants.** Each one has a unique `id` (letters, digits, `:`, `.`, `_`,
`-`), a `kind` and a display `name`.
- `client`: also has a unique `route`, the number events use in `from` and
  `to`, and its `clientId`.
- `exchange`: exactly one.
- `gateway` and `matching-engine`: optional finer hops. `within` may name the
  exchange they belong to.

A viewer draws a gateway or matching engine only when the trace declares one
*and* a connection uses it. Otherwise it draws the combined exchange.

**Clocks.** A clock domain is one clock on one host: `id`, the participant it
runs `at`, its `source` (for example `CLOCK_REALTIME`, or `synthetic` for
made-up values), and `unit` (`"ns"`, the only unit in version 1).

**Observers.** An observer is a place that records events: `id`, the
participant it is `at`, and the `clock` it timestamps with. The clock must be
on the observer's own host: `clock.at` is the observer's `at`, or the
participant that the observer's `at` is `within`.

## 5. Body lines

### Event (no `type`)

One message, as one observer recorded it.

| Field | Required | Meaning |
| --- | --- | --- |
| `seq` | yes | `id64`. The observer's order within one run (section 6). |
| `msg` | yes | A message name from `schemas/trading.xml` version 2 (below), or `InvalidCommand`. |
| `from` | commands only | `id32` route of the client that sent it. |
| `to` | replies only | `id32` route of the client it was sent to. |
| message fields | per message | Exactly the schema's field names, types as in section 3. |
| `resting` | no, commands only | `qty0`: orders resting on the book after the exchange processed this command. |
| `epoch` | no | `u64`. Identifies the run (section 6). |
| `timeNs` | no | `u64`. When the observer recorded the event, in the observer's clock domain. |
| `observer` | if the header declares more than one | The observer that recorded it. |
| `hop` | no | `{"from": participant, "to": participant}` when the message was observed on a finer hop (section 7). |

| Message | Kind | Fields |
| --- | --- | --- |
| `NewOrder` | command | `clientId` `clientOrderId` `symbolId` `side` `priceTicks` `quantity` |
| `CancelOrder` | command | `clientId` `clientOrderId` `origClientOrderId` `symbolId` |
| `ReplaceOrder` | command | `clientId` `clientOrderId` `origClientOrderId` `symbolId` `priceTicks` `quantity` |
| `InvalidCommand` | command | none: a frame the gateway could not decode |
| `OrderAccepted` | reply | `clientId` `clientOrderId` `orderId` `symbolId` `side` `priceTicks` `quantity` |
| `OrderRejected` | reply | `clientId` `clientOrderId` `symbolId` (optional) `requestType` `rejectReason` |
| `OrderCancelled` | reply | `clientId` `cancelClientOrderId` `origClientOrderId` `orderId` `symbolId` `cancelledQuantity` |
| `OrderExecuted` | reply | `clientId` `clientOrderId` `orderId` `symbolId` `side` `tradeId` `fillPriceTicks` `fillQuantity` `leavesQuantity` `liquidity` |
| `OrderReplaced` | reply | `clientId` `replaceClientOrderId` `origClientOrderId` `orderId` `symbolId` `side` `priceTicks` `quantity` `leavesQuantity` `priority` |

Enumerations use the schema's names: `side` is `Buy` or `Sell`, `liquidity` is
`Maker` or `Taker`, `priority` is `Retained` or `Lost`, and `requestType` and
`rejectReason` are as in the schema. The reader's placeholder `Unknown` (for
an unmapped kind or enum) is rejected. With a header, an event's route must
belong to a declared client, and its `clientId` must be that client's.

### Gap

`{"type":"gap","epoch":E,"fromSeq":a,"toSeq":b,"missed":n}`: the observer
recorded events `a` to `b`, but they were lost before being read, for
example overwritten in the tap ring. `missed` = `b − a + 1`, and `a` follows
the last `seq` seen. It needs `observer` if the header declares more than one.

`{"type":"gap","source":"relay","fromId":a,"toId":b,"missed":n}`: lines lost
in transit by the live relay. After this gap, `seq` continuity is unknown,
so the next event is not checked against the previous one.

### Status

`{"type":"status","state":S,"epoch":E,…}`: the state of the recording.
- `S` is `open`, `closed`, `exited`, `replaced`, `waiting` or
  `relay-input-ended`.
- `epoch` is required except for `waiting` and `relay-input-ended`.
- `pid`, `capacity` and `last` are optional `u64` values (`docs/operations/live-replay.md`).

### Checkpoint

`{"type":"checkpoint","afterSeq":n,"symbolId":s,"resting":[…],"source":"…",…}`:
the book as of event `n`. A checkpoint is book **evidence**, and a viewer shows
the book only from checkpoints. It never derives an intermediate book from
messages (#68).

| Field | Required | Meaning |
| --- | --- | --- |
| `afterSeq` | yes | The `seq` of the event on the line **directly before** this one, which must be from the checkpoint's own observer. |
| `symbolId` | yes | The book's symbol. |
| `resting` | yes | Resting orders, each `{side, priceTicks, orderId, clientId, clientOrderId, leavesQuantity}`, in priority order within each side: bids by price descending, asks by price ascending, time priority within a price. Each `orderId` appears at most once, and `leavesQuantity` ≥ 1. `[]` is an empty book. |
| `source` | yes | What the book is evidence of, in words. For example: confirmed by `local_exchange --fixture`. In a synthetic trace: hand-written. |
| `step`, `provenance` | no | Producer evidence: the fixture step, and the fixture lines and log line that confirm it. |
| `observer` | if the header declares more than one | |

## 6. Runs, ordering and clocks

**What is recorded and what is derived.**

| Value | Kind | Notes |
| --- | --- | --- |
| Each event's fields | recorded | What the observer saw, unchanged. |
| `seq` | recorded | The observer's own order: for the exchange tap, the exchange's processing order. |
| `timeNs` | recorded | A reading of the observer's clock. Optional. **Display only.** |
| `epoch` | recorded | Identifies the observer's run: for the exchange tap, the writer's start time. |
| gap and status lines | recorded | What the reader saw happen to the recording. |
| checkpoint `resting` | evidence | A book confirmed by the source named in `source`. Not derived from the events. |
| header `connections`, `correlation` | derived | Computed from the events by the rules in section 8. Each validator recomputes them, and a header that differs fails as `derived-mismatch`. |

**Runs.** A run is one recording session of one exchange process. A new run
starts at an `open` status, or at an event, gap or status line whose `epoch`
differs from the current run's. Each run numbers `seq` from 1 again, and
`orderId` and `tradeId` are only unique within a run. Lines without `epoch`
(older captures) rely on `open` statuses alone.

**Ordering.** Within one run and one observer, `seq` increases by exactly 1
from one event to the next. A larger jump must be covered by a gap line, and a
repeated or smaller `seq` is an error (`sequence`). The first event of a run may
start above 1, for example when a reader joins a live tap. Across runs and
across observers, only file order applies.

**Clock domains.** Every `timeNs` belongs to the clock of the observer that
recorded it. So:
- Timestamps from **different clock domains are never compared, subtracted or
  used for ordering**. Separate hosts' clocks are not synchronized to any
  stated accuracy, so a cross-host difference measures nothing reliable.
- Even within one domain, `timeNs` may repeat (same-time events) or go
  backwards (a wall clock can be stepped). Order always comes from `seq` and
  file order, never from time.
- A viewer may show `timeNs`, and may space playback by time differences
  between consecutive events of one domain. It must not reorder events by time.
  Playback time (the viewer's clock) is separate from recorded time.

## 7. Observed connections and hops

An observer records messages arriving at or leaving its own participant. An
event's **hop** is the connection it was observed on:
- a command (`from` = route R): from client R to the observer's participant;
- a reply (`to` = route R): from the observer's participant to client R;
- an explicit `hop` overrides this, for a trace that observes finer hops (for
  example gateway → matching engine). A command's hop must still *arrive at*
  the observer's participant, and a reply's must *leave* it.

The exchange tap observes inside the exchange. So the current capture has four
connections: each client to the exchange (`received`) and the exchange to each
client (`sent`). It does not observe client send or receive times, gateway or
matching-engine hops, or network or IPC transit. `notObserved` in the header
says so.

## 8. Correlation

Identifiers, per run:
- **Client order keys are client-scoped.** `clientOrderId` (and
  `origClientOrderId`, `cancelClientOrderId`, `replaceClientOrderId`) is
  unique only per `clientId`: two clients may both use 101. Always key them as
  `(clientId, id)`.
- **`orderId` is exchange-scoped.** The exchange assigns it in `OrderAccepted`,
  and it is unique within a run.
- **`tradeId` is exchange-scoped.** It is unique within a run and names one trade.

Linking:
- `NewOrder (c, k)` → `OrderAccepted (c, k, orderId)` or `OrderRejected (c, k, requestType=NewOrder)`.
- `CancelOrder (c, k′, origClientOrderId=k)` → `OrderCancelled (c, cancelClientOrderId=k′, origClientOrderId=k, orderId)`,
  or `OrderRejected (c, k′, requestType=CancelOrder)`. The target order is `(c, k)`.
- `ReplaceOrder (c, k′, origClientOrderId=k)` → `OrderReplaced (c, replaceClientOrderId=k′, origClientOrderId=k, orderId)`
  or `OrderRejected (c, k′, requestType=ReplaceOrder)`. The order keeps its
  IDs, so later commands still target `(c, k)`.
- `OrderExecuted (c, k, orderId, tradeId)`: one fill of one order.
- **One trade has two execution reports**, one per side, sharing a `tradeId`:
  one `Maker` and one `Taker`, on opposite sides, for different orders, with
  equal `fillPriceTicks` and `fillQuantity`. Each goes to its own order's
  client. A viewer shows one trade, not two.

Each observer sees each message once. So with a gateway tap and an engine tap,
one `OrderAccepted` appears twice, once per observer, and that is not a
duplicate. The validators enforce the following per run **and per observer**
(`correlation`):
- an `orderId` is accepted once, and a `(clientId, clientOrderId)` is accepted once;
- every reply naming an accepted `orderId` goes to that order's client;
- a trade has at most one `Maker` and one `Taker` report, which agree as above;
- in a run that ended `closed` with no gap, every trade has both reports.

A trade with one report is allowed when its run has a gap or has not closed,
for example a live recording stopped between the two reports.

**Derived header facts.** These are computed only from the events, exactly
like this. `scripts/replay_contract.py`'s `derive()` produces them for a
producer. `correlation` is derived only for one run seen by one observer.
- `connections`: one entry per distinct `(hop.from, hop.to, observer)`, in
  order of first use:
  `{from, to, observer, observedAs: "received" | "sent", count, messages: {msg: count}}`.
- `correlation.orders`: one entry per `OrderAccepted`, in order:
  `{orderId, clientId, clientOrderId, side, priceTicks, quantity, seqs, tradeIds, state}`.
  - `seqs` lists every event about the order: its command, replies, fills,
    cancel or replace, and the reject of a cancel or replace aimed at it.
  - `state` is `open`, `filled` (a fill left 0), `cancelled`, or `done` (a
    replace left 0).
- `correlation.trades`: one entry per `tradeId`, in order of first report:
  `{tradeId, priceTicks, quantity, maker, taker}`. `maker` and `taker` are each
  `{seq, clientId, orderId, clientOrderId, side, leavesQuantity}` and are
  absent until that report is seen.

## 9. Validating

```sh
python3 scripts/replay_contract.py TRACE.jsonl [--no-header]   # producer side
node viewer/replay_contract.js TRACE.jsonl [--no-header]       # viewer side, Node.js
```

Each prints `REPLAY CONTRACT OK … runs=R events=N`, or `REPLAY CONTRACT INVALID`
with the first problem, for example
`line 8: OrderExecuted is missing fillQuantity [missing-field]`. In the
browser, `ReplayContract.validate(text)` returns the same result object.

| Code | Meaning |
| --- | --- |
| `not-json` | The line is not valid JSON (`NaN` and `Infinity` are not JSON). |
| `non-integer-number` | A number has a fraction or exponent. |
| `not-object` | The line is valid JSON but not an object. |
| `missing-header` | The first line is not the header, or the file is empty (line 0). |
| `misplaced-header` | A header after line 1. |
| `unsupported-format`, `unsupported-version` | Another format, another version, or a provisional 0.1 recording. |
| `missing-field`, `wrong-type`, `out-of-range`, `unknown-value` | A field is missing, has the wrong JSON type, is outside its range (section 3), or is not an allowed name. |
| `unknown-reference` | A participant, clock, observer or route that the header does not declare. |
| `duplicate-id` | Two participants, clocks or observers with one `id`, or two clients with one route. |
| `header-rule` | Not exactly one exchange; a misplaced `within`; a clock on another host; a hop from a participant to itself. |
| `unknown-line-type`, `unknown-message` | A `type` or `msg` that is not in version 1. |
| `direction` | Not exactly one of `from` and `to`; a command with `to` or a reply with `from`; `resting` on a reply; a hop that does not arrive at or leave the observer. |
| `sequence` | A repeated, backwards or unexplained `seq`, or a gap that does not start after the last `seq`. |
| `checkpoint` | Not directly after its `afterSeq` event; a resting order listed twice; orders not in priority order. |
| `correlation` | A rule in section 8 is broken. |
| `derived-mismatch` | Header `connections` or `correlation` differ from what the events show. |
| `book` | Version 2: a book line whose levels are out of order, repeated or crossed; a state that doesn't fit where it was recorded; levels while recovering; not directly after its `afterSeq` md line. |

`scripts/replay_package.py` validates every recording it writes and every
recording it verifies against this contract. It then checks it against the
acceptance fixture (`docs/operations/replay-demo.md`). The viewer will validate loaded
files with `viewer/replay_contract.js` (issue #66).

## 10. Synthetic fixtures

The traces in `tests/fixtures/replay/` are **synthetic**: written for
development and testing, not observed. Each one is clearly labelled:
- `run.origin` is `"synthetic"` and the scenario name starts with `synthetic_`;
- `run.description` starts with `SYNTHETIC`;
- the clock `source` says the values are made up;
- each checkpoint's `source` says it was written by hand.

Never present one as a recording. `make_synthetic.py` generates all of them.
Their `connections` and `correlation` come from `derive()`, so they are
computed, not hand-typed. `make_synthetic.py --check`, run by the tests, fails
if a file is stale or was edited by hand.

| File | What it is for |
| --- | --- |
| `synthetic_partial_fill_then_cancel.jsonl` | The acceptance fixture `partial_fill_then_cancel.txt` as the exchange tap would see it: 3 commands, 5 replies, one trade with both execution reports, the maker order from acceptance through its fill to its cancel, and 3 checkpoints. The two execution reports share a `timeNs` on purpose, for same-time events. It is the base for most conformance cases and the development fixture for the viewer (#66–#69). |
| `synthetic_replace_and_rejects.jsonl` | Every correlation path: a replace that keeps priority, a replace that ends the order (state `done`), a rejected new order, a rejected cancel linked to its target order and one linked to none, and an undecodable `InvalidCommand`. Replies follow the version 2 acceptance fixture. Bundled with the viewer as `?demo=synthetic_replace_and_rejects` (#69). |
| `synthetic_gateway_hops.jsonl` | How finer hops would appear (#67): gateway and matching-engine participants inside the exchange, one observer at each, explicit `hop`s, each message seen twice, and no header correlation. No producer emits this yet; the exchange tap sees the exchange as one participant. Also bundled with the viewer (`viewer/recordings/synthetic_gateway_hops.js`, **Load synthetic gateway hops**). |
| `synthetic_md_gap_recovery.jsonl` | Version 2 (section 11): a subscriber synchronizes, misses md seq 2 while away from the feed, sees 3 (stale, "sequence gap"), and recovers from a snapshot at 2 plus the buffered 3, then applies 4. It has the shape of the captured `viewer/recordings/md_gap_recovery.jsonl`, with made-up times, and is the base for the version 2 conformance cases. |

`tests/fixtures/replay/conformance.json` edits these fixtures with a few
operations each (set or delete a field; replace, insert, remove, swap or copy
a line; CRLF endings). Each case then expects either a valid trace or one
error code at one line. The cases cover every error code and the valid edge
cases:
- unknown fields;
- no timestamps or epochs;
- CRLF endings and blank lines;
- headerless streams;
- tap and relay gaps;
- a half-reported trade after a gap;
- a restart;
- one message seen by two observers.

## 11. Version 2: market data (issue #71)

Version 2 adds what a market-data subscriber received, and what its book was,
so a replay can show a sequence gap and its recovery (docs/architecture/market-data.md).
It uses the version 1 header, with two additions:
- **`subscriber`**, a participant kind: a process that reads the market-data
  feed. It has no route.
- **Market-data connections.** The derived `connections` (section 8) also count
  `md` lines, by their `hop`. The observer at the subscriber records them as
  `received`.

Body lines added:

| Line | Fields |
| --- | --- |
| `md` | One feed frame as an observer recorded it. `seq` (the observer's own order, shared with any events it records), `observer`, `hop` (`{"from": the exchange, "to": a subscriber}`, required), `stream` (`incremental` for `LevelUpdate`, `snapshot` for the others), `msg`, the message's fields below, and optional `epoch` and `timeNs`. |
| `book` | An aggregate book as an observer held it. `observer`, `state`, `sequence` (`qty0`: the market-data sequence it is coherent at, or the last one for a stale book), `levels` (`[{side, priceTicks, quantity}]`, bids best first then asks best first, each price once, uncrossed). Optional: `failure` (the consumer's last failure, a string), `gaps` and `recoveries` (counters), `afterSeq` (the md line it follows, which must be the line directly before it, from the same observer), `timeNs`. |
| `subscription` | `observer` (at a subscriber), `state`: `joined` or `left` the feed. Optional `timeNs`. |

| Message | Fields (types as in section 3) |
| --- | --- |
| `LevelUpdate` | `sessionId` id64, `symbolId` id32, `sequence` id64, `updateIndex` qty0 (below `updateCount`), `updateCount` qty, `side`, `priceTicks` price, `quantity` qty0 (0 deletes the level) |
| `SnapshotBegin`, `SnapshotEnd` | `sessionId`, `symbolId`, `snapshotId` id64, `sequence` qty0, `levelCount` qty0 |
| `SnapshotLevel` | `sessionId`, `symbolId`, `snapshotId`, `levelIndex` qty0, `side`, `priceTicks`, `quantity` qty |

The field names are `schemas/market_data.xml`'s. Session IDs above 2^53 − 1
cannot be written exactly, as for every id64.

Book states:
- At the exchange, `published`: the book the exchange published at
  `sequence`.
- At a subscriber, the consumer's own state (`hft::md::Consumer`):
  - `synchronized`;
  - `stale`: an older book kept for display after a failure;
  - `recovering`: no book yet, so `levels` is empty.

A viewer derives "recovered", "current" and "behind" by comparing these lines.
It never derives them from the frames (docs/operations/replay-demo.md).

The validators check every line on its own. They do not check that a
subscriber's book follows from its frames, or that it equals the published
one. That is the recovery verifier's job: `scripts/md_recovery_package.py
verify`, for the captured recording. `synthetic_md_gap_recovery.jsonl` has
the capture's shape with made-up times. It is the base for the version 2
conformance cases, and the viewer bundles it too.
