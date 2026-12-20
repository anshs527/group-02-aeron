# Exchange

The exchange contains the single-symbol order book and gateway validation.
Issue #16 connects them in the `local_exchange` process over separate client IPC
routes. See [local trading](../../docs/operations/local-trading.md) for the launch command,
routing, deadlines, and failure behavior. With `--md-session-state`,
`local_exchange` also publishes market data (`src/market_data_publisher.cpp`,
`src/feed_session.cpp`); the wire contract is in
[market data](../../docs/architecture/market-data.md). A live recovery service is future work.

## Order book (issue #9)

`hft::OrderBook` in `include/hft/order_book.hpp` is a transport-independent
limit order book for one symbol. It builds as the static library `hft_matching`,
which links only `hft_common` for the protocol structs. It has no Aeron, SBE
frame, clock, thread or I/O dependency.

```cpp
hft::OrderBook book(symbol_id);
std::vector<hft::OrderEvent> events;
book.submit(new_order, events);
book.cancel(cancel_order, events);
book.replace(replace_order, events); // issue #38
```

Commands are the `NewOrder`, `CancelOrder` and `ReplaceOrder` structs from
`hft/protocol.hpp`. Each call appends its events to the caller's vector and
never clears it. An `OrderEvent` is one of `OrderAccepted`, `OrderRejected`,
`OrderCancelled`, `OrderExecuted` or `OrderReplaced`. Inspection functions return the best prices, per-level and
per-side resting quantity, resting orders in priority order, and a client's
live order.

### Matching behavior

- **Price-time priority.** The best price trades first: highest bid, lowest ask.
  At equal prices, orders trade in arrival order.
- **Partial fills keep priority.** A resting order that is partly filled stays
  at its place in the queue.
- **Crossing.** An incoming order trades while the best opposite price is at or
  inside its limit. Any remainder rests at the back of its price level.
- **IDs.** `orderId` and `tradeId` start at 1 and increase by one per accepted
  order and per trade, as protocol.md D-2 says. A rejected order gets no
  `orderId`. A command needing more order/trade IDs than remain throws
  `std::overflow_error` before changing state; reserved null IDs and wrapped IDs
  are never emitted. Cancellation remains available after ID exhaustion.
- **Reports.** Each trade emits two `OrderExecuted` reports with the same
  `tradeId`, price and quantity, as protocol.md D-7 says.
- **Validation split.** The book makes only the stateful checks that protocol.md
  section 8 gives the engine. Those are duplicate IDs, unknown cancel targets,
  ownership, already-done orders and aggregate overflow, and each produces an
  `OrderRejected`. Anything the gateway owns, and a symbol other than the
  book's, throws `std::invalid_argument` without changing state, under D-10.
  The gateway must never forward such a command.

| Case | Outcome |
| --- | --- |
| NewOrder reusing a clientOrderId of the same client, live or done | `OrderRejected` DuplicateClientOrderId (D-12, D-13) |
| CancelOrder reusing any clientOrderId of the same client | `OrderRejected` DuplicateClientOrderId (D-17) |
| Cancel of a live order of the same client | `OrderCancelled` with the open quantity only |
| Cancel of a filled or already cancelled order | `OrderRejected` OrderAlreadyDone (D-14, D-15) |
| Cancel of an ID the client never used for an order | `OrderRejected` UnknownOrder (D-16) |
| Cancel of another client's order | `OrderRejected` UnknownOrder; the order is untouched |
| NewOrder whose resting remainder would overflow its side's total | `OrderRejected` InvalidQuantity; book unchanged (D-28) |
| ReplaceOrder, same price, total not above the current one | `OrderReplaced` Retained; queue position kept (M-30) |
| ReplaceOrder, same price, larger total | `OrderReplaced` Lost; back of its level (M-30) |
| ReplaceOrder, new price | `OrderReplaced` Lost, then any fills as taker at resting prices; remainder rests at the back of the new level (M-31) |
| ReplaceOrder total at or below the filled quantity | `OrderReplaced` with leaves 0, Lost; order terminal, nothing trades (M-32) |
| ReplaceOrder reusing an ID, unknown or foreign target, terminal target, aggregate overflow | `OrderRejected` DuplicateClientOrderId, UnknownOrder, OrderAlreadyDone or InvalidQuantity, checked in that order (M-34); book unchanged (M-35) |

The same clientOrderId may be used by different clients. Ownership comes from
the (clientId, clientOrderId) key, so one client can never see or touch
another's order.

### Replace (issue #38)

