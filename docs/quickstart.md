# Quickstart

From nothing to an automated test of your own FIX client. FaultHex plays the
broker; your application is the FIX initiator that connects to it.

| You want to | You need | Read |
|---|---|---|
| **try FaultHex** | the program | steps [1](#1-get-the-program) and [2](#2-first-run): one PASS, one intended FAIL |
| **see an application book a fill twice** | the program, Git, Go ≥ 1.23 | step 1, then [Reproduce a repeated fill](#reproduce-a-repeated-fill) |
| **test your own FIX client** | the program and your client | steps 1, [3](#3-check-a-scenario), [4](#4-connect-your-fix-client) and [6](#6-read-the-result) |

An archive gives you the program without a C++ compiler. FaultHex itself needs neither
Go nor Python, and your application needs no library of FaultHex.

All steps:

1. [Get the program](#1-get-the-program): an archive, or a build from source
2. [First run](#2-first-run), without any FIX client
3. [Check a scenario](#3-check-a-scenario)
4. [Connect your FIX client](#4-connect-your-fix-client)
5. [Write an automated test](#5-write-an-automated-test), and
   [reproduce a repeated fill](#reproduce-a-repeated-fill), or
   [test your client's cancel behaviour](#test-your-clients-cancel-behaviour)
6. [Read the result](#6-read-the-result)
7. [Troubleshooting](#7-troubleshooting)

The commands are for Linux; [Windows](#windows-powershell) has its own section.
FaultHex is an **alpha**. Run it on your own machine, with synthetic data only.

## 1. Get the program

Use an archive (path A) or build the program (path B). Both paths end with the same
two shell variables, and everything after them is the same.

### Path A: from an archive

The archives of a version are on its page under
[Releases](https://github.com/MarvinParanoid/FaultHex/releases). **A version that has
no archives there is not published yet; take path B.**

`faulthex-<version>-linux-x86_64.tar.gz` needs Linux on x86_64 with glibc 2.28 or
newer and the distribution's own `libstdc++`. It is tested on AlmaLinux 8, Ubuntu
22.04 and 24.04, Debian 12 and 13, and Arch Linux; other distributions are not
tested. Those with another C library, such as Alpine, cannot run it. There is no
archive for ARM or macOS. There is nothing to compile, and no container is needed. In
the directory with the archive and
`SHA256SUMS`:

```bash
sha256sum --check --ignore-missing SHA256SUMS
tar -xzf faulthex-0.2.0-alpha.1-linux-x86_64.tar.gz
export FAULTHEX_BIN="$PWD/faulthex-0.2.0-alpha.1/bin/faulthex"
export FAULTHEX_EXAMPLES="$PWD/faulthex-0.2.0-alpha.1/share/doc/faulthex/examples"
```

`OK` after the archive's name means that it is intact; it is not a signature.
`BUILD-INFO.txt` in the extracted directory names the commit it was built from. Keep
that directory together: the program finds its FIX dictionary,
`share/faulthex/FIX44.xml`, relative to itself. The Go and Python helpers and their
examples are not in the archive; [step 5](#5-write-an-automated-test) gets them.

### Path B: build from source

You need Git, CMake ≥ 3.25, Ninja, network access for the first configure, and
GCC ≥ 14 or Clang ≥ 19 with the standard library of GCC ≥ 14.

If your default compiler is older, install a newer one and name it first. On
Ubuntu 24.04:

```bash
sudo apt-get install git cmake ninja-build g++-14
export CC=gcc-14 CXX=g++-14
```

Then, in the directory where the sources should go:

```bash
git clone https://github.com/MarvinParanoid/FaultHex.git
cd FaultHex
cmake --preset user-release
cmake --build --preset user-release
```

This builds the program and nothing else: an optimised build, without FaultHex's
own tests. Most of the time goes into QuickFIX. If the machine runs short of
memory, add `-j2` to the second `cmake`.

Still in the `FaultHex` directory, set the two variables:

```bash
export FAULTHEX_BIN="$PWD/build/user-release/src/faulthex"
export FAULTHEX_EXAMPLES="$PWD/examples"
```

`FAULTHEX_BIN` is also where the Go and Python helpers look for the program.
`FAULTHEX_EXAMPLES` only shortens the commands on this page.

### Check it

```bash
"$FAULTHEX_BIN" --version
```

```text
faulthex 0.2.0-alpha.1
  revision       4edacfc5575c5cc0b4bab1f0114fe8056a91f332
  platform       linux-x86_64
  build          Release (GNU 14.2.1)
  ...
  FIX44 dict     /home/you/faulthex-0.2.0-alpha.1/share/faulthex/FIX44.xml
```

`revision` is the commit the program was built from, with `-modified` after it if the
sources had local changes. It says more than the version, which many commits share.
The last line is the dictionary it found.

## 2. First run

Every run writes into the directory given with `--out`, which must be new or
empty. Work in a directory of your own:

```bash
mkdir -p ~/faulthex-runs && cd ~/faulthex-runs
"$FAULTHEX_BIN" demo baseline --out baseline; echo "exit=$?"
```

```text
faulthex 0.2.0-alpha.1 | scenario baseline | client healthy | timeout 60s
  [ok] evidence  experiment.completed                     completed
  ...
  [ok] invariant ledgers.agree                            broker executed=40 leaves=60 | client executed=40 leaves=60
  ...
PASS: baseline: every invariant held
artifacts: baseline
exit=0
```

`demo` runs a client of its own against the simulated broker, so this works
without any FIX client of yours, and says nothing about one. The next run uses a
client with a deliberate defect:

```bash
"$FAULTHEX_BIN" demo duplicate --client buggy --out buggy; echo "exit=$?"
```

```text
  [XX] invariant client.counts_execution_once             applied=2 executed_qty=80 leaves_qty=20 received_reports=2 unique_exec_ids=1
  ...
FAIL: duplicate: invariant client.counts_execution_once does not hold -- ...
exit=1
```

**This FAIL is the expected result.** The broker reported one execution twice, as
two new messages with the same `ExecID`. The client does not check `ExecID`, so
it booked 80 where 40 were executed.

These fault experiments work with the built-in client only. For your own client
FaultHex is a scripted broker, and the rest of this page is about that.

## 3. Check a scenario

A scenario is a JSON file that says what the broker does with each order. This
one acknowledges an order for 100, then fills 40 @ 100.00 and the rest @ 101.00:

```bash
cat "$FAULTHEX_EXAMPLES/scenarios/new-partial-filled.json"
"$FAULTHEX_BIN" scenario validate "$FAULTHEX_EXAMPLES/scenarios/new-partial-filled.json" \
  --config "$FAULTHEX_EXAMPLES/scenarios/serve-scenario.json"; echo "exit=$?"
```

```text
.../new-partial-filled.json: valid (1 script(s), 3 step(s), sha256 ...)
exit=0
```

Nothing is started. A mistake is reported with its place in the file and, for a
misspelt key, a suggestion. The format and more examples are in
[scenarios.md](scenarios.md#examples).

## 4. Connect your FIX client

**No client at hand?** The repository has two small ones with their tests, on
QuickFIX/Go and asyncfix: see
[examples/integration](https://github.com/MarvinParanoid/FaultHex/blob/main/examples/integration/README.md).

Start the broker in one terminal:

```bash
cd ~/faulthex-runs
"$FAULTHEX_BIN" serve --config "$FAULTHEX_EXAMPLES/scenarios/serve-scenario.json" \
  --scenario "$FAULTHEX_EXAMPLES/scenarios/new-partial-filled.json" --out serve-001
```

```text
FaultHex
Mode: serve
Profile: scenario

Listening: 127.0.0.1:19877
Waiting for FIX Logon
```

It waits up to 10 minutes for a Logon (`timeouts_seconds.logon` in the
configuration). Ctrl+C ends it earlier, as an ERROR.

Now start your client with these settings:

| Your client's setting | Value |
|---|---|
| Role | initiator: your client opens the TCP connection |
| Host and port | `127.0.0.1`, `19877` |
| BeginString | `FIX.4.4` |
| SenderCompID | `SIM_INITIATOR` (the configuration's `target_comp_id`) |
| TargetCompID | `SIM_BROKER` (the configuration's `sender_comp_id`) |
| Sequence numbers | a new session: Logon with MsgSeqNum 1. If your client keeps its store between runs, reset on Logon: `ResetSeqNumFlag=Y` **and** MsgSeqNum 1 |
| HeartBtInt | any usual value, such as 30 |
| Dictionary | standard FIX 4.4. The broker validates what it receives |

To use other CompIDs or another port, copy `serve-scenario.json` and change it. With
`"listen_port": 0` the broker takes any free port and names it in the line
`Listening:`.

Let the client:

1. log on;
2. send one NewOrderSingle: `OrderQty` 100, Market, or Limit with a price of at
   most two decimals;
3. wait for three ExecutionReports: New, Partially Filled (40 @ 100.00) and
   Filled (60 @ 101.00);
4. log out, or leave it to the broker, which logs out one second after its last
   report ([the observation window](scenarios.md#the-observation-window)).

The broker follows along and ends with its verdict:

```text
Session established
Running scenario 'new-partial-filled': 1 script(s)
Order bound to script 'o1'

Termination: initiator_logout
Simulator result: PASS
External business verdict: NOT EVALUATED
serve: the scenario completed (ended by initiator_logout)

Artifacts: serve-001
```

Now compare **your application's own state**. It should have booked, in two
executions, a quantity of 100 at an average of (40 × 100 + 60 × 101) / 100 =
100.6. FaultHex reports `AvgPx` as `100.600000`, the same number: compare
decimals by value, not as text and not as floating point.

For another run, choose another `--out`. Each run is a new FIX session and
remembers nothing.

## 5. Write an automated test

The helpers do step 4 inside a test: they start the broker on a free port, wait
until it listens, check its result, and stop it.

| | Guide | Complete example |
|---|---|---|
| Go | [helpers/go](https://github.com/MarvinParanoid/FaultHex/blob/main/helpers/go/README.md) | [with QuickFIX/Go](https://github.com/MarvinParanoid/FaultHex/tree/main/examples/integration/go) |
| pytest | [helpers/python](https://github.com/MarvinParanoid/FaultHex/blob/main/helpers/python/README.md) | [with asyncfix](https://github.com/MarvinParanoid/FaultHex/tree/main/examples/integration/python) |

If you have the program from an archive, get the helpers and examples of the same
version, not the newest ones. They need no C++ compiler:

```bash
git clone https://github.com/MarvinParanoid/FaultHex.git
git -C FaultHex checkout "$("$FAULTHEX_BIN" --version | awk '$1 == "revision" { print $2 }')"
```

You write a scenario, the few lines that point your client at the broker, and the
assertions about your application's state. A further case is another JSON file and
a line in a table of tests; FaultHex is not rebuilt.

In another language, start `faulthex serve` yourself with `"listen_port": 0`, take the
port from the line `Listening: 127.0.0.1:PORT`, and check the exit code and
`summary.json`: [a complete example](serve.md#from-a-test-without-a-helper) has
about twenty lines.

### Reproduce a repeated fill

The Go example has a test in which the broker sends the fill of 40 @ 100.00 a second
time, under the same `ExecID`. With `FAULTHEX_BIN` set and the sources of the same
version from above:

```bash
cd FaultHex/examples/integration/go
go test -count=1 -run TestRepeatedFillIsBookedOnce -v .                 # ok, exit code 0
DOUBLE_COUNT=1 go test -count=1 -run TestRepeatedFillIsBookedOnce -v .  # FAIL, exit code 1
```

`DOUBLE_COUNT=1` switches on a defect in the example application: it books the repeat as
another trade. Both times the broker's run is a PASS with 100 executed at 100.6. The
second time the application has 140 at 100.428571, and the test shows the two books side
by side, with the directory of the evidence.
[Application replay](https://github.com/MarvinParanoid/FaultHex/blob/main/docs/application-replay.md)
explains it step by step. The `demo duplicate` of [step 2](#2-first-run) is another
experiment, inside FaultHex, with 80 instead of 40.

### Test your client's cancel behaviour

A scenario can wait for your application to act. In
`partial-then-client-cancel.json` the broker acknowledges a buy order for 100,
fills 40 @ 100.00, and then expects an OrderCancelRequest for that order within
10 seconds:

```bash
cd ~/faulthex-runs
"$FAULTHEX_BIN" serve --config "$FAULTHEX_EXAMPLES/scenarios/serve-scenario.json" \
  --scenario "$FAULTHEX_EXAMPLES/scenarios/partial-then-client-cancel.json" --out cancel-001
```

Connect your client as in [step 4](#4-connect-your-fix-client) and send a buy order
for 100. When the report of the partial fill arrives (CumQty 40, OrdStatus 1),
send an OrderCancelRequest: OrigClOrdID = the order's ClOrdID, a new ClOrdID.

- **It cancels in time.** The broker answers with Canceled, under the new
  ClOrdID: CumQty 40, LeavesQty 0. Your client logs out, or the broker does a
  second later. The run ends PASS, exit code 0:

  ```text
  Script 'o1': expecting a cancel request within 10000 ms
  Script 'o1': the expected cancel request arrived
  ...
  Simulator result: PASS
  Client expectations: PASS
  Result: PASS
  ```

  Then check your application: the order is Canceled, with 40 executed at 100.00.
- **It does not cancel.** After 10 seconds the run ends FAIL, exit code 1, and
  says what was missing:

  ```text
  Client expectations: FAIL
    Script 'o1', step 2: expected OrderCancelRequest within 10000 ms
    Observed: no request about this order in the window (1286 ms to 11286 ms)
    Why: no OrderCancelRequest for this order within 10000 ms
    Order then: status PartiallyFilled, cum 40, leaves 60
  Result: FAIL
  ```

- **It sends something else**, a replace for example. The broker refuses it with
  an OrderCancelReject (CxlRejReason 2, Text `scenario_expectation_mismatch`) and
  the run ends FAIL, with `Observed: a replace request ...`.
- **The connection is lost while the broker waits.** The run ends ERROR, exit code
  2, `Termination: connection_lost`: the window was not watched to its end, so
  nothing is said about your client. A Logout of your client during the window
  gives ERROR too.

The reason is in the lines under `Client expectations:` and in `summary.json`
under `client_expectations`; the broker's book, with every OrderCancelReject, is
in `broker_state.json`. In an automated test the helper reports the same:
`RequirePass` or `require_pass()` for a client that should cancel, and
`RequireFail(t, "client_expectation")` for one that should not pass. The complete
tests are `expect_test.go` and `test_expectations.py` in
[examples/integration](https://github.com/MarvinParanoid/FaultHex/blob/main/examples/integration/README.md).

Eight more examples cover a cancel of a new order, refused cancels and replaces,
trades during Pending Cancel and Pending Replace, and a replace of price or
quantity: see [scenarios.md](scenarios.md#examples). The reference is
[Cancel and replace on request](scenarios.md#cancel-and-replace-on-request).

## 6. Read the result

| Exit | Verdict | Meaning for `serve` |
|---|---|---|
| 0 | PASS | the broker did its whole part, and your client sent every request the scenario expects |
| 1 | FAIL | a rule was broken, with proof. In a scenario: the broker did not receive an expected cancel or replace in time, or received another request (`client_expectation`); or a rule of the broker's own book broke |
| 2 | ERROR | no verdict: the scenario did not finish, or evidence is missing. A lost connection or a Logout while the broker waits for a request is an ERROR too |
| 64 | usage | the command line, a file or the output directory is unusable; nothing ran |

**ERROR does not mean that FaultHex is broken.** When a client sends an order the
scenario does not expect, the scenario cannot finish, and that is an ERROR too.
The cause is in the lines under `What happened:`, which are also `diagnosis` in
`summary.json` and in the helpers' output. For an order the scenario did not
expect:

```text
What happened:
  An order did not match the scenario:
    script o1: OrderQty (38) expected 100, observed 7
```

More detail is in `summary.json`: `unmatched_orders` for such an order, `session` →
`session_rejects` for a message the FIX engine refused, `session` → `sequence` for a
refused Logon.

**PASS is about the broker, and about the requests the scenario expects.** It
does not prove that your client received, processed or booked every report
correctly. `summary.json` has
`external_business.status: not_evaluated`: what your application did with the
reports happened in your process. Only your test can check that.

The run directory, `serve-001` above, holds:

| File | Contents |
|---|---|
| `summary.json` | the verdict, every check, `termination.reason`, orders that did not match, rejects; with `expect`, `client_expectations` and `requests` |
| `events.jsonl` | every event, in order |
| `broker_state.json` | the broker's book at the end: quantities, AvgPx, trades, versions of a replaced order, OrderCancelRejects ([fields](scenarios.md#the-brokers-book-broker_statejson)) |
| `ready.json` | the address, port and CompIDs, written when the broker listened |
| `manifest.json` | what was run, with version and dependency pins |
| `quickfix/log/` | the FIX messages and the FIX engine's own log |

`quickfix/` holds **the exact FIX messages exchanged, every field as sent**. Use
synthetic data only.

## 7. Troubleshooting

| Symptom | Possible cause | What to do |
|---|---|---|
| Your client: connection refused | the broker is not running yet, has already ended, or listens on another port | connect after the line `Listening:`; compare the port. One run takes one session and then ends |
| `cannot listen on 127.0.0.1:PORT` | the port is in use, perhaps by an earlier broker that still waits | stop that one, choose another `listen_port`, or use 0 for any free port, as the helpers do |
| exit 64, `already exists and is not empty` | `--out` names an earlier run; results are never overwritten | choose a new directory |
| `logon_timeout` | **no session was established in time.** The connection may be missing, but the FIX engine may also have refused a Logon by itself, before FaultHex could see it: for unknown CompIDs, another BeginString, or a SendingTime that is malformed or far from this machine's clock | the lines under `What happened:` say what was expected and which identifiers differ, if a message arrived. Compare host, port, BeginString and CompIDs (your Sender is the broker's target), then read `quickfix/log/GLOBAL.event.current.log` and your client's log |
| `Session not found` in that log | the CompIDs or BeginString do not match; often Sender and Target are swapped | see the table in [step 4](#4-connect-your-fix-client) |
| `logon_rejected`, `MsgSeqNum N does not match the expected 1` | your client continues an earlier session from its message store | clear the store, or reset on Logon with `ResetSeqNumFlag=Y` and MsgSeqNum 1 |
| The order is rejected with `no_matching_script` | quantity, side, type, symbol, price or TimeInForce differs from the scenario's `match`, or the script has already taken an order | the lines under `What happened:` name the field: see [step 6](#6-read-the-result). Correct the client or the scenario |
| The run waits long after a wrong order | by default the broker rejects the order and goes on waiting for the right one | set `"unmatched_orders": "end_run"` in the scenario |
| The order is rejected with `unsupported_price` | the price has more than two decimals that are not zero: `100.005` is refused; `100.0000` is the same as `100.00` | send prices with at most two significant decimals. FIX engines often have a setting or a parameter for the scale |
| FAIL, `client_expectation` | the broker did not receive the cancel or replace the scenario expects in time, received another one, or received it before the report it should react to | the lines under `Client expectations:` name the step, what was expected and what came; see [Test your client's cancel behaviour](#test-your-clients-cancel-behaviour) |
| Your client gets a session Reject (`35=3`) | the message fails the FIX 4.4 dictionary: a missing required field such as `TransactTime`, or an undefined value | the reason is in `Text` and in `quickfix/log/` |
| `Duplicate SessionID` in parallel Go tests | QuickFIX/Go keeps one registry of sessions per process | give each parallel test its own `Initiator` CompID |
| PASS, but your application's position is wrong | PASS does not cover your application | assert its status, quantity and average price in the test; compare AvgPx at six decimals ([how](scenarios.md#comparing-prices-and-averages)) |
| A test with QuickFIX/Go takes about a second | that engine connects on a one-second timer of its own | run tests in parallel |

All refusals of a Logon are listed in
[serve.md](serve.md#fix-session-sequence-numbers), with more symptoms in its
[troubleshooting section](serve.md#troubleshooting).

## Windows (PowerShell)

The same steps. Keep one PowerShell window open: the variables live in it.

### Get the program on Windows

**From an archive.** The ZIP is for x64 Windows. Windows PowerShell 5.1 or PowerShell 7
is enough; Visual Studio, a Visual C++ Redistributable, .NET, Go and Python are not
needed to run the program. It is not signed, so Windows SmartScreen may warn before it
runs. Check its sum first, as below, and leave your protection software on. It is tested
on Windows Server 2025; Windows 10 and 11 have not been tested yet. Paths can have any
letters from Windows 10 version 1903 on; keep them below about 260 characters.

In the directory with the ZIP from the version's page under
[Releases](https://github.com/MarvinParanoid/FaultHex/releases) and its `SHA256SUMS`:

```powershell
$Zip = 'faulthex-0.2.0-alpha.1-windows-x86_64.zip'
$Expected = (Select-String -LiteralPath SHA256SUMS -SimpleMatch "  $Zip").Line.Split(' ')[0]
(Get-FileHash -LiteralPath $Zip -Algorithm SHA256).Hash -eq $Expected
```

`True` means the archive is intact. On `False`, do not use the file.

```powershell
Expand-Archive -LiteralPath $Zip -DestinationPath .
$Kit = (Resolve-Path 'faulthex-0.2.0-alpha.1').Path
$env:FAULTHEX_BIN = Join-Path $Kit 'bin\faulthex.exe'
$Examples = Join-Path $Kit 'share\doc\faulthex\examples'
```

**Build from source.** You need Visual Studio 2022 17.14 or newer with the C++ x64
tools, and Git. Open the *x64 Native Tools Command Prompt*, start `powershell` in
it, and run, in the directory where the sources should go:

```powershell
git clone https://github.com/MarvinParanoid/FaultHex.git
Set-Location FaultHex
cmake --preset msvc-user-release
cmake --build --preset msvc-user-release
$env:FAULTHEX_BIN = Join-Path $PWD.Path 'build\msvc-user-release\src\faulthex.exe'
$Examples = Join-Path $PWD.Path 'examples'
```

### Run it on Windows

The results go to a new directory below `%LOCALAPPDATA%\FaultHex\runs`, so the
program's own directory can be read-only. Run the first two lines again before you
repeat a command: a result is never overwritten.

```powershell
$Runs = Join-Path $env:LOCALAPPDATA "FaultHex\runs\$(Get-Date -Format 'yyyyMMdd-HHmmss')"
New-Item -ItemType Directory -Force $Runs | Out-Null
& $env:FAULTHEX_BIN --version
& $env:FAULTHEX_BIN demo baseline --out (Join-Path $Runs 'baseline')
"exit=$LASTEXITCODE"
& $env:FAULTHEX_BIN demo duplicate --client buggy --out (Join-Path $Runs 'buggy')
"exit=$LASTEXITCODE"
```

Expected: PASS and `exit=0`, then FAIL and `exit=1`, which is
[the expected result](#2-first-run). The `&` runs the program whose path is in the
variable. `$LASTEXITCODE` belongs to the last program that ran, so read it at
once; a script that should pass it on ends with `exit $LASTEXITCODE`.

The scripted broker for [your own client](#4-connect-your-fix-client):

```powershell
$Config = Join-Path $Examples 'scenarios\serve-scenario.json'
$Scenario = Join-Path $Examples 'scenarios\new-partial-filled.json'
& $env:FAULTHEX_BIN scenario validate $Scenario --config $Config
& $env:FAULTHEX_BIN serve --config $Config --scenario $Scenario --out (Join-Path $Runs 'serve-001')
```

[Your client's cancel](#test-your-clients-cancel-behaviour), the same way:

```powershell
$Cancel = Join-Path $Examples 'scenarios\partial-then-client-cancel.json'
& $env:FAULTHEX_BIN serve --config $Config --scenario $Cancel --out (Join-Path $Runs 'cancel-001')
"exit=$LASTEXITCODE"
```

To start the broker from a script and go on, use `Start-Process`. It passes the
arguments on as one line, so each path needs its own quotation marks:

```powershell
$Arguments = 'serve --config "{0}" --scenario "{1}" --out "{2}"' -f $Config, $Scenario, (Join-Path $Runs 'serve-002')
$Broker = Start-Process -FilePath $env:FAULTHEX_BIN -ArgumentList $Arguments -NoNewWindow -PassThru
$null = $Broker.Handle   # without this, ExitCode stays empty in PowerShell 5.1
# ... run your client ...
$Broker.WaitForExit()
"exit=$($Broker.ExitCode)"
```

[The repeated fill](#reproduce-a-repeated-fill) needs Git and Go on Windows too, and is
tested on Linux only:

```powershell
$Revision = (& $env:FAULTHEX_BIN --version | Select-String '^  revision +(\S+)').Matches[0].Groups[1].Value
git clone https://github.com/MarvinParanoid/FaultHex.git
git -C FaultHex checkout $Revision
Set-Location FaultHex\examples\integration\go
go test -count=1 -run TestRepeatedFillIsBookedOnce -v .
$env:DOUBLE_COUNT = '1'
go test -count=1 -run TestRepeatedFillIsBookedOnce -v .
Remove-Item Env:DOUBLE_COUNT
```

### Stop a waiting broker

Press **Ctrl+C** in its window. (Ctrl+Break works too, but while a script runs it can
open PowerShell's debugger instead, with a prompt that begins with `[DBG]`; `q` leaves
it.) The run ends as an ERROR,
`Termination: interrupted`, writes its artifacts and exits with code 2. If an
initiator is logged on, the broker sends it a Logout first.

- **Ending the process by force is different.** `Stop-Process`, `taskkill /F`, *End task*
  in the Task Manager and a CI step that is killed give the program no chance to act:
  no Logout, and no complete `summary.json`. Do not read such a run as a result.
- Ctrl+C also reaches PowerShell, which stops a script, or the rest of a line
  with several commands. The exit code a wrapper script or a CI step reports
  can then be its own. `summary.json` in the run's directory has the verdict.
- **Closing the console window is not the same.** Windows gives the program a
  few seconds and then ends it: the artifacts may be incomplete, a Logout may
  not be sent, and the exit code may not be 2.
