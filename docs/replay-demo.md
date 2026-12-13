# Exchange replay demo (issue #70)

Present the partial-fill-then-cancel scenario in a browser from a verified,
bundled recording of a real exchange run. You can also capture a fresh one.
Presenting needs only a browser and this checkout. It needs no build, no
running exchange, no network, no server and no GCP.

The scenario is `tests/fixtures/acceptance/partial_fill_then_cancel.txt`:

1. Firm A (client 1) sells 10 @ 100.
2. Firm B (client 2) buys 4 @ 100. This partly fills A: one trade of 4.
3. A cancels the remaining 6.

That is 3 commands and 5 replies, and the resting sell goes 10, then 6, then
empty.

**Status of the prerequisites.** The replay trace format (#64), capture (#65)
and the viewer issues (#66–#69) were still open when this was done. So this
builds on the local live viewer from #72 (`docs/live-replay.md`). Recordings
now use replay trace format version 1 (issue #64,
[replay-format.md](replay-format.md)). The earlier provisional `0.1` recordings
are no longer accepted: re-export them. The diagram, book
and timeline here are the minimal versions this demo needs. They are not the
full #67–#69 features: there is no speed control or continuous playback, and no
separate gateway or matching-engine hops, because the tap records the exchange
as one participant.

## Present the bundled recording (offline)

Open `viewer/index.html` from disk in a browser and click **Load bundled demo**.
Or open this URL directly:

```text
file:///<checkout>/viewer/index.html?demo=partial_fill_then_cancel
```

The view opens paused at the start. Use the playback bar (below), the slider,
or click a timeline row. Add `&at=N` (0-based) to the URL to open at a given
position, or `&at=N,M,…` to seek through several positions in order within the
one loaded page (for example `&at=12,6` ends at 6 after visiting the end). Add
`&play=1` to start playing from there, and `&speed=X` (0.25, 0.5, 1, 2, 4 or 8)
to set the speed.

**Load synthetic example** (or `?demo=synthetic_partial_fill_then_cancel`) opens
the synthetic development fixture from issue #64. Its banner says **SYNTHETIC
trace**: it is hand-written, not a recording.

### Order flow (issue #67)

`viewer/replay_flow.js` computes the diagram from the trace, and the page draws it:
- **Nodes and paths.** These are the header's observed `connections`
  (docs/replay-format.md section 7), and only the participants those
  connections use. Each path has a direction, and the arrowhead points at the
  receiver. A pair with messages both ways gets two side-by-side paths. A
  headerless live stream derives the same paths from its events.
- **Exchange detail.** The exchange is one combined node unless the trace
  observed hops through a gateway or matching engine. Then those two are drawn
  separately inside a dashed Exchange box, and each event moves along its own
  hop (**Load synthetic gateway hops**). Declaring a participant does not
  draw it: it appears only if it was observed.
- **The dot.** It is the message at the playback position. Its colour shows the
  message type (legend under the diagram). Rejects and undecodable commands
  have a dashed path. A circle is a command and a square is a reply. Its label
  reads `Msg → seq N` for a command or `Msg ← seq N` for a reply. A new
  position's dot crosses its path in 60% of a playback step, between 0.15 and
  0.6 s, so it is faster at higher speeds. Any other redraw leaves it at rest.
  Pause, step and seek all show the dot of the new position, because the dot
  is read from the shared position.
- **Selecting.** Click a dot, or Tab to it and press Enter. Playback pauses and
  the event becomes the session's selection (`ReplaySession.selected()`).
  "Selected entry" then says "(selected in the order flow)". The selection
  ends when playback moves off that event.

### Timeline and inspector (issue #69)

- **The timeline** lists every entry in order, with its recorded offset. It
  follows playback: the current row is highlighted and later rows are dimmed.
- **Selecting an event.** A row, a diagram dot, and an entry in the inspector's
  lifecycle or Linked list all select an event the same way: playback pauses
  on that event and it becomes the shared selection. So clicking an event's
  row and clicking its dot give the same selection and the same inspector.
  "Selected entry" says where the selection came from.
- **The inspector** (`viewer/replay_inspect.js`) shows what the entry
  carries:
  - the message;
  - source and destination, by the same rule as the diagram;
  - sequence, observer and epoch;
  - client and client order IDs, always with their client, for example
    `Firm A #101`, because IDs are client-scoped;
  - exchange order and trade;
  - side, price, the quantities, and recorded time.

  A field the message doesn't carry is left out (an `InvalidCommand` has no
  IDs), never shown as blank. A capture `timeNs` above 2^53 is marked `≈`,
  because the browser rounds it. Gaps, statuses and checkpoints are described
  too. The raw line is under **Raw line**.
- **Order lifecycle** follows the contract's linking (docs/replay-format.md
  section 8), in order and per observer:
  - a `NewOrder` starts an order, so an ID reused after a reject is a new
    order;
  - a cancel or replace joins the order it targets, and its reject joins it
    too;
  - replies join by exchange order ID;
  - two observers' copies of one order are one lifecycle;
  - lifecycles never cross runs.

  For every order in the bundled and synthetic traces, the lifecycle equals
  the header's contract-checked `correlation.orders[].seqs`. **Linked** offers
  the other side of a fill's trade.

