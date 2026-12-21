# FaultHex v0.1.0-alpha.1

First public release of an engineering prototype. Not a product. Read the
limitations before you read anything else.

## What this is

A chaos engineering laboratory for FIX integrations. It breaks a FIX session
on purpose, in a precisely specified way, and asks whether the application on
the other side ends up with the right answer — with the evidence to support
whatever it concludes.

The question it exists for is the gap between the FIX session layer and the
application above it. A session engine recovers a lost message by its own
resend mechanism: does the application end up with the right position, or does
it double-count the recovered fill? A counterparty reports the same economic
execution twice as two distinct application messages: the session layer cannot
filter that, so does the application deduplicate on execution identity?

## What M0 actually does

- **A real loopback TCP relay** between two real QuickFIX engines. Frames are
  decoded length-first from `BodyLength(9)` — never by scanning for `10=` — and
  forwarded byte for byte, never re-serialised. Buffering is bounded in both
  directions.
- **A one-shot fault** matched on the decoded frame: direction, MsgType,
  ExecType, ExecID, CumQty, and whether PossDupFlag is set. It outlives a
  connection, which is what makes "suppress one transmission and let the engine
  recover" expressible.
- **Independent ledgers** for broker and client, as pure domain code with no
  FIX and no sockets. The client's position is built from `LastQty(32)` as
  executions arrive, never by copying the `CumQty(14)` the broker reported.
- **Three experiments**, run from the command line, each writing a full
  evidence bundle.
- **A result classification that refuses to guess**: PASS, FAIL and ERROR are
  distinct, and missing evidence never becomes a verdict.

## Commands

```bash
faulthex demo <scenario> --out DIR [--client healthy|buggy] [--timeout SECONDS]
faulthex --version    # build provenance, including every dependency pin
faulthex --help
```

| Scenario | What happens | Expected |
|---|---|---|
| `baseline` | an order is acknowledged and filled once; nothing is injected | PASS (exit 0) |
| `recovery` | the fill is suppressed on the wire; QuickFIX's own resend recovers it | PASS (exit 0) |
| `duplicate` | the same execution is reported twice, as two application messages | PASS (exit 0) |
| `duplicate --client buggy` | the same, against a client that omits business deduplication | **FAIL (exit 1)** |

Reproducible, from a clean checkout:

```bash
cmake --preset gcc && cmake --build --preset gcc && ctest --preset gcc

./build/gcc/src/faulthex demo baseline  --out runs/baseline   ; echo $?   # 0
./build/gcc/src/faulthex demo recovery  --out runs/recovery   ; echo $?   # 0
./build/gcc/src/faulthex demo duplicate --out runs/healthy    ; echo $?   # 0
./build/gcc/src/faulthex demo duplicate --client buggy --out runs/buggy ; echo $?   # 1

# A deadline too short to recover in is an ERROR, not a verdict:
./build/gcc/src/faulthex demo recovery --timeout 1 --out runs/deadline ; echo $?   # 2
```

## The defect it finds

**In its own synthetic client.** FaultHex ships two reference clients that
differ in exactly one thing: whether the application checks `ExecID` before
applying an execution. Nothing else — not the transport, not the engine, not
the ledger arithmetic.

```
healthy   applied=1  executed_qty=40  received_reports=2  unique_exec_ids=1   PASS  exit 0
buggy     applied=2  executed_qty=80  received_reports=2  unique_exec_ids=1   FAIL  exit 1
```

`received_reports=2` in both: the duplicate reached the application either way.
`unique_exec_ids=1`: there was only ever one economic execution. The healthy
client ends at 40 and the buggy one at 80, on byte-identical input. Every
evidence check is green in the failing run, so the FAIL is a proven invariant
violation rather than a timeout or a disconnection wearing its clothes.

**This is a defect in a client FaultHex wrote, as a negative control — proof
that the harness can detect an application-level mistake rather than only
observe a healthy run.** No claim whatsoever is made about any real trading
platform, vendor or counterparty. No third-party system has been tested.

## Evidence

Every run writes `events.jsonl` (every event in id order, with connection
ids), `wire.c2b.fix` and `wire.b2c.fix` (raw bytes, byte for byte as they
crossed), `manifest.json`, `summary.json`, and both engines' own FileStore and
FileLog.

The journal keeps the stages of a frame's life apart — observed, decided,
suppressed, enqueued, forwarded, write-failed with byte counts, abandoned,
closed — because conflating any two produces a confident claim nobody checked.
A completed local socket write is **not** evidence that the peer application
received anything; only the ledger is. Each `frame_observed` event carries the
offset and length of that frame in its raw stream file, so any claim can be
checked against the original bytes, and each check in `summary.json` cites the
event ids behind it.

The terminal line, `summary.json`'s `status` and the exit code are one verdict
rendered three times. A failure to write the artifact changes the verdict
rather than being noted beside it.

| Code | Verdict |
|---|---|
| 0 | PASS — all required evidence collected, every invariant holds |
| 1 | FAIL — all required evidence collected, a business invariant is violated |
| 2 | ERROR — the run could not establish what happened |
| 64 | USAGE — invalid command line or configuration |

## Limitations

