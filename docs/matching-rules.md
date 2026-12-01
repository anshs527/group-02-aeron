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

## 1. Scope

- One symbol per book. Every command carries `symbolId`; the book owns exactly
  one and never sees another (section 6).
- Limit orders and cancellation only. No market orders, replace/amend,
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
- **M-4. No priority changes otherwise.** Without replace/amend, nothing else
  moves an order within its level.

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

- **M-10. Conservation.** For every order at every point:
  `filled + cancelled + resting = quantity`, where `resting` is `leaves` for a
  live order and 0 for a terminal one.
- **M-11. No overfill.** A fill never exceeds the open quantity of either
  order. `leavesQuantity` in OrderExecuted is the open quantity after that
  fill.
- **M-12. Balance.** Every trade fills the same quantity on one buy and one
  sell, so total bought equals total sold.
- **M-13. Partial-fill cancel (answers Q-17).** OrderCancelled reports only the
  open quantity at cancel time. Fills already reported stand.
- **M-14. Aggregate overflow.** Sums over several orders use checked
  arithmetic (D-28). A NewOrder whose resting remainder would overflow an
  aggregate is rejected with InvalidQuantity and leaves the book unchanged.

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
- **M-26. Ownership.** Only the owner can cancel an order. Because the key
  includes the sender's `clientId`, a cancel can never reach another client's
  order. It is rejected as UnknownOrder and that order is untouched.

| Cancel case | Outcome |
| --- | --- |
| Live order of the sender | OrderCancelled with the open quantity (M-13) |
| Order already filled or cancelled | OrderRejected OrderAlreadyDone (D-14, D-15) |
| ID the sender never used for an order | OrderRejected UnknownOrder (D-16) |
| Order of another client | OrderRejected UnknownOrder (M-26) |
| Cancel reuses a used `clientOrderId` | OrderRejected DuplicateClientOrderId (D-17) |

## 7. Worked examples

Each example starts with an empty book for symbol 1. `C1`, `C2`, `C3` are
client IDs 1, 2 and 3. Events are listed in emission order. Event fields are
abbreviated: `coid` is clientOrderId, `oid` is orderId, `tid` is tradeId.

### 7.1 Partial fill, then cancel (the Week 3 acceptance scenario)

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

### 7.2 One order crossing several resting orders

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

### 7.3 Cancellation outcomes and duplicate IDs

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

## 8. Engine interface

The engine takes validated domain structs, never SBE frames or Aeron buffers
(D-10). The interface below is the one implemented in PR #39
(`cpp/exchange/include/hft/order_book.hpp`). This specification adopts it.

```cpp
namespace hft {
using OrderEvent = std::variant<OrderAccepted, OrderRejected,
                                OrderCancelled, OrderExecuted>;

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

## 9. Open decisions for the protocol owner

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

## 10. Known limits

- Used IDs and finished orders are kept for the life of the book (M-22), so
  memory grows with the number of commands. A bounded window needs a revised
  Q-5.
- No replace/amend (issues #37, #38), market orders, time-in-force or
  exchange-initiated cancels.
- No durability, restart or replay semantics. Those are roadmap task 4.
