# FaultHex

**A chaos engineering laboratory for FIX integrations.** FaultHex breaks a FIX
session on purpose, in a precisely specified way, and then asks whether the
application on the other side got the right answer — with the evidence to
support whatever it concludes.

> **Status: M0 engineering spike.** Not a product, not a release, not a tool
> for pointing at someone else's system. Everything here is synthetic and
> loopback-bound. See [Limitations](#limitations) before you form expectations.

## Why

An order management system that is correct on a healthy network is not the
same thing as an OMS that is correct. The interesting failures in electronic
trading live in the gap between the FIX session layer and the application
above it:

- A message is lost in flight. The session engine recovers it by its own
  resend mechanism. Does the application end up with the right position, or
  does it double-count the recovered fill?
- The counterparty reports the same economic execution twice, as two distinct
  application messages with different sequence numbers. The session layer
  cannot filter that — it is not a retransmission, it is a second message. Does
  the application deduplicate on execution identity, or does it book the trade
  twice?

Testing that requires making the failure happen, not waiting for it, and it
requires being able to tell apart "the message never arrived" from "the message
arrived and the application mishandled it". That distinction is the whole
design.

FaultHex is a laboratory for those questions: a real TCP relay between two real
FIX engines, a fault that fires exactly once on a frame you describe, and a
journal that records what happened at each stage so a verdict can be audited
rather than believed.

## Architecture

```
  ┌────────────────┐        ┌───────────────────────┐        ┌────────────────┐
  │ client engine  │        │        relay          │        │ broker engine  │
  │   (QuickFIX    │◄──TCP──┤  frame decoder        ├──TCP──►│   (QuickFIX    │
  │   initiator)   │        │  one-shot fault       │        │   acceptor)    │
  │                │        │  byte-for-byte relay  │        │                │
  │  client ledger │        └───────────┬───────────┘        │ broker ledger  │
  └────────────────┘                    │                    └────────────────┘
                                        │ every stage
                                        ▼
                                  ┌───────────┐
                                  │  journal  │──► events.jsonl, wire.*.fix,
                                  └───────────┘    manifest.json, summary.json
```

Five pieces, deliberately separated:

**`wire`** — a streaming FIX 4.4 frame decoder and a bidirectional loopback TCP
relay. The decoder is length-driven: it reads `BodyLength(9)` and takes exactly
that many bytes, never scanning for `10=`, so a field whose value contains the
checksum pattern cannot split a frame. The relay forwards bytes it has decoded
*unchanged* — it never re-serialises — and bounds how much it will hold for a
peer that has stopped reading.

**`chaos`** — the fault. One predicate, matched against the decoded frame's
fields (direction, MsgType, ExecType, ExecID, CumQty, and whether PossDupFlag
is set), firing a bounded number of times. The fault outlives a connection, so
"suppress one transmission and let the engine recover" is expressible at all.

**`fixtures`** — two real QuickFIX engines with real FileStores, and the FIX
4.4 ⇄ domain mapping. No shortcuts: the client reaches the broker only through
two TCP connections and the relay between them.

**`model`** — the broker's and the client's ledgers, as pure domain code with
no FIX and no sockets. They are independent: the client's position is built
from `LastQty(32)` as executions arrive, never by copying the `CumQty(14)` the
broker reported. A client that copied `CumQty` would arrive at the right total
by accident, and the experiment would prove the opposite of what it claims.

**`trace` and `experiment`** — the journal, and the runner that composes
everything into a scenario and decides what the result means.

## Quick start

Requirements on Linux x86_64: CMake ≥ 3.25, Ninja, Git, and one of

- **GCC ≥ 14** — the floor is `<print>`, which libstdc++ gained in 14;
- **Clang ≥ 19** with a **libstdc++ from GCC ≥ 14**. Clang on Linux compiles
  against libstdc++, which switches `<expected>` off unless the compiler
  reports `__cpp_concepts` as `202002L` or higher — Clang said `201907L` until
  19. Installing a newer Clang alone is not enough if the GCC it picks up is
  older.

Configuration compiles a short program using `std::expected`, `std::format`
and `std::print` before it builds anything, so an unusable pairing stops there
with a diagnosis rather than failing later inside a header.

Network access at **configure time only**, to fetch pinned dependencies;
nothing is downloaded while tests run.

```bash
cmake --preset gcc
cmake --build --preset gcc
ctest --preset gcc

./build/gcc/src/faulthex demo baseline --out runs/baseline
```

Requirements on Windows x64: Visual Studio 2022 17.14 or newer (MSVC 19.44)
with the C++ x64 tools, its CMake and Ninja, and Git for Windows. Run the
commands from a Developer Command Prompt for x64, or after `vcvars64.bat`:

```bat
cmake --preset msvc
cmake --build --preset msvc
ctest --preset msvc

build\msvc\src\faulthex.exe demo baseline --out runs\baseline
```

Git is needed at configure time on both platforms. It applies the QuickFIX
patch stack (`cmake/patches/quickfix/README.md`).

The first configure of a build directory downloads about 22 MB and takes
roughly 40 seconds.

To connect **your own** synthetic FIX 4.4 initiator instead, run the broker
alone:

```bash
./build/gcc/src/faulthex serve --config examples/serve/new-then-fill.json --out runs/serve-001
```

It listens on `127.0.0.1:19876` as `SIM_BROKER` for `SIM_INITIATOR`. See
[Your own initiator](#your-own-initiator-faulthex-serve).

## The three experiments

```bash
faulthex demo <scenario> --out DIR [--client healthy|buggy] [--timeout SECONDS]
```

| Scenario | What happens | Expected |
|---|---|---|
| `baseline` | an order is acknowledged and filled once; nothing is injected | PASS |
| `recovery` | the fill is suppressed on the wire; QuickFIX's own resend recovers it | PASS |
| `duplicate` | the same execution is reported twice, as two application messages | PASS |
| `duplicate --client buggy` | the same, against a client that omits business deduplication | **FAIL** |

### baseline

The control. An order crosses, is acknowledged, is filled once, and both
ledgers agree. Nothing is injected — and it runs through the identical relay
and the identical fault engine, merely disarmed, so a later result cannot be
explained by a path that was never exercised.

```console
$ faulthex demo baseline --out runs/baseline ; echo "exit=$?"
faulthex 0.0.1 | scenario baseline | client healthy | timeout 60s
  [ok] evidence  experiment.completed                     completed
  [ok] evidence  wire.order_delivered                     NewOrderSingle frames forwarded c2b: 1
  [ok] evidence  wire.execution_delivered                 ExecutionReport(TRADE-001) frames forwarded b2c: 1
  [ok] evidence  application.report_received              trade reports delivered: 1
  [ok] evidence  transport.intact                         observed=5 forwarded=5 abandoned=0 write_failed=0 injected=0 closed=0 errors=0
  [ok] invariant broker.executes_once                     executions=1 executed_qty=40 exec_ids=1
  [ok] invariant client.counts_execution_once             applied=1 executed_qty=40 leaves_qty=60 received_reports=1 unique_exec_ids=1
  [ok] invariant ledgers.agree                            broker executed=40 leaves=60 | client executed=40 leaves=60
  [ok] invariant ledgers.order_identity_agrees            broker CLIENT-ORDER-001/BROKER-001 TEST qty 100 | client CLIENT-ORDER-001/BROKER-001 TEST qty 100
  [ok] invariant ledgers.order_status_agrees              broker PartiallyFilled | client PartiallyFilled
  [ok] invariant ledgers.execution_ids_agree              broker [TRADE-001] | client [TRADE-001]
  [ok] invariant client.reported_cum_qty_agrees           the broker's last claimed CumQty was 40; the client accumulated 40 from LastQty
  [ok] invariant client.accounting_is_self_consistent     applied=1 distinct execution ids=1
  [ok] evidence  protocol.nothing_was_rejected            rejections observed: 0
  [ok] evidence  evidence.complete                        37 events kept
  [ok] evidence  engines.reported_no_errors               broker errors=0 client errors=0
  [ok] evidence  journal.complete                         37 events recorded

PASS: baseline: every invariant held
artifacts: runs/baseline
exit=0
```

### recovery — a native FIX resend

The relay suppresses one `ExecutionReport` on its way to the client and closes
the connection. Nothing in FaultHex writes a `ResendRequest`, replays a report,
resets a sequence number or touches a FileStore. The client's engine reconnects,
notices the gap, asks for it, and the broker's engine replays the report from
its own store with `PossDupFlag(43)=Y` and `OrigSendingTime(122)` set. The
client applies it once.

What the relay actually saw, with `SOH` shown as `|`:

```
c2b  35=A|34=1|…                      logon
c2b  35=D|34=2|11=CLIENT-ORDER-001|…  the order
b2c  35=8|34=2|17=ACK-001|150=0|…     acknowledged
b2c  35=8|34=3|17=TRADE-001|150=F|14=40|32=40|31=10.00|151=60     SUPPRESSED
     ── connection closed: fault_injected ──
c2b  35=A|34=4|…                      reconnect
c2b  35=2|7=3|16=0|…                  ResendRequest, sent by the client's engine
b2c  35=8|34=3|43=Y|122=…|17=TRADE-001|150=F|14=40|32=40|…        the replay
```

The verdict is a chain, and each link is established against the one before
it — because "the two ledgers agree" is worth nothing on its own. Ledgers also
agree when the fault never fired, when the client reconnected for an unrelated
reason, and when the replay the relay decoded was never written to anyone.

```console
  [ok] evidence  fault.suppressed_the_original            fault_injected events for TRADE-001: 1
  [ok] evidence  fault.nothing_was_written                connection=1 seq=3 forwarded_b2c=4 partial_writes=0
  [ok] evidence  session.reconnected                      connection 1 closed: fault_injected; reconnected as 2
  [ok] evidence  recovery.resend_requested                ResendRequests: 1 (conn 2 [3,0]); gap at seq 3, connections opened after the loss: 2
  [ok] evidence  recovery.replay_is_well_formed           ExecutionReport(TRADE-001) frames observed b2c: 2; retransmission after the request on connection 2: seq 3
  [ok] evidence  recovery.replay_was_delivered            ExecutionReport(TRADE-001) frames forwarded b2c: 1; the retransmission was written downstream
  [ok] evidence  recovery.native_replay                   requested=2 sent=3 resent=1 replayed_seq=3 lost_seq=3
  [ok] evidence  transport.only_expected_disruption       observed=9 forwarded=8 suppressed=1 abandoned=0 write_failed=0 errors=0 closes=[fault_injected]
```

The fault took frame 3 on connection 1; connection 1 closed *after that*, and
the close says `fault_injected`; a *different* connection opened after that
close; the `ResendRequest` covering sequence 3 was seen on a connection that
opened after the loss, *after* it opened; the retransmission arrived on that
same connection *after* the request; and it was written downstream, not
merely decoded.

Only orderings the network already guarantees are asserted — a client cannot
ask for a gap on a connection that does not exist yet, and a broker cannot
answer a request it has not received. *Which* connection carries the recovery
is not one of them: an initiator may open a connection and drop it before
sending anything, so the connection that matters is found from where the
`ResendRequest` arrived rather than assumed to be the first reopen.

### duplicate — a business duplicate, which is a different thing

The broker sends the *same execution* a second time: same `ExecID`, same
`LastQty`, same price, but a fresh `MsgSeqNum` and no `PossDupFlag`.

```
b2c  35=8|34=3|17=TRADE-001|150=F|39=1|14=40|32=40|31=10.00|151=60
b2c  35=8|34=4|17=TRADE-001|150=F|39=1|14=40|32=40|31=10.00|151=60
```

This is not a retransmission and the session layer must not treat it as one:

| | session retransmission | business duplicate |
|---|---|---|
| `MsgSeqNum(34)` | the original's | a new one |
| `PossDupFlag(43)` | `Y` | absent |
| `OrigSendingTime(122)` | present | absent |
| produced by | the FIX engine, from its store | the application |
| may be filtered by the engine | yes | **no** |

So the second message reaches the client's application callback, and whether
the execution is counted once is a question about the application, not about
the session. That is what makes it the interesting test.

### healthy versus buggy

The two clients differ in exactly one thing: whether the application checks
`ExecID` before applying an execution. Nothing else — not the transport, not
the engine, not the ledger arithmetic.

```console
$ faulthex demo duplicate --out runs/healthy ; echo "exit=$?"
  [ok] invariant client.counts_execution_once             applied=1 executed_qty=40 leaves_qty=60 received_reports=2 unique_exec_ids=1
  [ok] invariant client.reported_cum_qty_agrees           the broker's last claimed CumQty was 40; the client accumulated 40 from LastQty
  [ok] invariant client.accounting_is_self_consistent     applied=1 distinct execution ids=1
PASS: duplicate: every invariant held
exit=0

$ faulthex demo duplicate --client buggy --out runs/buggy ; echo "exit=$?"
  [XX] invariant client.counts_execution_once             applied=2 executed_qty=80 leaves_qty=20 received_reports=2 unique_exec_ids=1
  [XX] invariant ledgers.agree                            broker executed=40 leaves=60 | client executed=80 leaves=20
  [XX] invariant client.reported_cum_qty_agrees           the broker's last claimed CumQty was 40; the client accumulated 80 from LastQty
  [XX] invariant client.accounting_is_self_consistent     applied=2 distinct execution ids=1
FAIL: duplicate: invariant client.counts_execution_once does not hold -- expected that the client application counted the execution exactly once; observed applied=2 executed_qty=80 leaves_qty=20 received_reports=2 unique_exec_ids=1
exit=1
```

`received_reports=2` in both: the duplicate reached the application either way.
`unique_exec_ids=1`: there was only ever one economic execution. The healthy
client ends at 40 and the buggy one at 80, on identical input.

`--client buggy` is the negative control, and it is accepted only for
`duplicate` — offering it elsewhere would be a switch that silently changes
nothing. Every evidence check is green in the failing run: the FAIL is a proven
invariant violation, not a timeout or a disconnection wearing its clothes.

## Your own initiator: `faulthex serve`

```bash
faulthex serve --config FILE --out DIR
```

`serve` is the broker of a demo without the rest of it: a FIX 4.4 acceptor on
`127.0.0.1` for an initiator you run yourself. It waits for your Logon, takes
one NewOrderSingle, answers with an ExecutionReport *New* and an
ExecutionReport *Filled* at the configured price, and waits for your Logout.

```
your initiator  --- Logon ------------------------>  serve
                --- NewOrderSingle (Buy 100) ----->
                <-- ExecutionReport New  (39=0) ---
                <-- ExecutionReport Filled (39=2) -   LastQty 100, CumQty 100,
                --- Logout ----------------------->   LeavesQty 0, AvgPx 100.00
```

| | `demo` | `serve` |
|-|--------|---------|
| Client side | FaultHex's own engine and ledger | your application |
| Relay and fault | yes | no |
| Order | fixed by the scenario | yours, checked against a profile |
| Verdict | about the client: PASS / FAIL / ERROR | about the simulator: PASS / FAIL / ERROR; the business verdict is **NOT EVALUATED** |

The last row is the important one. `serve` cannot see what your application
did with the reports, so a `serve` PASS says the simulator did its part
correctly, with evidence, and nothing about your application's position.

The configuration is a small, strict JSON file (`examples/serve/new-then-fill.json`):
CompIDs, port, accepted sides and order types, `max_qty`, the fill price, and
timeouts. Exit codes are the demo's: 0 PASS, 1 FAIL (the initiator violated
the profile or the protocol), 2 ERROR (no verdict), 64 (unusable command line,
configuration or output directory). `docs/serve.md` has the configuration
reference, the lifecycle, the evidence, the supported messages and
troubleshooting.

An order outside the profile is answered with an `ExecutionReport` *Rejected*
(or a `BusinessMessageReject` when it cannot be correlated) before the broker
logs out. A later order counts as a repeat only when its content agrees with
the first, not merely its `ClOrdID`. Every run records its lifecycle as
explicit state transitions.

Each run starts a new FIX session state with MsgSeqNum 1 on both sides. A
Logon that does not agree with it is refused before it is answered: a
Logout with the reason, no ResendRequest, and the run is an ERROR
(`logon_rejected`). An agreed reset (`ResetSeqNumFlag=Y` with MsgSeqNum 1) is
accepted, so an initiator that keeps its store between runs must reset on
Logon. Only the run's own first order can be executed: a first order marked
`PossDupFlag=Y` or `PossResend=Y`, or an order from a later FIX session, is
never executed. `summary.json` → `session.sequence` records the decision and
the numbers it was based on.

A second profile, `session-only` (`examples/serve/session-only.json`),
executes nothing: it establishes the session, holds it for a planned period
and closes it, which checks an initiator's session handling alone.

Limits: one order per run, Buy only, Market and Limit, whole shares, one
complete fill at a fixed price, no cancel or replace, loopback only,
synthetic data only.

## Reading a result

Three claims, in three renderings of one verdict — the terminal line, the
`status` field in `summary.json`, and the process exit code. They cannot
disagree; a failure to write the artifact changes the verdict rather than being
noted beside it.

| Code | Verdict | Meaning |
|---|---|---|
| 0 | PASS | every required piece of evidence was collected, and every invariant holds |
| 1 | FAIL | every required piece of evidence was collected, and a business invariant is violated |
| 2 | ERROR | the run could not establish what happened: I/O, a timeout, missing evidence |
| 64 | USAGE | the command line or configuration is wrong |

The distinction between 1 and 2 is load-bearing, and it is why checks carry a
kind:

- An **evidence** check asserts something the experiment must have observed for
  its verdict to mean anything — the order crossed the wire, the fault fired,
  the journal was written. A failed evidence check is an **ERROR**. The run did
  not happen as described, so neither pass nor fail can be claimed about it.
- An **invariant** check asserts a business property — the broker executed once,
  the client counted it once, the two ledgers agree. A failed invariant is a
  **FAIL**: the run did happen as described, and the application got the answer
  wrong.

A run that could not establish what happened is never reported as a pass, and
never as a business failure either. Missing evidence never becomes a verdict.

## The evidence model

Every run writes, into `--out`:

```
events.jsonl   every evidence event, in id order, with connection ids
wire.c2b.fix   raw bytes, client → broker, byte for byte as they crossed
wire.b2c.fix   raw bytes, broker → client
manifest.json  what was run, against which pinned dependencies
summary.json   the verdict, and every check behind it with the events it cites
quickfix/      both engines' own FileStore and FileLog
```

The journal keeps the stages of a frame's life apart, because conflating any
two of them produces a confident claim nobody checked:

| Event | What it means, and what it does not |
|---|---|
| `frame_observed` | the relay decoded a complete frame. Not that it will be delivered. |
| `fault_decision` | the predicate was evaluated. Not that anything was suppressed. |
| `fault_injected` | the frame was dropped and not one byte was written downstream. |
| `frame_enqueued` | queued for writing. Not written. |
| `frame_forwarded` | the local write completed. **Not** that the peer application received anything. |
| `frame_write_failed` | with how many of how many bytes actually went out. A partial write is neither delivery nor suppression. |
| `frame_abandoned` | queued, then discarded on close. |
| `connection_close` | with the reason it ended — the first reason, not the last thing to happen. |

Application-level facts — a report reaching the client's callback, an execution
being applied to a ledger — are separate events again. A completed socket write
is not evidence that an application received anything; only the ledger is.

Every `frame_observed` event carries the offset and length of that frame in its
raw stream file, so any claim can be checked against the original bytes:

```bash
python3 - <<'PY'
import json
e = [json.loads(l) for l in open("runs/buggy/events.jsonl")]
raw = {"c2b": open("runs/buggy/wire.c2b.fix","rb").read(),
       "b2c": open("runs/buggy/wire.b2c.fix","rb").read()}
for ev in e:
    if ev["type"] == "frame_observed":
        w = ev["context"]["wire"]
        print(ev["event_id"], raw[w["stream"]][w["offset"]:w["offset"]+w["length"]])
PY
```

Each check in `summary.json` cites the event ids behind it. A claim with no
citation is a claim nobody can check.

## Limitations

This is an engineering spike. The following are known and deliberate, not
oversights:

**Run it only in a trusted, isolated environment.** Both listeners of a run,
the broker acceptor and the relay, bind `127.0.0.1` only, and no other socket
can bind the same address and port while they listen. Integration tests check
both. The broker's bind address comes from a patch to QuickFIX
(`cmake/patches/quickfix`, patch 0002), because QuickFIX v1.16.0 itself only
binds `INADDR_ANY` (`docs/M0-deviations.md`, C8, closed in M0.9). That is the
extent of the isolation claim: nothing here has had a security review.

- **No external system under test in `demo`.** Both FIX engines are
  FaultHex's own fixtures. `serve` accepts a synthetic initiator of your own
  on the loopback address, and does not evaluate it. You cannot point either
  at another party's gateway, and nothing here constitutes a finding about
  any third-party trading platform.
- **Not production software.** No stability guarantee, no supported upgrade
  path, no security review.
- **Linux and Windows x86_64 only.** Windows builds with MSVC, see
  `docs/adr/0003-windows-native-port.md`. Four journal tests need a POSIX FIFO
  and are skipped on Windows, with the reason in the test output.
- **One session, one connection, three scenarios and one serve profile.** No
  scenario language, no TLS, no multi-session topology, no GUI.
- **FIX 4.4 only**, against the stock dictionary, with validation always on.
- **Synthetic data throughout.** No production systems, no real accounts, no
  credentials.
- **QuickFIX still races internally.** The use-after-free in QuickFIX's
  acceptor shutdown that could crash a run at teardown is patched (patch 0001,
  upstream PR #740). The data races ThreadSanitizer reports inside QuickFIX
  (`Mutex`, `SessionState`) are not, so TSan is still not a gate for the
  integration binary. (`docs/M0-deviations.md`, C25.)

`docs/M0-deviations.md` is the full record: every departure from the
specification this was built against, and every review finding that was
accepted rather than fixed, with the reason. `docs/M1-backlog.md` carries
those findings forward with priorities and closure criteria, and
`docs/upstream/QF-01-quickfix-thread-safety.md` is the upstream defect.

## Building and testing in detail

Presets: `gcc`, `gcc-debug`, `clang`, `clang-asan-ubsan` on Linux; `msvc`,
`msvc-debug`, `msvc-asan` on Windows. `msvc-asan` instruments QuickFIX as well
as FaultHex. Its test preset puts the ASan runtime DLL from the compiler
directory on `PATH`. To run its test binaries by hand, do the same.

```bash
cmake --preset clang-asan-ubsan
cmake --build --preset clang-asan-ubsan
ctest --preset clang-asan-ubsan
```

### Running each test binary whole

`ctest` runs every case in its own process, which hides anything that leaks
between cases — shared state, a thread left running, a gauge read before the io
thread has ordered it. One genuinely flaky relay test failed 22 runs out of 25
this way while passing under CTest every time. So a second gate runs each binary
as a single process:

```bash
./build/gcc/tests/unit/faulthex_unit_tests
./build/gcc/tests/integration/faulthex_integration_tests
```

Both gates are required, under every preset. Catch2 randomises case order per
run, so repeating the whole-binary run is worthwhile.

When filtering by name, note that Catch2 splits its command-line filter on
commas, so a test whose name contains one needs the parts quoted separately or
a wildcard — a filter that silently matches nothing otherwise looks like a pass.

### Portable test code

Two rules that every supported compiler does not enforce alike, and that
have broken CI before:

- **Compare a `nlohmann::json` with a string as `json`.** Write
  `value == json(text)` or compare with `std::string`. `value == text` with a
  `std::string_view` is ambiguous under MSVC (C2666) while GCC and Clang
  accept it.
- **No range-`for` over a member of a temporary.** `for (auto &e :
  read_json(path).at("lifecycle"))` relies on C++23's lifetime extension of
  temporaries in the range initializer (P2718). GCC implements it from 15 and
  Clang from 19, but the GCC 14 used in CI does not, and the loop then reads a
  destroyed object. Bind the document to a named variable first.

### Dependencies

All four are pinned twice over: the download URL names an immutable commit SHA,
and the archive is verified against a recorded SHA-256. Nothing floats.

| Component | Version | Commit |
|---|---|---|
| QuickFIX/C++ | v1.16.0 | `2ce8a60667d95a55cdc57a210f165e19cb757126` |
| Asio (standalone) | 1.39.0 | `190a8d8daf1cc62909b4e0c72ff491ba264ca98e` |
| Catch2 | v3.16.1 | `08092139210881f01a34e60c5f2fd6afa0ea4024` |
| nlohmann/json | v3.12.0 | `55f93686c01528224f448c19128836e7df245f72` |

`faulthex --version` reports every pin and the QuickFIX patch stack. Each
run's `manifest.json` reports every pin. To change one, update both the commit and the hash in
`cmake/FaultHexDependencies.cmake`:

```bash
curl -sSL "https://codeload.github.com/<owner>/<repo>/tar.gz/<full-commit-sha>" | sha256sum
```

To reuse an already-populated dependency tree instead of re-downloading per
build directory:

```bash
cmake --preset clang \
  -DFETCHCONTENT_SOURCE_DIR_QUICKFIX=$PWD/build/gcc/_deps/quickfix-src \
  -DFETCHCONTENT_SOURCE_DIR_ASIO=$PWD/build/gcc/_deps/asio-src
```

These overrides are machine-local, are never committed, and the release gate
builds from a clean checkout without them. A QuickFIX override has to point at
a tree that already carries the patch stack. Configure checks that and stops
otherwise.

### Installing

```bash
cmake --install build/gcc --component faulthex --prefix <dir>
```

This installs `bin/faulthex` (`faulthex.exe` on Windows),
`share/faulthex/FIX44.xml`, and `share/doc/faulthex` with the licences, the
notice, the QuickFIX patches, `serve.md` and the serve example configurations
(`share/doc/faulthex/examples/serve/new-then-fill.json` and `session-only.json`). The installed binary uses the dictionary
beside it. Pass `--component faulthex`: without it CMake also installs what
QuickFIX's own build declares (headers, a static library). On Windows the
binary links the C runtime statically and imports only system DLLs.

## Repository layout

```
cmake/          pinned dependency manifest, strict flags, test helpers,
                and the QuickFIX patch stack (cmake/patches/quickfix)
docs/           ADRs, the deviation record, and the observed FIX exchange
include/        public headers for FaultHex's own targets
src/wire/       streaming FIX 4.4 frame decoder and the loopback TCP relay
src/chaos/      the one-shot fault predicate
src/model/      broker and client ledgers — pure domain, no FIX, no sockets
src/fixtures/   the QuickFIX acceptor and initiator, and FIX44 ⇄ domain mapping
src/trace/      the run journal and the relay-to-journal adapter
src/experiment/ the scenario runner and the pass/fail/error classification
src/serve/      `faulthex serve`: configuration, the two profiles, the lifecycle,
                order comparison, the run
src/cli/        the command line
examples/       serve configurations to start from
tools/stability the serve stability matrix and its runner (development only)
tests/          unit tests, plus integration tests over real loopback TCP
```

## Documentation

- `docs/M0-deviations.md` — every departure from the specification this was
  built against, with justification, and every review finding accepted rather
  than fixed. The specification itself is owner-maintained, lives outside this
  repository, and is not a project artifact.
- `docs/serve.md` — `faulthex serve`: configuration, lifecycle, exit codes,
  evidence, supported messages, troubleshooting
- `docs/order-model.md` — order states, quantity invariants, `Filled` as a
  terminal state, `AvgPx` and its rounding
- `docs/protocol-notes.md` — the FIX 4.4 exchange actually observed, including
  the native retransmission, and why a session replay and a duplicate
  application report are not the same thing
- `docs/adr/0001-m0-dependencies.md` — toolchain and dependency decisions
- `docs/adr/0002-project-name.md` — the rename from the working title
- `docs/adr/0003-windows-native-port.md`: the Windows build and the patched
  QuickFIX
- `docs/adr/0004-serve-broker-only.md` — why `serve` runs the broker alone,
  and why it does not judge the external application
- `docs/adr/0005-serve-session-correctness.md` — order identity by content,
  the explicit lifecycle, the answer to a refused order, `session-only`, and
  how wire text reaches the artifacts
- `docs/adr/0006-serve-sequence-policy.md` — the strict sequence policy at
  Logon, persistent initiators, and why only the run's own first order can
  be executed
- `docs/M1-backlog.md` — what the M0.7 review found and did not fix, with
  priorities and the condition under which each can be called closed
- `docs/upstream/QF-01-quickfix-thread-safety.md` — the QuickFIX races, the
  one that crashed a run, and what fixing it upstream would take

## Licence

FaultHex's own code is licensed under the Apache License 2.0; see `LICENSE`.
Third-party components are fetched at build time and remain under their own
licences; see `NOTICE` for attributions, including the acknowledgment required
by the QuickFIX Software License.
