# Protocol contract, schema 421

`schemas/trading.xml` is the source of truth for what is implemented. SBE 1.35.0
generates C++ codecs during the build; handwritten adapters validate before
decoding. These are fixed-length, little-endian messages without variable-length
fields or repeating groups. No compiler struct packing, host byte order, native
pointer, or floating-point representation is placed on the wire.

Schema version 2 adds ReplaceOrder and OrderReplaced. The wire adapter checks headers, ranges, versions and enums. The gateway checks session identity and forwards valid commands. The [matching rules](matching-rules.md) define order priority, fills and duplicate handling.

Sections 11 and 12 identify design assumptions referenced by the acceptance fixtures. They describe current behavior. Formal joint review of the semantics remains unrecorded.

## 1. Framing, Ping/Pong and NewOrder

Every message starts with an 8-byte SBE header: `blockLength`, `templateId`,
`schemaId`, `version`, each an unsigned 16-bit integer in that order. Schema ID
is 421, schema version is 2. The body starts at byte 8. Version 1 added
templates 4–8 and the enums of section 3.1; templates 1–3 are byte-identical to
version 0 apart from the header's version field. Version 2 added templates 9–10,
RequestType ReplaceOrder=3 and the QueuePriority enum; templates 1–8 are
byte-identical to version 1 apart from the header's version field.

| Template | ID | Body bytes | Total bytes | Fields |
| --- | --- | --- | --- | --- |
| Ping | 1 | 8 | 16 | correlationId: uint64 |
| Pong | 2 | 8 | 16 | correlationId: uint64 |
| NewOrder | 3 | 33 | 41 | fields below, tightly encoded |

Ping and Pong are fully integrated into the Aeron IPC test. Correlation IDs run
from 1 through warm-up + measured count, and Pong echoes each ID. Ping requires
the exact outstanding ID; Pong requires the next ID. Correlation IDs are not
wall-clock timestamps. NewOrder and the messages of sections 4 and 14 have typed IPC adapters (section 13).
The adapters do not wire the gateway or matching engine into a running exchange.

| NewOrder field | Body offset | Representation | Units / valid values |
| --- | --- | --- | --- |
| clientId | 0 | uint32, 4 bytes | opaque ID, 1..2^32−2 |
| clientOrderId | 4 | uint64, 8 bytes | client-assigned ID, 1..2^64−2 |
| symbolId | 12 | uint32, 4 bytes | instrument ID, 1..2^32−2 |
| side | 16 | uint8, 1 byte | Buy=1, Sell=2 |
| priceTicks | 17 | int64, 8 bytes | positive integer ticks, 1..2^63−1 |
| quantity | 25 | uint64, 8 bytes | positive integral instrument units, 1..2^64−2 |

Ping/Pong correlation IDs use the same uint64 ID range. Zero is invalid for all
IDs and quantities. The unsigned maximum is reserved as the SBE null sentinel;
Side=255 and any value other than 1/2 are rejected. The signed int64 minimum is
the SBE null sentinel and is rejected; zero and negative prices are also rejected
by this initial cash-equity-like example. Tick size, lot rules, symbol catalog,
client identity allocation, and uniqueness scope require contracts before trading.
The representation deliberately reserves signed price space for later review;
negative prices are not silently accepted today.

## 2. Adapter behavior

Handwritten enums use exactly the numeric codes of the generated enums, and
`static_assert` checks each one. Generated setters are not business validation.
The adapter enforces ranges and
recognized enums on encode and decode, rejects every short/oversized fixed frame,
and validates all header fields before invoking message decoders. The decoder API
accepts mutable spans because SBE flyweights require `char*`; decoding does not
mutate the buffer. No SBE bounds checks are disabled in project code.

Ping and Pong keep the original strict policy: they accept **only exactly the
current version**, their template and their exact block length. Both smoke-test
peers come from one build, so accepting other versions would add nothing. Order
messages (templates 3–10) follow the version-range policy of section 10. Never
reuse template or field IDs. Incompatible semantic changes need new templates or
schema IDs. Do not equate SBE wire compatibility with application semantic
compatibility.

Every encoder validates its struct and every decoder validates the length,
header and each field; all failures throw `std::invalid_argument`. Enum fields
are decoded from their raw byte, so an unknown code or the 255 null never maps
to a default. `peek_template` reads a header for dispatch: it requires at least
8 bytes, schema 421 and a template from 1 to 10, and leaves version and length
checks to the message decoder.

`tests/protocol_test.cpp` covers Ping/Pong and NewOrder: both side values,
minimum/maximum valid integers, generated accessor values, golden little-endian
Ping bytes, every truncation, header corruption, unknown enum values, nulls, bad
prices and correlations. `tests/order_protocol_test.cpp` covers templates 3–10:
min/max round trips for every message and every enum code, golden
little-endian OrderExecuted, ReplaceOrder and OrderReplaced frames, every
truncation and oversize, corruption of
each header field, all 256 values of every enum byte, zero/null/non-positive
values of every integer field, encoder-side validation, the compatibility cases
of section 10, and template dispatch.

## 3. Scope of the order protocol

The first order protocol covers one symbol, limit
orders, cancellations and replacements (section 14). Every price is an integer
number of ticks and every quantity an integer number of instrument units; no
floating-point value appears on the wire or in validation. Market orders, time-in-force variants, session logon, sequencing and recovery are outside this schema. [Market data](market-data.md) uses schema 422. The single-symbol scope still carries
`symbolId` in every message so multi-symbol support does not need a new template.