`replace` implements matching-rules.md section 7. `quantity` is the new total
including filled quantity, so the open quantity becomes `quantity − filled`.
The order keeps its side, `clientOrderId` and `orderId`; later fills, cancels
and replaces use the original IDs, and `RestingOrder::quantity` becomes the
current total. A replace never uses an `orderId`. `OrderReplaced` is always the
first event of a successful replace and reports the open quantity before any
fill. Moving an order relinks its existing list node, so a replace allocates
only the request's ID entry and, after a price change, a new price level. Both
are allocated before any state changes and rolled back if allocation fails.

### Matching rules specification

The book implements [docs/architecture/matching-rules.md](../../docs/architecture/matching-rules.md),
which defines priority, execution price, events, ID handling and worked
examples. That specification is still pending joint review. It answers the
open questions of docs/architecture/protocol.md section 11 that the book depends on:

| Question | Behavior | Rule |
| --- | --- | --- |
| Q-5 uniqueness window | IDs are unique per client for the life of the book | M-22 |
| Q-6 accept before execute | `OrderAccepted` always comes first, even when the order fills completely on entry | M-16 |
| Q-7 execution price | the resting order's price | M-6 |
| Q-8 report order | maker report, then taker report | M-18 |
| Q-9 cancel target | `origClientOrderId` of the same client | M-25 |
| Q-10 self-trade | allowed; both reports go to the same client | M-19 |
| Q-15 duplicate NewOrder | reject, no idempotent replay | M-24 |

A command consumes its clientOrderId once it passes the duplicate check,
whatever its outcome (M-23). A rejected cancel or an overflow-rejected order
therefore still uses up its ID. A command that throws consumes nothing (M-27). Submission preflights its fill
count and reserves output capacity, then stages all container allocations before
matching. Allocation failure rolls back staged nodes and IDs, preserving book
state and existing output events. Cancellation reserves its output before
changing state. The caller's vector capacity may grow even when an operation
throws. Invalid `Side` values in inspection methods throw `std::invalid_argument`.

### Known limits

- Aggregates are checked per side. Each level total is at most its side's
  total, so checking the side covers every level. The book keeps no cumulative
  traded volume.
- Used IDs and finished orders are kept for the life of the book, so memory
  grows with the number of commands. A bounded window needs Q-5.
- Price levels and queues are standard containers that allocate per order. This
  is fine for functional testing. A pooled layout is needed before the book is
  on a measured hot path.
- There is no market order, time-in-force, or exchange-initiated cancel. Side
  and symbol cannot be replaced; cancel and resubmit instead.

### Tests

`tests/order_book_test.cpp` builds as `hft_matching_tests` and runs as the
ctest test `matching`, labelled both `unit` and `matching`:

```bash
ctest --preset debug -L matching --output-on-failure
```

`matching_exceptions` is a separate test executable that injects failures into
each allocation of submission, cancellation and replace. It verifies unchanged state and
outputs on failure, then compares a retry against a clean execution. Boundary
tests use a private friend test accessor to set order/trade counters near
exhaustion, without exposing counter mutation in the public API.

The tests check exact event sequences for each rule above. A seeded
2000-command random run checks the following after every command:
- the book never crosses
- no order overfills, and each fill's leaves quantity is exact
- every trade has one maker and one taker report

Side totals are compared with the sum of resting quantities every 100
commands and after the last one. Rebuilding the resting list after every
command made the asan run exceed the 20-second ctest limit with GCC 13 on
arm64, where ASan's stack-use-after-return detection is slow. For the same
reason the run has 2000 commands rather than 5000. At the end of that run, it
checks that filled plus cancelled plus resting
quantity equals each order's quantity, and that bought equals sold. It then
replays the same commands into a fresh book and requires identical events and
final state.

A second seeded run of 2000 commands, sized for the same asan limit, adds
replaces, including reused request IDs and targets that are unknown, request
IDs or terminal. Each OrderReplaced
is checked against the order's state just before it: total, open quantity,
side, price and reported priority, and a retained order's level queue must be
unchanged. A rejected replace must leave the book unchanged. The same
conservation, trade and replay checks apply, with each order's quantity being
its current total. Examples 8.4 and 8.5 of the matching rules are checked
event for event.

## Gateway validation (issue #10)

`hft::GatewaySession` in `include/hft/gateway.hpp` validates the command frames
of one client session and forwards only valid commands to the engine. It builds
as the static library `hft_gateway`, which links only `hft_common`. It has no
Aeron, thread or I/O dependency.

```cpp
hft::GatewaySession session(bound_client_id, symbol_catalog, engine);
hft::GatewayResult result = session.on_frame(frame);
```

