# Exchange replay demo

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

The viewer accepts [trading and market-data traces](../architecture/replay-format.md). Use the controls to play, pause, step, inspect a fill or replay a gap recovery.

## Present the bundled recording (offline)

Open `viewer/index.html` from disk in a browser and click **Play example order**.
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
the synthetic development fixture. Its banner says **SYNTHETIC
trace**: it is hand-written, not a recording.

### Order flow

`viewer/replay_flow.js` computes the diagram from the trace, and the page draws it:
- **Nodes and paths.** These are the header's observed `connections`
  (docs/architecture/replay-format.md section 7), and only the participants those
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

### Timeline and inspector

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
- **Order lifecycle** follows the contract's linking (docs/architecture/replay-format.md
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

### Market-data recovery

The **Market-data recovery** button (or `?demo=md_gap_recovery`) loads
`viewer/recordings/md_gap_recovery.jsonl`. It is a real capture over Aeron IPC
by `md_recovery_capture`, which uses the project's own publisher, order book
and `hft::md::Consumer`. It is a version 2 trace (docs/architecture/replay-format.md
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

### Playback

| Control | Key | Does |
| --- | --- | --- |
| **Restart** | <kbd>Home</kbd> | Back to the first entry. Keeps playing if it was. |
| **◀ Step** / **Step ▶** | <kbd>←</kbd> / <kbd>→</kbd> | One entry back or forward. Always pauses. |
| **Play** / **Pause** | <kbd>Space</kbd> | Plays from the position, one entry per second at 1×. At the end it stops. Play at the end starts again from the beginning. On a live stream, Pause freezes the view and Play replays the buffer, then returns to live; at the newest entry, Play just returns to live. |
| **Speed** | | 0.25× to 8×. Changing it keeps the progress toward the next entry. |
| Slider | <kbd>End</kbd> jumps to the end | Jumps to that entry. Keeps playing if it was. |
| Diagram dot, timeline row, lifecycle or linked entry | <kbd>Tab</kbd> to it, <kbd>Enter</kbd> | Pauses there and selects that event (see Order flow, and Timeline and inspector, above). |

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
runs, and it never paces or reorders playback (docs/architecture/replay-format.md section 6).
Capture timestamps exceed 2^53, so a browser holds their offsets only to within
256 ns; the viewer marks those offsets with `≈`.

`viewer/replay_playback.js` keeps the controller free of timers. The page
feeds it measured elapsed time, in integer microseconds, so the same elapsed
time always reaches the same entry, however it is split into ticks.

**Opening a file.** Every file is checked against the replay trace contract
(`viewer/replay_contract.js`, docs/architecture/replay-format.md) before it replaces the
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
| Order flow | The participants and directed paths the trace **observed** (see Order flow above). The current message is a dot crossing its path. |
| Timeline | Every entry in order, with its recorded offset: commands, replies, book checks and tap status. The current row is highlighted, and a selected one outlined. Rows in the selected order's lifecycle are bold, and later rows are dimmed. |
| Book | The newest **confirmed** book at or before the current position: the best ask and best bid nearest each other, each price level with its total quantity and its orders in priority order (order, leaves quantity, owner). Between checkpoints it shows the previous checkpoint and lists every later event it doesn't reflect yet, by `seq` and message. It never derives an intermediate book from the messages, and before the first checkpoint it says there is no confirmed book. |
| Latest trade | The trade whose newest execution report is at or before the position. Its maker and taker come from the two reports grouped by `tradeId`. It shows "1 of 2" until both reports have arrived. |
| Trades | Every trade in the run up to the position, one row per trade, not one per report. A report repeated exactly (same recipient, order and trade) is counted once and noted. |

**Book evidence.** The recording's only book evidence is the checkpoints:
the exchange's own book, confirmed after each fixture step. The tap records no
market-data events, so the book changes only at checkpoints. Seeking to any
position, backward or forward, recomputes the book and trades from the
recording up to that position. Nothing is carried over from where you came
from.
| Selected entry | The inspector: the entry's fields, its order's lifecycle, linked entries and the raw line (see Timeline and inspector above). Following A's order gives NewOrder, OrderAccepted, OrderExecuted (Maker), CancelOrder, then OrderCancelled. |

The bundled files are:

- `viewer/recordings/partial_fill_then_cancel.jsonl` is the recording. It also
  opens with **Open replay file**.
- `viewer/recordings/partial_fill_then_cancel.js` is the same text wrapped as a
  script, because browsers do not let `file://` pages fetch files. It is
  generated by `scripts/replay_package.py`; don't edit it.

## Recording format

A recording is a trace in replay format version 1
([replay-format.md](../architecture/replay-format.md)). `scripts/replay_package.py`
writes one and validates it against the contract before writing, and `verify`
validates it again before the fixture checks. The packager fills in the
contract's lines as follows:

| Line | Meaning |
| --- | --- |
| `{"type":"header",…}` | First line. `run`: `scenario`, `origin` `"captured"`, `capturedAt` (UTC) and `capturedWith`, the `fixture` path and SHA-256, `provenance` (the `source` commit and changed paths, the `build` type and compiler, the `host`) and `logs` (the exchange and trader result lines). `participants`: the fixture's clients, named from its description, and the exchange. `clocks` and `observers`: the exchange host's `CLOCK_REALTIME` and the exchange tap. `connections` and `correlation` (below). `notObserved`, and `verification`: the facts checked at packaging. |
| `{"type":"checkpoint","step":k,"afterSeq":n,"symbolId":1,"resting":[…],"source":…,"provenance":{…}}` | The book after fixture step `k`, placed right after that step's last reply (`seq` `n`). `provenance` gives the fixture path, the `book:` and `resting:` line numbers, the confirming exchange log line (`evidence`), and the command `seq` after which the exchange checked its book (`checkedAfterCommandSeq`). See the note below. |

**Observed connections only.** The tap is inside the exchange, so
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

**Correlation.** `correlation.orders` gives, for each accepted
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
`docs/development/dependencies.md`), starting from a fresh clone:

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
repeatable export of the event tap: one command runs the acceptance scenario, captures
it, and exports and verifies it. An incomplete capture (a gap, a missing
record, or a run that didn't close cleanly) is refused with a
`REPLAY INVALID: …` message, and nothing is written.

**Tracing stays off in benchmarks.** `local_exchange` taps only with
`--event-tap`. Every benchmark path (`scripts/run_baseline.sh`,
`monitoring/benchmark.sh`, `optimizer/experiment.py`) runs
`scripts/local_workload.sh`, which never passes it and fails a run whose
exchange log shows a tap. The header records
the commit and any uncommitted paths, so capture from a committed tree when you
can. To watch the run live instead, use the relay in `docs/operations/live-replay.md`.

## Verify the recording without launching the exchange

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

## Replay checks

Run `ctest --preset release -L replay --output-on-failure` after a Release build. CMake registers the JavaScript tests when Node.js is available and the browser test when it finds Chrome or Chromium. Browser exit code 77 indicates a skipped check.

| Area | Coverage |
|---|---|
| Trace contracts | `replay_contract` and `replay_contract_viewer` check the Python and JavaScript validators against shared conformance cases. |
| Bundled evidence | `replay_recording` and `md_recovery_recording` verify the captured order sequence and recovery trace. The JSONL files hold the evidence. Their JavaScript companions let the viewer load it from disk. |
| Viewer | `replay_viewer_model`, `replay_flow`, `replay_inspect`, `replay_playback` and `replay_md` test the diagram, lifecycle, controls, trades and book state. |
| Browser | [End-to-end check](../../tests/replay_browser_check.py) compares rendered positions, seeks, links, playback speeds and market-data recovery against expected results. |
| Fresh captures | `event_tap_capture` and `md_recovery_capture` exercise native IPC. Additional tap and relay tests cover stalled readers, live streaming and event loss. |

The recording header identifies the original capture. See the [verification record](../development/verification.md) for the checks run on the submission.
