# Aggregated market-data contract (issue #19)

Schema **422**, version **1**, namespace `hft.market_data.sbe`, is separate from
private trading schema 421. The wire contract and validated C++ codecs are
implemented alongside an opt-in local-exchange publisher and a client-side
consumer (`hft_market_data_consumer`, issue #21; see
[Consumer](#consumer-issue-21)). There is no snapshot-request server or recovery
service.
The single-symbol feed exposes aggregate open quantity per side and integer
price tick. It does not expose client IDs, order IDs, or FIFO queue position.
Trading protocol and matching-rule review markers remain unchanged.

## Wire format

The standard eight-byte little-endian SBE header contains uint16 block length,
template ID, schema ID, and version. All messages are fixed size and fit one
unfragmented Aeron payload on the publisher's Aeron IPC streams.
`hft::md::encode` overloads and `decode`/typed decoders use generated codecs;
generation from `schemas/market_data.xml` occurs only in the build tree.

| Template | ID | Body bytes | Fields in wire order (body offset:type) |
| --- | --- | --- | --- |
| LevelUpdate | 1 | 45 | sessionId 0:u64, symbolId 8:u32, sequence 12:u64, updateIndex 20:u32, updateCount 24:u32, side 28:u8, priceTicks 29:i64, quantity 37:u64 |
| SnapshotBegin | 2 | 32 | sessionId 0:u64, symbolId 8:u32, snapshotId 12:u64, sequence 20:u64, levelCount 28:u32 |
| SnapshotLevel | 3 | 41 | sessionId 0:u64, symbolId 8:u32, snapshotId 12:u64, levelIndex 20:u32, side 24:u8, priceTicks 25:i64, quantity 33:u64 |
| SnapshotEnd | 4 | 32 | sessionId 0:u64, symbolId 8:u32, snapshotId 12:u64, sequence 20:u64, levelCount 28:u32 |

- Identifier values are 1 through the corresponding unsigned maximum minus
  one. Unsigned maxima are SBE null sentinels and are rejected.
- Prices are 1 through INT64_MAX. Quantities are instrument units, never lots
  or floating-point values; valid positive values are 1 through UINT64_MAX-1.
- Side is Buy=1 or Sell=2; other values are rejected.
- LevelUpdate quantity zero deletes the level (including an already absent
  level). Positive quantity **sets** the absolute aggregate; it is not a delta.
- An update's sequence and updateCount are positive. updateIndex starts at zero
  and must be smaller than updateCount.
- Snapshot sequence and levelCount may be zero. SnapshotLevel quantity is
  positive; its zero-based levelIndex must be below the enclosing levelCount.
  Snapshot identity/index/count coherence is a consumer state check, not a
  single-frame codec check.

## Sessions, batches, and ordering

A feed is identified by its configured source, sessionId and symbolId, separately
from Aeron's transport session IDs. A publisher must allocate a nonreused session
ID on restart; the local publisher durably reserves IDs as described below.
A consumer learns the expected session from that trusted source/recovery exchange,
not merely from arbitrary packets. IDs have no numerical recency ordering.

Sequence starts at 1 and increases once per matching command that changes the
visible aggregate book. Commands with no visible change emit no batch. Use the
post-command quantities, coalescing multiple changes to the same side/price into
one update. Every batch carries a common sequence and updateCount. Send indexes
0 through count-1 in order, bids by descending price then asks by ascending price.
Each side/price appears at most once. Private trading-event count/order does not
set market-data sequence numbers.

Stage an entire batch and apply it atomically. A consumer must not expose an
intermediate crossed or partially updated book. A completed book must have no
zero-quantity levels and best bid must be strictly below best ask when both exist.
Sequence UINT64_MAX-1 is the final representable sequence. Never wrap; establish
a new session and snapshot before publishing another book change.

## Atomic snapshots and recovery

Capture a snapshot at a completed command boundary. Its sequence S covers all
visible changes through S; S=0 represents the initial empty book. Snapshot IDs
are nonreused within a session. Begin/end repeat the same session, symbol,
snapshot ID, sequence, and count. Between them, send exactly levelCount positive
levels with indexes 0..count-1 in the same canonical order as updates. An empty
snapshot consists of begin/end with count zero. Duplicate levels, missing or
repeated indexes, interleaved snapshots, mismatched boundaries and crossed books
invalidate the snapshot. Incrementals may arrive during snapshot delivery.

A consumer must:

1. Subscribe to incrementals before requesting a snapshot from the same source.
2. Mark the existing complete book stale and stage snapshot data separately.
   Buffer incrementals without exposing partially reconstructed state.
3. Validate the complete snapshot and discard buffered batches through S.
4. Replay complete contiguous batches starting at S+1. Preserve batch ordering
   and atomicity. A gap prevents declaring the recovered book synchronized.
5. Publish the new coherent state only after validation. Retain a previous book
   solely as explicitly stale data when recovery fails.

No snapshot-request wire message or live recovery service is introduced here.
The future service must ensure its returned S covers the point at which
incremental subscription became active, or permit another bounded retry.

## Failure and resource policy

- Ignore sequences already applied in the active session. While staging a
  batch, tolerate an identical repeated index; a conflicting duplicate fails.
- A skipped sequence/index, changed count, repeated level, malformed frame,
  incomplete snapshot/batch deadline, or resource-limit breach invalidates
  synchronization. Discard staging and begin a fresh recovery attempt.
- Retired-session traffic cannot overwrite current state. A genuinely new
  session invalidates synchronization and requires source selection plus a new
  snapshot. Never combine sessions or accept a new session solely by numeric ID.
- Require explicit finite limits for snapshot/book levels, batch updates,
  buffered recovery updates, and snapshot/batch durations. Check limits before
  allocating storage from wire counts. Overflow or timeout must be visible,
  never silently evict updates or extend a deadline on partial progress.
- This contract provides detection and recovery rules, not durable delivery,
  exactly-once processing, or a gap-free live service.

The test-only model uses configurable count limits (default 1024) and one-second
injected-clock deadlines; it remains a test oracle. The production consumer's
limits are listed under [Consumer](#consumer-issue-21).

## Validation and compatibility

Codecs check header presence, schema/template/version, full frame length and
known block length **before** wrapping a generated decoder. They validate all
field ranges on encoding and decoding and report invalid input using
`std::invalid_argument`. Domain structs reside in `hft/market_data.hpp`; the
`hft_market_data` target has no transport dependency.

Version 1 requires exact body sizes. Versions below 1 fail. A future version
may append fields to a known template; the current decoder requires at least the
known prefix, an exact match between advertised block length and frame length,
and valid known fields. Unknown templates/enums fail. Existing fields and enum
values cannot be repurposed; incompatible changes need a separate schema.
No generated file is hand-edited and no schema-421 bytes or template IDs change.

Tests cover golden bytes, malformed frames, boundaries, compatibility, atomic
snapshots/batches, recovery overlap, duplicates, gaps, resets, resource limits,
and reconciliation with the existing order book. Native-driver publication tests additionally cover frame order, snapshot overlap,
backpressure recovery, bounded failure, and opt-in exchange integration.

## Local publisher and resource ownership

`local_exchange --md-session-state /absolute/persistent/path/feed-state` enables
schema-422 publication for symbol 1. Configure the driver and trading routes as
in [local trading](../operations/local-trading.md). The state directory must already exist.
Market data is disabled by default. The wire schema and dependency pins are unchanged.

| Exchange option | Default | Meaning |
| --- | --- | --- |
| `--md-incremental-stream` | 3001 | Ordered LevelUpdate batches on `aeron:ipc` |
| `--md-snapshot-stream` | 3002 | SnapshotBegin/Level/End on `aeron:ipc` |
| `--md-snapshot-interval-ms` | 1000 | Delay after one snapshot completes before capturing another; 1..60000 |
| `--md-max-orders` | 65536 | Maximum live orders after a completed command |
| `--md-max-levels` | 4096 | Maximum aggregate side/price levels |
| `--md-max-updates` | 8192 | Maximum changed levels in one batch |

Streams must be positive and distinct from each other and all four trading
streams. Limits are positive integers up to INT32_MAX and must fit available
startup memory. All `--md-*` options require `--md-session-state`; trader tools do
not accept them. A publisher requires a subscriber on each feed stream to make
progress; no artificial reverse stream is registered.

`hft_market_data_publisher` has no Aeron dependency. Its noncopyable, single-owner
`md::Publisher` consumes exactly one completed command's ordered exchange-event
batch via `process`. It supports the current engine's acceptance, paired
maker/taker execution, cancellation, replacement, and rejection events. A batch
starting with OrderReplaced (issue #38) moves the order to its new price and
open quantity, then applies any maker/taker pairs in which it is the taker
(matching-rules.md M-31); a terminal replace (leaves 0) must have no fills.
An inconsistent batch fails the feed. Processing an empty batch is a no-op. Call
`drain_updates` before processing the next command or capturing a snapshot.
Callbacks must send the supplied frame completely or throw, and must not reenter
the publisher. `capture_snapshot` starts one immutable snapshot;
`drain_snapshot_frame` delivers at most one frame per call. A callback exception,
inconsistent batch, overflow, or capacity breach permanently fails this instance.
The caller must stop publication and establish a new session before restarting.

Live orders use preallocated sorted vectors. The publisher retains accepted
limit prices and final leaves quantities, rebuilds bounded aggregate levels,
and compares them with the previous command boundary. Fills at the same price
coalesce, and a taker's execution price never changes its remaining resting
limit price. No-change commands do not advance the feed sequence. Storage for
live orders, both aggregate images, updates, and an immutable snapshot is reserved
at startup; processing, snapshot capture/draining, and fixed-size codec encoding
introduce no application allocations or synchronous logging on successful paths.
An extra temporary order slot permits a fully filled incoming taker when live
order capacity is full. Failure diagnostics may allocate. This is a bounded
correctness implementation, with no throughput or latency acceptance claim;
the existing engine's own allocations are unchanged.

The exchange publishes incrementals after matching commits each command and
before routing private replies, with one absolute `--timeout-ms` deadline shared
by that command's feed batch and replies. It captures an initial empty snapshot
at sequence 0, then periodic snapshots at completed command boundaries. At most
one snapshot frame is sent per exchange-loop iteration; subsequent commands can
publish incrementals while the captured snapshot is delivered. Each whole
snapshot has a single `--timeout-ms` deadline, including time spent servicing
commands and private replies. Partial progress never resets this deadline, and
the next periodic interval begins only after the previous end frame succeeds.
Idle snapshots do not extend the existing command-idle timeout.

`hft_market_data_transport` owns publication-only Aeron resources. It retries
NOT_CONNECTED, BACK_PRESSURED, and ADMIN_ACTION with the same encoded frame until
the supplied deadline. Timeout, closed/max-position publications, and asynchronous
client errors fail the transport permanently. Any feed failure stops the exchange
with a feed-specific diagnostic and nonzero exit. A command may already have
changed matching state, and some feed frames/private replies may already have
been accepted: there is no rollback, automatic replay, or same-session retry
after failure. Consumers must treat incomplete batches/snapshots as stale.

## Persistent sessions

`md::FeedSession` holds an exclusive, nonblocking lock on `PATH.lock` for the
publisher lifetime. A missing PATH reserves session 1; an existing PATH contains
the next unused session ID as decimal ASCII followed by one newline. Startup
writes the following ID to a sibling temporary file, fsyncs it, atomically renames
it over PATH, and fsyncs the parent directory **before** exposing the reserved ID.
A failed startup can consume an ID; skipped IDs are safe. UINT64_MAX is stored
only as the exhausted marker after reserving UINT64_MAX-1, and is never published.
Snapshot IDs start at 1 per session and never wrap; feed sequences also never wrap.

Use one stable state path per configured feed source on a local persistent
filesystem supporting flock, atomic rename, and file/directory fsync. Do not
unlink or replace the lock file, delete/restore/copy the counter, or move the
source between independent state files: those actions can reuse session IDs.
Malformed state, symlinks/nonregular state or lock files, concurrent ownership,
identifier exhaustion, and persistence failures prevent startup. Crash-left
temporary files are unused and can be removed when the publisher is stopped.
There are no per-command disk writes or matching-state persistence guarantees.

Consumers must obtain the expected session from a trusted source configuration;
packets do not establish trust or numerical recency. Subscribe to incrementals
before selecting a complete periodic snapshot whose boundary covers subscription
activation, then replay contiguous later batches. Periodic snapshots provide a
capture opportunity, not a request/acknowledgment or a gap-free recovery service.
Validation, bounded buffering, and resubscription remain consumer responsibilities.

## Consumer (issue #21)

`hft::md::Consumer` (`cpp/trader/include/hft/market_data_consumer.hpp`) rebuilds
one symbol's aggregate book from the rules above. It does no I/O: feed it frames
with `on_frame(bytes, now)` (or decoded messages with `on_message`) and call
`tick(now)` regularly with a steady clock, even when nothing arrives.
`md::Subscriptions` (`hft/market_data_transport.hpp`) is the matching Aeron
reader: it subscribes to incrementals before snapshots and hands over one whole
frame per `poll`. Fragmented or oversized frames are reported as invalid; pass
them to `on_malformed`.

- **State.** The consumer starts `recovering`. `synchronized()` means the book
  is coherent at `sequence()`. `stale()` means an older book is kept for
  display only. `levels()` is in canonical order; `bids()`, `asks()`,
  `best_bid()` and `best_ask()` are views of it.
- **Recovery.** While recovering, incrementals are buffered. A valid snapshot
  at S is used only if the first buffered update after S is batch S+1, index 0
  (or nothing is buffered). Otherwise it is counted in `snapshots_not_covering`
  and the consumer waits for the next one. Buffered batches are replayed on a
  scratch copy, and the book is swapped in only when that succeeds. A trailing
  partial batch continues to stage after synchronizing.
- **Minimum sequence.** A recovered book is published only if snapshot plus
  replay reaches the session's minimum: the last committed sequence, or the
  highest update recovery had to discard (after a gap, timeout, overflow or
  failed replay). An older snapshot is counted in `snapshots_not_covering` and
  the consumer waits for a newer one, so the book never moves backwards or skips
  an update it knows happened. Timeouts and retries never lower the minimum;
  `select_session` resets it. Replayed batches count in `batches_applied` only
  once the recovered book is committed.
- **Cross-check.** While synchronized, a snapshot whose S equals `sequence()`
  (with no batch partly staged) is compared to the book. A match counts in
  `cross_checks_passed`. A mismatch adopts the snapshot and is counted in
  `cross_check_mismatches`. Any other snapshot is skipped.
- **Sessions.** The session comes from trusted configuration (constructor or
  `select_session`). Frames from retired sessions are ignored. Frames from any
  other unknown session mark the book stale but are never adopted. After an
  exchange restart, the operator or launcher must call `select_session(new_id)`.
  Up to 16 retired sessions are remembered.
- **Failures.** Every failure path increments a counter in `stats()` and sets
  `last_failure()` (a static string). Recovery then restarts; nothing throws on
  feed input.

Default `ConsumerLimits`:

| Limit | Default |
| --- | --- |
| Book or snapshot levels | 4096 |
| Updates in one batch | 8192 |
| Buffered updates during recovery | 65536 |
| Recovery deadline (no usable snapshot) | 5 s |
| Snapshot begin-to-end deadline | 2 s |
| Batch first-to-last update deadline | 1 s |

All storage is reserved in the constructor, and wire counts are checked against
these limits before any storage is used. Steady-state processing does not
allocate or log.

Run `ctest --preset debug -R 'market_data|local_trading_options' --output-on-failure`
for publisher, allocation, codec/model, option, and native-driver tests. The IPC
launcher retains logs under `build/<preset>/logs/market-data-ipc.*`.

A replay of a real gap and snapshot recovery, captured through this consumer,
is in docs/operations/replay-demo.md ("Market-data recovery", issue #71).
