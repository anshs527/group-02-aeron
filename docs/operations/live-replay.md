# Local live replay viewing (issue #72)

Watch the exchange's commands and replies in a browser while it runs locally,
pause or rewind recent history, and return to live. The same files open offline.
Nothing is hosted: everything runs on the local machine and binds to loopback.

The prerequisite replay issues (#64 trace format, #65 capture, #66–#69 viewer,
#70 packaged demo) were not merged when this was implemented. The record, gap
and status lines below use the acceptance-fixture vocabulary
(`tests/fixtures/acceptance/README.md`). They are now the body lines of replay
trace format version 1 (issue #64, [replay-format.md](../architecture/replay-format.md)). A
live stream is a trace without its header line. The packaged demo (#70, [replay-demo.md](replay-demo.md)) adds
minimal order-flow, book, trade and order-lifecycle panels to the same viewer,
plus a verified bundled recording; the full #66–#69 views remain open.

## Pieces

```
local_exchange --event-tap /dev/shm/…   (opt-in; off by default and in benchmarks)
      │ shared-memory ring on tmpfs: fixed size, never waits, oldest overwritten
      ▼
event_tap_reader --tap /dev/shm/… --follow     (separate process; JSON lines)
      │ pipe
      ▼
python3 -I scripts/replay_live.py [--record replay.jsonl]   (stdlib, 127.0.0.1)
      │ Server-Sent Events, Last-Event-ID resume, bounded history
      ▼
viewer/index.html in a browser            (also opens stored files from file://)
```

### Exchange tap (`cpp/common/include/hft/event_tap.hpp`)

- Off unless `local_exchange` is given `--event-tap PATH`. The path must be
  absolute and on tmpfs (for example `/dev/shm`). `--event-tap-capacity N` sets
  the ring size, from 16 to 1048576 records (default 65536, about 8.9 MB).
- The exchange creates the file before it waits for clients, faults every page
  in, and prints `EXCHANGE EVENT TAP path=… capacity=…`. If the file can't be
  created, the exchange fails at startup instead of silently not streaming.
- Each processed command is written after the gateway and the book have handled
  it, together with the live-order count (`resting`). Each event is written after
  `send_event` has published it. So the record order is the exchange's real
  processing order: a command, then its replies in send order.
- Writing is a seqlock store into preallocated shared memory. It makes no system
  call and no allocation, and it never waits. When the ring is full, the oldest
  records are overwritten. Readers detect this from the sequence numbers.
- The exchange never reads anything back. So a slow, stopped, crashed or missing
  reader, relay or browser can't block or slow trading. The only extra cost,
  paid only when the tap is on, is the record copy and a second decode of each
  command frame for its fields.
- A restarted exchange writes a new file under a temporary name and renames it
  over the path. Readers of the old file see it closed (clean exit) or its
  writer gone (crash), never a mix of the two runs' records.

### Reader (`event_tap_reader`)

`event_tap_reader --tap PATH [--follow] [--from-latest] [--poll-ms N] [--open-timeout-ms N]`
prints one JSON object per line:

| Line | Meaning |
| --- | --- |
| `{"seq":1,"epoch":…,"timeNs":…,"from":1,"msg":"NewOrder",…,"resting":1}` | A command from client route 1, with the live orders after it. |
| `{"seq":2,"epoch":…,"timeNs":…,"to":1,"msg":"OrderAccepted",…}` | An event sent to client route 1. |
| `{"type":"gap","epoch":…,"fromSeq":3,"toSeq":9,"missed":7}` | Records overwritten before this reader got to them. |
| `{"type":"status","state":"open","epoch":…,"pid":…,"capacity":…,"last":…}` | A tap file was opened; `seq` starts again at 1 for each epoch. |
| `{"type":"status","state":"closed"\|"exited"\|"replaced"\|"waiting",…}` | The writer shut down cleanly, died without closing, or was replaced by a restart; or no tap exists yet. |

Message and field names are the fixture's. `msg` is one of `NewOrder`,
`CancelOrder`, `ReplaceOrder`, `InvalidCommand` (a frame the gateway rejected
because it couldn't be decoded), `OrderAccepted`, `OrderRejected`,
`OrderCancelled`, `OrderExecuted` or `OrderReplaced`. Prices are integer ticks
and quantities are integer units. `timeNs` is `CLOCK_REALTIME` at capture: use
it for display only, and use `seq` for order.

Records and gaps carry the writer's `epoch`, the same value as in the `open`
status. So a consumer that misses an `open` status, for example inside a relay
gap after a reconnect, can still tell that `seq` started again. Files written
before `epoch` was added still load; they rely on the `open` status alone.

Once the writer has stopped (closed, exited or replaced), the reader drains
the whole retained ring before it prints the terminal status or moves to a new
file. It reads in batches of 4096 records and checks for SIGINT/SIGTERM
between batches.

Without `--follow`, the reader prints what the file holds and its final status,
then exits. That is how a finished run is read offline. With `--follow`, it
keeps reading and moves to the new file when the exchange restarts. If its
output pipe closes, it exits with status 1.

### Relay (`scripts/replay_live.py`)

```bash
build/debug/bin/event_tap_reader --tap /dev/shm/hft-tap/exchange.tap --follow --open-timeout-ms 600000 \
  | python3 -I scripts/replay_live.py --port 8072 --record /tmp/replay.jsonl
# open http://127.0.0.1:8072/
```

- Python standard library only. It accepts loopback `--host` values only.
- `--buffer N` (default 10000) is the bounded history kept for reconnecting
  browsers. Each browser connection also has a bounded queue (`--client-queue`,
  default 2000). A browser that falls behind is disconnected rather than allowed
  to block the relay.
- Every message carries an SSE `id`. A browser resumes with `Last-Event-ID` and
  gets the next line, so nothing is repeated or lost. If what it needs is no
  longer buffered, or doesn't fit its queue, it first receives a single
  `{"type":"gap","source":"relay","fromId":…,"toId":…,"missed":…}`. The gap
  runs exactly from the line after `Last-Event-ID` to the line before the first
  one delivered, and it takes one queue slot. For example, with 20 lines,
  `--buffer 10`, `--client-queue 4` and `Last-Event-ID: 0`, the browser gets a
  gap of lines 1–17 (`missed` 17), then lines 18–20.
- Socket writes are bounded by `--write-timeout-ms` (default 5000). A
  connection that stops reading is closed when a write times out, even before
  its queue fills, and its subscription is always removed. That includes a
  failure while the response headers are being written.
- Heartbeat comments every `--heartbeat-ms` keep disconnect detection prompt.
- `--record FILE` appends every received line unchanged: a stored replay. The
  relay's own `relay-input-ended` status is streamed but not recorded.
- `/status` reports the buffer bounds and open connections. It also counts the
  connections dropped for a full queue (`closedSlowConnections`) and for a
  write timeout (`closedStalledConnections`).

### Viewer (`viewer/index.html`, `viewer/replay_view.js`)

- Served by the relay, it follows the stream live. Pause, the step buttons and
  the slider move through the buffered history (rewind and forward). Play
  replays the buffer from the position and returns to live when it catches up.
  **Return to live** follows the stream again. The controls are described in
  [replay-demo.md](replay-demo.md) ("Playback", issue #66).
- Duplicate and break accounting is per observer, because each observer
  numbers its own events (replay-format.md).
- The browser's history is bounded (5000 entries). Trimming is counted and shown.
- Warnings show and never hide: disconnected (with automatic retry),
  overwritten events (tap gaps), relay gaps, unexplained sequence breaks,
  ignored duplicates, unreadable messages, and a writer that closed, exited or
  restarted.
- Offline: open `viewer/index.html` from disk and use **Open replay file** on a
  `--record` file, a saved history, or `event_tap_reader` output. Live and
  offline use the same model (`ReplayModel`), so a stored replay produces the
  same view as the stream that recorded it. **Save buffered history** writes
  that same format.
- Each opened file is parsed into a fresh model. The model replaces the current
  view only if the whole file parses; a bad file leaves the current session as
  it was. Opening a file closes the live stream, so playback never mixes with
  live events.
- The viewer loads no external resources.

## Benchmarks

The tap is never enabled in measured runs. `scripts/local_workload.sh`, which
`scripts/run_baseline.sh` uses for every trial, fails a run whose exchange log
contains `EXCHANGE EVENT TAP`. The workload scripts never pass `--event-tap`.

## Checks

| Test | Label | What it shows |
| --- | --- | --- |
| `event_tap` | unit;replay | The reader tool drains a stopped 4,500-record ring (more than one 4,096-record batch) completely and in order before printing `closed`, both one-shot and with `--follow`; records and gaps carry the epoch. Fixture-named JSON for every message kind; write order; one exact gap after overwrites; a concurrent reader never returns a torn record and accounts for every sequence; invalid paths, capacities, non-tmpfs and foreign files are rejected; closed, exited (crashed child) and replaced states. |
| `local_trading_options` | unit | `--event-tap` is exchange-only, absolute and off by default; capacity bounds; a capacity without a tap is an error. |
| `replay_live_relay` | unit;replay | Resume without duplicates or losses; a relay gap when resuming past the buffer; one exact gap (1–17, then 18–20) when both the history and the queue truncate; a stalled connection is closed by the write timeout while another keeps receiving every line; a stalled browser is dropped without blocking others; the recording equals the stream; serves the viewer; refuses non-loopback. |
| `replay_viewer_model` | unit;replay | Registered only when Node.js is found. A reconnect across an exchange restart is recognized from the epoch when the `open` status is missing, and epoch-less files still work; each file loads into a fresh model that replaces the previous one and closes the stream; a file that fails to parse leaves the session unchanged. Live, pause, rewind and return to live; bounded history; gap, break and duplicate accounting; disconnect, exit and restart warnings; a stored replay loads to the same state as the live stream. |
| `event_tap_acceptance` | integration;replay | The real partial-fill-then-cancel run, read from the tap, matches the fixture's 3 commands and 5 replies in order, with resting counts 1, 1, 0 and a closed status. |
| `event_tap_stalled-reader` | integration;replay | With the reader stopped for a whole workload on a 16-record tap, the exchange and trader finish with matching counts. The resumed reader accounts for every record exactly once. |
| `event_tap_live-relay` | integration;replay | Two exchange runs on one path (restart, new epoch, `seq` from 1). SSE resume continues at the next id. The recording equals the stream and matches the fixture for both runs. A resume past the buffer reports a relay gap. After the relay is killed, a third run completes and the reader exits on the closed pipe. |
| `local_workload_*` | integration;workload | Each run also asserts the tap is off. |

Not checked automatically: rendering and interaction in a real browser. The
reference container has no browser, and no browser automation is set up.
