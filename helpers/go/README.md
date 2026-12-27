# FaultHex in Go tests

1. [Build FaultHex](../../docs/building.md) and set `FAULTHEX_BIN` to the binary.
2. Copy [faulthex.go](faulthex.go) into your module, for example to
   `internal/faulthex/`.
3. Write a scenario, `testdata/filled.json`:

```json
{
  "schema": "faulthex.scenario/1",
  "name": "filled",
  "orders": [
    { "id": "o1",
      "match": { "qty": "100" },
      "steps": [ { "ack": {} }, { "trade": { "qty": "rest", "px": "100.00" } } ] }
  ],
  "unmatched_orders": "end_run",
  "end": { "after_last_step_ms": 0, "logout": "await_initiator" }
}
```

4. Write the test. `Connect`, `Buy` and `WaitDone` stand for your application's
   own code; [trader_test.go](../../examples/integration/go/trader_test.go) is
   the same test, complete, with QuickFIX/Go:

```go
func TestFilled(t *testing.T) {
	broker := faulthex.Start(t, "testdata/filled.json")
	app := Connect(t, broker.Host, broker.Port, broker.Initiator, broker.BrokerCompID)
	app.Buy("A1", "SYNX", "100")
	if order := app.WaitDone("A1"); order.Status != Filled {
		t.Errorf("order %+v", order)
	}
	app.Close() // logs out
	broker.Wait(t).RequirePass(t)
}
```

5. Run `go test ./...`.

## Your client's side

Connect to `broker.Host:broker.Port` with SenderCompID `broker.Initiator` and
TargetCompID `broker.BrokerCompID`, FIX.4.4, and a new session: MsgSeqNum 1.

**A fixed configuration.** Give the broker the port and CompIDs your application
already has. They are used as given, or the test fails:

```go
broker := faulthex.Start(t, "testdata/filled.json",
	faulthex.Options{Port: 15044, Initiator: "DESK1", BrokerCompID: "VENUE"})
```

**Parallel tests.** Each `Start` has its own port, process and directory. An
engine that registers sessions per process, such as QuickFIX/Go, also needs a
different `Initiator` in each parallel test.

## Checking the outcome

- `RequirePass` for the normal case. An order the broker rejects because the
  scenario says so is a PASS.
- `RequireError(t, "ended_by_policy")` when the test sends something the
  scenario does not accept; other reasons are listed
  [here](../README.md#what-makes-a-test-fail).
- `RequireFail(t, reason)` when the scenario is to be violated.
- `RequireNoWarnings` also refuses warnings, Session Rejects and
  BusinessMessageRejects. `Result.Warnings` and `Result.Rejects` list them.

**Partial fills and money.** Compare quantities and prices exactly, never as
`float64`: `math/big.Rat`, or your engine's decimal type. Compare what *your
application* booked from the ExecutionReports. FaultHex's own book, in
`broker_state.json`, tells you what the broker did, not what you did.

**A new case** is a new scenario file; a table-driven test needs one line more.

## When a test fails

The output has the reason and the evidence's path:

```text
FaultHex scenario: ERROR
  serve: no verdict -- could not establish that every script of the scenario was bound to an order and completed; ...
  An order did not match the scenario:
    script o1: OrderQty expected 100, observed 7
  reason: ended_by_policy
  evidence: /tmp/faulthex-TestFilled-707931707/1/run
```

`summary.json` there explains the verdict, `events.jsonl` has every event, and
`quickfix/` the FIX messages. The evidence of a failed test is kept, also when
only your own assertion failed. To keep every run, set `FAULTHEX_RUNS` or
`Options.Dir`.

The broker's own time limits are `Options.LogonTimeout`, `ScenarioTimeout` and
`LogoutTimeout`. If `go test -timeout` is close, `Wait` gives up in time to
report.

## Testing the helper itself

`go test .` uses an imitated process. With `FAULTHEX_BIN` set it also runs the
real FaultHex; `FAULTHEX_REQUIRED=1` turns a missing binary into a failure.