Commands flow client → gateway → matching engine. Events flow matching engine →
gateway → client. Gateway rejections flow gateway → client without reaching the
engine.

| Message | Template ID | Direction | Body bytes | Total bytes |
| --- | --- | --- | --- | --- |
| NewOrder | 3 (existing) | client → exchange | 33 | 41 |
| CancelOrder | 4 | client → exchange | 24 | 32 |
| OrderAccepted | 5 | exchange → client | 41 | 49 |
| OrderRejected | 6 | exchange → client | 18 | 26 |
| OrderCancelled | 7 | exchange → client | 40 | 48 |
| OrderExecuted | 8 | exchange → client | 58 | 66 |
| ReplaceOrder | 9 | client → exchange | 40 | 48 |
| OrderReplaced | 10 | exchange → client | 58 | 66 |

Template 3 keeps its
existing layout unchanged. All frames stay well below the Aeron IPC fragment
size, so no reassembly is needed. Templates 4–8 are implemented since schema
version 1 and templates 9–10 since version 2; sizes are checked by
`static_assert` against the generated codecs.

### 3.1 Shared types

Existing types are reused. Additional types are used only where a zero value or an
enumeration is needed.

| Type | Representation | Valid range | Null sentinel | Status |
| --- | --- | --- | --- | --- |
| Identifier32 | uint32 | 1..2^32−2 | 2^32−1 | existing |
| Identifier64 | uint64 | 1..2^64−2 | 2^64−1 | existing |
| PriceTicks | int64 | 1..2^63−1 | −2^63 | no additional price band (Q-4) |
| Quantity | uint64 | 1..2^64−2 | 2^64−1 | no additional quantity cap (Q-3) |
| Side | uint8 enum | Buy=1, Sell=2 | 255 | existing |
| QuantityOrZero | uint64 | 0..2^64−2 | 2^64−1 | implemented |
| RequestType | uint8 enum | NewOrder=1, CancelOrder=2, ReplaceOrder=3 (since version 2) | 255 | implemented |
| RejectReason | uint8 enum | section 7 | 255 | implemented |
| Liquidity | uint8 enum | Maker=1, Taker=2 | 255 | implemented |
| QueuePriority | uint8 enum | Retained=1, Lost=2 (since version 2) | 255 | implemented |

`QuantityOrZero` exists because `leavesQuantity` is zero once an order is fully
filled, or once a replace reduces it to its filled quantity (section 14). A null sentinel is never a valid value in any field unless a field
explicitly says it is optional. The only optional field is OrderRejected
`symbolId`, encoded with the schema type `OptionalIdentifier32` (uint32,
1..2^32−2, null 2^32−1 means absent; zero is still invalid).

## 4. Message definitions

All offsets are body offsets. Add 8 for the frame offset. All fields are required unless stated otherwise.

### 4.1 NewOrder (template 3, existing)

**Purpose:** submit a limit order to rest or match. Layout and ranges are in
section 1 and are unchanged. `clientOrderId` names the new order and correlates
every response about it.

### 4.2 CancelOrder (template 4)

**Purpose:** request cancellation of the remaining open quantity of one of the
sender's own live orders.

| Field | Offset | Type | Units / valid values |
| --- | --- | --- | --- |
| clientId | 0 | Identifier32 | sending client, 1..2^32−2 |
| clientOrderId | 4 | Identifier64 | ID of this cancel request, 1..2^64−2 |
| origClientOrderId | 12 | Identifier64 | clientOrderId of the order to cancel, 1..2^64−2 |
| symbolId | 20 | Identifier32 | instrument of the target order, 1..2^32−2 |

The cancel carries its own `clientOrderId` so that its
response can be correlated independently of the target order. Targeting by
exchange `orderId` instead would require a wire change (Q-9, B-2).

### 4.3 OrderAccepted (template 5)

**Purpose:** the matching engine has validated the order and assigned it an
exchange `orderId`. It confirms acceptance by the engine, not by the transport.

| Field | Offset | Type | Units / valid values |
| --- | --- | --- | --- |
| clientId | 0 | Identifier32 | owning client |
| clientOrderId | 4 | Identifier64 | echoed from NewOrder |
| orderId | 12 | Identifier64 | exchange-assigned, 1..2^64−2 |
| symbolId | 20 | Identifier32 | echoed from NewOrder |
| side | 24 | Side | echoed from NewOrder |
| priceTicks | 25 | PriceTicks | echoed limit price in ticks |
| quantity | 33 | Quantity | accepted original quantity in units |

Echoing the order terms lets a client verify the engine
recorded what it sent. Acceptance precedes fills even when the order matches immediately (Q-6).

### 4.4 OrderRejected (template 6)

**Purpose:** a NewOrder, CancelOrder or ReplaceOrder was refused. No book state
changed as a result of the rejected command. A rejected ReplaceOrder leaves its
target order's price, quantity and queue position unchanged.

| Field | Offset | Type | Units / valid values |
| --- | --- | --- | --- |
| clientId | 0 | Identifier32 | clientId bound to the sending session, never the received value |
| clientOrderId | 4 | Identifier64 | echoed from the rejected command |
| symbolId | 12 | Identifier32 | echoed as received; null allowed (see below) |
| requestType | 16 | RequestType | which command was rejected |
| rejectReason | 17 | RejectReason | section 7 |

