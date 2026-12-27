# FaultHex in Go tests

1. [Build FaultHex](../../docs/quickstart.md#1-get-the-program) and set
   `FAULTHEX_BIN` to the absolute path of the binary.
2. Copy [faulthex.go](faulthex.go) into your module, for example to
   `internal/faulthex/`, or [add it with `go get`](#as-a-module).
3. Write a scenario, `testdata/partial-then-filled.json`:

```json
{
  "schema": "faulthex.scenario/1",
  "name": "partial-then-filled",
  "orders": [
    { "id": "o1",
      "match": { "side": "buy", "qty": "100" },
      "steps": [
        { "ack": {} },
        { "trade": { "qty": "40", "px": "100.00" } },
        { "trade": { "qty": "rest", "px": "101.00" } }
      ] }
  ],
  "unmatched_orders": "end_run",
  "end": { "after_last_step_ms": 0, "logout": "await_initiator" }
}
```

4. Write the test. `Connect`, `Buy`, `WaitDone` and the fields of `order` stand
   for your application's own code, `dec` for its exact decimal type;
   [trader_test.go](../../examples/integration/go/trader_test.go) is the same test,
   complete, with QuickFIX/Go:

```go
func TestPartialFills(t *testing.T) {
	broker := faulthex.Start(t, "testdata/partial-then-filled.json")
	app := Connect(t, broker.Host, broker.Port, broker.Initiator, broker.BrokerCompID)
	app.Buy("A1", "SYNX", "100")
	order := app.WaitDone("A1")

	// Your application's books. FaultHex cannot see them.
	if order.Status != Filled || !order.CumQty.Equal(dec("100")) ||
		!order.AvgPx.Equal(dec("100.6")) || order.Executions != 2 {
		t.Errorf("order %+v", order)
	}

	app.Close()                   // logs out, which ends the scenario
	broker.Wait(t).RequirePass(t) // the broker's side
}
```

5. Run `go test ./...`.

**The assertions in the middle are the test.** `RequirePass` alone stays green when
your application books 60 of 100; see
[what a PASS does not say](../README.md#what-a-pass-does-not-say).

### As a module

The helper is a Go module of its own inside this repository, without version tags.
Name a commit:

```bash
go get github.com/MarvinParanoid/FaultHex/helpers/go@af3d57de3cd5
```

```go
import faulthex "github.com/MarvinParanoid/FaultHex/helpers/go"
```

`go.mod` then records that commit, as `v0.0.0-…-af3d57de3cd5`. This gets the
helper only, not the program: build FaultHex from the same commit or a later one.

## Your client's side

Connect to `broker.Host:broker.Port` with SenderCompID `broker.Initiator` and
TargetCompID `broker.BrokerCompID`, FIX.4.4, and a new session: MsgSeqNum 1.

**A fixed configuration.** Give the broker the port and CompIDs your application
already has. They are used as given, or the test fails:

```go
broker := faulthex.Start(t, "testdata/partial-then-filled.json",
	faulthex.Options{Port: 15044, Initiator: "DESK1", BrokerCompID: "VENUE"})
```

**Parallel tests.** Each `Start` has its own port, process and directory. An
engine that registers sessions per process, such as QuickFIX/Go, also needs a
different `Initiator` in each parallel test:

```go
t.Parallel()
broker := faulthex.Start(t, "testdata/partial-then-filled.json",
	faulthex.Options{Initiator: "TRADER1"})
```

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
`float64` and never as text: `Equal` of your engine's decimal type, or `Cmp` of
`math/big.Rat`. Both take 100.6 and 100.600000 for the same number. Compare what *your
application* booked from the ExecutionReports. FaultHex's own book, in
`broker_state.json`, tells you what the broker did, not what you did.

**A new case** is a new scenario file; a table-driven test needs one line more.

## When a test fails

The output has the reason and the evidence's path:

```text
FaultHex scenario: ERROR
  serve: no verdict -- An order did not match the scenario: script o1: OrderQty (38) expected 100, observed 7
  An order did not match the scenario:
    script o1: OrderQty (38) expected 100, observed 7
  reason: ended_by_policy
  evidence: /tmp/faulthex-TestFilled-707931707/run
```

`summary.json` there explains the verdict, `events.jsonl` has every event, and
`quickfix/` the FIX messages. The evidence of a failed test is kept, also when
only your own assertion failed. To choose the place and keep every run, set
`FAULTHEX_RUNS` or `Options.Dir`; see
[daily use and CI](../README.md#daily-use-and-ci).

An ERROR here means that the scenario did not finish, not that FaultHex is broken.
The lines between the summary and the reason are FaultHex's own diagnosis.

Without the binary the test fails at once:
`FaultHex not found: set FAULTHEX_BIN to its binary, or add its directory to PATH`.
More causes are in the
[troubleshooting table](../../docs/quickstart.md#7-troubleshooting).

The broker's own time limits are `Options.LogonTimeout`, `ScenarioTimeout` and
`LogoutTimeout`. If `go test -timeout` is close, `Wait` gives up in time to
report.

## Testing the helper itself

`go test .` uses an imitated process. With `FAULTHEX_BIN` set it also runs the
real FaultHex; `FAULTHEX_REQUIRED=1` turns a missing binary into a failure.
