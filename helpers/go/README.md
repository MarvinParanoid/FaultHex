# FaultHex in Go tests

1. [Download or build FaultHex](../../docs/quickstart.md#1-get-the-program) and set
   `FAULTHEX_BIN` to the absolute path of the program. The published Linux archive is
   enough; you need no C++ compiler.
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

5. Run `go test -count=1 ./...`. Without `-count=1`, Go may show the cached result
   of a passing test after you have changed only a scenario file: FaultHex reads
   that file, so Go does not know about it.

**The assertions in the middle are the test.** `RequirePass` alone stays green when
your application books 60 of 100; see
[what a PASS does not say](../README.md#what-a-pass-does-not-say).

### As a module

The helper is a Go module of its own inside this repository, without version tags.
Name a commit, here that of version 0.2.0-alpha.1:

```bash
go get github.com/MarvinParanoid/FaultHex/helpers/go@daef1aee098c
```

```go
import faulthex "github.com/MarvinParanoid/FaultHex/helpers/go"
```

`go.mod` then records that commit, as `v0.0.0-…-daef1aee098c`. This gets the
helper only, not the program: [get that](../../docs/quickstart.md#1-get-the-program)
from the archive of the same version, or build it from the same commit or a later one.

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
application* booked from the ExecutionReports.

**The broker's book.** Instead of numbers of your own, compare with what the broker
executed. The helper does not compare for you. Write one function of your own for your
order model, here with `shopspring/decimal`:

```go
func sameOrder(t *testing.T, order Order, book faulthex.Order) {
	t.Helper()
	if string(order.Status) != book.OrdStatus || order.ClOrdID != book.ClOrdID ||
		!order.CumQty.Equal(decimal.NewFromInt(book.CumQty)) ||
		!order.AvgPx.Equal(decimal.RequireFromString(book.AvgPx)) || order.Executions != len(book.Trades) {
		t.Errorf("the application booked %+v, the broker %+v", order, book)
	}
}
```

and use it in every test:

```go
app.Close()
sameOrder(t, order, broker.Wait(t).Order(t, "o1")) // o1: the order's id in the scenario
```

`Order` requires the PASS. After an outcome you expect, name it first:

```go
result := broker.Wait(t)
result.RequireFail(t, "client_expectation") // or RequireError(t, "connection_lost")
book := result.Order(t, "o1")               // what the broker did until then, not what your client received
```

`book.Trades` has the ExecID, quantity, price and ClOrdID of each execution. After a
replace the earlier trades keep the earlier ClOrdID. `book.AvgPx` is rounded half up
to six decimals, as `DivRound(quantity, 6)` does.
The function above only counts the trades: with the right totals it misses a wrong
price or ClOrdID of a single one.
[book_test.go](../../examples/integration/go/book_test.go) compares the trades too,
after a replace and with two orders. What a comparison does not tell you is in
[Comparing with the broker's book](../README.md#comparing-with-the-brokers-book).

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

When only an assertion of your own failed, the output still says `FaultHex scenario:
PASS`: that line is about the broker, and the test fails all the same.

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