**Following the maker order.** Open the bundled demo at Firm A's
OrderAccepted, then click each lifecycle entry in turn: NewOrder,
OrderAccepted, OrderExecuted (Maker), CancelOrder, OrderCancelled. From the
fill, **Linked** goes to Firm B's taker report. `?demo=synthetic_replace_and_rejects`
shows replaces, rejects and an undecodable command.

### Market-data recovery (issue #71)

The **Market-data recovery** button (or `?demo=md_gap_recovery`) loads
`viewer/recordings/md_gap_recovery.jsonl`. It is a real capture over Aeron IPC
by `md_recovery_capture`, which uses the project's own publisher, order book
and `hft::md::Consumer`. It is a version 2 trace (docs/replay-format.md
section 11).

What happens in it:
1. The subscriber synchronizes from the initial snapshot. Then it applies
   seq 1.
2. It leaves the feed, and seq 2 is published while it is away.
3. It rejoins and receives seq 3. The consumer reports a gap ("sequence gap",
   expected 2, received 3). Its book goes **stale**: the last good book is
   kept and marked.
4. A snapshot at 2 arrives, and the buffered 3 is applied. The book is
   **recovered**: synchronized at 3, and equal to the exchange's book at 3.
5. Seq 4 is applied, and the subscriber is **current**.

What the page shows:
- The diagram has a subscriber column. Feed frames are diamond dots: blue
  for updates and purple for snapshot frames. The subscriber's box takes its
  status colour.
- The **Market data** panel shows, side by side, the subscriber's book and the
  exchange's book published at the same sequence. It shows whether they
  match, the gap and the counters.

Statuses come only from the recorded `book` lines (`viewer/replay_md.js`):
- **recovering**: no book yet;
- **stale**: after a failure;
- **recovered**: synchronized after being stale, at the latest published
  sequence;
- **current**: synchronized at the latest published sequence;
- **behind**: synchronized, but the exchange has published more.

The viewer never rebuilds a book from frames. The exchange-only panels are
hidden for a market-data-only trace. `?demo=synthetic_md_gap_recovery` has the
same shape with made-up times.

To capture it again, on Linux with a release build:

```sh
python3 -I scripts/md_recovery_package.py capture --build build/release \
  --out viewer/recordings/md_gap_recovery.jsonl --js viewer/recordings/md_gap_recovery.js
python3 -I scripts/md_recovery_package.py verify viewer/recordings/md_gap_recovery.jsonl \
  --js viewer/recordings/md_gap_recovery.js
```