`symbolId` is optional here and carries null when the
received value was itself out of range. `clientId`, `clientOrderId` and
`requestType` are required, so the gateway can send this message only for a
correlatable command (section 5.1). Other frames are handled by D-26 and D-27.
See B-3 for the optional-ID alternative.

### 4.5 OrderCancelled (template 7)

**Purpose:** the remaining open quantity of an order was removed from the book.
The order is terminal afterwards.

| Field | Offset | Type | Units / valid values |
| --- | --- | --- | --- |
| clientId | 0 | Identifier32 | owning client |
| cancelClientOrderId | 4 | Identifier64 | clientOrderId of the CancelOrder that caused this |
| origClientOrderId | 12 | Identifier64 | clientOrderId of the cancelled order |
| orderId | 20 | Identifier64 | exchange orderId of the cancelled order |
| symbolId | 28 | Identifier32 | instrument |
| cancelledQuantity | 32 | Quantity | open quantity removed, units, ≥ 1 |

`cancelledQuantity` is only the quantity still open at
cancel time; previously filled quantity is not included. `cancelClientOrderId`
is required, so this layout cannot report an exchange-initiated cancel, which
has no CancelOrder behind it. See Q-13 and B-4.

### 4.6 OrderExecuted (template 8)

**Purpose:** report one fill of one order. Each trade produces one report per
participating order.

| Field | Offset | Type | Units / valid values |
| --- | --- | --- | --- |
| clientId | 0 | Identifier32 | owner of the order this report describes |
| clientOrderId | 4 | Identifier64 | that order's clientOrderId |
| orderId | 12 | Identifier64 | that order's exchange orderId |
| symbolId | 20 | Identifier32 | instrument |
| side | 24 | Side | side of the order this report describes |
| tradeId | 25 | Identifier64 | exchange-assigned, shared by both reports of a trade |
| fillPriceTicks | 33 | PriceTicks | execution price in ticks |
| fillQuantity | 41 | Quantity | units filled in this trade, ≥ 1 |
| leavesQuantity | 49 | QuantityOrZero | units still open after this fill; 0 means fully filled |
| liquidity | 57 | Liquidity | Maker for the resting order, Taker for the aggressor |

The counterparty's `clientId` and order IDs are never
included. The execution price rule belongs to the matching specification (Q-7).
Invariant for every order: sum of `fillQuantity` + `leavesQuantity` after the
latest fill equals the order's current total quantity, and a later cancel
removes exactly `leavesQuantity`. The current total is the accepted quantity,
or the `quantity` of the latest OrderReplaced for that order (section 14).

## 5. Identifiers and correlation

| ID | Scope | Assigned by | Appears in |
| --- | --- | --- | --- |
| clientId | global | exchange configuration (Q-11) | every message |
| clientOrderId | per clientId | client | every message |
| origClientOrderId | per clientId | client | CancelOrder, OrderCancelled, ReplaceOrder, OrderReplaced |
| orderId | global, per engine instance | matching engine | OrderAccepted, OrderCancelled, OrderExecuted, OrderReplaced |
| tradeId | global, per engine instance | matching engine | OrderExecuted |
| symbolId | global | exchange configuration (Q-2) | every order message |

- **D-1.** `clientOrderId` is unique only within one `clientId`. The pair
  (`clientId`, `clientOrderId`) identifies a command globally. NewOrder,
  CancelOrder and ReplaceOrder share one namespace per client, so a cancel or
  replace cannot reuse an order's ID. IDs stay reserved for the life of the book (Q-5).
- **D-2.** `orderId` and `tradeId` are assigned by the engine, start at 1, and
  increase strictly within one engine run. Their behavior across restarts is
  unspecified.
- **D-3.** Correlation: every response to a command echoes that command's
  `clientId` and `clientOrderId` (for OrderCancelled, as `cancelClientOrderId`;
  for OrderReplaced, as `replaceClientOrderId`). OrderExecuted is not a
  response to one command; a client correlates it to its order by
  `clientOrderId` or `orderId`.
- **D-4.** Each correlatable command (section 5.1) receives exactly one
  terminal response for the command itself: NewOrder gets OrderAccepted or
  OrderRejected; CancelOrder gets OrderCancelled or OrderRejected; ReplaceOrder
  gets OrderReplaced or OrderRejected. Fills are additional events. A frame that is not correlatable gets no order message,
  because OrderRejected cannot encode it; D-26 and D-27 define what happens
  instead.
- **D-5.** The gateway verifies the received `clientId` against the clientId
  bound to the session. A mismatch, zero or null is rejected with UnknownClient,
  and the reject carries the bound clientId, not the received value. A client
  cannot act on another client's orders.

### 5.1 Commands the gateway cannot answer

OrderRejected requires a valid `clientId`,
`clientOrderId` and `requestType`. The gateway can therefore reject a command
only when it is **correlatable**, meaning all of the following hold:

1. The session is bound to a clientId (Q-11).
2. The frame has a full 8-byte header with schema ID 421 and template ID 3
   (NewOrder), 4 (CancelOrder) or 9 (ReplaceOrder). The template gives
   `requestType`.
