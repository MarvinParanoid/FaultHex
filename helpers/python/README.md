# FaultHex in Python tests

1. [Build FaultHex](../../docs/building.md) and set `FAULTHEX_BIN` to the binary.
2. Copy [faulthex.py](faulthex.py) and [pytest_faulthex.py](pytest_faulthex.py)
   next to your top `conftest.py`, and add to it:

```python
pytest_plugins = ["pytest_faulthex"]
```

3. Write a scenario, `scenarios/filled.json`:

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

4. Write the test. `connect`, `buy` and `wait_done` stand for your application's
   own code; [test_trader.py](../../examples/integration/python/test_trader.py)
   is the same test, complete, with asyncfix:

```python
def test_filled(faulthex):
    broker = faulthex("scenarios/filled.json")
    with connect(broker.host, broker.port, broker.initiator, broker.broker_comp_id) as app:
        app.buy("A1", "SYNX", "100")
        order = app.wait_done("A1")
    assert order.status == "filled"  # the with block has logged out
    broker.wait().require_pass()
```

5. Run `python -m pytest`.

Without pytest, use the context manager: `with faulthex.Broker("filled.json") as
broker:`. It checks and cleans up in the same way.

## Your client's side

Connect to `broker.host`, `broker.port` with SenderCompID `broker.initiator` and
TargetCompID `broker.broker_comp_id`, FIX.4.4, and a new session: MsgSeqNum 1.

**A fixed configuration.** Give the broker the port and CompIDs your application
already has. They are used as given, or the test fails:

```python
broker = faulthex("scenarios/filled.json", port=15045, initiator="DESK1", broker_comp_id="VENUE")
```

**asyncio.** `wait()` blocks. Inside a coroutine it would stop your client too:

```python
result = await asyncio.to_thread(broker.wait)
```

**Parallel tests.** Each broker has its own port, process and directory, so
threads and pytest-xdist workers need no coordination.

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
`decimal.Decimal`, never as `float`. Compare what *your application* booked from
the ExecutionReports. FaultHex's own book, in `broker_state.json`, tells you what
the broker did, not what you did.

**A new case** is a new scenario file; a parametrized test needs one line more.

## When a test fails

The output has the reason and the evidence's path:

```text
FaultHex scenario: ERROR
  serve: no verdict -- could not establish that every script of the scenario was bound to an order and completed; ...
  An order did not match the scenario:
    script o1: OrderQty expected 100, observed 7
  reason: ended_by_policy
  evidence: /tmp/faulthex-test_filled-4cdcsoad/1/run
```

`summary.json` there explains the verdict, `events.jsonl` has every event, and
`quickfix/` the FIX messages. The evidence of a failed test is kept, also when
only your own assertion or another fixture's teardown failed. To keep every run,
set `FAULTHEX_RUNS` or pass `dir=`.

The broker's own time limits are `logon_timeout`, `scenario_timeout` and
`logout_timeout`, in seconds.

## Testing the helper itself

`python -m pytest tests` uses an imitated process. With `FAULTHEX_BIN` set it also
runs the real FaultHex; `FAULTHEX_REQUIRED=1` turns a missing binary into a
failure.