`verify` prints `MD RECOVERY VERIFIED published=[0, 1, 2, 3, 4] missed=[2] gap
expected 2 received 3; snapshot at 2; recovered at 3; final 4; 4 books match
the exchange`. It checks all of the following from the recording alone:
- the missed sequences were published while the subscriber was away, and
  never received;
- there is exactly one stale "sequence gap" book, with that gap;
- a snapshot came between the gap and the recovery;
- every synchronized book equals the published one;
- the final book equals the last published one.

**Timing note.** A new Aeron IPC subscription joins at the slowest existing
subscriber's position, and the media driver updates that position on its
duty cycle. The capture therefore drains a keeper subscription, and it waits
200 ms before rejoining, so that the rejoin really skips seq 2. A slow
machine could still deliver seq 2. If it does, the capture fails its "a gap
happened" assertion. It never records a run without a gap.

### Playback (issue #66)

| Control | Key | Does |
| --- | --- | --- |
| **Restart** | <kbd>Home</kbd> | Back to the first entry. Keeps playing if it was. |
| **◀ Step** / **Step ▶** | <kbd>←</kbd> / <kbd>→</kbd> | One entry back or forward. Always pauses. |
| **Play** / **Pause** | <kbd>Space</kbd> | Plays from the position, one entry per second at 1×. At the end it stops. Play at the end starts again from the beginning. On a live stream, Pause freezes the view and Play replays the buffer, then returns to live; at the newest entry, Play just returns to live. |
| **Speed** | | 0.25× to 8×. Changing it keeps the progress toward the next entry. |
| Slider | <kbd>End</kbd> jumps to the end | Jumps to that entry. Keeps playing if it was. |
| Diagram dot (#67), timeline row, lifecycle or linked entry (#69) | <kbd>Tab</kbd> to it, <kbd>Enter</kbd> | Pauses there and selects that event (see Order flow, and Timeline and inspector, below). |

**One shared position.** Every panel reads the same playback position: the
diagram, timeline, book, trades, selected entry and lifecycle. So pausing,
restarting, stepping or seeking in either direction always shows exactly the
state of opening that position directly. Events recorded at the same time are
still separate entries, in file order. Seeking backward recomputes everything
from the recording, and carries nothing over from where you were.

**Playback time is not recorded time.** Playback runs on the viewer's own
clock: each entry takes one step, whatever its `timeNs`. The recorded time is
shown beside the position as `recorded +X µs (clock)`, the offset from the
run's first event on the **same clock**. It is never compared across clocks or
runs, and it never paces or reorders playback (docs/replay-format.md section 6).
Capture timestamps exceed 2^53, so a browser holds their offsets only to within
256 ns; the viewer marks those offsets with `≈`.

`viewer/replay_playback.js` keeps the controller free of timers. The page
feeds it measured elapsed time, in integer microseconds, so the same elapsed
time always reaches the same entry, however it is split into ticks.

**Opening a file.** Every file is checked against the replay trace contract
(`viewer/replay_contract.js`, docs/replay-format.md) before it replaces the
view:
- A file whose first line is a header is checked as a trace.
- A file without one is checked as a stream. A relay `--record` file has no
  header.

A file that fails stays out of the view. The page shows the first problem, with
its line, its code and what to do, and the previous replay stays on screen. For
example, a provisional 0.1 recording says to re-export it with
`scripts/replay_package.py`. A stored file is shown whole: the live view's
5,000-entry history cap does not trim it.

| Panel | Shows |
| --- | --- |
| Header line | The recording's scenario, capture time, commit and host, and what was verified when it was packaged. |
| Order flow (#67) | The participants and directed paths the trace **observed** (see Order flow below). The current message is a dot crossing its path. |
| Timeline | Every entry in order, with its recorded offset: commands, replies, book checks and tap status. The current row is highlighted, and a selected one outlined. Rows in the selected order's lifecycle are bold, and later rows are dimmed. |
| Book (#68) | The newest **confirmed** book at or before the current position: the best ask and best bid nearest each other, each price level with its total quantity and its orders in priority order (order, leaves quantity, owner). Between checkpoints it shows the previous checkpoint and lists every later event it doesn't reflect yet, by `seq` and message. It never derives an intermediate book from the messages, and before the first checkpoint it says there is no confirmed book. |
| Latest trade (#68) | The trade whose newest execution report is at or before the position. Its maker and taker come from the two reports grouped by `tradeId`. It shows "1 of 2" until both reports have arrived. |
| Trades (#68) | Every trade in the run up to the position, one row per trade, not one per report. A report repeated exactly (same recipient, order and trade) is counted once and noted. |

**Book evidence.** The recording's only book evidence is the checkpoints:
the exchange's own book, confirmed after each fixture step. The tap records no
market-data events, so the book changes only at checkpoints. Seeking to any
position, backward or forward, recomputes the book and trades from the
recording up to that position. Nothing is carried over from where you came
from.
| Selected entry (#69) | The inspector: the entry's fields, its order's lifecycle, linked entries and the raw line (see Timeline and inspector above). Following A's order gives NewOrder, OrderAccepted, OrderExecuted (Maker), CancelOrder, then OrderCancelled. |

The bundled files are:

- `viewer/recordings/partial_fill_then_cancel.jsonl` is the recording. It also
  opens with **Open replay file**.
- `viewer/recordings/partial_fill_then_cancel.js` is the same text wrapped as a
  script, because browsers do not let `file://` pages fetch files. It is
  generated by `scripts/replay_package.py`; don't edit it.

## Recording format

A recording is a trace in replay format version 1
([replay-format.md](replay-format.md), issue #64). `scripts/replay_package.py`
writes one and validates it against the contract before writing, and `verify`
validates it again before the fixture checks. The packager fills in the
contract's lines as follows:

| Line | Meaning |
| --- | --- |
| `{"type":"header",…}` | First line. `run`: `scenario`, `origin` `"captured"`, `capturedAt` (UTC) and `capturedWith`, the `fixture` path and SHA-256, `provenance` (the `source` commit and changed paths, the `build` type and compiler, the `host`) and `logs` (the exchange and trader result lines). `participants`: the fixture's clients, named from its description, and the exchange. `clocks` and `observers`: the exchange host's `CLOCK_REALTIME` and the exchange tap. `connections` and `correlation` (below). `notObserved`, and `verification`: the facts checked at packaging. |
| `{"type":"checkpoint","step":k,"afterSeq":n,"symbolId":1,"resting":[…],"source":…,"provenance":{…}}` | The book after fixture step `k`, placed right after that step's last reply (`seq` `n`). `provenance` gives the fixture path, the `book:` and `resting:` line numbers, the confirming exchange log line (`evidence`), and the command `seq` after which the exchange checked its book (`checkedAfterCommandSeq`). See the note below. |

**Observed connections only (issue #65).** The tap is inside the exchange, so
the recording observes two kinds of connection:

- **client N → exchange (`received`):** a command, recorded when the exchange
  has processed it.
- **exchange → client N (`sent`):** a reply, recorded when the exchange has
  published it.

`connections` lists each connection that occurs in the records, with its
message counts. `notObserved` names what the recording does not contain:

- client send and receive times;
- gateway and matching-engine hops inside the exchange;
- network or IPC transit.

`timeNs` is `CLOCK_REALTIME` on the exchange host, for display only. Order
comes from `seq`.

**Correlation (issue #65).** `correlation.orders` gives, for each accepted
order:

- its exchange `orderId`, with the client's `clientId` and `clientOrderId`;
- the `seqs` of every event about it: the NewOrder, the replies, the fills,
  and a cancel through `origClientOrderId`;
- its `tradeIds`;
- its `state`: `open`, `filled` or `cancelled`.

`correlation.trades` gives each `tradeId` with both execution reports: the
maker's and the taker's `seq`, `orderId`, `clientOrderId`, side and leaves
quantity. Records keep every identifier unchanged.

Both are computed from the records alone, by the contract's own rules. The
packager computes them with `replay_contract.derive()`. Every validator
recomputes them and rejects a trace whose header differs, so a connection or
link that wasn't observed can't be added. `verify` also checks the correlated
orders and trades directly against the fixture's `OrderAccepted` and
`OrderExecuted` identifiers.

**Where checkpoints come from.** The resting orders in a checkpoint are the
fixture's `resting:` lines. They count as observations, not assumptions:

- `local_exchange --fixture` compares its live book with exactly those lines
  after each step's command, and fails the run if any differ. The recording
  includes the run's `EXCHANGE BOOK OK steps=3` line.
- The packager also checks every checkpoint against the captured replies. Each
  resting order's quantity must match its latest reply, and every order missing
  from the book must have been filled or cancelled.

The tap has no book snapshot record. So between checkpoints the viewer shows
the previous checkpoint and marks it as not yet updated.

## Capture a fresh recording (clean checkout)

On the reference runtime (Ubuntu 24.04, with the prerequisites from
`docs/dependencies.md`), starting from a fresh clone:

```bash
cmake --preset release
cmake --build --preset release
bash scripts/event_tap.sh build/release capture
```

This command does the following:

1. Starts the native Aeron driver and then `local_exchange --fixture … --event-tap`
   (opt-in; off by default and in benchmarks).
2. Runs `scripted_trader` through the fixture.
3. Reads the finished run from the tap with `event_tap_reader`.
4. Packages and verifies it with `scripts/replay_package.py`.
5. Compares it with the bundled recording, ignoring capture times, process IDs
   and tap epochs.

It prints `REPLAY PACKAGED`, `REPLAY VERIFIED`, `REPLAY SAME` and
`EVENT TAP OK scenario=capture`, plus the log directory, and exits nonzero on
any mismatch. It does not modify the checkout.

To replace the bundled recording, give an output path:

```bash
bash scripts/event_tap.sh build/release capture viewer/recordings/partial_fill_then_cancel.jsonl
```

The `.js` file next to it is regenerated at the same time. This is the
repeatable export of #65: one command runs the acceptance scenario, captures
it, and exports and verifies it. An incomplete capture (a gap, a missing
record, or a run that didn't close cleanly) is refused with a
`REPLAY INVALID: …` message, and nothing is written.

**Tracing stays off in benchmarks.** `local_exchange` taps only with
`--event-tap`. Every benchmark path (`scripts/run_baseline.sh`,
`monitoring/benchmark.sh`, `scripts/experiment.py`) runs
`scripts/local_workload.sh`, which never passes it and fails a run whose
exchange log shows a tap. The header records
the commit and any uncommitted paths, so capture from a committed tree when you
can. To watch the run live instead, use the relay in `docs/live-replay.md`.

## Verify without running anything

```bash
python3 -I scripts/replay_package.py verify viewer/recordings/partial_fill_then_cancel.jsonl \
  --fixture tests/fixtures/acceptance/partial_fill_then_cancel.txt \
  --js viewer/recordings/partial_fill_then_cancel.js
python3 -I tests/replay_browser_check.py   # needs a local Chrome or Chromium
```

`verify` re-checks the following against the fixture alone:

- **Run:** one complete run with no gaps that ends `closed`.
- **Messages:** every command and reply in order, with all fixture fields as
  integers where required. The resting counts are 1, 1 and 0.
- **Trade:** trade 1 has two reports, one maker and one taker, both 4 @ 100.
- **Checkpoints:** each one is in place and equals the fixture's book, giving
  Sell 10@100, then Sell 6@100, then empty.
- **Header and script:** the header's claims match the recording, the fixture's
  hash hasn't changed, and the `.js` file is generated from the `.jsonl`.

The browser check opens the page from disk in headless Chrome at every position,
using a throwaway profile. At each position, it checks that all of these agree
with the fixture and with each other:

- the diagram's arrow;
- the highlighted timeline row;
- the book checkpoint and its levels;
- the latest trade;
- the maker order's lifecycle.

It also checks that an unsafe `demo` name is refused.

## Checks

| Test | Label | What it shows |
| --- | --- | --- |
| `replay_contract` | unit;replay | Issue #64. The producer's validator (`scripts/replay_contract.py`) on the shared conformance cases (`tests/fixtures/replay/conformance.json`): the expected code and line for each, every error code exercised. The synthetic fixture is labelled and valid, and the bundled capture satisfies the contract. `derive()` reproduces the header facts and still rejects other problems. The synthetic fixtures are fresh output of `make_synthetic.py`; replace and reject correlation and finer hops come out as specified. The command line reports OK, INVALID or usage. |
| `replay_flow` | unit;replay | Issue #67; registered only when Node.js is found. A trace without finer hops draws Firm A, Firm B and one exchange. Edges are the header's observed connections with their counts, and a headerless stream derives the same edges. Gateway and matching engine are drawn, inside the exchange, only when observed. Every event's dot lies on a graph edge, with its kind and direction, and follows the event's own hop. Opposite directions get separate lanes, and lines end outside the boxes. The dot follows play, pause, step and seek. Selection exposes the event, and is dropped on a new file or when playback moves. |
| `replay_inspect` | unit;replay | Issue #69; registered only when Node.js is found. The maker order is followed from acceptance through its fill to its cancel, from any step. Lifecycles equal the header correlation for all 6 orders. Client-scoped IDs: two clients' #101 stay apart, including a later cancel. An ID reused after a reject starts a new order. A cancel of an unknown order, and an InvalidCommand, stand alone. Two observers' copies make one lifecycle, and runs don't mix. The inspector's fields for a fill and a command are checked. No field of any entry in any trace is blank or `undefined`, and approximate capture times are marked. Fills link to the other side of their trade, from the same observer. Markers are described. A dot and the inspector describe the same event. Selecting by row or by dot gives the same object, and lifecycles grow with a live stream. |
| `replay_md` | unit;replay | Issue #71; registered only when Node.js is found. The recording is a valid version 2 trace, and it loads whole. The subscriber's statuses, in both the recording and the synthetic trace, run recovering, current, behind, current, behind, stale, recovered, behind, current. At the stale book, the sequence, the gap (expected 2, received 3) and the kept old book come from the recording, and "not subscribed" is shown while the subscriber is away. The recovered and final books equal the header's verification facts, and every synchronized position matches the exchange. A mismatching book is reported. The diagram has the subscriber path, feed dots on it, and no overlapping boxes in any layout; the exchange-only layout is unchanged. The inspector describes frames, books and subscription changes, with no blank fields. |
| `md_recovery_recording` | unit;replay;market-data | Issue #71. The bundled capture passes `verify`, as a captured version 2 trace with a 40-hex commit. These are rejected: a subscriber that received the missed update; a stale book for another failure; a recovered book that differs from the exchange's; a recovery without a snapshot; a subscriber that ends behind; edited header verification claims, an edited capture log, or a synthetic origin; a stale `.js`. The synthetic fixture has the recording's shape. Without `--capture`, the fresh-capture test is skipped. |
| `md_recovery_capture` | integration;replay;market-data | Issue #71. Runs the same test file with `--capture`: a fresh IPC capture by `md_recovery_capture`, packaged and verified. It must equal the bundled recording under `compare`, which ignores timing. Here a skip counts as a failure. |
| `replay_playback` | unit;replay | Issue #66; registered only when Node.js is found. One entry per step at each speed. The same elapsed time reaches the same position however it is split into ticks (down to 0.4 ms ticks). Pause, resume, end, play-at-end, restart, scrub, step and clamping. Speed changes keep the progress toward the next entry. Every path to every position (direct, played, stepped back, restarted and scrubbed) gives identical views, including the same-time execution reports. Playback ignores recorded timing, and recorded offsets stay within one clock domain. On a live stream, Play at the edge does nothing, and playback of the buffer returns to live. Invalid files are refused with their code, line and hint, leaving the view unchanged. Headerless streams load, and stored files are not trimmed. Every synthetic fixture loads whole, including two observers' own seq numbers. |
| `replay_contract_viewer` | unit;replay | Issue #64; registered only when Node.js is found. The viewer's validator (`viewer/replay_contract.js`) on the same cases, with the same codes and lines. It leaves parsed lines unchanged, and its messages name the line, field and code. |
| `replay_recording` | unit;replay | The bundled recording passes `verify`, as a version 1 trace, and it names a 40-hex commit. Missing reports, gaps, a disagreeing fill, an `exited` end, wrong resting counts, string numbers, moved or altered checkpoints, edited header claims, unobserved connections, altered correlation, a synthetic trace, a changed fixture and a stale `.js` are rejected. Re-packaging the bundled run's capture reproduces it exactly. Packaging refuses logs that disagree with the capture. `compare` ignores timing but not content. |
| `replay_viewer_model` | unit;replay | Registered only when Node.js is found. On the bundled recording: diagram flow order; book 10, 6, empty, using checkpoints only; the events a checkpoint doesn't reflect yet, and its orders; levels best price first and orders in priority order; one trade per pair of reports, with maker and taker; a repeated report counted once; seeking backward from the end restores each book and last trade, and matches a fresh model at every position; the paired trade 4@100 and the "1 of 2" state; the same views after seeking backward or forward as after stepping; the maker order's lifecycle; client-scoped IDs; runs that don't mix. |
| `event_tap_capture` | integration;replay | A fresh real run is captured, packaged and verified, and it matches the bundled recording. |
| `replay_browser` | integration;replay | Registered only when Chrome or Chromium is found; exit 77 counts as skipped. Runs the browser check above. It also checks, at every position: the trades list, the book's orders and the events not yet reflected. Six seek paths within one page (for example end → 6 and 0 → end → 8 → 4) must end in exactly the view of opening that position directly. Playback (#66): under Chrome's virtual time, `play=1&speed=8` plays to the end and stops there, paused, in the end's view. At 1× the same time leaves playback running mid-recording. The synthetic demo is labelled SYNTHETIC and shows each entry's recorded offset (the two execution reports both +1.200 µs). An unsafe demo name is refused on the page. Order flow (#67): at every position, the nodes are the combined exchange's, and the dot's event, edge, direction (circle or square) and kind class match the recording, with exactly one active edge. At each of the 16 entries of `synthetic_gateway_hops`, the gateway and matching engine are drawn and the dot is on that event's hop. `click=dot` and `click=dot-enter` pause 1× playback and select that event, and the dot rests instead of animating again. Without a click nothing is selected, and the dot animates. Inspector (#69): for each of the 8 events, clicking its timeline row (from the end) and clicking its dot give the same selection, position, inspector fields, lifecycle, links and selected row. The maker order is followed by clicking each lifecycle entry from its acceptance. The maker fill's inspector and its link to the taker report are checked. Every entry of `synthetic_replace_and_rejects` has no blank or `undefined` field, and the InvalidCommand shows only what it carries.. Market data (#71): at all 25 positions of the recovery recording, the subscriber status, its book and the exchange book, the match flag and the subscriber node status equal values computed independently from the trace. The statuses run recovering, current, behind, current, behind, stale, recovered, behind, current. The recovered book equals the recording's verification facts. The market-data panel is hidden for the exchange trace. |

## Provenance and verification of the bundled recording

See the "Exchange replay demo, issue #70" entry in `docs/verification.md`.
