# Matching rules specification

Issue #5. This document defines how the first order book chooses which orders
trade, at what price, and what remains afterward. It is the matching-side
counterpart of [protocol.md](protocol.md), which defines the wire messages.
Decision IDs (D-n) and open questions (Q-n) refer to protocol.md.

> **Document status: Proposed - pending joint review.** Every rule below is a
> proposal for the joint review required by protocol.md section 12. Most rules
> match the defaults already implemented by the order book in PR #39 (issue #9),
> so adopting this specification needs no engine change. Nothing here changes
> the version 1 wire layout.
>
> **Replace (issue #37, 2026-12-01).** Section 7, rules M-28 to M-37 and the
> examples in section 8.4 and 8.5 add replace semantics. They are also
> **Proposed - pending joint review**. The wire messages are in protocol.md
> section 14 (schema version 2). Issue #38 (2026-12-07) implements them in
> `OrderBook::replace`; implementing them does not approve them.

## 1. Scope

- One symbol per book. Every command carries `symbolId`; the book owns exactly
  one and never sees another (section 6).
- Limit orders, cancellation and replace (section 7). No market orders,
  time-in-force variants, or exchange-initiated cancels.
- Every price is an integer number of ticks (`priceTicks`, int64) and every
  quantity an integer number of units (uint64). No floating-point value is used
  in matching, validation or reporting.
- The book is deterministic: the same sequence of commands always produces the
  same events and the same final book. It reads no clock, random source or
  transport state.

## 2. Priority

- **M-1. Best price first.** The highest bid and the lowest ask have priority.
- **M-2. FIFO at equal prices.** Orders at the same price trade in the order
  the book accepted them.
- **M-3. Partial fills keep priority.** A resting order that is partly filled
  keeps its queue position until it is fully filled or cancelled.
- **M-4. No priority changes otherwise.** Apart from fills (M-3), only a
  replace changes an order's queue position, and only as M-30 defines.

## 3. Crossing and execution price

- **M-5. Crossing.** An incoming buy trades while the best ask is less than or
  equal to its limit price. An incoming sell trades while the best bid is
  greater than or equal to its limit price.
- **M-6. Execution price (answers Q-7).** Every trade executes at the resting
  order's price. An aggressor whose limit is better than the resting price
  receives the better price (price improvement).
- **M-7. Fill quantity.** Each trade fills the smaller of the aggressor's
  remaining quantity and the resting order's remaining quantity.
- **M-8. Sweep.** The aggressor keeps trading against the next order by M-1 and
  M-2 until it is fully filled or the book no longer crosses.
- **M-9. Remainder.** Any unfilled aggressor quantity rests at its own limit
  price, at the back of that level. An order never rests at a crossed price.

## 4. Order state and quantity conservation

Each order has an original `quantity` and an open (`leaves`) quantity.

| Event | Effect on the order |
| --- | --- |
| Accepted | `leaves = quantity`; the order is live |
| Fill of q units | `leaves -= q`; the order is terminal when `leaves = 0` |
| Cancel | open quantity removed; `cancelledQuantity = leaves`; the order is terminal |
| Replace | `quantity` and `leaves` reset by M-29; the order is terminal when `leaves = 0` (M-32) |

- **M-10. Conservation.** For every order at every point:
  `filled + cancelled + resting = quantity`, where `resting` is `leaves` for a
  live order and 0 for a terminal one, and `quantity` is the order's current
  total: the accepted quantity, or the quantity set by its latest replace.
- **M-11. No overfill.** A fill never exceeds the open quantity of either
  order. `leavesQuantity` in OrderExecuted is the open quantity after that
  fill.
- **M-12. Balance.** Every trade fills the same quantity on one buy and one
  sell, so total bought equals total sold.
- **M-13. Partial-fill cancel (answers Q-17).** OrderCancelled reports only the
  open quantity at cancel time. Fills already reported stand.
- **M-14. Aggregate overflow.** Sums over several orders use checked
  arithmetic (D-28). A price level may hold at most UINT64_MAX−1, the largest
  quantity a market-data level can carry (UINT64_MAX is the wire null). A side
  total may reach UINT64_MAX when it is spread over several levels. A NewOrder
  whose resting remainder would push its level above UINT64_MAX−1 or its side
  above UINT64_MAX is rejected with InvalidQuantity and leaves the book
  unchanged.

## 5. Events

- **M-15. Command responses (D-4).** A NewOrder gets exactly one OrderAccepted
  or OrderRejected. A CancelOrder gets exactly one OrderCancelled or
  OrderRejected.
- **M-16. Accept before execute (answers Q-6).** OrderAccepted is always sent,
  and always before the order's first OrderExecuted, even when the order fills
  completely on entry. Every NewOrder then has one uniform first response,
  which simplifies client correlation and latency measurement.
- **M-17. Two reports per trade (D-7).** Each trade emits one OrderExecuted for
  the resting order (`liquidity = Maker`) and one for the aggressor
  (`liquidity = Taker`), with the same `tradeId`, `fillPriceTicks` and
  `fillQuantity`.
- **M-18. Report order (answers Q-8).** Within a trade, the maker report is
  emitted before the taker report. Trades are emitted in match order.
- **M-19. Self-trade (answers Q-10).** Allowed. When an aggressor matches a
  resting order of the same client, the trade happens normally and that client
  receives both the maker and the taker report. Self-trade prevention is out of
  scope: it would need an exchange-initiated cancel, which the version 1 wire
  cannot express (Q-13, B-4).
- **M-20. IDs (D-2).** `orderId` and `tradeId` start at 1 and increase by one
  per accepted order and per trade. A rejected NewOrder gets no `orderId`.

## 6. Identifiers, ownership and cancellation

- **M-21. Order key.** An order is identified by (`clientId`,
  `clientOrderId`). Different clients may use the same `clientOrderId`.
- **M-22. Uniqueness window (answers Q-5).** A `clientOrderId` is unique per
  client for the life of the book. NewOrder and CancelOrder share one namespace
  (D-1). IDs need not increase monotonically.
- **M-23. ID consumption.** A command uses up its `clientOrderId` once it passes
  the duplicate check, whatever its outcome. A rejected cancel or an
  overflow-rejected order still consumes its ID. This answers the question
  raised in PR #39.
- **M-24. Duplicate NewOrder (answers Q-15).** Rejected with
  DuplicateClientOrderId, whether the original is live or terminal (D-12,
  D-13). No idempotent replay. The original order is unaffected.
- **M-25. Cancel target (Q-9, B-2).** CancelOrder targets the sender's own order
  by `origClientOrderId`. The proposal is to keep this for version 1, because
  it needs no wire change.
- **M-26. Ownership.** Only the owner can cancel or replace an order. Because
  the key includes the sender's `clientId`, a cancel or replace can never reach
  another client's order. It is rejected as UnknownOrder and that order is
  untouched.

| Cancel case | Outcome |
| --- | --- |
| Live order of the sender | OrderCancelled with the open quantity (M-13) |
| Order already filled or cancelled | OrderRejected OrderAlreadyDone (D-14, D-15) |
| ID the sender never used for an order | OrderRejected UnknownOrder (D-16) |
| Order of another client | OrderRejected UnknownOrder (M-26) |
| Cancel reuses a used `clientOrderId` | OrderRejected DuplicateClientOrderId (D-17) |

## 7. Replace

A ReplaceOrder (protocol.md section 14) changes the limit price, the total
quantity, or both, of one of the sender's own live orders. The order's side,
symbol, `clientOrderId` and `orderId` never change (D-30). In this section `P`
and `L` are the order's price and open quantity before the replace, `P'` and
`L'` after it, `Q` is the requested total quantity, and `filled` is the
quantity the order has filled when the book processes the replace.

- **M-28. Target.** A replace finds its target exactly as a cancel does: by
  (`clientId`, `origClientOrderId`), and only among the sender's own orders
  (M-25, M-26). The request's own `clientOrderId` is consumed under M-23 and
  never names an order.
- **M-29. Quantity is the new total.** `Q` includes quantity already filled.
  If `Q > filled`, then `L' = Q − filled`; otherwise `L' = 0` (M-32). The
  order's total quantity becomes `max(Q, filled)`, which OrderReplaced reports
  as `quantity`, with `L'` as `leavesQuantity`. Both values are integers, the
  subtraction happens only when `Q > filled`, and `max(Q, filled)` never exceeds
  2^64−2, so neither can wrap. A total rather than an open quantity means a
  replace that races fills (D-38) can never give the client more total
  quantity than it asked for.
- **M-30. Priority.** The first matching row applies:

  | Change | Queue position | `priority` reported |
  | --- | --- | --- |
  | `L' = 0` (M-32) | removed from the book | Lost |
  | `P' ≠ P` | back of level `P'`, after any trading under M-31 | Lost |
  | `P' = P` and `L' > L` | back of level `P` | Lost |
  | `P' = P` and `L' < L` | unchanged | Retained |
  | `P' = P` and `L' = L` (no change) | unchanged | Retained |

  A reduction keeps priority because it cannot disadvantage the orders behind
  it. An increase or a price change is a new arrival at its level for time
  priority. The reported value follows these rules, not the observed position:
  an increase of an order that is already last in its level still reports
  Lost.
- **M-31. Price change that crosses.** If `P'` crosses the opposite side
  (M-5), the order leaves level `P` and trades as an aggressor with `L'` open,
  under M-5 to M-8, at the resting orders' prices (M-6). Its reports carry
  `liquidity = Taker`; the resting orders keep their own priority. Any
  remainder rests at the back of level `P'` (M-9). Self-trade is allowed
  (M-19). A replace that keeps the price never trades, because the book never
  rests crossed (M-9).
- **M-32. Reducing to the filled quantity.** If `Q ≤ filled`, the open quantity
  is removed and the order is terminal. OrderReplaced reports
  `quantity = filled`, `leavesQuantity = 0` and `priority = Lost`. No
  OrderCancelled is sent and nothing trades, whatever `P'` is. A later cancel or
  replace of the order is rejected with OrderAlreadyDone.
- **M-33. Events.** A replace emits exactly one OrderReplaced or one
  OrderRejected (D-4). OrderReplaced comes first and reports `L'` before any
  fill. The trades of M-31 follow in match order with the maker report before
  the taker report (M-18), each with decreasing `leavesQuantity`. Trades take
  the next `tradeId` (M-20). A replace never consumes an `orderId`.
- **M-34. Engine checks, in order.** The first failure decides the outcome:
  1. The request's `clientOrderId` was already used: DuplicateClientOrderId.
  2. The target is not an order of the sender: UnknownOrder.
  3. The target is terminal: OrderAlreadyDone.
  4. The new open quantity would overflow an aggregate (M-36): InvalidQuantity.

  Once check 1 passes, the request's ID is consumed even if a later check
  rejects it (M-23). Gateway-owned defects are defensive assertions under M-27.
- **M-35. A rejected replace has no effect.** The target's price, quantity,
  open quantity and queue position are unchanged, and nothing trades.
- **M-36. Aggregate overflow.** Before any state changes or fills, the book
  checks with checked arithmetic (D-28) that every price level it would change
  stays at or below UINT64_MAX−1 and the side total at or below UINT64_MAX, the
  same limits as a NewOrder (M-14). At the same price, the level and side grow
  by `L' − L` when `L' > L`. After a price change, `L` leaves level `P` and the
  remainder left after the planned M-31 trades joins level `P'` and the side.
  A replace that would overflow is rejected with InvalidQuantity under M-35,
  like a NewOrder under M-14.
- **M-37. Sequential processing.** The book processes commands one at a time.
  A replace sees the effects of every earlier command, including fills the
  client had not yet received. There is no pending-replace state, and the same
  command sequence always produces the same events (section 1).

| Replace case | Outcome |
| --- | --- |
| Live order, same price, smaller total | OrderReplaced, `priority = Retained` |
| Live order, same price and total | OrderReplaced, `priority = Retained`; nothing changes |
| Live order, same price, larger total | OrderReplaced, `priority = Lost`; back of its level |
| Live order, new price | OrderReplaced, `priority = Lost`; may trade as taker (M-31) |
| Live order, total at or below its filled quantity | OrderReplaced, `leavesQuantity = 0`, `priority = Lost`; order terminal (M-32) |
| Order filled, cancelled, or made terminal by a replace | OrderRejected OrderAlreadyDone (D-37) |
| ID the sender never used for an order, a request ID, or another client's order | OrderRejected UnknownOrder (D-36) |
| Replace reuses a used `clientOrderId` | OrderRejected DuplicateClientOrderId (D-35) |
| New open quantity would push its level above UINT64_MAX−1 or its side above UINT64_MAX | OrderRejected InvalidQuantity (M-36) |

## 8. Worked examples

Each example starts with an empty book for symbol 1. `C1`, `C2`, `C3` are
client IDs 1, 2 and 3. Events are listed in emission order. Event fields are
abbreviated: `coid` is clientOrderId, `oid` is orderId, `tid` is tradeId.

### 8.1 Partial fill, then cancel (the Week 3 acceptance scenario)

| # | Command | Events |
| --- | --- | --- |
| 1 | C1 NewOrder coid 1, sell 10 @ 100 | OrderAccepted C1 coid 1, oid 1, sell 10 @ 100 |
| 2 | C2 NewOrder coid 1, buy 4 @ 100 | OrderAccepted C2 coid 1, oid 2, buy 4 @ 100 |
| | | OrderExecuted C1 coid 1, oid 1, tid 1, 4 @ 100, leaves 6, Maker |
| | | OrderExecuted C2 coid 1, oid 2, tid 1, 4 @ 100, leaves 0, Taker |
| 3 | C1 CancelOrder coid 2, orig 1 | OrderCancelled C1 cancel coid 2, orig 1, oid 1, cancelled 6 |

Book after step 2: asks `100: [oid 1, 6]`. Final book: empty.

| Order | Quantity | Filled | Cancelled | Resting |
| --- | --- | --- | --- | --- |
| oid 1 (C1 sell) | 10 | 4 | 6 | 0 |
| oid 2 (C2 buy) | 4 | 4 | 0 | 0 |

Bought 4 = sold 4.

### 8.2 One order crossing several resting orders

| # | Command | Events |
| --- | --- | --- |
| 1 | C1 NewOrder coid 1, sell 3 @ 100 | OrderAccepted oid 1 |
| 2 | C2 NewOrder coid 1, sell 2 @ 100 | OrderAccepted oid 2 |
| 3 | C1 NewOrder coid 2, sell 5 @ 101 | OrderAccepted oid 3 |
| 4 | C3 NewOrder coid 1, buy 7 @ 101 | OrderAccepted C3 coid 1, oid 4, buy 7 @ 101 |
| | | OrderExecuted C1 oid 1, tid 1, 3 @ 100, leaves 0, Maker |
| | | OrderExecuted C3 oid 4, tid 1, 3 @ 100, leaves 4, Taker |
| | | OrderExecuted C2 oid 2, tid 2, 2 @ 100, leaves 0, Maker |
| | | OrderExecuted C3 oid 4, tid 2, 2 @ 100, leaves 2, Taker |
| | | OrderExecuted C1 oid 3, tid 3, 2 @ 101, leaves 3, Maker |
| | | OrderExecuted C3 oid 4, tid 3, 2 @ 101, leaves 0, Taker |

Book before step 4: asks `100: [oid 1, 3] [oid 2, 2]`, `101: [oid 3, 5]`.
Final book: asks `101: [oid 3, 3]`, no bids.

This shows best price first (M-1: level 100 before 101), FIFO (M-2: oid 1
before oid 2), the resting price (M-6: C3 pays 100 for 5 units despite its 101
limit), and a partially filled maker keeping its place (M-3: oid 3).

| Order | Quantity | Filled | Cancelled | Resting |
| --- | --- | --- | --- | --- |
| oid 1 (C1 sell) | 3 | 3 | 0 | 0 |
| oid 2 (C2 sell) | 2 | 2 | 0 | 0 |
| oid 3 (C1 sell) | 5 | 2 | 0 | 3 |
| oid 4 (C3 buy) | 7 | 7 | 0 | 0 |

Bought 7 = sold 3 + 2 + 2 = 7.

### 8.3 Cancellation outcomes and duplicate IDs

| # | Command | Events |
| --- | --- | --- |
| 1 | C1 NewOrder coid 1, buy 10 @ 99 | OrderAccepted C1 coid 1, oid 1 |
| 2 | C2 NewOrder coid 1, sell 4 @ 98 | OrderAccepted C2 coid 1, oid 2 |
| | | OrderExecuted C1 oid 1, tid 1, 4 @ 99, leaves 6, Maker |
| | | OrderExecuted C2 oid 2, tid 1, 4 @ 99, leaves 0, Taker |
| 3 | C2 CancelOrder coid 2, orig 1 | OrderRejected C2 coid 2, CancelOrder, OrderAlreadyDone |
| 4 | C1 CancelOrder coid 2, orig 1 | OrderCancelled C1 cancel coid 2, orig 1, oid 1, cancelled 6 |
| 5 | C1 CancelOrder coid 3, orig 1 | OrderRejected C1 coid 3, CancelOrder, OrderAlreadyDone |
| 6 | C1 CancelOrder coid 4, orig 9 | OrderRejected C1 coid 4, CancelOrder, UnknownOrder |
| 7 | C1 NewOrder coid 2, buy 1 @ 99 | OrderRejected C1 coid 2, NewOrder, DuplicateClientOrderId |

- Step 2: C2 sells at 98 but trades at 99, the resting bid's price (M-6).
- Step 3: C2's own order 1 is already filled. The same `clientOrderId` belongs
  to different orders for C1 and C2 (M-21).
- Step 4: only the open 6 units are cancelled (M-13).
- Steps 5 and 6 still consume IDs 3 and 4 (M-23).
- Step 7: ID 2 was used by C1's cancel in step 4 (D-1, D-17). The book is
  unchanged.

Final book: empty.

| Order | Quantity | Filled | Cancelled | Resting |
| --- | --- | --- | --- | --- |
| oid 1 (C1 buy) | 10 | 4 | 6 | 0 |
| oid 2 (C2 sell) | 4 | 4 | 0 | 0 |

Bought 4 = sold 4.

### 8.4 Replace and queue priority

`rcoid` is the replace request's clientOrderId; `pri` is the reported
QueuePriority. Replace commands give the new price and the new total quantity.

| # | Command | Events |
| --- | --- | --- |
| 1 | C1 NewOrder coid 1, buy 10 @ 100 | OrderAccepted C1 coid 1, oid 1, buy 10 @ 100 |
| 2 | C2 NewOrder coid 1, buy 5 @ 100 | OrderAccepted C2 coid 1, oid 2, buy 5 @ 100 |
| 3 | C1 ReplaceOrder coid 2, orig 1, 100, total 6 | OrderReplaced C1 rcoid 2, orig 1, oid 1, buy 6 @ 100, leaves 6, pri Retained |
| 4 | C1 ReplaceOrder coid 3, orig 1, 100, total 9 | OrderReplaced C1 rcoid 3, orig 1, oid 1, buy 9 @ 100, leaves 9, pri Lost |
| 5 | C3 NewOrder coid 1, sell 7 @ 100 | OrderAccepted C3 coid 1, oid 3, sell 7 @ 100 |
| | | OrderExecuted C2 coid 1, oid 2, tid 1, 5 @ 100, leaves 0, Maker |
| | | OrderExecuted C3 coid 1, oid 3, tid 1, 5 @ 100, leaves 2, Taker |
| | | OrderExecuted C1 coid 1, oid 1, tid 2, 2 @ 100, leaves 7, Maker |
| | | OrderExecuted C3 coid 1, oid 3, tid 2, 2 @ 100, leaves 0, Taker |
| 6 | C1 ReplaceOrder coid 4, orig 1, 101, total 6 | OrderReplaced C1 rcoid 4, orig 1, oid 1, buy 6 @ 101, leaves 4, pri Lost |

- Step 3: a reduction at the same price keeps oid 1 ahead of oid 2 (M-30).
  Bids: `100: [oid 1, 6] [oid 2, 5]`.
- Step 4: an increase sends oid 1 to the back of its level (M-30). Bids:
  `100: [oid 2, 5] [oid 1, 9]`. Without step 4, C3 would have filled 6 against
  C1 and 1 against C2.
- Step 5: oid 1's executions still carry coid 1, its original ID (D-30).
- Step 6: oid 1 has filled 2, so a total of 6 leaves 4 open (M-29). The price
  changed, so priority is lost; 101 does not cross an empty ask side (M-31).

Final book: bids `101: [oid 1, 4]`, no asks.

| Order | Quantity | Filled | Cancelled | Resting |
| --- | --- | --- | --- | --- |
| oid 1 (C1 buy) | 6 | 2 | 0 | 4 |
| oid 2 (C2 buy) | 5 | 5 | 0 | 0 |
| oid 3 (C3 sell) | 7 | 7 | 0 | 0 |

Bought 2 + 5 = 7 = sold 7. Quantity for oid 1 is its current total, set by
step 6 (M-10).

### 8.5 Crossing replace, reducing to the filled quantity, and rejects

| # | Command | Events |
| --- | --- | --- |
| 1 | C1 NewOrder coid 1, sell 4 @ 102 | OrderAccepted C1 coid 1, oid 1, sell 4 @ 102 |
| 2 | C2 NewOrder coid 1, buy 10 @ 100 | OrderAccepted C2 coid 1, oid 2, buy 10 @ 100 |
| 3 | C2 ReplaceOrder coid 2, orig 1, 103, total 10 | OrderReplaced C2 rcoid 2, orig 1, oid 2, buy 10 @ 103, leaves 10, pri Lost |
| | | OrderExecuted C1 coid 1, oid 1, tid 1, 4 @ 102, leaves 0, Maker |
| | | OrderExecuted C2 coid 1, oid 2, tid 1, 4 @ 102, leaves 6, Taker |
| 4 | C2 ReplaceOrder coid 3, orig 1, 103, total 3 | OrderReplaced C2 rcoid 3, orig 1, oid 2, buy 4 @ 103, leaves 0, pri Lost |
| 5 | C2 ReplaceOrder coid 4, orig 1, 103, total 10 | OrderRejected C2 coid 4, ReplaceOrder, OrderAlreadyDone |
| 6 | C2 ReplaceOrder coid 3, orig 1, 101, total 5 | OrderRejected C2 coid 3, ReplaceOrder, DuplicateClientOrderId |
| 7 | C2 ReplaceOrder coid 5, orig 2, 101, total 5 | OrderRejected C2 coid 5, ReplaceOrder, UnknownOrder |
| 8 | C3 ReplaceOrder coid 7, orig 1, 101, total 5 | OrderRejected C3 coid 7, ReplaceOrder, UnknownOrder |

- Step 3: the new price crosses the ask at 102, so oid 2 trades as taker at the
  resting price, 102, not its new limit of 103 (M-31, M-6). OrderReplaced comes
  first and reports leaves 10, before the fill (M-33). Book after step 3: bids
  `103: [oid 2, 6]`, no asks.
- Step 4: the total of 3 is below the 4 already filled, so the open 6 units are
  removed, the reported total is the filled 4, and the order is terminal
  (M-32). No OrderCancelled is sent.
- Step 5: the order is terminal (D-37).
- Step 6: coid 3 was used by step 4 (D-35). Nothing else is checked.
- Step 7: coid 2 named a replace request, not an order (D-36).
- Step 8: C3 has no order with coid 1. C1's and C2's orders with coid 1 are
  unreachable for C3 (M-26).
- Steps 5, 7 and 8 consume IDs C2 4, C2 5 and C3 7 (M-23).

Final book: empty.

| Order | Quantity | Filled | Cancelled | Resting |
| --- | --- | --- | --- | --- |
| oid 1 (C1 sell) | 4 | 4 | 0 | 0 |
| oid 2 (C2 buy) | 4 | 4 | 0 | 0 |

Bought 4 = sold 4. The 6 units removed in step 4 are not cancelled quantity:
the replace lowered oid 2's total to 4 (M-10, M-29).

## 9. Engine interface

The engine takes validated domain structs, never SBE frames or Aeron buffers
(D-10). The interface below is the one implemented in PR #39
(`cpp/exchange/include/hft/order_book.hpp`). This specification adopts it.

```cpp
namespace hft {
using OrderEvent = std::variant<OrderAccepted, OrderRejected,
                                OrderCancelled, OrderExecuted,
                                OrderReplaced>; // OrderReplaced since version 2

class OrderBook {
  public:
    explicit OrderBook(std::uint32_t symbol_id);
    void submit(const NewOrder& order, std::vector<OrderEvent>& events);
    void cancel(const CancelOrder& request, std::vector<OrderEvent>& events);
    // Read-only inspection: best_bid, best_ask, level_quantity,
    // side_quantity, resting, live_order, live_order_count.
};
} // namespace hft
```

- Commands and events are the structs in `hft/protocol.hpp`, using integer
  ticks and quantities.
- Each call appends its events to the caller's vector in emission order and
  never clears it. The caller decides where events go, so the gateway routes
  them by `clientId` (protocol.md section 6) and the book has no transport
  dependency.
- **M-27. Validation split (protocol.md section 8).** The book makes only the
  stateful checks: duplicate IDs, cancel target, ownership, already-done
  orders and aggregate overflow. Each produces OrderRejected. A gateway-owned
  defect, or a `symbolId` other than the book's, is a defensive assertion: the
  book throws `std::invalid_argument` and changes no state. The gateway must
  never forward such a command.
- A command that throws consumes no `clientOrderId`.
- Schema version 2 adds `OrderReplaced` to `OrderEvent` and `ReplaceOrder` to
  `OrderCommand` in `hft/protocol.hpp`. Issue #38 adds
  `void replace(const ReplaceOrder& request, std::vector<OrderEvent>& events);`
  to the book with the same append-only, throw-without-change contract.
  `RestingOrder::quantity` is the order's current total (M-10, M-29).

## 10. Open decisions for the protocol owner

The matching rules answer Q-5, Q-6, Q-7, Q-8, Q-10, Q-15 and Q-17 above. The
following stay with the protocol owner and the joint review:

| Item | Matching-side recommendation |
| --- | --- |
| B-1 version 1 sign-off | No layout change is needed for these rules. |
| B-2 / Q-9 cancel target | Keep `origClientOrderId` for version 1 (M-25). |
| B-3 / Q-12 uncorrelatable commands | No matching impact. Keep count-and-close (D-26, D-27). |
| B-4 / Q-13 exchange-initiated cancels | Out of scope for version 1. Self-trade is allowed (M-19), so none are needed. |
| Q-2 tick and lot size | Wire prices are already ticks. Propose tick 1 and lot 1 for symbol 1 until a catalog exists. |
| Q-3 / Q-4 quantity cap, price band | No cap needed for correctness; D-28 keeps aggregates safe. |
| Q-11 client identity | Gateway concern; no matching impact. |
| Q-14 Throttled | Gateway concern; no matching impact. |
| Q-16 sequencing and timestamps | Defer to roadmap task 4; the book is deterministic without them. |

After the joint review, record each outcome with its date and participants in
protocol.md section 12, then remove the "Proposed" status here.

## 11. Known limits

- Used IDs and finished orders are kept for the life of the book (M-22), so
  memory grows with the number of commands. A bounded window needs a revised
  Q-5.
- No market orders, time-in-force or exchange-initiated cancels. A replace
  cannot change side or symbol (D-30).
- No durability, restart or replay semantics. Those are roadmap task 4.
