# Exchange

Gateway, transport-independent single-symbol matching engine, and market-data
service (roadmap tasks 2–5). Only the gateway's validation exists so far. There
is no matching engine, engine process, or market-data service yet.

## Gateway validation (issue #10)

`hft::GatewaySession` in `include/hft/gateway.hpp` validates the command frames
of one client session and forwards only valid commands to the engine. It builds
as the static library `hft_gateway`, which links only `hft_common`. It has no
Aeron, thread or I/O dependency.

```cpp
hft::GatewaySession session(bound_client_id, symbol_catalog, engine);
hft::GatewayResult result = session.on_frame(frame);
```

`engine` is any `hft::CommandSink`, whose `submit(NewOrder)` and
`cancel(CancelOrder)` match the planned `OrderBook` interface. `on_frame`
returns one of three actions:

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
| 2 | ≥ 8 bytes, schema 421, template NewOrder or CancelOrder, ≥ 20 bytes, clientOrderId in 1..2^64−2 | close session (D-26) |
| 3 | Version ≥ the template's minimum (NewOrder 0, CancelOrder 1) | UnsupportedVersion |
| 4 | blockLength matches the version, and frame length = 8 + blockLength | MalformedMessage |
| 5 | clientId equals the bound clientId | UnknownClient |
| 6 | symbolId is in the catalog | UnknownSymbol |
| 7 | NewOrder side is Buy or Sell | InvalidSide |
| 8 | NewOrder price ≥ 1 tick | InvalidPrice |
| 9 | NewOrder quantity in 1..2^64−2 | InvalidQuantity |
| 10 | CancelOrder origClientOrderId in 1..2^64−2 | MalformedMessage |

- Every reject carries the bound clientId, never the received one (D-5), and
  echoes the command's clientOrderId and request type.
- The reject echoes `symbolId` as received, or null when it is 0 or the null
  value. It is also null for version and length failures (checks 3 and 4),
  because the body layout is not trusted then.
- Check 10 uses MalformedMessage because no reason code names an invalid cancel
  target, and UnknownOrder is raised only by the engine (protocol.md section 7).
- Version and length rules are the same as the protocol adapter's
  (protocol.md section 10). Fields are read through the generated SBE codecs.
- After a close, the session forwards nothing and counts each further frame in
  `frames_after_close()`. `uncorrelatable_frames()` counts the closing frame.
- `on_frame` does not allocate or throw for any frame content. Only the
  constructor throws, for an invalid bound clientId or symbol catalog.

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
each byte of a valid NewOrder and CancelOrder frame and requires the gateway to
forward exactly the frames the protocol adapter decodes for the bound client
and catalog.
