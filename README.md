# FaultHex

**A scriptable FIX 4.4 broker for integration testing trading applications.**

Define execution scenarios in JSON. Connect your real FIX client over TCP.
Verify how your application handles fills, partial fills, rejections and
cancellations, and whether it cancels or replaces its orders when it should.

[![ci](https://github.com/MarvinParanoid/FaultHex/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/MarvinParanoid/FaultHex/actions/workflows/ci.yml)
[![helpers](https://github.com/MarvinParanoid/FaultHex/actions/workflows/helpers.yml/badge.svg?branch=main)](https://github.com/MarvinParanoid/FaultHex/actions/workflows/helpers.yml)
[![license](https://img.shields.io/badge/license-Apache--2.0-blue)](LICENSE)

> **Status: alpha.** [Version 0.2.0-alpha.1](https://github.com/MarvinParanoid/FaultHex/releases/tag/v0.2.0-alpha.1)
> is ready to run on [Linux x86-64](#install); on Windows, build it from source.
> FIX 4.4 only, loopback only, synthetic data only. See [Limitations](#limitations).

**Start here:** [Website](https://marvinparanoid.github.io/FaultHex/) · [Install](#install) · [Quickstart](docs/quickstart.md) ·
[Go tests](helpers/go/README.md) · [pytest](helpers/python/README.md) ·
[Example scenarios](docs/scenarios.md#examples) · [What PASS means](#what-pass-means)

## What can I test?

Your application is the FIX initiator; FaultHex is the broker it trades with.
If your application speaks standard FIX 4.4, it usually needs no change beyond the
host, port and CompIDs it connects to, and a new FIX session for each run. A client
written for one venue's dialect may need more: messages are checked against the
standard dictionary, and prices have at most two decimals. A scenario can make the broker:

- fill an order at once, or in parts at different prices, with delays;
- reject it, with a reason and a text;
- cancel the rest of a partly filled order, or let it expire;
- acknowledge it and then leave it working;
- wait for your application to cancel or replace it, and answer as a broker
  would: Pending Cancel or Pending Replace, trades while the request is
  pending, then Canceled, Replaced or an OrderCancelReject;
- send a report it already sent again, under a new MsgSeqNum: a fill twice, or an
  old OrderCancelReject while a later replace is pending
  ([Repeating a report](docs/scenarios.md#repeating-a-report));
- handle several orders in one session, each in its own way.

## A scenario

A buy order for 100 is acknowledged, then filled in two parts:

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

You write no FIX fields. FaultHex works out the ids, statuses, CumQty, LeavesQty
and AvgPx; the last report here says Filled, CumQty 100, AvgPx 100.600000. The
last two settings suit automated tests: end the run at an order the scenario
does not expect, and as soon as the client logs out.

## A test

With the Go helper; the [pytest one](helpers/python/README.md) works the same
way. `connect`, `Buy`, `WaitDone` and `Close` stand for **your application's own
code**:

```go
func TestPartialFills(t *testing.T) {
	broker := faulthex.Start(t, "testdata/partial-then-filled.json")
	app := connect(t, broker) // to broker.Host, broker.Port, with its CompIDs
	app.Buy("A1", "SYNX", dec("100"))
	order := app.WaitDone("A1", 5*time.Second)

	// What your application made of the reports. Only your test can check this.
	if order.Status != Filled || !order.CumQty.Equal(dec("100")) ||
		!order.AvgPx.Equal(dec("100.6")) || order.Executions != 2 {
		t.Errorf("order %+v", order)
	}

	app.Close()                   // logs out, which ends the scenario
	broker.Wait(t).RequirePass(t) // the broker's side went as scripted
}
```

The helper finds the program, starts and stops the broker on a free port,
and keeps the evidence of a failed test. Complete projects to copy from:
[QuickFIX/Go](examples/integration/go) and [asyncfix](examples/integration/python).

## A client action

A scenario can also wait for your application to act. Here the broker fills 40,
then expects a cancel of the rest within five seconds:

```json
{
  "schema": "faulthex.scenario/1",
  "name": "partial-then-cancel-expected",
  "orders": [
    { "id": "o1",
      "match": { "side": "buy", "qty": "100" },
      "steps": [
        { "ack": {} },
        { "trade": { "qty": "40", "px": "100.00" } },
        { "expect": { "request": "cancel", "within_ms": 5000 } },
        { "accept_cancel": {} }
      ] }
  ],
  "unmatched_orders": "end_run",
  "end": { "after_last_step_ms": 0, "logout": "await_initiator" }
}
```

When your application sends the OrderCancelRequest, the broker confirms it:
Canceled, CumQty 40, LeavesQty 0, and the run can PASS. When the request does not
come within the window, or a replace comes instead, the run ends **FAIL**, reason
`client_expectation`, and names the order, the step and what came instead. A lost
connection during the window is an **ERROR**, not a FAIL. Your test still checks
what the application booked: Canceled, 40 executed at 100.00.
[Quickstart](docs/quickstart.md#test-your-clients-cancel-behaviour) walks
through it; [Cancel and replace on request](docs/scenarios.md#cancel-and-replace-on-request)
is the reference.

## The same execution, twice

What does your client do when it receives a fill twice? One more step sends the
40 @ 100.00 report again, with the same ExecID under a new MsgSeqNum:

```json
{ "trade": { "qty": "40", "px": "100.00" }, "label": "fill1" },
{ "repeat_report": { "step": "fill1" } },
{ "trade": { "qty": "rest", "px": "101.00" } }
```

The broker still executes 100 at 100.6, and its run is a PASS. A client that
books the repeat holds 140 at 100.428571, and only your test can see that. The Go
example shows both. It needs `FAULTHEX_BIN` ([Install](#install)), Git and Go 1.23 or
later, but no C++ compiler:

```bash
git clone --branch v0.2.0-alpha.1 https://github.com/MarvinParanoid/FaultHex.git
cd FaultHex/examples/integration/go
go test -count=1 -run TestRepeatedFillIsBookedOnce -v .
DOUBLE_COUNT=1 go test -count=1 -run TestRepeatedFillIsBookedOnce -v .
```

The first test books the repeat once and passes. `DOUBLE_COUNT=1` switches on a
deliberate defect in the example application: it books the repeat too, and the second
command fails, exit code 1, while the broker's verdict stays PASS:

```text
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
```

The broker's column is FaultHex's own book of the run, read by the test.
[Application replay](docs/application-replay.md) walks through the test and the
evidence. This is not `faulthex demo duplicate`, which needs no client of yours:
there FaultHex's built-in client books 80 instead of 40 ([Two modes](#two-modes)).

## Install

### From an archive

[faulthex-0.2.0-alpha.1-linux-x86_64.tar.gz](https://github.com/MarvinParanoid/FaultHex/releases/download/v0.2.0-alpha.1/faulthex-0.2.0-alpha.1-linux-x86_64.tar.gz)
holds the program, its FIX dictionary, the documentation and the example scenarios.
There is nothing to compile or install. It needs Linux x86-64, glibc 2.28 or newer,
with the distribution's libstdc++ and libgcc
([tested distributions](docs/quickstart.md#path-a-from-an-archive)).

Save it in a new, empty directory and open a terminal there. **If this reports an
error, stop:** nothing is started, and an existing `faulthex-0.2.0-alpha.1` is not
overwritten.

```bash
unset FAULTHEX_BIN
printf '%s  %s\n' ababdc235a71ce783b98bfc27b384742ae3c9cd90c836abd643b5dbf4e27c555 faulthex-0.2.0-alpha.1-linux-x86_64.tar.gz | sha256sum --check --strict &&
  mkdir faulthex-0.2.0-alpha.1 &&
  tar -xzf faulthex-0.2.0-alpha.1-linux-x86_64.tar.gz &&
  export FAULTHEX_BIN="$PWD/faulthex-0.2.0-alpha.1/bin/faulthex"
```

Keep the extracted directory together. This version has no archive for Windows.

### From source

On Linux you need Git, CMake ≥ 3.25, Ninja, and GCC ≥ 14 or Clang ≥ 19:

```bash
git clone https://github.com/MarvinParanoid/FaultHex.git
cd FaultHex
cmake --preset user-release
cmake --build --preset user-release
export FAULTHEX_BIN="$PWD/build/user-release/src/faulthex"
```

If your default compiler is older, as on Ubuntu 24.04, install `g++-14` and run
`export CC=gcc-14 CXX=g++-14` before the first `cmake`. The first `cmake`
downloads the pinned dependencies. On Windows, see the
[quickstart](docs/quickstart.md#get-the-program-on-windows).

### Check that it works

No FIX client is needed for this:

```bash
"$FAULTHEX_BIN" --version
"$FAULTHEX_BIN" demo baseline --out runs/baseline
"$FAULTHEX_BIN" demo duplicate --client buggy --out runs/buggy
```

The first line prints `faulthex 0.2.0-alpha.1`. The first demo ends with PASS, the
second with **FAIL, as it should**: its built-in client has a deliberate defect.
`--out` names a new directory for each run. To see an application's own test fail in the same way, run
the [example above](#the-same-execution-twice).

## Use it

| Next step | Where |
|---|---|
| Connect your FIX client by hand, once | [Quickstart, step 4](docs/quickstart.md#4-connect-your-fix-client) |
| Add an automated test | [Go](helpers/go/README.md) · [pytest](helpers/python/README.md) |
| Find a scenario close to yours | [Example scenarios](docs/scenarios.md#examples) |
| Test your client's cancel or replace | [Quickstart](docs/quickstart.md#test-your-clients-cancel-behaviour) · [Reference](docs/scenarios.md#cancel-and-replace-on-request) |
| Run the tests in CI, in parallel, and keep evidence | [Daily use and CI](helpers/README.md#daily-use-and-ci) |
| Something went wrong | [Troubleshooting](docs/quickstart.md#7-troubleshooting) |

Other languages work too: `faulthex serve` is a program that picks a free port, says
[when it is ready](docs/serve.md#the-port-and-readiness), and ends with an
[exit code and JSON results](docs/serve.md#exit-codes-and-output). A test
[without a helper](docs/serve.md#from-a-test-without-a-helper) is about twenty lines.

## Why not write a small FIX acceptor?

With a custom FIX acceptor, your tests also have to maintain the broker's order
state, execution arithmetic and message validation. FaultHex provides those
behaviours as a reusable counterparty, and tells you when the scenario and your
client disagree. Suppose the scenario expects an order for 100 and a bug makes
your client send 7. With `"unmatched_orders": "end_run"` the test does not pass,
and says why:

```text
An order did not match the scenario:
  script o1: OrderQty (38) expected 100, observed 7
reason: ended_by_policy
```

What an unexpected order leads to depends on the
[profile and its policies](docs/scenarios.md#scripts).

## Two modes

`faulthex serve` is the broker for **your** client: it needs a FIX 4.4 initiator, and
the archive has none. No client at hand? Use one of the [example
projects](examples/integration/README.md) in this repository. `faulthex demo` runs
fixed experiments between FaultHex's own client and broker. Fault injection is in the
demo, except for a report sent again (`repeat_report`):

| | `serve` | `demo` |
|---|---|---|
| Your own FIX initiator | yes | no, the client is built in |
| Order lifecycle | scripted in JSON | three fixed scenarios |
| Several orders in a session | yes | no |
| Partial fills | yes, any number, at prices with up to two decimals | one fixed partial fill |
| Reject, cancel by the broker, expire | yes | no |
| Cancel or replace **requested by the client** | yes, as the scenario says (`expect`); otherwise refused with an OrderCancelReject | no |
| The same execution reported twice | yes, as the scenario says (`repeat_report`) | yes |
| A lost report, recovered by FIX resend | no | yes |
| Checks the client's accounting | no, your test does | yes, of the built-in client |
| Evidence as JSON | yes | yes |

The demo shows what such a defect looks like: `demo duplicate --client buggy`
reports one execution twice to a client that does not check `ExecID`. The client
books 80 instead of 40, and the run ends with FAIL, as it should.
[docs/architecture.md](docs/architecture.md) explains the experiments.

## What PASS means

| Exit | Verdict | `serve` with a scenario |
|---|---|---|
| 0 | PASS | the broker did every step of the scenario, and your client sent every request the scenario expects |
| 1 | FAIL | the broker did not receive an expected cancel or replace in time, or received another request (`client_expectation`); or the broker's own book broke a rule |
| 2 | ERROR | the scenario did not finish: its order never came or was a different one, no Logon, a timeout, a lost connection or a Logout while the broker waited for a request. Also a scenario file that cannot be read |
| 64 | usage | the command line, the configuration, the scenario's content or the output directory is unusable; nothing ran |

`demo` and `scenario validate` differ in details:
[exit codes by command](docs/quickstart.md#exit-codes-by-command).

An ERROR outranks a FAIL: when the broker could not watch a request's whole
window, it gives no verdict about your client.

**A PASS says nothing about your application's books.** These are four different
statements, and FaultHex can make only the first two:

1. The scenario was completed, including the requests it expects from your client.
2. Each report was handed to a logged-on FIX session.
3. Your client received it.
4. Your client booked it correctly.

So a test that only requires PASS is hollow: it stays green while your client
books 60 of 100. Always check your application's own status, quantity and price.
By default, further orders the broker refused do not change a PASS either; they are
[warnings](docs/scenarios.md#verdicts-and-artifacts).
In Go and Python tests you can compare them with
[the broker's book](helpers/README.md#comparing-with-the-brokers-book).

Every run leaves its evidence in the `--out` directory: `summary.json` with the
verdict and the reason, `events.jsonl` with every event, and the FIX messages in
`quickfix/`. A `serve` run with a scenario adds `broker_state.json`, the broker's book.

## Limitations

- **Alpha.** Interfaces, scenario format and artifacts may change. No stability
  guarantee, no security review; not production software.
- **The version number does not identify a build.** Sources before and after a
  release can carry the same number. `faulthex --version` names the commit; in a
  release archive, `BUILD-INFO.txt` does too. Take the test helpers from the same
  commit.
- **The archive is not signed.** Its checksum shows that a download is intact.
- **FIX 4.4 only**, with the standard dictionary and validation always on. No
  FIXT, no FIX 5.0.
- **Cancel and replace on request, within limits.** One open request per order;
  a replace cannot change Side, Symbol or OrdType. A request the scenario does not
  expect is refused with an OrderCancelReject.
- **Not a full FIX 4.4 order lifecycle.** FaultHex has policies of its own, for
  repeated messages, reused ClOrdIDs and requests that cross an answer among others.
  Before you take a refusal or a FAIL for a defect of your client, see
  [Differences from FIX 4.4](docs/scenarios.md#differences-from-fix-44).
- **Few faults for your own client.** A scenario can send a report again
  (`repeat_report`); lost reports, changed fields and session-level faults are
  demo-only or not available.
- **One session per run**, always new: your client must log on with MsgSeqNum 1.
  Start several brokers for several sessions.
- **Whole quantities, and prices of at most two decimals.** No setting changes that.
  Zeros beyond them are the same price (`100.0000` is `100.00`); `100.005` is
  refused. Prices in a scenario file have at most two decimals.
- **Loopback only, no TLS, no authentication.** Both listeners bind `127.0.0.1`.
  Run it in a trusted environment.
- **Synthetic data only.** The run directory keeps everything exchanged,
  including the raw FIX messages.
- **Linux x86-64 and Windows x64**, on Windows from source only. The Go and Python
  helpers are tested on Linux only. On Windows, stop a waiting broker with Ctrl+C,
  not by closing the console, and keep paths below about 260 characters. Windows 10
  and 11 have not been tested yet.
- **Known QuickFIX data races** inside the FIX engine are not fixed; a teardown
  crash they caused is patched.

## Documentation

The pages on `main` can be ahead of the last release. Each archive has those of its own
version, and [CHANGELOG.md](CHANGELOG.md) lists the changes under *Unreleased*.

- [Quickstart](docs/quickstart.md): from the download to a first automated test
- [Scenarios](docs/scenarios.md): examples and the reference of the format
- [`faulthex serve`](docs/serve.md): session rules, configuration, evidence
- [Helpers](helpers/README.md) for Go and pytest, with complete
  [example projects](examples/integration/README.md)
- [Building](docs/building.md): all presets, tests, dependencies, packaging
- [CHANGELOG.md](CHANGELOG.md)

Background: [architecture](docs/architecture.md),
[order model](docs/order-model.md), [protocol notes](docs/protocol-notes.md),
[design decisions](docs/adr/), [accepted deviations](docs/M0-deviations.md),
[open findings](docs/M1-backlog.md), [QuickFIX patches](cmake/patches/quickfix/README.md)
and [defects reported upstream](docs/upstream/).

## License

FaultHex's own code is licensed under the Apache License 2.0; see
[LICENSE](LICENSE). The binary also contains third-party code under its own
licences: QuickFIX/C++ (with code it bundles), Asio and nlohmann/json. See
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and [NOTICE](NOTICE),
which includes the acknowledgment the QuickFIX Software License requires. A
kit carries the licence texts in `share/doc/faulthex/licenses/`.

FIX Protocol is a trademark of FIX Protocol Ltd. FaultHex is an independent
project and is not affiliated with, endorsed by, or sponsored by FIX Protocol
Ltd or quickfixengine.org.