3. The frame is at least 20 bytes long, so `clientOrderId` at body offset 4 is
   present. All three command templates place it there in every accepted
   version.
4. `clientOrderId` is in 1..2^64−2.

**Gateway support for template 9.** The gateway validates ReplaceOrder under D-40. Send it only to a compatible exchange. An older gateway that recognizes only templates 3 and 4 closes the session on template 9.

Any other defect of a correlatable command, such as a bad version, a length
that disagrees with `blockLength`, a wrong `clientId` field or an out-of-range
`symbolId`, side, price or quantity, is answered with OrderRejected and the
reason from section 7.

- **D-26. Unusable command ID on a bound session.** Conditions 2 to 4 fail. The
  gateway forwards nothing to the engine and sends no order message. It
  increments a per-session counter of uncorrelatable frames, records the event
  on the asynchronous diagnostic path, and closes the session. The client sees
  the closed session and must treat its outstanding commands as having an
  unknown outcome. The frame is never dropped without that counter and the
  session close.
- **D-27. Unbound session.** Condition 1 fails, so no valid `clientId` exists to
  put in OrderRejected. The gateway forwards nothing to the engine, sends no
  order message, increments the same counter, and closes the session. Until a
  logon protocol exists, the binding comes from gateway configuration (Q-11).

D-26 and D-27 fit the current wire layout. The alternative of a reject with a
null `clientOrderId` would need a wire change (B-3).

## 6. Event recipients

| Event | Recipient |
| --- | --- |
| OrderAccepted | owner of the new order |
| OrderRejected | sender of the rejected command |
| OrderCancelled | owner of the cancelled order |
| OrderExecuted | owner of the order described; two reports per trade |
| OrderReplaced | owner of the replaced order, who is always the sender (section 14) |

- **D-6.** Order events go only to the owning client. Public trade and book
  information is market data and is not part of this protocol.
- **D-7.** For each trade the engine emits two OrderExecuted reports with the
  same `tradeId`, `fillPriceTicks` and `fillQuantity`. The resting order's owner
  receives one with `liquidity=Maker` and its own IDs. The aggressor's owner
  receives one with `liquidity=Taker` and its own IDs.
- **D-8.** An aggressor that matches several resting orders receives one report
  per trade, in match order, each with decreasing `leavesQuantity`. Each resting
  owner receives only reports for its own orders. A resting order partially
  filled by several aggressors receives one report per trade.
- **D-9.** Within one client, events are delivered in engine emission order.
  No ordering is promised between different clients' streams.

The engine emits the maker report first. In a self-trade both reports go to the same client (Q-8, Q-10).

## 7. Rejection reasons

Codes are fixed once released and never reused.
"All" means NewOrder, CancelOrder and ReplaceOrder. Schema version 2 adds no
reason code; ReplaceOrder reuses the codes below.

| Code | Name | Applies to | Raised by | Meaning |
| --- | --- | --- | --- | --- |
| 1 | MalformedMessage | all | gateway | header, length or encoding invalid in a correlatable command (section 5.1); also an invalid `origClientOrderId` in CancelOrder or ReplaceOrder |
| 2 | UnsupportedVersion | all | gateway | schema version outside the accepted range (section 10) |
| 3 | UnknownClient | all | gateway | received clientId is zero, null, or differs from the clientId bound to the session; the reject carries the bound clientId. An unbound session gets no reject (D-27) |
| 4 | UnknownSymbol | all | gateway | symbolId null or not in the symbol catalog |
| 5 | InvalidSide | NewOrder | gateway | side not Buy or Sell |
| 6 | InvalidPrice | NewOrder, ReplaceOrder | gateway | price null, ≤ 0, above limit, or not a valid tick (Q-2, Q-4) |
| 7 | InvalidQuantity | NewOrder, ReplaceOrder | gateway; engine for D-28 | quantity null, zero, above cap, or not a lot multiple (Q-2, Q-3); or resting it would overflow an aggregate (D-28, matching-rules M-36) |
| 8 | DuplicateClientOrderId | all | engine | clientOrderId already used by this client within the window |
| 9 | UnknownOrder | CancelOrder, ReplaceOrder | engine | no order with origClientOrderId for this client and symbol |
| 10 | OrderAlreadyDone | CancelOrder, ReplaceOrder | engine | target order is already fully filled, cancelled, or reduced to its filled quantity by a replace |
| 11 | Throttled | all | gateway | admission policy refused the command; not retried by the exchange |
| 12 | InternalError | all | either | exchange failed to process; outcome of the command is "not applied" |

Code 0 is invalid and 255 is the null sentinel. Whether `Throttled` is in scope
for the first release is part of Q-14.

## 8. Validation ownership

The split keeps the engine free of transport concerns
and keeps stateless checks out of the matching hot path.

**Gateway (stateless, per message):**
- Frame length equals header length plus `blockLength` of a known template.
- Header `schemaId` is 421; `version` is in the accepted range; `templateId` is
  a client → exchange template.
- `clientId` matches the session identity.
- Every field is in range and not null; enums are known values.
- `symbolId` exists in the catalog; price and quantity respect tick, lot, cap
  and band rules once those are defined (Q-2, Q-3, Q-4). For ReplaceOrder these
  are the new price and the new total quantity.
- Admission policy (Throttled), if adopted.

