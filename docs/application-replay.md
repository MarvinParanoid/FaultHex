# Application replay: the same report, twice

What does your FIX client do when it receives the same execution twice?

A broker or a gateway may send an ExecutionReport again, for example after a
failover or because of a fault on its side. The second copy carries the same ExecID.
It is not a new trade. A client that books it anyway reports a position the
broker never executed. Every test of the normal flow stays green.

FaultHex can send a report again, on purpose, with one line in a scenario
(`repeat_report`). This page runs a test that catches a client booking a fill
twice, and shows where to look when it fails.
[Repeating a report](scenarios.md#repeating-a-report) is the reference.

## A duplicate partial fill

The broker fills a buy order for 100 in two parts, and sends the first part
twice:

| # | Report | ExecID | CumQty | AvgPx |
|---|---|---|---|---|
| 1 | New | E1 | 0 | 0 |
| 2 | Trade 40 @ 100.00 | E2 | 40 | 100.000000 |
| 3 | the same report again, under a new MsgSeqNum | **E2** | 40 | 100.000000 |
| 4 | Trade 60 @ 101.00, Filled | E3 | 100 | 100.600000 |

The broker executed two trades: 40 × 100.00 + 60 × 101.00 = 10060.00 for 100
shares, an average of **100.600000**.

A client that books report 3 as a third trade has 40 + 40 + 60 = **140** shares
for 4000.00 + 4000.00 + 6060.00 = 14060.00, an average of **100.428571**. The
quantity is wrong. So is the price, because the repeated trade was cheaper than
the last one.

The scenario is a two-part fill with one more step,
[examples/integration/scenarios/duplicate-partial-fill.json](../examples/integration/scenarios/duplicate-partial-fill.json).
The archive has another file of that name,
[examples/scenarios/duplicate-partial-fill.json](../examples/scenarios/duplicate-partial-fill.json),
for a limit order at 101.00; this page does not use it.

```json
"steps": [
  { "ack": {} },
  { "trade": { "qty": "40", "px": "100.00" }, "label": "fill1" },
  { "repeat_report": { "step": "fill1" } },
  { "trade": { "qty": "rest", "px": "101.00" } }
]
```

## Run the example

The [Go example](../examples/integration/go) is a small QuickFIX/Go
application. Its tests use the [Go helper](../helpers/go/README.md). You need Git, Go
1.23 or later, and `FAULTHEX_BIN` set to the FaultHex binary; the
[published archive](../README.md#install) will do:

```bash
git clone --branch v0.2.0-alpha.1 https://github.com/MarvinParanoid/FaultHex.git
cd FaultHex/examples/integration/go
go test -count=1 -run TestRepeatedFillIsBookedOnce -v .
```

`-count=1` makes Go run the test again. Go keeps the result of a passing test,
and does not notice that you changed the scenario file, so without it an edit
to the JSON can leave you with an old `ok (cached)`.

```text
=== RUN   TestRepeatedFillIsBookedOnce
    repeat_test.go:36: FaultHex scenario: PASS
    repeat_test.go:38: Application assertion: PASS, its books are the broker's:
                      broker                     application
          OrdStatus   2                          2
          ClOrdID     A1                         A1
          CumQty      100                        100
          AvgPx       100.600000                 100.600000
          executions  2                          2
          notional    10060.00                   10060.00
          trades      A1 40@100.00 A1 60@101.00  A1 40@100.00 A1 60@101.00
--- PASS: TestRepeatedFillIsBookedOnce (0.99s)
PASS
ok  	example.com/trader	0.991s
```

The application skips a report whose ExecID it has already booked
([trader.go](../examples/integration/go/trader.go), in `FromApp`):

```go
if t.booked[execID] && !t.bookRepeats {
	return nil
}
t.booked[execID] = true
```

## See the failing assertion

`DOUBLE_COUNT=1` turns that check off. The application now books every report
it receives. Nothing else changes: not the scenario, not the broker.

```bash
DOUBLE_COUNT=1 go test -count=1 -run TestRepeatedFillIsBookedOnce -v .
```

```text
=== RUN   TestRepeatedFillIsBookedOnce
    repeat_test.go:36: FaultHex scenario: PASS
    repeat_test.go:38: Application assertion: FAIL, its books differ from the broker's (*):
                      broker                     application
          OrdStatus   2                          2
          ClOrdID     A1                         A1
        * CumQty      100                        140
        * AvgPx       100.600000                 100.428571
        * executions  2                          3
        * notional    10060.00                   14060.00
        * trades      A1 40@100.00 A1 60@101.00  A1 40@100.00 A1 40@100.00 A1 60@101.00
        evidence: /tmp/faulthex-TestRepeatedFillIsBookedOnce-3566522528/run
    faulthex.go:332: FaultHex scenario: PASS
          serve: the scenario completed (ended by initiator_logout)
          reason: initiator_logout
          evidence: /tmp/faulthex-TestRepeatedFillIsBookedOnce-3566522528/run
--- FAIL: TestRepeatedFillIsBookedOnce (0.58s)
FAIL
FAIL	example.com/trader	0.585s
FAIL
```

The broker's verdict is PASS: it did everything the scenario says. The test
fails because the application's books do not match what the broker executed; the
rows marked `*` differ, and the repeated `A1 40@100.00` shows where the extra 40
came from. FaultHex did not detect the double count. The test did, by comparing the
two. The defect is in this example application, switched on by `DOUBLE_COUNT=1`;
it is not a defect of QuickFIX/Go. (`faulthex demo duplicate --client buggy` is another
experiment: there the client is FaultHex's own, it books 80 instead of 40, and FaultHex
itself says FAIL.) `go test ./...`
without `DOUBLE_COUNT` runs this test with the others, and it passes.

The test ([repeat_test.go](../examples/integration/go/repeat_test.go)) does
two things:

- It reads the broker's own book, `broker.Wait(t).Order(t, "o1")`, and compares
  the application's order with it: status, ClOrdID, quantity, average price,
  executions, notional and each trade. The broker's column above is that book,
  not numbers written into the test. `Order` opens the book only after a PASS;
  see [Comparing with the broker's book](../helpers/README.md#comparing-with-the-brokers-book).
- It checks the book itself against the arithmetic of the scenario, worked out
  by hand as above: 100 at 100.600000 in two trades, 10060.00 in all. Without
  that check, the comparison would say nothing about whether the scenario does
  what you meant.

To test your own client, keep the scenario and the two checks, and replace
`connect`, `Buy` and `WaitDone` with your application's code. The Python example
runs the same scenario against the book in
[test_broker_book.py](../examples/integration/python/test_broker_book.py), with
`result.order("o1")`.

Skipping a known ExecID is the right answer to this duplicate, not a complete
recipe for a production order book: corrections, trade cancels (ExecType H)
and status reports need logic of their own.

## Understand the broker evidence

A failed test keeps its run directory, the `evidence:` line above.

**`broker_state.json`** is the broker's book. The repeat is not in `trades`:

```json
"cum_qty": 100,
"avg_px": "100.600000",
"executions": 2,
"trades": [
  { "cl_ord_id": "A1", "event_id": 11, "exec_id": "SIM-EXEC-20261228171120426-2", "px": "100.00", "qty": 40 },
  { "cl_ord_id": "A1", "event_id": 13, "exec_id": "SIM-EXEC-20261228171120426-3", "px": "101.00", "qty": 60 }
],
"repeats": [
  { "step": 2, "label": "", "state": "sent", "msg_type": "8",
    "exec_id": "SIM-EXEC-20261228171120426-2", "poss_resend": false,
    "msg_seq_num": 4, "event_id": 12,
    "source_step": 1, "source_label": "fill1", "source_action": "trade",
    "source_msg_seq_num": 3, "source_event_id": 11 }
]
```

- The original fill is the first entry of `trades`. It went out as MsgSeqNum 3.
- The repeat is the entry of `repeats`: the same ExecID, sent as MsgSeqNum 4,
  pointing back to step 1 and MsgSeqNum 3.
- One business trade: its ExecID appears once in `trades`. `cum_qty`,
  `executions` and `executed_notional` (1006000 hundredths, 10060.00) count
  it once.

**`summary.json`** → `repeats` counts them: `planned` 1, `sent` 1.

**`events.jsonl`** has a `report_sent` event for each report, and a
`report_repeated` event for the repeat, with `business_transition: none` and
`report_constructed: reused`.

**`quickfix/log/`** has the FIX messages as sent. Reports 3 and 4 have the same
body: ExecID, ClOrdID, LastQty, LastPx, CumQty, LeavesQty, AvgPx and
TransactTime. Only the header differs: MsgSeqNum and SendingTime, and with them
the CheckSum.

`sent` means that the broker handed the message to its FIX session. It does not
mean that your client received it or processed it. Nothing in these files says
what your client did with the repeat. Only your test can say that.

## Replay an OrderCancelReject

`repeat_report` can also send an OrderCancelReject again. In
[stale-cancel-reject-then-client-cancel.json](../examples/scenarios/stale-cancel-reject-then-client-cancel.json),
the broker refuses a cancel. Then, while the client's replace is pending, the
broker sends that old refusal again. A client that takes the old refusal for the
answer to its replace may lose track of which ClOrdID is in force. Here FaultHex
can check part of the outcome itself: the scenario expects the client's next
cancel to name the replace in OrigClOrdID (41), and fails the run when it names
the old order.

## What this test does not verify

A green run says three different things, and each says less than the next:

1. **FaultHex ran the scenario.** It sent every report, including the repeat,
   and received every request the scenario expects. This is the broker's
   verdict.
2. **The client received each message.** FaultHex does not observe this. A
   report handed to the session can still be lost before your code sees it.
3. **The client applied each message correctly.** Only your test can check
   this, by looking at your application's state.

A PASS is statement 1. Statement 1 does not prove statement 2, and statement 2
does not prove statement 3. The example above has a PASS from the broker and a
client that booked 140 instead of 100.

**A wrong state that does not last.** Some clients go wrong only for a while.
Take an order model that copies OrdStatus from every OrderCancelReject it
receives:

| # | Message | The broker's order | The client's order |
|---|---|---|---|
| 1 | Cancel refused, OrdStatus New | New | New |
| 2 | Trade 40 @ 100.00 | PartiallyFilled, 40 | PartiallyFilled, 40 |
| 3 | the refusal from 1, sent again | PartiallyFilled, 40 | **New** |
| 4 | Trade 60 @ 100.00, Filled | Filled, 100 | Filled, 100 |

Between messages 3 and 4, for as long as the scenario waits (`after_ms`), the
client holds a wrong status. If your application acts on it in that window, the
consequences can last. At the end, both books agree. A test that compares only
the final state stays green.

To catch this, record what your application holds after each message it
processes: status, CumQty, LeavesQty, and AvgPx. Compare each record with what
should hold at that point. A repeated report should leave the state as it was
before the repeat. FaultHex records only the broker's book at the end. It does
not take snapshots of your client.

## Application replay and FIX session retransmission

They are different things:

| | Application replay (`repeat_report`) | Session retransmission |
|---|---|---|
| Why it is sent | the scenario says so | your client asked with a ResendRequest (35=2), after a gap in MsgSeqNum |
| MsgSeqNum | new, the next in the session | the original numbers |
| PossDupFlag (43), OrigSendingTime (122) | never present | present |
| PossResend (97) | optional: `"poss_resend": true` | not used |
| Handled by | your application's message handler | your FIX engine, usually below your code |
| Body | the same as the first report | the same as the first message |

A repeat answers no ResendRequest and does not recover a session. A scenario
cannot make FaultHex leave a gap in MsgSeqNum or retransmit at the session
level. FIX does not require a
counterparty to send repeats this way. A repeat models a duplicate your
application may receive, so that you can test how it handles one.
