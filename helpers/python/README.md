# FaultHex in Python tests

1. [Download or build FaultHex](../../docs/quickstart.md#1-get-the-program) and set
   `FAULTHEX_BIN` to the absolute path of the program. The published Linux archive is
   enough; you need no C++ compiler.
2. Copy [faulthex.py](faulthex.py) and [pytest_faulthex.py](pytest_faulthex.py)
   next to your top `conftest.py`, and add to it:

```python
pytest_plugins = ["pytest_faulthex"]
```

There is no package to install with pip.

3. Write a scenario, `scenarios/partial-then-filled.json`:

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

4. Write the test. `connect`, `buy`, `wait_done` and the attributes of `order`
   stand for your application's own code; [test_trader.py](../../examples/integration/python/test_trader.py)
   is the same test, complete, with asyncfix:

```python
from decimal import Decimal

def test_partial_fills(faulthex):
    broker = faulthex("scenarios/partial-then-filled.json")
    with connect(broker.host, broker.port, broker.initiator, broker.broker_comp_id) as app:
        app.buy("A1", "SYNX", "100")
        order = app.wait_done("A1")
    # the with block has logged out, which ends the scenario

    # Your application's books. FaultHex cannot see them.
    assert order.status == "filled"
    assert order.cum_qty == Decimal("100")
    assert order.avg_px == Decimal("100.6")
    assert order.executions == 2

    broker.wait().require_pass()  # the broker's side
```

5. Run `python -m pytest` from the directory with `scenarios/`: a relative path
   counts from the current directory.

**The assertions in the middle are the test.** `require_pass()` alone stays green
when your application books 60 of 100; see
[what a PASS does not say](../README.md#what-a-pass-does-not-say).

Without pytest, use the context manager: `with
faulthex.Broker("partial-then-filled.json") as broker:`. It checks and cleans up in the same way.

## Your client's side

Connect to `broker.host`, `broker.port` with SenderCompID `broker.initiator` and
TargetCompID `broker.broker_comp_id`, FIX.4.4, and a new session: MsgSeqNum 1.

**A fixed configuration.** Give the broker the port and CompIDs your application
already has. They are used as given, or the test fails:

```python
broker = faulthex("scenarios/partial-then-filled.json", port=15045, initiator="DESK1", broker_comp_id="VENUE")
```

**asyncio.** `wait()` blocks. Inside a coroutine it would stop your client too:

```python
result = await asyncio.to_thread(broker.wait)
```

**Parallel tests.** Each broker has its own port, process and directory, so
threads and pytest-xdist workers need no coordination. If your FIX engine keeps one
registry of sessions per process, give each parallel test its own CompID:
`faulthex(scenario, initiator="TRADER1")`.

## Checking the outcome

- `require_pass()` for the normal case. An order the broker rejects because the
  scenario says so is a PASS.
- `require_error("ended_by_policy")` when the test sends something the scenario
  does not accept; other reasons are listed
  [here](../README.md#what-makes-a-test-fail).
- `require_fail(reason)` when the scenario is to be violated.
- `require_no_warnings()` also refuses warnings, Session Rejects and
  BusinessMessageRejects. `result.warnings` and `result.rejects` list them.

A wrong outcome raises `ScenarioError`, an `AssertionError`. `FaultHexError`
means that there is no trustworthy result at all.

**Partial fills and money.** Compare quantities and prices exactly, with
`decimal.Decimal`, never as `float` or as text. `Decimal("100.6")` equals
`Decimal("100.600000")`; the strings differ. Compare what *your application* booked from
the ExecutionReports.

**The broker's book.** Instead of numbers of your own, compare with what the broker
executed. The helper does not compare for you. Write one function of your own for your
order model:

```python
def assert_same_order(order, book):
    assert (order.status, order.cl_ord_id, order.cum_qty, order.avg_px, order.executions) == (
        book.ord_status, book.cl_ord_id, book.cum_qty, book.avg_px, len(book.trades))
```

and use it in every test:

```python
assert_same_order(order, broker.wait().order("o1"))  # o1: the order's id in the scenario
```

`order()` requires the PASS. After an outcome you expect, name it first:

```python
result = broker.wait()
result.require_fail("client_expectation")  # or require_error("connection_lost")
book = result.order("o1")  # what the broker did until then, not what your client received
```

`book.trades` has the ExecID, quantity, price and ClOrdID of each execution. After a
replace the earlier trades keep the earlier ClOrdID. `book.avg_px` is rounded half up
to six decimals: use `quantize(Decimal("0.000001"), ROUND_HALF_UP)` for yours, since
`round()` rounds half to even.
The function above only counts the trades: with the right totals it misses a wrong
price or ClOrdID of a single one.
[test_broker_book.py](../../examples/integration/python/test_broker_book.py) compares
the trades too, after a replace and with two orders. What a comparison does not tell
you is in [Comparing with the broker's book](../README.md#comparing-with-the-brokers-book).

**A new case** is a new scenario file; a parametrized test needs one line more.

## When a test fails

The output has the reason and the evidence's path:

```text
FaultHex scenario: ERROR
  serve: no verdict -- An order did not match the scenario: script o1: OrderQty (38) expected 100, observed 7
  An order did not match the scenario:
    script o1: OrderQty (38) expected 100, observed 7
  reason: ended_by_policy
  evidence: /tmp/faulthex-test_filled-4cdcsoad/run
```

`summary.json` there explains the verdict, `events.jsonl` has every event, and
`quickfix/` the FIX messages. The evidence of a failed test is kept, also when
only your own assertion or another fixture's teardown failed. To choose the place
and keep every run, set `FAULTHEX_RUNS` or pass `dir=`; see
[daily use and CI](../README.md#daily-use-and-ci).

An ERROR here means that the scenario did not finish, not that FaultHex is broken.
The lines between the summary and the reason are FaultHex's own diagnosis.

Without the binary the test fails at once:
`FaultHex not found: set FAULTHEX_BIN to its binary, or add its directory to PATH`.
More causes are in the
[troubleshooting table](../../docs/quickstart.md#7-troubleshooting).

The broker's own time limits are `logon_timeout`, `scenario_timeout` and
`logout_timeout`, in seconds.

## Testing the helper itself

`python -m pytest tests` uses an imitated process. With `FAULTHEX_BIN` set it also
runs the real FaultHex; `FAULTHEX_REQUIRED=1` turns a missing binary into a
failure.
