# Acceptance fixtures

Each file is one deterministic order scenario: the commands clients send, the
responses each client must receive, and the book after each step. Fixtures use
the message and field names of `schemas/trading.xml` (schema 421) but
hold no SBE bytes. A matching engine test can apply them to domain structs, and
an end-to-end test can encode the same commands as frames. Golden SBE frames
stay in `tests/order_protocol_test.cpp`.

`hft_scripted_client` provides a strict parser and transport-independent
client state machine. Its deterministic unit tests read this fixture. The integration tests run it against the live exchange over Aeron IPC: the trader checks every
response, and the exchange (`local_exchange --fixture`) compares its live book
with each step's `book:`/`resting:` lines after that step's command. See the
[client interface](../../../cpp/trader/README.md).

The parser accepts schema 421 versions 1 and 2 for NewOrder, CancelOrder,
OrderAccepted, OrderExecuted, OrderCancelled and OrderRejected. Version 2
fixtures may also use ReplaceOrder and OrderReplaced, and OrderRejected with
`requestType=ReplaceOrder`. Other message names are explicitly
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

### Fixture assumptions

Each `pending=` reference on a command or expected event resolves to a `requires:` line with `status=pending-review`. The optional `source` field records the origin of that assumption. The parser checks these references and preserves the metadata.

See [protocol sections 11 and 12](../../../docs/architecture/protocol.md#11-design-assumptions) for the Q and B identifiers and [matching examples](../../../docs/architecture/matching-rules.md#8-worked-examples) for execution order, price, fills and cancellation quantities. The fixture tests behavior without implying formal review of the protocol.
