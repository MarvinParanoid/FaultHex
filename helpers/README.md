# Test helpers

Use FaultHex as the broker of an automated test. Your FIX client connects to a
scripted FIX 4.4 acceptor on loopback; the test fails if the scenario was not
completed.

| Language | Copy into your project | Guide |
|---|---|---|
| Go 1.21+ | [go/faulthex.go](go/faulthex.go) | [go/README.md](go/README.md) |
| Python 3.9+ | [python/faulthex.py](python/faulthex.py), for pytest 7+ also [python/pytest_faulthex.py](python/pytest_faulthex.py) | [python/README.md](python/README.md) |

The helpers use the standard library only and work with any FIX engine. Complete
projects with a real client: [QuickFIX/Go](../examples/integration/go) and
[asyncfix](../examples/integration/python).

## What a helper does

- finds the binary: the path you give, then `FAULTHEX_BIN`, then `PATH`;
- writes the configuration, picks a free port, starts `faulthex serve`, and
  returns once FaultHex reports that it listens;
- waits for the end and checks `summary.json` against the exit code;
- stops its own process if the test fails early or a time limit passes;
- keeps the evidence of a failed test and prints where it is.

## What makes a test fail

PASS is expected unless the test names another outcome. A test that forgets to
wait, ignores the result or returns early is checked when it ends.

A negative test names the verdict **and** its reason:

| Situation | Outcome |
|---|---|
| The broker rejects the order, as the scenario says | PASS: check the rejection in your application |
| The order does not match the scenario, `"unmatched_orders": "end_run"` | ERROR, `ended_by_policy` |
| No Logon in time | ERROR, `logon_timeout` |
| A Logon that does not begin a new session | ERROR, `logon_rejected` |
| The client does not send the cancel or replace an `expect` step waits for, or sends another request | FAIL, `client_expectation` |
| The connection is lost while an `expect` step waits | ERROR, `connection_lost` |

A missing binary, a crash, a damaged or incomplete `summary.json`, or a process
the helper had to stop is never an expected outcome.

## What a PASS does not say

FaultHex sees the messages on the wire and its own ledger. It does not see your
application's positions or order states: assert those yourself, with exact
decimals. Warnings and rejects from your client are recorded only while the
scenario still observes the session.

## Writing scenarios for tests

The format is described in [docs/scenarios.md](../docs/scenarios.md). Two
settings suit automated clients:

```json
"unmatched_orders": "end_run",
"end": { "after_last_step_ms": 0, "logout": "await_initiator" }
```

The first ends the run at an unexpected order instead of waiting for the
scenario's time limit. The second ends it as soon as your client logs out, so
the client must log out by itself. Without it, the broker observes the session
for one more second and logs out itself. The helpers never change a scenario.

## Limits

- One broker takes one FIX session. Start several brokers for several sessions.
- A free port is picked before FaultHex binds it. If another process takes it in
  between, the helper tries another port, up to five times. A port you gave is
  never replaced.
- If the test process is killed, the broker is not stopped at once: before a
  Logon it ends at the Logon timeout, after it when the connection breaks.
- The hint about CompIDs comes from FIX engine log text and is only a hint.
- On Windows a broker that has to be stopped is killed, so its `summary.json`
  is missing. The helpers' tests run on Linux; Windows has not been tested yet.

## Compatibility

The helpers need the `scenario` profile. It is not part of version 0.2.0-alpha.1,
which has not been released either, so there is no kit to download:
[build FaultHex](../docs/building.md) from this repository. A build from `main`
also reports `0.2.0-alpha.1`, so the version number does not tell you whether
the profile is there. The helpers check the fields they read instead, and say so
if a binary does not fit.

Tested on Linux x86_64 with FaultHex built from commit
`7a8cbb832104698088f750d922f1451168db9f7b`.
