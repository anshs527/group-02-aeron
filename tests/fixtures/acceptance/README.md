# Acceptance fixtures

Each file is one deterministic order scenario: the commands clients send, the
responses each client must receive, and the book after each step. Fixtures use
the message and field names of `schemas/trading.xml` (schema 421, version 1) but
hold no SBE bytes. A matching engine test can apply them to domain structs, and
an end-to-end test can encode the same commands as frames. Golden SBE frames
stay in `tests/order_protocol_test.cpp`.

Issue #11 provides `hft_scripted_client`: a strict parser and transport-independent
client state machine. Its deterministic unit tests read this fixture. Issues #16
and #17 run it against the live exchange over Aeron IPC: the trader checks every
response, and the exchange (`local_exchange --fixture`) compares its live book
with each step's `book:`/`resting:` lines after that step's command. See the
[client interface](../../../cpp/trader/README.md).

The parser accepts schema 421 versions 1 and 2 for NewOrder, CancelOrder,
OrderAccepted, OrderExecuted, OrderCancelled and OrderRejected. Version 2
fixtures may also use ReplaceOrder and OrderReplaced, and OrderRejected with
`requestType=ReplaceOrder` (issue #38). Other message names are explicitly
rejected. The version-1 fixture is unchanged. Requirement metadata remains
pending review; successful parsing or execution does not approve it.

| File | Scenario |
| --- | --- |
| `partial_fill_then_cancel.txt` | A sells 10 @ 100, B buys 4 @ 100, A cancels the remaining 6; book ends empty |
| `replace_priority_and_fills.txt` | Version 2. A reduce keeps priority, an increase loses it, a crossing replace partly fills at the resting price, three replaces are rejected (duplicate ID, unknown target, filled target), and a replace below the filled quantity ends the order; book ends empty |

## Format

- Plain ASCII text with LF line endings.
- `#` starts a comment line. Blank lines are ignored. Comments appear only on
  their own lines, never after a directive.
- Every other line is a directive: a keyword ending in `:`, then
  space-separated `key=value` tokens. Keys are unique within a line. Values
  contain no spaces. A list value is comma-separated, for example `wait=2a,2b`.
- Integers are decimal with no sign, no separators and no leading zeros. No
  value is ever floating point. Prices are `priceTicks` or `fillPriceTicks` in
  integer ticks; quantities are integer instrument units. Literal `0` is allowed
  only for execution and OrderReplaced `leavesQuantity` and the `book:`
  resting count.
- Enum values use the schema names: `side=Buy|Sell`, `liquidity=Maker|Taker`,
  `priority=Retained|Lost`, `requestType=NewOrder|CancelOrder|ReplaceOrder`,
  and `rejectReason` as in the schema's RejectReason enum.
- OrderRejected lines always state `symbolId`. Rejects with a null symbol come
  only from the gateway and are covered by gateway tests, not fixtures.

### Directives

| Directive | Keys | Meaning |
| --- | --- | --- |
| `scenario:` | `name`, `schemaId`, `version`, `symbolId` | first directive; the schema version the fixture is written against and the single symbol it uses |
| `requires:` | `id`, `rule`, `status`, optional `source` | a draft decision the scenario depends on; all appear before the first `step:` |
| `step:` | `n` | starts step `n`; steps are numbered 1, 2, 3, ... and run in order |
| `cmd:` | `from`, `msg`, then message fields | the one command of the step, sent by client `from` |
| `expect:` | `ref`, `to`, `msg`, then message fields, optional `pending` | one response that client `to` must receive |
| `gate:` | `wait` | the `ref`s of every expected response that must arrive before the next `cmd:` is sent |
| `book:` | `symbolId`, `resting` | book state once the gate is met; `resting` is the number of `resting:` lines that follow, and `resting=0` means the book is empty |
| `resting:` | `side`, `priceTicks`, `orderId`, `clientId`, `clientOrderId`, `leavesQuantity` | one resting order, listed in priority order per side |

Each step has exactly this order: `step:`, one `cmd:`, one or more `expect:`,
one `gate:`, one `book:`, then `resting` lines of `resting:`.

### Message fields

`msg` is a schema message name. The keys after it are exactly that message's
schema fields, all present, with no others. The fixture states every field of
every message, including echoed ones, so a consumer compares whole messages.
`from`, `to`, `ref`, `msg` and `pending` are reserved keys; no schema field uses
these names.

`clientId` in a `cmd:` equals `from`, and in an `expect:` it equals `to`.
Clients are identified only by `clientId`; session binding (Q-11) is outside
these fixtures.

### Ordering and gating

`expect:` lines are listed in the engine's emission order under the draft
defaults. A consumer checks order only between responses to the same client,
because the protocol orders events only within one client's stream (D-9).
Across clients, only the set of responses is checked. An engine-level test that
sees the single emission stream may also check the cross-client order, which
is where Q-8 (maker report first) is observable.

The gate makes the scenario deterministic: the next command is sent only after
every response listed in `wait` has arrived. A gate lists every `expect:` of
its step. A response that is missing within the runner's deadline, or a
response that the step does not list, fails the scenario. No response may be
dropped silently.

### Identifiers

All IDs are fixed so results are exactly comparable. `clientOrderId` values are
chosen per client (101, 102 for client 1; 201 for client 2) to make lines easy
to read; uniqueness is only required per `clientId` (D-1). `orderId` and
`tradeId` start at 1 and increase by one per accepted order and per trade
(D-2).

### Pending markers

A `requires:` line names one draft decision the whole scenario depends on,
with `status=pending-review`. `source=origin/keshav-issue-4` marks a default
taken from the order book draft on that branch; it is cited, not copied.
`pending=` on a `cmd:` or `expect:` line names which of those decisions that
line depends on. Every ID in a `pending=` list has a `requires:` line. When a
decision is made, update or remove its `requires:` line and every line that
names it.

## Open questions

Each item below is pending. The fixture uses the stated current value, and the
listed decision will settle it. Protocol blockers are in `docs/architecture/protocol.md`
section 12 and questions in section 11. Matching questions are settled by the
Matching Rules Specification (issue #5), which does not exist yet, jointly with
the protocol owner. The fixture's `requires:` lines cover B-1, B-2, B-4, Q-6,
Q-7, Q-8 and Q-17, the decisions that could change a value or an order the
fixture asserts. The rows after Q-17 are assumptions or cases this scenario
does not exercise, so they appear only here.

| ID | Pending field or rule | Current value in the fixture | Lines affected | Settled by |
| --- | --- | --- | --- | --- |
| B-1 | Version 1 wire layout: templates 4–8, field names, offsets, enum and RejectReason codes | as in `schemas/trading.xml` version 1 | every `cmd:` and `expect:` | joint sign-off recorded in protocol.md section 12 |
| B-2 | Cancel target key (Q-9): `origClientOrderId` or `orderId` | CancelOrder uses `origClientOrderId=101` | step 3 `cmd:` and `expect:` | B-2 decision; targeting by `orderId` adds a CancelOrder field, and accepting either makes both optional |
| B-3 | Uncorrelatable rejects (Q-12): count-and-close or reject with a null `clientOrderId` | not exercised; every command is correlatable | none | B-3 decision; affects later reject fixtures |
| B-4 | Exchange-initiated cancels (Q-13): `cancelClientOrderId` required or optional | required, `cancelClientOrderId=102` | step 3 `expect:` | B-4 decision; if in scope the field becomes optional and a cancel reason field is likely added |
| Q-6 | OrderAccepted before the first OrderExecuted, and sent even for an order that fills completely on entry | B's OrderAccepted (2a) precedes its fill (2c) | step 2 | matching spec (draft default from `origin/keshav-issue-4`) |
| Q-7 | Execution price | resting price, `fillPriceTicks=100` | step 2 | matching spec (draft default from `origin/keshav-issue-4`); prices are equal here, so only the rule is pending, not the value |
| Q-8 | Maker report before taker report in one trade | 2b (Maker) listed before 2c (Taker) | step 2 | matching spec (draft default from `origin/keshav-issue-4`) |
| Q-17 | OrderCancelled reports only the open quantity | `cancelledQuantity=6`, not 10 | step 3 | joint review of protocol.md section 4.5 |
| Q-16 | Per-client sequence numbers and engine timestamps on events | not present; the fixture has no such fields | every `expect:` | joint review; adding them later is compatible under D-21 and would add keys to `expect:` lines |
| Q-2, Q-3, Q-4 | Tick size, lot size, quantity cap, price bounds | values 100, 10, 4, 6 are assumed valid | every order | symbol catalog and protocol review |
| Q-5 | `clientOrderId` uniqueness window | no ID is reused, so any window gives the same result | none | matching spec |
| Q-10 | Self-trade behavior | not exercised; A and B are different clients | none | matching spec |
| Q-11 | Client identity and session binding | `clientId` equals `from`/`to`; binding assumed | every line | gateway and logon design |
| Format | This file format itself | as above | all | implemented by issue #11; a format change updates the parser, this README and every fixture together |
