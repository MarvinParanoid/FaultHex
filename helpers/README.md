# Test helpers

Use FaultHex as the broker of an automated test. Your FIX client connects to a
scripted FIX 4.4 acceptor on loopback; the test fails if the scenario was not
completed.

Four parts work together. The **client** stays your application's own code. The
**scenario** says what the broker does. The **helper** starts and stops the broker
and checks its side. The **test** checks what your application made of it, which
nothing else can.

| Language | Copy into your project | Guide |
|---|---|---|
| Go 1.21+ | [go/faulthex.go](go/faulthex.go), or `go get` | [go/README.md](go/README.md) |
| Python 3.9+ | [python/faulthex.py](python/faulthex.py), for pytest 7+ also [python/pytest_faulthex.py](python/pytest_faulthex.py) | [python/README.md](python/README.md) |

The helpers use the standard library only and work with any FIX engine. Complete
projects with a real client: [QuickFIX/Go](../examples/integration/go) and
[asyncfix](../examples/integration/python).

## What a helper does

- finds the binary: the path you give, then `FAULTHEX_BIN`, then `PATH`;
- writes the configuration, starts `faulthex serve` on any free port, and returns
  once that process says that it listens, with the port it names;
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
| The broker does not receive the cancel or replace an `expect` step waits for, or receives another request | FAIL, `client_expectation` |
| The connection is lost while an `expect` step waits | ERROR, `connection_lost` |

A missing binary, a crash, a damaged or incomplete `summary.json`, or a process
the helper had to stop is never an expected outcome.

## What a PASS does not say

These are four different statements:

| Statement | Who can make it |
|---|---|
| The scenario was completed | FaultHex: this is the PASS |
| Each report was handed to a logged-on FIX session | FaultHex: part of the PASS |
| Your client sent the cancel or replace the scenario expects, in time | FaultHex, when the scenario has an `expect` step |
| Your client received the report | your client, or its FIX log |
| Your client booked it correctly | **only your test**, with numbers of your own or [the broker's book](#comparing-with-the-brokers-book) |

A test that only requires PASS is hollow. It stays green when your application
loses a partial fill, books it twice, or works out a wrong average price. So assert
at least the order's **status**, its **filled quantity**, its **average price** and,
if your application knows it, the **number of executions**.

There are two sources for the expected values. Work them out from the scenario:
40 @ 100.00 and 60 @ 101.00 is 100 at (40 × 100 + 60 × 101) / 100 = 100.6. Or
[compare with the broker's book](#comparing-with-the-brokers-book).
Compare them as exact decimals. `100.6`, `100.60` and `100.600000` are the same
number and three different strings, and a `float` cannot hold it exactly.

To see that a test is not hollow, break your application once on purpose, for
example by skipping one execution. The test has to turn red.

Warnings and rejects from your client are recorded only while the scenario still
observes the session.

## Comparing with the broker's book

The result of a run gives you the orders as the broker holds them, found by their
id in the scenario:

| | Go | Python |
|---|---|---|
| one order | `result.Order(t, "o1")` | `result.order("o1")` |
| all, in the order they came | `result.Orders(t)` | `result.orders` |

An order has its ClOrdID in force, status, quantities, average price, the accepted
`versions`, the `trades` and the refused cancels and replaces. Each trade names the
ClOrdID it executed under, which after a replace is not the order's latest.
Quantities are whole numbers. Prices are exact: `Decimal` in Python, text such as
`"100.600000"` in Go, for the decimal type you use.

The helpers have no function that compares. You write one of your own and use it in
every test; a new scenario then needs no numbers of its own. It is yours because only
you know your application's model. `sameOrder` in
[book_test.go](../examples/integration/go/book_test.go) and `assert_same_order` in
[test_broker_book.py](../examples/integration/python/test_broker_book.py) belong to
those example projects. Their tests have a replace, two orders at once and runs that
end otherwise than in a PASS.

A report the scenario sends again (`repeat_report`) is not a trade: the book has the
execution once, however often it was reported, and the API is the same with or without
repeats. [repeat_test.go](../examples/integration/go/repeat_test.go) compares an
application that receives a fill twice with the book; see
[Application replay](../docs/application-replay.md).

- **Nothing is compared for you.** A test that never asks for the book, or does not
  compare it, is as hollow as before.
- **The book is the broker's side only.** It does not say that your client received
  a report, nor that it booked one. Your comparison finds that out: your
  application's order can only match if the reports arrived and were booked.
- **Asking for an order requires the PASS.** After a FAIL or an ERROR the book stays
  closed until the test has named that outcome and its reason. It then shows what the
  broker executed until the end, **not what reached your client**. After a lost
  connection the last reports may never have arrived, and your application rightly
  knows less than the book.
- **A comparison finds only what it compares.** Totals can be right by accident, or
  because your application copies CumQty and AvgPx from the report: 60 @ 100.40 and
  40 @ 100.90 also make 100 at 100.6 in two executions. Compare the trades too, each
  with its ClOrdID, quantity and price, as the two examples do. They do not compare
  ExecIDs, `versions` or refused requests.
- **Average price.** The broker rounds half up to six decimals. Round yours alike.
- **Keep some tests with numbers of your own.** A comparison cannot tell you that the
  scenario does something else than you meant.
- An order refused because no script was left for it is not in the book.
- ClOrdIDs longer than 128 bytes are cut in the evidence. If one was, the book of the
  whole run is refused, because two of them could look the same.
- ClOrdIDs and the Symbol are as your client sent them, read as UTF-8. The evidence
  files show some characters escaped (`A\1` as `A\x5C1`); the helpers undo that. In
  Python a byte that is not UTF-8 is what `errors="surrogateescape"` makes of it. An
  engine that decodes FIX otherwise, as Latin-1 for example, gives you another text
  for a ClOrdID that is not ASCII.
- With temporary evidence, ask before the test ends: a passed test removes it.

## Testing your client's cancel or replace

A scenario with an `expect` step waits for your application to send a cancel or
replace, and answers it. The helper's PASS then also says that the request came in
time; the test still checks what the application booked. In Go, with
`examples/integration/scenarios/partial-then-cancel-expected.json` (a fill of 40,
then a cancel is expected); `connect`, `Buy`, `Cancel` and `WaitDone` are your
application's code:

```go
broker := faulthex.Start(t, "testdata/partial-then-cancel-expected.json")
app := connect(t, broker)
app.Buy("A1", "SYNX", dec("100"))
app.WaitStatus("A1", PartiallyFilled, 5*time.Second)
app.Cancel("A1", "A2", "SYNX", dec("100"))
order := app.WaitDone("A1", 5*time.Second)
// Canceled, 40 executed at 100, one execution: only your test can check this.
app.Close()
broker.Wait(t).RequirePass(t)
```

A test of a client that must **not** pass names the outcome it expects:
`RequireFail(t, "client_expectation")` when the request is missing or wrong,
`RequireError(t, "connection_lost")` when the connection is cut while the broker
waits. pytest is the same with `require_pass()`, `require_fail(...)` and
`require_error(...)`. Complete tests:
[expect_test.go](../examples/integration/go/expect_test.go) and
[test_expectations.py](../examples/integration/python/test_expectations.py).
Which end of the run to choose for such a scenario is in
[Short runs in CI](../docs/scenarios.md#short-runs-in-ci).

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

Ready-made scenarios, by what the broker does, are listed in
[docs/scenarios.md](../docs/scenarios.md#examples). The nine in
[examples/integration/scenarios](../examples/integration/scenarios) already have
these settings.

## Daily use and CI

**Order of the end.** Send, wait until your application has booked the last report,
assert, log out, then wait for the broker. With `"logout": "await_initiator"` the
broker ends only when your client has logged out.

**Repeated runs** need no cleaning up: every broker has a new directory and a new
FIX session. A client with a message store of its own must start a new session too,
with an empty store or by resetting on Logon.

**Parallel tests.** Each broker is a process with its own port and directory. The
CompIDs may be the same, unless your FIX engine keeps one registry of sessions per
process, as QuickFIX/Go does; then give each parallel test its own `Initiator`. A
test with a fixed port cannot run in parallel with another one on that port.

**Duration.** The broker is usually listening within a fraction of a second. What
remains is the scenario's own delays, the [end of the
run](../docs/scenarios.md#short-runs-in-ci) and your FIX engine: some connect on a
one-second timer. Measure your own test, and run tests in parallel.

**Evidence.** The run directory of a failed test is kept in the system's temporary
directory, `/tmp/faulthex-<test>-…` on Linux, and nothing removes it. Set
`FAULTHEX_RUNS` to a directory of your choice, as an **absolute path** because test
runners change directories. Then the evidence of every run goes there, passed ones
too, and you remove it when you like. It holds the exact FIX messages.

**In CI**, build FaultHex once from a commit you name, keep the build, and upload
the evidence when a test fails. For GitHub Actions:

```yaml
env:
  FAULTHEX_COMMIT: 24016193a332dd2bf1eb802f7ba6881310e586c4   # the one you tested with
steps:
  - uses: actions/checkout@v4
  - uses: actions/cache@v4
    id: faulthex
    with:
      path: faulthex-kit
      key: faulthex-${{ runner.os }}-${{ env.FAULTHEX_COMMIT }}
  - if: steps.faulthex.outputs.cache-hit != 'true'
    env: { CC: gcc-14, CXX: g++-14 }
    run: |
      sudo apt-get update && sudo apt-get install -y ninja-build g++-14
      git clone https://github.com/MarvinParanoid/FaultHex.git "$RUNNER_TEMP/faulthex-src"
      cd "$RUNNER_TEMP/faulthex-src"
      git checkout "$FAULTHEX_COMMIT"
      cmake -S . -B build/user -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DFAULTHEX_BUILD_TESTING=OFF -DFAULTHEX_WERROR=OFF
      cmake --build build/user --target faulthex
      cmake --install build/user --component faulthex --prefix "$GITHUB_WORKSPACE/faulthex-kit"
  - run: go test ./...        # or: python -m pytest
    env:
      FAULTHEX_BIN: ${{ github.workspace }}/faulthex-kit/bin/faulthex
      FAULTHEX_RUNS: ${{ runner.temp }}/faulthex-runs
  - if: failure()
    uses: actions/upload-artifact@v4
    with: { name: faulthex-runs, path: '${{ runner.temp }}/faulthex-runs' }
```

## Limits

- One broker takes one FIX session. Start several brokers for several sessions.
- A port you gave is never replaced by another. The helper starts FaultHex once and
  never repeats a run.
- If the test process is killed, or `go test -timeout` ends it, no cleanup runs
  and the broker ends by itself: before a Logon at the Logon timeout (20 seconds
  unless you set another); after it at once if the FIX client ran in the test
  process, because its connection breaks. A client that is a process of its own
  keeps the session up, and the broker then ends within the scenario and Logout
  timeouts, plus a few seconds if the client does not answer the Logout. A failed
  assertion, an exception or a panic does stop the broker.
- On Windows a file FaultHex has just written can be held by another program for a
  moment, a virus scanner for example. The helpers then try again: for `ready.json`
  until the time limit for the start, for the results up to two seconds.
- On Windows a broker that has to be stopped is killed, so its `summary.json`
  is missing. The helpers' tests run on Linux; Windows has not been tested yet.

## Compatibility

The helpers need the `scenario` profile. It is not part of version 0.2.0-alpha.1,
which has not been released either, so there is no kit to download:
[build FaultHex](../docs/quickstart.md#1-get-the-program) from this repository. A
build from `main` also reports `0.2.0-alpha.1`, so the version number does not tell
you whether the profile is there. The helpers check the fields they read instead,
and say so if a binary does not fit.

| | FaultHex with `listen_port` 0 and `ready.json` | FaultHex before that |
|---|---|---|
| These helpers | yes | only with a port you give; otherwise the test fails and says that FaultHex is older than the helper |
| Helpers copied before that | yes, some explanations are printed twice | yes |

So update the program first, or both together.

`Order` and `Orders` (`order` and `orders` in Python) need a FaultHex whose
`broker_state.json` names the ClOrdID of each trade. With an older one they say so
and fail the test; everything else works as before. An order without trades has
nothing unknown in it, so its book opens with a FaultHex that lists `versions`, even
if it does not name the ClOrdID of trades.

Tested on Linux x86_64 with FaultHex built from commit
`24016193a332dd2bf1eb802f7ba6881310e586c4`.