**Matching engine (stateful):**
- `clientOrderId` uniqueness for the client (DuplicateClientOrderId).
- Cancel or replace target exists, belongs to the client, and is still live
  (UnknownOrder, OrderAlreadyDone).
- Checked arithmetic for every aggregate quantity (D-28), including the
  quantity a replace adds to a price level or side.
- Everything that depends on the target's state: filled quantity, priority, and
  whether the new price crosses the book (matching-rules section 7).

- **D-10.** The engine re-checks nothing the gateway owns except as defensive
  assertions, which fail loudly rather than emit a reject. The engine takes
  validated domain structs, not SBE frames, so matching stays independent of
  transport and encoding.
- **D-11.** The adapter throws `std::invalid_argument` on any invalid field.
  For correlatable commands the gateway maps failed checks to specific
  RejectReason values and withholds the command from the engine.
- **D-28. Aggregate quantities use checked arithmetic.** A per-order cap does
  not bound a sum over orders: two resting orders of 2^63 units already
  overflow uint64. Per-order sums are safe without checks, because the filled
  quantity never exceeds the accepted quantity, which is at most 2^64−2. Every
  sum over several orders is computed with checked addition before any state
  changes. That covers resting quantity at a price level and per side, and any
  cumulative traded volume the engine keeps. A NewOrder whose resting quantity
  would overflow an aggregate is rejected with InvalidQuantity and leaves the
  book unchanged. An overflow in a statistic that no command can reject is a
  defensive assertion under D-10.
- **D-29. Replacing checks with a static bound.** Checked addition on a resting
  aggregate may be dropped only if Q-3 documents and enforces both a maximum
  order quantity Qmax and a maximum count of live orders Nmax, with
  Qmax × Nmax ≤ 2^64−2. For example, Qmax = Nmax = 2^32−1 gives
  2^64 − 2^33 + 1, which fits. Such a bound never covers cumulative traded
  volume, which grows with order count over time and keeps its checks.

## 9. Duplicate handling

See Q-5 and Q-15 for the ID policy.

- **D-12. Duplicate NewOrder while the original is live:** rejected with
  DuplicateClientOrderId. The original order, its priority and its fills are
  unaffected. The reject echoes the duplicate's `clientOrderId`.
- **D-13. Duplicate NewOrder after the original is terminal:** behavior depends
  on the uniqueness window (Q-5). The book rejects duplicates for the life of
  the engine run.
- **D-14. Second CancelOrder for an already cancelled order:** rejected with
  OrderAlreadyDone. No second OrderCancelled is sent.
- **D-15. CancelOrder for an order filled before the cancel is processed:**
  rejected with OrderAlreadyDone. The fills already reported stand.
- **D-16. CancelOrder for an order that never existed:** rejected with
  UnknownOrder.
- **D-17. CancelOrder that reuses a clientOrderId:** rejected with
  DuplicateClientOrderId, because commands share one namespace (D-1).
- **D-18.** No duplicate is ever dropped silently. Every correlatable command
  gets exactly one response per D-4. A frame that is not correlatable is
  counted and closes its session under D-26 or D-27.

Replace duplicates and target states are D-35 to D-39 in section 14.

Transport delivery alone does not provide exactly-once processing; see
architecture.md. Resubmitting after an ambiguous failure is safe only if the
retry semantics chosen in Q-15 say so.

## 10. Schema versioning and compatibility

Implemented for order messages (templates 3–10) in
schema versions 1 and 2. Ping and Pong keep the exact-version policy (section 2).

- **D-19.** Schema ID 421 never changes for this protocol family. An
  incompatible change requires a new schema ID.
- **D-20.** Any change to the schema increments `version`. Template IDs, field
  IDs, enum codes and RejectReason codes are never reused or renumbered.
- **D-21.** Allowed compatible changes: append a field to the end of a message
  with `sinceVersion` set to the new version; add a new template; add a new enum
  value. Everything else is incompatible: removing, reordering, retyping or
  resizing a field, changing units or meaning, or narrowing a valid range.
  A new enum value or template is compatible for the schema only. A sender must
  not emit it until every receiver of that message accepts it, because D-25 and
  the adapter reject unknown enum values and templates. Receivers are upgraded
  first, then senders.
- **D-22. Newer sender, older receiver:** the receiver uses the header
  `blockLength` to find the end of the body, reads only fields it knows, and
  ignores trailing bytes. A frame whose `blockLength` is shorter than the
  receiver's known minimum for that template is malformed.
- **D-23. Older sender, newer receiver:** fields with `sinceVersion` greater
  than the header version are treated as absent and read as null; the receiver
  must define a behavior for each absent field.
- **D-24.** Each component declares the minimum version it accepts. Versions
  below that minimum, or a frame length that disagrees with `blockLength`, are
  rejected (UnsupportedVersion or MalformedMessage) rather than guessed.
- **D-25.** A receiver that sees an unknown enum value or unknown template
  rejects the frame; it never maps it to a default. Sending a new enum value
  or template therefore requires receiver support first, as D-21 says.

Implementation details of D-22 to D-24 in schema version 2:

| Template | Minimum accepted version | Reason |
| --- | --- | --- |
| NewOrder (3) | 0 | layout unchanged since version 0 |
| CancelOrder, OrderAccepted, OrderRejected, OrderCancelled, OrderExecuted (4–8) | 1 | introduced in version 1, layout unchanged in version 2 |
| ReplaceOrder, OrderReplaced (9–10) | 2 | introduced in version 2 |