**C8 — run this only in a trusted, isolated environment.** M0 is designed
around loopback traffic, but loopback-only operation is *not enforceable* at
this layer: QuickFIX/C++ binds its acceptor with `INADDR_ANY` and offers no
setting to restrict the bind address, so the broker acceptor's listening
socket is reachable from any interface for the duration of a run. FaultHex's
own relay listener does bind `127.0.0.1` explicitly. **No claim of network
isolation is made.** Resolving this is a prerequisite for any pilot.

**C25 / QF-01 — a run can crash at teardown.** QuickFIX/C++ v1.16.0's acceptor
shutdown contains a use-after-free: the acceptor thread deletes the socket
server while the stopping thread is still using it. Reproduced as a SIGSEGV
with a core backtrace, and corroborated by ThreadSanitizer, which reports 119
data races in the integration binary — every one with both conflicting
accesses inside QuickFIX, none touching FaultHex code. Observed once in six
whole-binary test runs under heavy load; never in sixty consecutive CLI runs.
It happens before any artifact is written, so a crashed run looks crashed
rather than producing a misleading verdict. No argument FaultHex can pass
avoids it, and the dependency is not patched. Details and an upstream plan:
`docs/upstream/QF-01-quickfix-thread-safety.md`.

**C23 — CI builds on the compiler floor, not the development toolchain.**
Development is on GCC 16.2.1 and Clang 23.1.7. GitHub's `ubuntu-24.04` image
carries neither, so CI builds with GCC 14 and Clang 19 — the floor CMake
enforces. CI proves the project builds and passes *on the floor*; the newer
toolchains are covered by local runs only. Warning gates are not relaxed for
CI.

This workflow ran for the first time when the repository was published, and it
earned its place immediately. It found three things:

- the stated Clang floor of 18 was wrong — libstdc++ switches `<expected>` off
  unless the compiler reports `__cpp_concepts` as `202002L`, which Clang did
  not do until 19;
- a dangling pointer in `Journal::finish()`, which GCC 14 diagnoses and GCC
  16, Clang and both sanitizer builds do not;
- the UndefinedBehaviorSanitizer gate had been narrower than its name. The
  `vptr` check is in the `undefined` group on Clang 19 and not on the Clang 23
  used for development, so it had never run. Naming it explicitly surfaced
  **QF-02** (below).

The first two are fixed in this release. The build now proves its toolchain by
compiling a program that uses `std::expected`, `std::format` and `std::print`
before it builds anything else, because a version number cannot see a compiler
paired with an older standard library. Details in `docs/M0-deviations.md`
under C23.

**QF-02 — QuickFIX accesses objects through types they do not have.** Two
sites, `Session.cpp:664` and `fix44/Message.h:70`, both on the path every FIX
session takes, both undefined behaviour, neither with a FaultHex frame above
it. They are excluded from the `vptr` check by
`tests/data/ubsan-ignorelist.txt` — that check only, that dependency only,
with the exclusion's scope verified in both directions: a deliberate violation
in third-party code is not reported, one in FaultHex's own code still is.
Nothing is hidden and nothing is fixed; the defects are upstream's, and like
QF-01 they block an external pilot. See
`docs/upstream/QF-02-quickfix-type-confusion.md`.

**C24 — known issues carried forward.** Ten findings from the M0.7 control
review were deliberately not fixed, each with a reason, a priority and a
closure criterion in `docs/M1-backlog.md`. The two marked as blocking a pilot
are an unbounded join in `Proxy::stop()` against an observer that never
returns, and an accounting hole when an observer calls `stop()` re-entrantly.

**Not present, and not in progress:**

- **No external system under test.** Both FIX engines are FaultHex's own
  fixtures. You cannot point this at another party's gateway.
- **No Windows support.** Linux x86_64 only.
- **Not production software.** No stability guarantee, no supported upgrade
  path, no security review.
- One session, one connection, three scenarios. No scenario language, no TLS,
  no multi-session topology, no GUI.
- FIX 4.4 only, against the stock dictionary, with validation always on.
- Synthetic data throughout. No production systems, no real accounts, no
  credentials.

## Status

**Technical prototype — milestone M0.** The purpose of this release is to put
the approach and the evidence model in front of people who work on FIX
integrations, and to be told where it is wrong. It is not ready to be pointed
at a system anyone depends on, and QF-01 must be resolved before any external
corporate pilot.

## Verification in this release

| Gate | Result |
|---|---|
| GCC 16.2.1 — build + CTest | 0 warnings · 144/144 |
| Clang 23.1.7 — build + CTest | 0 warnings · 144/144 |
| Clang ASan+UBSan (incl. `vptr`) — CTest | 144/144, no sanitizer reports; one exclusion, `vptr` only, QuickFIX only (QF-02) |
| Whole-binary runs (each binary as one process) | unit 75 cases / 20 589 assertions · integration 51 cases |
| ThreadSanitizer — unit binary | 75 cases / 20 589 assertions, **0 warnings** |
| ThreadSanitizer — integration binary | 50 cases pass; 119 races, all inside QuickFIX (QF-01) |
| Clean clone — configure, build, CTest | 0 warnings · 144/144 |

## Licence

Apache-2.0 for FaultHex's own code. Dependencies are fetched at configure time
at pinned commits, verified by SHA-256, and remain under their own licences —
see `NOTICE`, which includes the acknowledgment required by the QuickFIX
Software License.
