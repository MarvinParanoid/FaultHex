# Quickstart

This page starts from a downloaded FaultHex kit. No source code, no QuickFIX
installation and no compiler are needed. To build from source instead, see
`docs/building.md` in the [source repository](https://github.com/MarvinParanoid/FaultHex).

FaultHex 0.2.0-alpha.1 is an **alpha**. Run it only on your own machine, with
synthetic data.

- [Part 1: the built-in demonstration](#part-1-the-built-in-demonstration)
- [Part 2: your own FIX initiator](#part-2-your-own-fix-initiator)
- [Windows (PowerShell)](#windows-powershell)

Two commands do the work, and they answer different questions:

| Command | Who is the FIX client | What the verdict is about |
|---|---|---|
| `faulthex demo` | FaultHex's own, built in | the built-in client, healthy or deliberately defective. It shows that the kit works and what a finding looks like; it says nothing about your software |
| `faulthex serve` | **yours**: a FIX 4.4 initiator that you start | the simulated broker's side of a session with your initiator |

`serve` does not start a client, and the kit does not contain one. If you have
no FIX initiator at hand, Part 1 is the way to check the kit.

## The kit

```
faulthex-0.2.0-alpha.1/
  bin/faulthex                     the program (faulthex.exe on Windows)
  share/faulthex/FIX44.xml         the FIX 4.4 dictionary it loads
  share/doc/faulthex/              documentation, example configurations,
                                   licences, the QuickFIX patches
  README.md  LICENSE  NOTICE  THIRD_PARTY_NOTICES.md  BUILD-INFO.txt
```

Keep the kit together. `faulthex` finds its dictionary at
`share/faulthex/FIX44.xml` under the directory above `bin/`, wherever the kit
is moved. Without it, `demo` and `serve` stop with exit code 2 and say which
file is missing.

## Part 1: the built-in demonstration

A demo runs both sides itself: a client FIX engine with its own ledger, a
relay that can inject one fault, and a simulated broker. It then judges the
client.

### 1. Verify, extract and check the version

In the directory with the downloaded archive and `SHA256SUMS`:

```bash
sha256sum -c SHA256SUMS --ignore-missing
```

`SHA256SUMS` lists every archive of the release; `--ignore-missing` skips the
ones you did not download. `faulthex-0.2.0-alpha.1-linux-x86_64.tar.gz: OK`
means the download is intact. It is not a signature.

```bash
tar -xzf faulthex-0.2.0-alpha.1-linux-x86_64.tar.gz
KIT=$PWD/faulthex-0.2.0-alpha.1
"$KIT/bin/faulthex" --version
```

```
faulthex 0.2.0-alpha.1
  build          Release (GNU 16.2.1)
  quickfix       2ce8a60667d95a55cdc57a210f165e19cb757126
  quickfix patch 0001-0007 (7 patches, stack 13720798c18b3c2d8582181b02ce95af3521ddbf1232237e2f9063e8ca2015ec)
  asio           1.39.0 (190a8d8daf1cc62909b4e0c72ff491ba264ca98e)
  nlohmann/json  3.12.0 (55f93686c01528224f448c19128836e7df245f72)
  FIX44 dict     /home/you/faulthex-0.2.0-alpha.1/share/faulthex/FIX44.xml
```

The compiler line depends on the build. The last line shows the dictionary in
your copy of the kit.

Work in a directory of your own; every run writes into the directory you give
it with `--out`:

```bash
mkdir faulthex-runs && cd faulthex-runs
```

### 2. Run the baseline

```bash
"$KIT/bin/faulthex" demo baseline --out runs/baseline ; echo "exit=$?"
```

```
faulthex 0.2.0-alpha.1 | scenario baseline | client healthy | timeout 60s
  [ok] evidence  experiment.completed                     completed
  [ok] evidence  wire.order_delivered                     NewOrderSingle frames forwarded c2b: 1
  ...
  [ok] invariant client.counts_execution_once             applied=1 executed_qty=40 leaves_qty=60 received_reports=1 unique_exec_ids=1
  [ok] invariant ledgers.agree                            broker executed=40 leaves=60 | client executed=40 leaves=60
  ...
  [ok] evidence  journal.complete                         37 events recorded

PASS: baseline: every invariant held
artifacts: runs/baseline
exit=0
```

An order is acknowledged and filled once; nothing is injected. Every check
holds.

### 3. Run a client with a business defect

```bash
"$KIT/bin/faulthex" demo duplicate --client buggy --out runs/buggy ; echo "exit=$?"
```

```
faulthex 0.2.0-alpha.1 | scenario duplicate | client buggy | timeout 60s
  [ok] evidence  wire.execution_reported_twice            ExecutionReport(TRADE-001) frames observed b2c: 2
  [ok] evidence  duplicate.is_a_new_application_message   seq 3 then 4, poss_dup false then false
  [ok] evidence  application.report_received_twice        trade reports delivered: 2
  ...
  [ok] invariant broker.executes_once                     executions=1 executed_qty=40 exec_ids=1
  [XX] invariant client.counts_execution_once             applied=2 executed_qty=80 leaves_qty=20 received_reports=2 unique_exec_ids=1
  [XX] invariant ledgers.agree                            broker executed=40 leaves=60 | client executed=80 leaves=20
  ...
FAIL: duplicate: invariant client.counts_execution_once does not hold -- expected that the client application counted the execution exactly once; observed applied=2 executed_qty=80 leaves_qty=20 received_reports=2 unique_exec_ids=1
artifacts: runs/buggy
exit=1
```

### 4. Why this FAIL is the expected result

In `duplicate`, the broker reports the same execution (`ExecID` `TRADE-001`)
twice, as two separate application messages with new sequence numbers. The
FIX engine must deliver both: this is not a retransmission it could filter.
The `buggy` client does not check `ExecID` before booking, so it counts 80
where 40 were executed.

FaultHex is supposed to catch that, and it does:

- every **evidence** check is `[ok]`: the run happened as described, the
  duplicate really reached the application;
- the failed checks are **invariants**, business properties of the client;
- so the verdict is **FAIL** (exit code 1), not ERROR.

Run `demo duplicate` without `--client buggy` and the same input gives PASS:
the healthy client books the execution once.

### 5. Find the results

```
runs/buggy/
  summary.json    the verdict and every check, with the event ids behind it
  events.jsonl    the journal: every evidence event, in order
  manifest.json   what was run, with which version and dependency pins
  wire.c2b.fix    raw bytes client -> broker, as they crossed the relay
  wire.b2c.fix    raw bytes broker -> client
  quickfix/       both engines' own stores and logs
```

`summary.json` has the same verdict as the terminal and the exit code. Each
failed check there names what was expected, what was observed, and the events
that show it.

### 6. Verdicts

| Exit | Verdict | Meaning |
|---|---|---|
| 0 | PASS | all evidence collected, every invariant holds |
| 1 | FAIL | all evidence collected, a business invariant is violated |
| 2 | ERROR | what happened could not be established: a timeout, missing evidence, an I/O error, a missing dictionary |
| 64 | usage | the command line, configuration or output directory is unusable |

An ERROR is never a PASS and never a FAIL. In particular, if the journal could
not be written completely, the run is an ERROR.

The other scenarios are `recovery` (a fill lost on the wire and recovered by
the FIX engine's own resend; PASS) and `duplicate` with the healthy client
(PASS). `faulthex --help` lists the commands and options.

## Part 2: your own FIX initiator

`faulthex serve` runs the simulated broker alone, on `127.0.0.1`, for a
FIX 4.4 initiator that you run yourself. It takes one order, answers it with
an ExecutionReport *New* and an ExecutionReport *Filled*, and waits for your
Logout. Full reference: `share/doc/faulthex/serve.md` in the kit.

### 1. Take an example configuration

```bash
cp "$KIT/share/doc/faulthex/examples/serve/new-then-fill.json" my-broker.json
```

```json
{
  "session": {
    "begin_string": "FIX.4.4",
    "sender_comp_id": "SIM_BROKER",
    "target_comp_id": "SIM_INITIATOR",
    "listen_port": 19876,
    ...
  },
  "profile": {
    "name": "new-then-fill",
    "accept": { "sides": ["buy"], "ord_types": ["market", "limit"], "max_qty": "1000" },
    "fill_price": "100.00"
  },
  ...
}
```

### 2. Set CompIDs and a port

- `sender_comp_id` is the simulated broker, `target_comp_id` is your
  initiator. Use made-up identifiers: 1–32 characters of `A-Z a-z 0-9 _ . -`.
- `listen_port` is any free port; the broker listens on `127.0.0.1` only.

Every key is required and unknown keys are refused. A mistake is reported with
the parameter it is in, and nothing is started.

### 3. Start the broker

```bash
"$KIT/bin/faulthex" serve --config my-broker.json --out runs/serve-001
```

```
FaultHex
Mode: serve
Profile: new-then-fill

Listening: 127.0.0.1:19876
Waiting for FIX Logon
```

It now waits for your initiator, for up to `timeouts_seconds.logon` seconds,
and does nothing until one logs on. Without a Logon in that time the run ends
as an ERROR (`logon_timeout`). To stop it earlier, press Ctrl+C: the run ends
as an ERROR (`interrupted`), exit code 2, with its artifacts written.

### 4. Connect your initiator

| Setting | Value |
|---|---|
| Host, port | `127.0.0.1`, the `listen_port` |
| BeginString | `FIX.4.4` |
| SenderCompID | the configuration's `target_comp_id` |
| TargetCompID | the configuration's `sender_comp_id` |
| Sequence numbers | Logon with MsgSeqNum 1, or with `ResetSeqNumFlag=Y` and MsgSeqNum 1 |

Then send one NewOrderSingle and, after the two reports, a Logout.

**Supported order:** Buy (`54=1`), Market (`40=1`) or Limit (`40=2`), a whole
`OrderQty` from 1 to `max_qty`, `ClOrdID` and `Symbol` present, `TransactTime`
as the FIX 4.4 dictionary requires. A Limit price must be at or above
`fill_price`. `TimeInForce` may be Day, GTC, IOC or FOK. Nothing else: no
Sell, no cancel or replace, no partial fills.

**Expected reports:** an ExecutionReport `150=0 39=0` (New), then
`150=F 39=2` (Filled) with `LastQty` = `CumQty` = your quantity,
`LeavesQty 0`, and `LastPx` = `AvgPx` = `fill_price`. Both carry the same
`OrderID`, different `ExecID`s, and your `ClOrdID`.

An order outside the profile is answered with an ExecutionReport *Rejected*
and the run is a FAIL: the initiator broke the profile.

### 5. Sequence numbers: the fresh-store contract

Every run starts a new FIX session: the broker expects your MsgSeqNum 1 and
sends its own from 1. Nothing carries over between runs. A Logon with any
other number is refused with a Logout that says why, and the run is an ERROR
(`logon_rejected`). An initiator that keeps its message store between runs
must log on with `ResetSeqNumFlag=Y` and MsgSeqNum 1.

Only the run's own first order can be executed. A first order flagged
`PossDupFlag=Y` or `PossResend=Y` is neither executed nor refused, and the
run is an ERROR. Nothing is remembered between runs, so FaultHex cannot
recognise an order your application already sent to an earlier run.

### 6. Results

While the run goes on, the terminal follows it. After your Logout it ends
with the verdict:

```
Session established
Waiting for order
Order accepted
  ClOrdID: SYN-ORD-0001
  Symbol: SYNX
  Quantity: 100
Acknowledgement issued
Execution issued
  LastQty: 100
  LastPx: 100.00
  AvgPx: 100.00
  CumQty: 100
  LeavesQty: 0
Waiting for Logout

Termination: initiator_logout
Simulator result: PASS
External business verdict: NOT EVALUATED
serve: the simulator completed new-then-fill (ended by initiator_logout)

Artifacts: runs/serve-001
```

The exit codes are those of Part 1.
`runs/serve-001/summary.json` holds the verdict, the session's sequence
decisions, the order and the reports sent; `events.jsonl` is the journal.

**The verdict is about the simulator, not your application.** A `serve` PASS
means the broker did its part correctly and has the evidence for it.
`summary.json` → `external_business.status` is `not_evaluated`: what your
application did with the reports happened in your process, where FaultHex
cannot see it. A PASS does not confirm your application's position, and a
message the FIX engine sent is not proof that your application processed it.

### 7. The session-only profile

`examples/serve/session-only.json` executes nothing. The broker establishes
the session, holds it for the configured period, and logs out. Use it to check
your initiator's session handling alone.

### 8. The scenario profile

The `scenario` profile follows a script you write: many orders, Buy and Sell,
partial fills at different prices, rejects, holds, venue cancels and expiries,
with delays, and cancel or replace on request. The kit has twenty examples and a configuration for them:

```bash
EX="$KIT/share/doc/faulthex/examples/scenarios"
"$KIT/bin/faulthex" scenario validate "$EX/new-partial-filled.json" --config "$EX/serve-scenario.json"
"$KIT/bin/faulthex" serve --config "$EX/serve-scenario.json" \
  --scenario "$EX/new-partial-filled.json" --out runs/scenario
```

For automated tests, `fast-ci.json` ends the run on your client's own Logout,
without the default one-second window; see
[scenarios.md](scenarios.md#short-runs-in-ci).

Connect your initiator as in step 4 (port 19877). Besides the files of step 6,
the run directory holds `broker_state.json`, the broker's book at the end.
Reference: `share/doc/faulthex/scenarios.md` in the kit.

A scenario can also wait for your application to cancel or replace an order.
`partial-then-client-cancel.json` sends New and a partial fill of 40, then
expects an OrderCancelRequest for the order within 10 seconds:

```bash
"$KIT/bin/faulthex" serve --config "$EX/serve-scenario.json" \
  --scenario "$EX/partial-then-client-cancel.json" --out runs/cancel
```

Send a buy order for 100; when the report of the partial fill arrives, send an
OrderCancelRequest with OrigClOrdID = the order's ClOrdID. The broker answers
with Canceled (CumQty 40, LeavesQty 0) and the run ends PASS. If no request
comes within the window, or a different one comes, the run ends FAIL (exit
code 1) and prints what was expected and what was observed. The other
interactive examples cover a cancel of a new order, refused cancels and
replaces, trades during Pending Cancel and Pending Replace, and a replace of
price or quantity.

### 9. The output directory and privacy

- `--out` must not exist or must be empty; an earlier run is never
  overwritten (exit 64).
- Two runs cannot share one directory: the second is refused before it
  listens.
- `quickfix/` holds QuickFIX's own store and message logs: **the exact FIX
  messages exchanged, every field as sent.** FaultHex's own artifacts record
  some fields by tag only; the QuickFIX logs do not. Use synthetic data only,
  and treat the run directory as containing everything your initiator sent.

## Windows (PowerShell)

The same steps, for `faulthex-0.2.0-alpha.1-windows-x86_64.zip`. Windows
PowerShell 5.1 or PowerShell 7 is enough: the kit needs no Visual C++
Redistributable and no other tool. The commands use full paths in variables,
so they work from any directory, also one with spaces in its name. Keep one
PowerShell window open for all of them.

### 1. Verify, extract and check the version

In the directory with the downloaded ZIP and `SHA256SUMS`:

```powershell
$Zip = 'faulthex-0.2.0-alpha.1-windows-x86_64.zip'
$Expected = (Select-String -LiteralPath SHA256SUMS -SimpleMatch "  $Zip").Line.Split(' ')[0]
(Get-FileHash -LiteralPath $Zip -Algorithm SHA256).Hash -eq $Expected
```

`True` means the download is intact. On `False`, do not use the file.

```powershell
Expand-Archive -LiteralPath $Zip -DestinationPath .
$Kit = (Resolve-Path 'faulthex-0.2.0-alpha.1').Path
$FaultHex = Join-Path $Kit 'bin\faulthex.exe'
$Runs = Join-Path $PWD.Path 'faulthex-runs'
New-Item -ItemType Directory -Force $Runs | Out-Null
& $FaultHex --version
```

The `&` runs the program whose path is in the variable.

### 2. Run the demonstration

```powershell
& $FaultHex demo baseline --out (Join-Path $Runs 'baseline')
"exit=$LASTEXITCODE"
& $FaultHex demo duplicate --client buggy --out (Join-Path $Runs 'buggy')
"exit=$LASTEXITCODE"
Get-ChildItem (Join-Path $Runs 'buggy')
```

Expected: PASS and `exit=0` for the baseline, FAIL and `exit=1` for the buggy
client, with the same output as on Linux. The FAIL is
[the expected result](#4-why-this-fail-is-the-expected-result).

`$LASTEXITCODE` is the exit code of the last program PowerShell ran, so read
it before you run another one. The codes are in [Verdicts](#6-verdicts). A
script that should pass the code on has to end with `exit $LASTEXITCODE`.

### 3. Run the simulated broker

```powershell
$Config = Join-Path $Runs 'my-broker.json'
Copy-Item (Join-Path $Kit 'share\doc\faulthex\examples\serve\new-then-fill.json') $Config
& $FaultHex serve --config $Config --out (Join-Path $Runs 'serve-001')
```

It prints `Waiting for FIX Logon` and waits for **your** FIX 4.4 initiator,
as [Part 2](#part-2-your-own-fix-initiator) describes. Without one there is
nothing more to see here; the demonstration above already shows that the kit
works.

### 4. Stop a waiting broker

Press **Ctrl+C** (or Ctrl+Break) in its window. The run ends as an ERROR,
`Termination: interrupted`, writes its artifacts and exits with code 2. If an
initiator is logged on, the broker sends it a Logout first; before a Logon
there is no session and so no Logout.

- Ctrl+C also reaches PowerShell, which stops a script, or the rest of a line
  with several commands. The exit code a wrapper script or a CI step reports
  can then be its own. `summary.json` in the run's directory has the verdict.
- **Closing the console window is not the same.** Windows gives the program a
  few seconds and then ends it: the artifacts may be incomplete, a Logout may
  not be sent, and the exit code may not be 2.