- Frame length must always equal 8 + header `blockLength`.
- For a header version up to the current one, `blockLength` must equal the known
  block exactly, because no field has been appended since any accepted version.
  A shorter or longer block is rejected.
- For a newer header version, `blockLength` must be at least the known block.
  Unknown trailing bytes are ignored and known fields are decoded normally.
- No field yet has a `sinceVersion` later than its message, so D-23's absent
  field behavior has no case to exercise until a field is appended.

- **D-33. Version-gated enum values.** An enum value added in version N is
  valid only in a frame whose header version is N or later. A version 1
  OrderRejected frame carrying RequestType 3 (ReplaceOrder) is malformed,
  because no version 1 sender can produce it. QueuePriority appears only in
  OrderReplaced, which already requires version 2.
- **D-34. Who may receive version 2 values.** Under D-21 and D-25 a version 1
  receiver rejects templates 9–10 and RequestType 3. The exchange sends
  OrderReplaced, and OrderRejected with RequestType ReplaceOrder, only in
  answer to a ReplaceOrder. Only a version 2 client can send ReplaceOrder, so a
  version 1 client that never replaces never receives a version 2 value. The
  exchange upgrades first (D-21); a client then upgrades before it sends its
  first ReplaceOrder. Every frame an encoder writes carries the current header
  version, so version 1 clients must accept version 2 headers on templates 5–8
  (D-22), which the version 1 adapter already does.

The tested compatibility directions are the version 2 decoder reading version 0
NewOrder frames and version 1 frames of templates 3–8. No version 0 or version 1
decoder exists in this repository, so an older receiver reading version 2
frames is tested only through the version 1 rules that D-22 already covered:
the newer-version cases below are hand-built headers that simulate a future
sender. No real version 3 schema exists.

Tests cover: NewOrder at versions 0 and 1 accepted; templates 4–8 at version 1
accepted; version 0 with a shorter block rejected; versions 3 and 65535 with
longer blocks and trailing bytes accepted for every order template; newer
versions with a shorter block or a length that disagrees with `blockLength`
rejected; current version with a longer block rejected; wrong schema ID
rejected; version 0 rejected for templates 4–10 and version 1 rejected for
templates 9–10; RequestType 3 rejected in a version 1 OrderRejected; and
unknown templates rejected by `peek_template`.

## 11. Design assumptions

The question IDs connect the protocol, [matching rules](matching-rules.md) and [acceptance fixture](../../tests/fixtures/acceptance/README.md). The table records the choices exercised by this implementation.

| ID | Behavior |
|---|---|
| Q-1 | Schema version 1 introduced templates 4–8. Version 2 adds templates 9 and 10. |
| Q-2 | The local fixture uses symbol 1, integer ticks and whole units. |
| Q-3, Q-4 | Wire ranges constrain price and quantity. The gateway has no extra price band or instrument cap. D-28 protects level and side totals. |
| Q-5 | A client cannot reuse a command ID during the lifetime of the book. |
| Q-6 | OrderAccepted precedes execution reports, including for orders filled in full on arrival. |
| Q-7, Q-8 | Trades execute at the resting price. The engine emits the maker report first. Clients on separate streams can observe different delivery times. |
| Q-9 | Cancel and replace target the original client order ID within the bound client. |
| Q-10 | Self-trades are allowed. Both reports go to the same client. |
| Q-11 | A configured session binds a client ID. The gateway checks the received ID. |
| Q-12 | An uncorrelatable command closes the session and increments a counter (D-26, D-27). |
| Q-13 | Only client-requested cancels are supported. |
| Q-14 | The gateway has no admission throttling policy. |
| Q-15 | Duplicate NewOrder commands receive a rejection. The exchange does not replay the prior result. |
| Q-16 | Private events have no per-client sequence number or engine timestamp. Public market data has separate sequencing. |
| Q-17 | OrderCancelled reports the remaining open quantity. |

## 12. Wire compatibility constraints

The fixture retains the original B identifiers to track assumptions that affect the encoded messages.

| ID | Constraint | Effect of changing it |
|---|---|---|
| B-1 | Templates 4–8 retain their version 1 offsets and codes. | Check golden frames and version compatibility before changing any layout. |
| B-2 | A cancel requires `origClientOrderId`. | Targeting exchange IDs would require a different field. |
| B-3 | OrderRejected requires both client and command IDs. | Rejecting uncorrelatable frames on the wire would require nullable IDs. |
| B-4 | OrderCancelled requires `cancelClientOrderId`. | An unsolicited cancellation would need a way to represent a missing request ID. |

## 13. Trading IPC adapters

`TradingEndpoint` in `hft/transport.hpp` sends the current schema v2 layouts
using the generated SBE codecs through the handwritten protocol validators.
This implements transport, not
session identity, gateway policy, matching, or recovery.

| Channel | Default stream | Publisher process | Subscriber process |
| --- | --- | --- | --- |
| `aeron:ipc` | 2001 | client or gateway (`TradingRole::client`) | exchange (`TradingRole::exchange`) |
| `aeron:ipc` | 2002 | exchange (`TradingRole::exchange`) | client or gateway (`TradingRole::client`) |

