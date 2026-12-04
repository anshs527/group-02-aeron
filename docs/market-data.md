# Aggregated market-data contract (issue #19)

Schema **422**, version **1**, namespace `hft.market_data.sbe`, is separate from
private trading schema 421. This implements the wire contract and validated
C++ codecs, not a live publisher, consumer, snapshot server, or recovery service.
The single-symbol feed exposes aggregate open quantity per side and integer
price tick. It does not expose client IDs, order IDs, or FIFO queue position.
Trading protocol and matching-rule review markers remain unchanged.

## Wire format

The standard eight-byte little-endian SBE header contains uint16 block length,
template ID, schema ID, and version. All messages are fixed size and fit one
unfragmented Aeron payload when a future transport binds this contract.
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
ID on restart; its allocator/persistence is the future publisher's responsibility.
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

A future consumer must:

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
injected-clock deadlines. It is deliberately not exported as a production
consumer. Production limit choices and retry budgets belong to the future service.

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
and reconciliation with the existing order book. Runtime publication is separate
implementation work.
