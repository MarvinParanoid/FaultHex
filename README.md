# FaultHex

**A scriptable FIX 4.4 broker for integration testing trading applications.**

Define execution scenarios in JSON. Connect your real FIX client over TCP.
Verify how your application handles fills, partial fills, rejections and
cancellations.

[![ci](https://github.com/MarvinParanoid/FaultHex/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/MarvinParanoid/FaultHex/actions/workflows/ci.yml)
[![helpers](https://github.com/MarvinParanoid/FaultHex/actions/workflows/helpers.yml/badge.svg?branch=main)](https://github.com/MarvinParanoid/FaultHex/actions/workflows/helpers.yml)
[![license](https://img.shields.io/badge/license-Apache--2.0-blue)](LICENSE)

> **Status: alpha.** There is no binary release yet: [build it from
> source](#install), on Linux or Windows. FIX 4.4 only, loopback only, synthetic
> data only. See [Limitations](#limitations).

**Start here:** [Install](#install) · [Quickstart](docs/quickstart.md) ·
[Go tests](helpers/go/README.md) · [pytest](helpers/python/README.md) ·
[Example scenarios](docs/scenarios.md#examples) · [What PASS means](#what-pass-means)

## What can I test?

Your application is the FIX initiator; FaultHex is the broker it trades with.
Your application needs no change beyond the host, port and CompIDs it connects to,
and a new FIX session for each run. A scenario can make the broker:

- fill an order at once, or in parts at different prices, with delays;
- reject it, with a reason and a text;
- cancel the rest of a partly filled order, or let it expire;
- acknowledge it and then leave it working;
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

The helper finds the program, picks a free port, starts and stops the broker,
and keeps the evidence of a failed test. Complete projects to copy from:
[QuickFIX/Go](examples/integration/go) and [asyncfix](examples/integration/python).

## Install

There is nothing to download yet, so the first step is a build. On Linux you need
Git, CMake ≥ 3.25, Ninja, and GCC ≥ 14 or Clang ≥ 19:

```bash
git clone https://github.com/MarvinParanoid/FaultHex.git
cd FaultHex
cmake --preset user-release
cmake --build --preset user-release
export FAULTHEX_BIN="$PWD/build/user-release/src/faulthex"
```

If your default compiler is older, as on Ubuntu 24.04, install `g++-14` and run
`export CC=gcc-14 CXX=g++-14` before the first `cmake`. The first `cmake`
downloads the pinned dependencies. For Windows, see the
[quickstart](docs/quickstart.md#windows-powershell).

Check that it works; no FIX client is needed for this:

```bash
"$FAULTHEX_BIN" --version                                  # faulthex 0.2.0-alpha.1
"$FAULTHEX_BIN" demo baseline --out runs/baseline          # ends with PASS
```

`--out` names a new directory for each run.

## Use it

| Next step | Where |
|---|---|
| Connect your FIX client by hand, once | [Quickstart, step 4](docs/quickstart.md#4-connect-your-fix-client) |
| Add an automated test | [Go](helpers/go/README.md) · [pytest](helpers/python/README.md) |
| Find a scenario close to yours | [Example scenarios](docs/scenarios.md#examples) |
| Run the tests in CI, in parallel, and keep evidence | [Daily use and CI](helpers/README.md#daily-use-and-ci) |
| Something went wrong | [Troubleshooting](docs/quickstart.md#7-troubleshooting) |

Other languages work too: `faulthex serve` is a program with an
[exit code and JSON results](docs/serve.md#exit-codes-and-output).

## Why not write a small FIX acceptor?

With a custom FIX acceptor, your tests also have to maintain the broker's order
state, execution arithmetic and message validation. FaultHex provides those
behaviours as a reusable counterparty, and tells you when the scenario and your
client disagree. Suppose the scenario expects an order for 100 and a bug makes
your client send 7. With `"unmatched_orders": "end_run"` the test does not pass,
and says why:

```text
An order did not match the scenario:
  script o1: OrderQty expected 100, observed 7
reason: ended_by_policy
```

What an unexpected order leads to depends on the
[profile and its policies](docs/scenarios.md#scripts).

## Two modes

`faulthex serve` is the broker for **your** client. `faulthex demo` runs fixed
experiments between FaultHex's own client and broker. Fault injection is in the
demo only:

| | `serve` | `demo` |
|---|---|---|
| Your own FIX initiator | yes | no, the client is built in |
| Order lifecycle | scripted in JSON | three fixed scenarios |
| Several orders in a session | yes | no |
| Partial fills | yes, any number and price | one fixed partial fill |
| Reject, cancel by the broker, expire | yes | no |
| Cancel or replace **requested by the client** | refused with an OrderCancelReject | no |
| The same execution reported twice | no | yes |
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
| 0 | PASS | the broker did every step of the scenario |
| 1 | FAIL | the broker's own book broke a rule |
| 2 | ERROR | the scenario did not finish: an unexpected order, no Logon, a timeout, a lost connection |
| 64 | usage | the command line, a file or the output directory is unusable; nothing ran |

**A PASS says nothing about your application's books.** These are four different
statements, and FaultHex can make only the first two:

1. The scenario was completed.
2. Each report was handed to a logged-on FIX session.
3. Your client received it.
4. Your client booked it correctly.

So a test that only requires PASS is hollow: it stays green while your client
books 60 of 100. Always check your application's own status, quantity and price.

Every run leaves its evidence in the `--out` directory: `summary.json` with the
verdict and the reason, `events.jsonl` with every event, `broker_state.json` with
the broker's book, and the FIX messages in `quickfix/`.

## Limitations

- **Alpha.** Interfaces, scenario format and artifacts may change. No stability
  guarantee, no security review; not production software.
- **No download.** `0.2.0-alpha.1` is the version in the sources, not a release.
  An archive named `faulthex-0.2.0-alpha.1-…` exists only if somebody
  [packaged one](docs/building.md#distribution-kit). The number does not tell you
  which features a build has either: pin a commit.
- **FIX 4.4 only**, with the standard dictionary and validation always on. No
  FIXT, no FIX 5.0.
- **No cancel or replace on request.** The broker refuses such requests. It can
  cancel an order by itself.
- **No faults for your own client.** Duplicate and lost reports are demo-only.
- **One session per run**, always new: your client must log on with MsgSeqNum 1.
  Start several brokers for several sessions.
- **Whole quantities, and prices with at most two decimals**: `100.0000` is refused.
- **Loopback only, no TLS, no authentication.** Both listeners bind `127.0.0.1`.
  Run it in a trusted environment.
- **Synthetic data only.** The run directory keeps everything exchanged,
  including the raw FIX messages.
- **Linux x86_64 and Windows x64.** The Go and Python helpers are tested on Linux
  only. On Windows, stop a waiting broker with Ctrl+C, not by closing the console.
- **Known QuickFIX data races** inside the FIX engine are not fixed; a teardown
  crash they caused is patched.

## Documentation

- [Quickstart](docs/quickstart.md): from the build to a first automated test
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