`TradingOptions` requires an absolute driver directory; command/event streams
and startup timeout are configurable. Startup timeout must be 1–60,000 ms,
matching the existing tool limit and preventing clock-duration overflow. Streams
must differ; invalid endpoint roles are rejected before connecting. These streams are
for one trusted peer pair in a private driver directory, not a broadcast service
for multiple clients: Aeron subscriptions do not enforce event ownership.
The Ping/Pong tools retain streams 1001/1002 and their original interface.

`send_command(OrderCommand, Deadline)` / `receive_command(Deadline)` handle
NewOrder, CancelOrder and ReplaceOrder. `send_event(OrderEvent, Deadline)` /
`receive_event(Deadline)` handle OrderAccepted, OrderRejected, OrderCancelled,
OrderExecuted and OrderReplaced. Variants and domain structs live in the common protocol
header, which has no Aeron dependency. Wrong-role operations throw
`std::logic_error`; malformed input and invalid options throw
`std::invalid_argument`. Receive errors are raised outside Aeron's callback;
the invalid fragment is consumed and no domain message is returned. Fragmented
input is rejected, not reassembled; a continuation may produce another error.
The caller decides whether to close its session after a protocol error.

One application thread owns each endpoint. Endpoints cannot be copied or moved,
so their publication/subscription cannot be accidentally aliased or used through
a moved-from wrapper. Frames use fixed storage; successful
message operations perform no handwritten heap allocation or synchronous logging.
Receive storage allows the SBE header plus the full uint16 block-length range
(65,543 bytes); accepted frames must additionally fit one Aeron fragment.
Outbound frames exceeding the publication's `maxPayloadLength()` are rejected.
The version compatibility rules in section 10 apply within this size limit;
future messages requiring fragmentation need a new transport implementation.

Every operation receives an absolute `steady_clock` deadline. Temporary offer
statuses NOT_CONNECTED, BACK_PRESSURED and ADMIN_ACTION retry the same encoded
bytes until that deadline. Timeout, closed/max-position publications and Aeron
client errors propagate to the caller as exceptions; failures are never silently
counted as sent. Startup separately uses `startup_timeout`. Deadlines bound retry
loops, not operating-system scheduling or time spent inside an Aeron call.
A successful send only means Aeron accepted the publication; it does not mean
the engine accepted or processed the command. Retries inside one send are not
application resubmissions. After uncertain delivery there is no automatic replay
or exactly-once guarantee.

Correlation uses the existing fields, with no new wire ID: NewOrder responses
carry `clientOrderId`; CancelOrder and ReplaceOrder have their own request ID
and target `origClientOrderId`; OrderCancelled and OrderReplaced echo both as
`cancelClientOrderId` or `replaceClientOrderId` and `origClientOrderId`.
Executions identify the order and trade. Adapters preserve
these values but do not maintain an outstanding-request ledger.

Verification: `bash scripts/trading_ipc.sh build/debug` starts the native C
Media Driver and runs test peers as independent Aeron clients in one test
process. It covers typed round trips for all eight messages, full field equality,
role errors, malformed frames in both directions, future-version extension,
fragment rejection, actual BACK_PRESSURED status and bounded typed send failure
with a connected, unpolled subscriber. Each run retains driver/test logs under
`build/<preset>/logs/trading-ipc.*`; watchdog termination is a failure.

## 14. Replace contract

Implemented as wire layouts in schema version 2.
This section defines the messages, correlation, validation ownership,
duplicate handling and acknowledgment meaning. The effect of a replace on the
book, its quantity arithmetic and its priority consequences are matching rules
M-28 to M-37 in [matching-rules.md](matching-rules.md) section 7. The gateway validates each request under D-40 and `OrderBook::replace` applies it.

### 14.1 ReplaceOrder (template 9, since version 2)

**Purpose:** change the limit price, the total quantity, or both, of one of the
sender's own live orders. Side and symbol cannot change; to change them, cancel
the order and submit a new one.

| Field | Offset | Type | Units / valid values |
| --- | --- | --- | --- |
| clientId | 0 | Identifier32 | sending client, 1..2^32−2 |
| clientOrderId | 4 | Identifier64 | ID of this replace request, 1..2^64−2 |
| origClientOrderId | 12 | Identifier64 | clientOrderId the target order was submitted with, 1..2^64−2 |
| symbolId | 20 | Identifier32 | instrument of the target order, 1..2^32−2 |
| priceTicks | 24 | PriceTicks | new limit price in ticks, 1..2^63−1 |
| quantity | 32 | Quantity | new **total** order quantity in units, including quantity already filled, 1..2^64−2 |

Both terms are always present. A client that changes only one repeats the
current value of the other. `clientOrderId` sits at body offset 4, as in the
other command templates, so section 5.1 can correlate a reject; a
`static_assert` checks this against the generated codec.

### 14.2 OrderReplaced (template 10, since version 2)

**Purpose:** the matching engine applied a ReplaceOrder to its target order.