`engine` is any `hft::CommandSink`, with `submit(NewOrder)`,
`cancel(CancelOrder)` and `replace(ReplaceOrder)`. `OrderBook` also takes an events vector, so a small
adapter that owns that vector connects the two (issue #16). `on_frame` returns
one of three actions:

| Action | Meaning | Caller's job |
| --- | --- | --- |
| `forwarded` | The command passed every check and was given to the engine unchanged | nothing |
| `rejected` | The command is correlatable but invalid; `result.reject` holds the OrderRejected | send it to the client |
| `session_closed` | The frame is not correlatable (D-26) or the session is unbound (D-27) | close the session |

### Checks

The gateway applies only the stateless checks that protocol.md section 8 gives
it. Duplicate IDs, cancel targets and ownership stay with the engine. The
checks run in this order, and a frame with several defects gets the reason of
the first one that fails:

| # | Check | Failure |
| --- | --- | --- |
| 1 | Session is bound to a clientId | close session (D-27) |
| 2 | ≥ 8 bytes, schema 421, template NewOrder, CancelOrder or ReplaceOrder, ≥ 20 bytes, clientOrderId in 1..2^64−2 | close session (D-26) |
| 3 | Version ≥ the template's minimum (NewOrder 0, CancelOrder 1, ReplaceOrder 2) | UnsupportedVersion |
| 4 | blockLength matches the version, and frame length = 8 + blockLength | MalformedMessage |
| 5 | clientId equals the bound clientId | UnknownClient |
| 6 | symbolId is in the catalog | UnknownSymbol |
| 7 | NewOrder side is Buy or Sell | InvalidSide |
| 8 | NewOrder price ≥ 1 tick | InvalidPrice |
| 9 | NewOrder quantity in 1..2^64−2 | InvalidQuantity |
| 10 | CancelOrder origClientOrderId in 1..2^64−2 | MalformedMessage |

ReplaceOrder follows protocol.md D-40: checks 3 to 6, then origClientOrderId
in 1..2^64−2 (MalformedMessage), price ≥ 1 tick (InvalidPrice) and quantity
in 1..2^64−2 (InvalidQuantity). Its rejects carry RequestType ReplaceOrder.

- Every reject carries the bound clientId, never the received one (D-5), and
  echoes the command's clientOrderId and request type.
- The reject echoes `symbolId` as received, or null when it is 0 or the null
  value. It is also null for version and length failures (checks 3 and 4),
  because the body layout is not trusted then.
- Check 10, and the ReplaceOrder target check, use MalformedMessage because no
  reason code names an invalid target, and UnknownOrder is raised only by the
  engine (protocol.md section 7).
- Version and length rules are the same as the protocol adapter's
  (protocol.md section 10). Fields are read through the generated SBE codecs.
- After a close, the session forwards nothing and counts each further frame in
  `frames_after_close()`. `uncorrelatable_frames()` counts the closing frame.
- Frame validation itself does not allocate or throw for frame contents. The
  constructor rejects an invalid bound clientId or symbol catalog. Exceptions
  from the configured `CommandSink` propagate to the caller; the gateway does
  not convert them into a rejection or claim the command was forwarded.

### Known limits

- The symbol catalog is a list given at construction. Until protocol.md Q-2 is
  decided, the matching rules propose symbol 1 with tick and lot size 1, so the
  gateway has no tick, lot, cap or band checks.
- Session binding comes from configuration (Q-11). There is no logon.
- D-26 asks for the event to be recorded on an asynchronous diagnostic path.
  None exists yet, so the counters are the only record.
- No admission control (Throttled, Q-14).
- Nothing connects the gateway to Aeron or to an engine yet. That is issue #16.

### Tests

`tests/gateway_test.cpp` builds as `hft_gateway_tests` and runs as the ctest
test `gateway`, labelled `unit` and `gateway`:

```bash
ctest --preset debug -L gateway --output-on-failure
```

A recording `CommandSink` checks that valid commands arrive unchanged and that
no rejected or uncorrelatable frame ever reaches it. The tests cover every
reason in the table, the check order for frames with several defects, version 0
and newer-version frames, and invalid configuration. A property test corrupts
each byte of a valid NewOrder, CancelOrder and ReplaceOrder frame and requires
the gateway to forward exactly the frames the protocol adapter decodes for the
bound client and catalog. ReplaceOrder also has its own reject table covering
every D-40 reason and check-order pair, and version 0 and 1 frames are
rejected with UnsupportedVersion.
