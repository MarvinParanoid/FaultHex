# FaultHex

**A local laboratory for reproducible testing of FIX 4.4 integrations.**
FaultHex breaks a FIX session on purpose, in a precisely specified way, and
then checks whether the application on the other side got the right answer,
with recorded evidence for whatever it concludes. It can also act as a
simulated broker for a FIX initiator you run yourself.

> **Alpha: 0.2.0-alpha.1.** For experiments on your own machine with synthetic
> data. Not production software: no stability guarantee, no supported upgrade
> path, no security review. See [Current limitations](#current-limitations).

## What FaultHex does

The interesting failures in electronic trading live between the FIX session
layer and the application above it. A fill is lost and recovered by the
engine's resend: does the application count it once? The counterparty reports
the same execution twice, as two distinct messages the engine cannot filter:
does the application book the trade twice?

FaultHex makes such a failure happen on demand and tells apart "the message
never arrived" from "the message arrived and the application mishandled it".

- **Built-in experiments** (`faulthex demo`). FaultHex runs both sides: a
  client FIX engine with its own ledger, a TCP relay that injects one fault on
  a frame you describe, and a simulated broker. It then judges the client
  against business invariants, such as "every execution is counted once" and
  "both ledgers agree".
- **External initiator mode** (`faulthex serve`). FaultHex runs only the
  simulated broker on `127.0.0.1`. Your own FIX 4.4 initiator logs on, sends
  one order and receives the reports. FaultHex judges its own side, the
  broker, with evidence. What your application did with the reports stays in
  your process: that business outcome is reported as **not evaluated**.

Every run writes a journal of what happened at each stage, the raw bytes
exchanged, and a `summary.json` whose verdict cites the events behind every
check.

```mermaid
flowchart LR
  subgraph demo["faulthex demo"]
    C[client engine + ledger] <-->|TCP| R[relay, one-shot fault] <-->|TCP| B1[simulated broker + ledger]
  end
  subgraph serve["faulthex serve"]
    Y[your FIX 4.4 initiator] <-->|TCP 127.0.0.1| B2[simulated broker + ledger]
  end
  R --> J[(journal, raw wire bytes, summary.json)]
  B2 --> J
```

## Minimal example

From an extracted kit (see [Installation](#installation--building)):

```bash
faulthex-0.2.0-alpha.1/bin/faulthex demo baseline --out runs/baseline
faulthex-0.2.0-alpha.1/bin/faulthex demo duplicate --client buggy --out runs/buggy
```

## Expected result

The baseline passes:

```
faulthex 0.2.0-alpha.1 | scenario baseline | client healthy | timeout 60s
  [ok] evidence  experiment.completed                     completed
  [ok] evidence  wire.order_delivered                     NewOrderSingle frames forwarded c2b: 1
  ...
  [ok] invariant client.counts_execution_once             applied=1 executed_qty=40 leaves_qty=60 received_reports=1 unique_exec_ids=1
  [ok] invariant ledgers.agree                            broker executed=40 leaves=60 | client executed=40 leaves=60
  ...
PASS: baseline: every invariant held
artifacts: runs/baseline
```

The client with a deliberate defect fails, exit code 1:

```
faulthex 0.2.0-alpha.1 | scenario duplicate | client buggy | timeout 60s
  [ok] evidence  duplicate.is_a_new_application_message   seq 3 then 4, poss_dup false then false
  [ok] evidence  application.report_received_twice        trade reports delivered: 2
  [ok] invariant broker.executes_once                     executions=1 executed_qty=40 exec_ids=1
  [XX] invariant client.counts_execution_once             applied=2 executed_qty=80 leaves_qty=20 received_reports=2 unique_exec_ids=1
  [XX] invariant ledgers.agree                            broker executed=40 leaves=60 | client executed=80 leaves=20
  ...
FAIL: duplicate: invariant client.counts_execution_once does not hold -- expected that the client application counted the execution exactly once; observed applied=2 executed_qty=80 leaves_qty=20 received_reports=2 unique_exec_ids=1
```

This FAIL is the tool working. The broker reported one execution twice as two
new application messages; the `buggy` client does not deduplicate on `ExecID`
and books 80 instead of 40. Every evidence check held, so FaultHex can say the
duplicate really reached the application, and the failure is the client's.

## Demo scenarios

```
faulthex demo <scenario> --out DIR [--client healthy|buggy] [--timeout SECONDS]
```

| Scenario | What happens | Expected |
|---|---|---|
| `baseline` | an order is acknowledged and filled once; nothing is injected | PASS |
| `recovery` | the fill is suppressed on the wire; QuickFIX's own resend recovers it | PASS |
| `duplicate` | the same execution is reported twice, as two application messages | PASS |
| `duplicate --client buggy` | the same, against a client that omits business deduplication | **FAIL** |

The two clients differ in one thing only: whether the application checks
`ExecID` before applying an execution. [docs/architecture.md](docs/architecture.md)
explains each scenario, how a recovery is proven step by step, and why a
session retransmission and a business duplicate are different things.

## Running a local FIX broker

```bash
faulthex-0.2.0-alpha.1/bin/faulthex serve \
  --config faulthex-0.2.0-alpha.1/share/doc/faulthex/examples/serve/new-then-fill.json \
  --out runs/serve-001
```

```
FaultHex
Mode: serve
Profile: new-then-fill

Listening: 127.0.0.1:19876
Waiting for FIX Logon
```

Point a FIX 4.4 initiator at `127.0.0.1:19876` as `SIM_INITIATOR`, with
`SIM_BROKER` as its target. Log on with MsgSeqNum 1 (or `ResetSeqNumFlag=Y`
and MsgSeqNum 1), send one NewOrderSingle (Buy, Market or Limit), and log out
after the two reports:

```
your initiator  --- Logon ------------------------>  serve
                --- NewOrderSingle (Buy 100) ----->
                <-- ExecutionReport New  (39=0) ---
                <-- ExecutionReport Filled (39=2) -   LastQty 100, CumQty 100,
                --- Logout ----------------------->   LeavesQty 0, AvgPx 100.00
```

The configuration is a small, strict JSON file: CompIDs, port, accepted sides
and order types, maximum quantity, fill price, timeouts. A second profile,
`session-only`, executes nothing and checks session handling alone. Each run
starts a fresh FIX session with sequence numbers at 1; a Logon that does not
agree is refused, with the reason. Only the run's own first order is executed.

[docs/quickstart.md](docs/quickstart.md) walks through it, and
[docs/serve.md](docs/serve.md) is the reference: configuration, lifecycle,
sequence policy, evidence and troubleshooting.

### Scripted brokers, and cancel or replace on request

The `scenario` profile follows a JSON script per order: acknowledge, partial
fills at given prices, rejects, venue cancels, delays. A script can also
wait for your application to cancel or replace the order, and answer it as a
broker would, with Pending Cancel or Pending Replace, trades while the
request is pending, Canceled or Replaced, or an OrderCancelReject:

```json
"steps": [
  {"ack": {}},
  {"trade": {"qty": "40", "px": "100.00"}, "after_ms": 200},
  {"expect": {"request": "cancel", "within_ms": 10000}},
  {"accept_cancel": {}}
]
```

An `expect` is mandatory: when your application does not send the request
in time, sends another one, or sends it before the report it should react
to, the run ends FAIL (exit code 1) and says which order, which step and
what came instead. A lost session during the window is an ERROR (exit code
2), not a FAIL. See [docs/scenarios.md](docs/scenarios.md#cancel-and-replace-on-request).

## Evidence and verdicts

Every run writes into `--out`:

```
summary.json   the verdict, and every check behind it with the events it cites
events.jsonl   every evidence event, in order
manifest.json  what was run, with the version and dependency pins
wire.c2b.fix   raw bytes client -> broker (demo)
wire.b2c.fix   raw bytes broker -> client (demo)
quickfix/      the FIX engines' own stores and message logs
```

| Exit | Verdict | Meaning |
|---|---|---|
| 0 | PASS | every required piece of evidence was collected, and every invariant holds |
| 1 | FAIL | every required piece of evidence was collected, and a business invariant is violated |
| 2 | ERROR | the run could not establish what happened: a timeout, missing evidence, an I/O error |
| 64 | usage | the command line, configuration or output directory is unusable |

Checks come in two kinds. An **evidence** check asserts something the run must
have observed for its verdict to mean anything: the order crossed the wire,
the fault fired, the journal was written completely. If one fails, the run is
an ERROR. An **invariant** check asserts a business property, and if one fails
the run is a FAIL. Missing evidence never becomes a PASS or a FAIL.

What a verdict does **not** say:

- A `serve` PASS is about the simulated broker. `external_business` is
  `not_evaluated`: FaultHex does not see, and does not confirm, the financial
  state of your application.
- A message handed to the FIX engine, or written to a socket, is not proof
  that the other side processed it. Only a demo client's ledger is evidence of
  application processing, and only in a demo.
- `quickfix/` contains the exact FIX messages exchanged. Use synthetic data.

## Supported platforms

| Platform | Build | Kit |
|---|---|---|
| Linux x86_64 | GCC ≥ 14 or Clang ≥ 19 (with libstdc++ from GCC ≥ 14), tested in CI on Ubuntu 24.04 | `faulthex-0.2.0-alpha.1-linux-x86_64.tar.gz`: links the system's glibc and libstdc++ dynamically, so it needs versions at least as new as those it was built against; the release notes state them |
| Windows x64 | Visual Studio 2022 17.14+ (MSVC 19.44 or newer), tested in CI on GitHub's `windows-2025` image, whose toolset changes over time | `faulthex-0.2.0-alpha.1-windows-x86_64.zip`: static C runtime, no redistributable needed |

`BUILD-INFO.txt` in a kit names the compiler and toolset that kit was built
with.

FIX 4.4 only, with the QuickFIX FIX 4.4 dictionary and validation always on.
Loopback only.

## Installation / building

**From a kit:** extract the archive and run `bin/faulthex` from it. The kit
can be moved as a whole; `faulthex` finds its dictionary relative to its own
location. Verify the download first. A release has one `SHA256SUMS` for all
its archives; `--ignore-missing` skips the ones you did not download:

```bash
sha256sum -c SHA256SUMS --ignore-missing
```

```powershell
$Zip = 'faulthex-0.2.0-alpha.1-windows-x86_64.zip'
$Expected = (Select-String -LiteralPath SHA256SUMS -SimpleMatch "  $Zip").Line.Split(' ')[0]
(Get-FileHash -LiteralPath $Zip -Algorithm SHA256).Hash -eq $Expected
```

The first prints the archive's name and `OK`, the second `True`. A matching
sum means the archive is the one the sum was published for. It is not a
signature: it does not prove who published it.

**From source:**

```bash
cmake --preset gcc
cmake --build --preset gcc
ctest --preset gcc
./build/gcc/src/faulthex demo baseline --out runs/baseline
```

On Windows, use the `msvc` preset from a Developer Command Prompt for x64.
CMake fetches the pinned dependencies at configure time. Requirements, all
presets, the test gates and how to build a distribution kit are in
[docs/building.md](docs/building.md).

## Current limitations

- **Alpha.** Interfaces, configuration and artifact formats may change.
- **FIX 4.4 only.** No other FIX version, no FIXT/FIX 5.0.
- **`serve`:** one session per run. The `new-then-fill` profile takes one
  order (Buy, Market or Limit) and fills it completely at a fixed price; the
  `session-only` profile takes none. The `scenario` profile follows a script
  (many orders, Buy and Sell, partial fills, rejects, venue cancels, delays,
  cancel and replace on request), with one unresolved request per order and
  no replace of Side, Symbol or OrdType.
- **`serve` does not evaluate your application's business state.** Its
  verdict covers the simulated broker, and, with `expect`, which requests
  your application sent and when; not what it did with the reports.
- **No idempotency across runs.** Each run starts a fresh FIX session and
  remembers nothing from earlier runs. An order resent from an earlier run is
  not executed; a fresh order that repeats an earlier `ClOrdID` is.
- **`demo`:** three fixed scenarios against FaultHex's own client and broker;
  no scenario language.
- **Loopback only, no TLS, no authentication.** Run it in a trusted
  environment. Both listeners bind `127.0.0.1` only (a FaultHex patch to
  QuickFIX, which otherwise binds all interfaces). Nothing has had a security
  review.
- **Synthetic data only.** The run directory keeps everything exchanged,
  including QuickFIX's raw message logs.
- **QuickFIX races internally.** The data races ThreadSanitizer reports inside
  QuickFIX are not fixed; a teardown crash it caused is patched.
- **Windows:** end a waiting `serve` with Ctrl+C or Ctrl+Break. Closing the
  console window leaves it only the few seconds Windows allows, so its
  artifacts and exit code are not guaranteed. Four journal tests that need
  a POSIX FIFO are skipped on Windows.
- **Linux kit:** built on one distribution; not a universal Linux binary.

## Documentation

- [docs/quickstart.md](docs/quickstart.md): first runs from a kit, Linux and
  Windows
- [docs/serve.md](docs/serve.md): `faulthex serve` reference
- [docs/scenarios.md](docs/scenarios.md): the `scenario` profile: scripted
  broker behaviour, and short runs for automated clients
- [helpers/](helpers/): FaultHex as the broker of a Go or pytest test, with
  complete [examples](examples/integration/)
- [docs/architecture.md](docs/architecture.md): how the experiments work, and
  the evidence model
- [docs/order-model.md](docs/order-model.md): order states, quantity
  invariants, `AvgPx`
- [docs/protocol-notes.md](docs/protocol-notes.md): the FIX 4.4 exchange as
  observed, native retransmission versus duplicate reports
- [docs/building.md](docs/building.md): building, testing, dependencies,
  packaging
- [CHANGELOG.md](CHANGELOG.md): changes between releases
- [docs/adr/](docs/adr/): design decisions
- [docs/M0-deviations.md](docs/M0-deviations.md),
  [docs/M1-backlog.md](docs/M1-backlog.md): the engineering record of accepted
  deviations and open findings
- [docs/upstream/](docs/upstream/): QuickFIX defects reported upstream
- [cmake/patches/quickfix/README.md](cmake/patches/quickfix/README.md): the
  QuickFIX patch stack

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