| Field | Offset | Type | Units / valid values |
| --- | --- | --- | --- |
| clientId | 0 | Identifier32 | owning client |
| replaceClientOrderId | 4 | Identifier64 | clientOrderId of the ReplaceOrder |
| origClientOrderId | 12 | Identifier64 | clientOrderId of the replaced order, unchanged |
| orderId | 20 | Identifier64 | exchange orderId of the replaced order, unchanged |
| symbolId | 28 | Identifier32 | instrument |
| side | 32 | Side | side of the order, unchanged |
| priceTicks | 33 | PriceTicks | limit price after the replace, in ticks |
| quantity | 41 | Quantity | total quantity after the replace: the requested total, or the filled quantity if that is larger (M-29) |
| leavesQuantity | 49 | QuantityOrZero | open quantity after the replace and before any fill it triggers; 0 means the order is now terminal (M-32) |
| priority | 57 | QueuePriority | Retained: the order kept its queue position; Lost: it moved to the back of a price level, or it is terminal (M-30) |

Invariant: `quantity − leavesQuantity` equals the order's filled quantity when
the replace was applied. The adapter enforces the wire-level part of this
invariant: it rejects an OrderReplaced whose `leavesQuantity` exceeds
`quantity`, on encode and on decode.

### 14.3 Identity, correlation and acknowledgment

- **D-30. A replace keeps the order's identity.** After any number of
  replaces, (`clientId`, `origClientOrderId`) and `orderId` still identify the
  order. OrderExecuted reports, cancels and later replaces use those original
  IDs. The ReplaceOrder's own `clientOrderId` only correlates its
  OrderReplaced or OrderRejected and never names an order. It shares the
  command namespace (D-1) and is consumed under M-23. `orderId` never changes,
  even when priority is lost.
- **D-31. Target key.** ReplaceOrder targets by `origClientOrderId`, like
  CancelOrder (Q-9, B-2). Because the key includes the sender's `clientId`, a
  replace can only reach the sender's own order (D-5, M-26).
- **D-32. Acknowledgment meaning.** OrderReplaced means the engine applied the
  replace atomically to the order's state when it processed the command. It
  does not mean the order rests: fills may follow at once (M-31), and
  `leavesQuantity` may be 0 (M-32). A successful transport send of a
  ReplaceOrder means only that Aeron accepted the publication (section 13).
  Until OrderReplaced or OrderRejected arrives, the order's previous terms are
  live and may still trade.

### 14.4 Validation ownership

- **D-40. Gateway checks for ReplaceOrder**, in this order; the first failure
  selects the reason and nothing is forwarded:
  1. Framing: version at least 2 and length rules of section 10
     (UnsupportedVersion or MalformedMessage).
  2. `clientId` matches the session (UnknownClient, D-5).
  3. `symbolId` is in the catalog (UnknownSymbol).
  4. `origClientOrderId` is in 1..2^64−2 (MalformedMessage, as for CancelOrder).
  5. `priceTicks` is valid (InvalidPrice).
  6. `quantity` is valid (InvalidQuantity).

  A frame that fails section 5.1's correlatable conditions is handled by D-26
  or D-27 instead. The engine checks, in order, the duplicate request ID, the
  target's existence and ownership, the target's liveness, and aggregate
  overflow (M-34). Under D-10 it does not repeat the gateway's checks.

### 14.5 Duplicates and target states

- **D-35. Reused request ID:** rejected with DuplicateClientOrderId whatever
  the ID was used for before, including when it equals the target's own
  `clientOrderId`. The target order is unchanged.
- **D-36. Unknown target:** a target ID the sender never used for an order, an
  ID of another client's order, or the ID of a CancelOrder or ReplaceOrder
  request is rejected with UnknownOrder.
- **D-37. Terminal target:** an order that is fully filled, cancelled, or was
  made terminal by an earlier replace (M-32) is rejected with
  OrderAlreadyDone. Fills already reported stand. A replace never revives an
  order.
- **D-38. Replace racing fills:** a replace applies to the order's state when
  the engine processes it, which may include fills the client had not yet seen.
  Because `quantity` is the new total (M-29), the order's total filled and open
  quantity never exceeds what the client requested.
- **D-39. Resending a replace:** reusing the request ID is a duplicate (D-35);
  there is no idempotent replay (M-24). Resending the same terms under a new
  `clientOrderId` is safe. If the first replace was applied, the resend asks for
  the same price and total, so it changes nothing, keeps priority, and is
  answered with OrderReplaced `priority = Retained` (M-30). If the first made
  the order terminal, the resend is rejected with OrderAlreadyDone.

### 14.6 Events for one replace

A ReplaceOrder produces exactly one OrderReplaced or one OrderRejected (D-4).
OrderReplaced comes before any OrderExecuted the replace triggers (M-33). No
OrderAccepted or OrderCancelled is ever sent for a replace, including one that
makes the order terminal. Event recipients follow section 6: every event of a
replace goes to its sender, who owns the order, and fills against other
clients' orders go to those owners as usual.

### 14.7 Out of scope

Replace cannot change the side or symbol or target an exchange `orderId` (Q-9). There is no pending replace state. The engine processes
commands one at a time, so several replaces of one order are applied in arrival
order, each to the state left by the previous command.

## 15. Local routing and public market-data contracts

The [local trading loop](../operations/local-trading.md) binds clients 1 and 2 to
separate command/event stream pairs and sends raw frames through gateway policy.
The original single-pair adapter remains available. Deferred registration and
nonblocking polling extend the adapter without changing schema 421.

The [public feed](market-data.md) uses separate schema
422 version 1. These public level updates and snapshots do not enter OrderEvent
or private event streams. Existing trading layouts and golden bytes are unchanged.
