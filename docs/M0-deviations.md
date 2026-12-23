# M0 deviations from `FIXLab-M0.md`

The project was named FIXLab when this specification was written; it is now
FaultHex (ADR 0002). The specification keeps its original filename.

`FIXLab-M0.md` is the original specification. It is owner-maintained, kept
**unchanged**, and deliberately not tracked in this repository -- it is an input
to the work, not an artifact of it. This file is the authoritative record of
where the implementation departs from it, and why.
Each entry is owner-approved. Entries marked *pending* are agreed in principle
but not yet implemented, because the milestone that implements them has not run.

Legend: **S** = simplification (removes planned work), **C** = correction
(spec assumption was wrong), **L** = accepted limitation.

| ID | Kind | Spec ref | Deviation | Status |
|---|---|---|---|---|
| C1 | S | §5.2 | ~~No ephemeral-port retry loop for the broker acceptor~~ **withdrawn**: the retry loop the spec prescribed is required after all | **withdrawn (M0.4)** |
| C2 | S | §3 | No C++17 adapter boundary; FaultHex is C++23 throughout | **done (M0.1)** |
| C3 | C | §3 | `find_package(QuickFIX)` is impossible; pinned FetchContent only | **done (M0.1)** |
| C4 | S | §3 | Standalone Asio 1.39.0 instead of Boost.Asio | **done (M0.1)** |
| C5 | C | §5.1.6 | Framing is length-driven; DATA-field rejection belongs to the metadata scanner | **done (M0.2)** |
| C6 | C | §6 | `SendNextExpectedMsgSeqNum` must stay `N` | **done (M0.6)** |
| C7 | C | §6 | Broker `toApp` must never throw `DoNotSend` | **done (M0.5)** |
| C8 | L | §1.1, §2 | QuickFIX acceptor binds `INADDR_ANY`; loopback-only is not enforceable | **closed (M0.9)** |
| C9 | S | §6 | `FIX::MessageCracker` is not used; manual `MsgType` dispatch instead | **done (M0.4)** |
| C10 | C | §8 | Deadlines scale under sanitizers via `FAULTHEX_TIMEOUT_SCALE` | **done (M0.4)** |
| C11 | C | §9, §10 | Assertions are classified `evidence` or `invariant` | **done (M0.6)** |
| C12 | C | §10 | Added anti-vacuity assertion: no `35=3` / `35=j` observed | **done (M0.6)** |
| C13 | — | §0, §4 | Repository created at M0.1; licence is Apache-2.0 | **done (M0.1)** |

Two further deviations were discovered while executing M0.1 and are recorded as
C14 and C15.

| ID | Kind | Spec ref | Deviation | Status |
|---|---|---|---|---|
| C14 | C | §3 | Dependencies fetched as archives pinned by commit SHA **and** SHA-256, not git clones | **done (M0.1)** |
| C15 | C | §10 | `-Wnull-dereference` excluded from the strict warning set | **done (M0.1)** |
| C16 | C | §5.2 | EOF from either side ends the pair after flushing; no half-open relaying | **done (M0.3)** |
| C17 | C | §5.2 | A second connection supersedes the active pair instead of being refused | **done (M0.3)** |
| C18 | C | §5.1 | Frames decoded before a decode error in the same read are still forwarded | **done (M0.3)** |
| C19 | C | §5.2 | The flush that precedes a close is bounded by a deadline | **done (M0.3R)** |
| C20 | C | §5.2 | A throwing observer or predicate is a diagnosable close, and a throwing predicate fails closed | **done (M0.3R)** |
| C21 | S | §8 | A frame whose write fails part-way is accounted for as neither delivered nor suppressed | **closed (M0.6)** |
| C22 | C | §10 | A GCC 16 false positive is worked around in one test rather than silenced project-wide | **done (M0.6)** |
| C23 | L | §10 | CI builds on GCC 14 / Clang 19, not the GCC 16 / Clang 23 the project is developed against | **accepted (M0.7)** |
| C26 | L | §6, §9 | The fixture models partial fills only; a fill that would close the order is refused by both ledgers | **lifted (P1.1)**: `Filled` is modelled and terminal; a new execution on a filled order is `order_closed`; B-12 closed |
| C28 | C | §3 | Native Windows build with MSVC, against QuickFIX with a verified patch stack | **done (M0.9)** |

---

## C1 — Withdrawn: the ephemeral-port retry loop is needed after all

§5.2 assumed QuickFIX has no reliable port-0 API and prescribed an
OS-selected port with bounded retry on bind collision. **This deviation
proposed skipping that, and it was wrong.** The spec's original prescription
stands and is what M0.4 implements.

What was measured at M0.1 was true but did not establish what it was taken to
establish. `SocketAcceptor::onInitialize()` does record
`m_sessionToPort[sessionID] = socket_hostport(acceptSocket)` — the result of
`getsockname()`, not the configured value — and `sessionToPort()` does expose
it, so with `SocketAcceptPort=0` the real bound port can be read back. Three
runs reported 33227, 44705 and 44755. All of that is still accurate.

It is not sufficient. Inbound connections are routed to a session by a
*different* map, and that one is keyed on the **configured** port:

```cpp
// SocketServer::add -- the port as configured, i.e. 0
SocketInfo info(socket, port, noDelay, sendBufSize, rcvBufSize);
m_socketToInfo[socket] = info;

// SocketAcceptor::onConnect -- looks the session up by that same value
uint16_t port = server.socketToPort(a);
Sessions sessions = m_portToSessions[port];
```

while `onInitialize` registered the session under `m_portToSessions[<bound
port>]`. With port 0 configured the two never meet. Measured end to end: the
acceptor listens, the client connects, and every logon is refused with

```
Accepted connection from 127.0.0.1 on port 0
Session not found for incoming message: 8=FIX.4.4|9=66|35=A|34=1|49=CLIENT|...
```

The client then reconnects once a second for as long as it is allowed to.

The lesson is the specific one, not a general caution: reading a port back
proved the socket was bound, and was taken to prove the session was
reachable. Those are different claims, and only the second one mattered.

Implemented instead, as §5.2 originally asked:

1. Ask the OS for a loopback port, read it, close the probe socket.
2. Configure the acceptor with that explicit port and start it.
3. On failure, retry from step 1, bounded (8 attempts) — the probe is closed
   before the acceptor binds, so the port genuinely can be taken in between.
   The release of a probed port is not treated as a guarantee.
4. Verify the acceptor's own `sessionToPort()` agrees with the port the client
   will be told to use; a mismatch fails the start rather than becoming a
   logon timeout with no explanation.
5. Proxy binds `127.0.0.1:0` — Asio reports its bound port correctly and the
   relay has no session registry — read port **P**; upstream is **B**.
6. Client settings are generated with `SocketConnectPort=P`.

Incidental finding, not a defect in practice: `SocketAcceptor.cpp:74` casts the
configured port through `(short)`, making ephemeral-range ports negative. The
value round-trips correctly because every consumer converts via `uint16_t` and
`htons`. It is nonetheless another reason to read the port from
`sessionToPort()` rather than trust the configuration.

## C5 — Framing is length-driven

§5.1.6 conflates frame delimitation with support for `DATA` fields. Frame
boundaries derive **only** from `BodyLength(9)`:

```
8=FIX.4.4<SOH> 9=<n><SOH>  +  exactly n body bytes  +  "10=ddd<SOH>" (7 bytes)
```

This is immune to embedded SOH and to `10=` appearing inside a payload. The
restriction to plain tag-value belongs to the **metadata scanner**, which walks
the body extracting 35/34/17/150/14/43 and must refuse the 16 `LENGTH` tags of
the FIX 4.4 dictionary (90, 93, 95, 212, 348, 350, 352, 354, 356, 358, 360, 362,
364, 445, 618, 621) with an explicit `unsupported_data_field` error.

External behaviour is unchanged from the spec — unsupported input still closes
the connection diagnosably — but a whole class of mis-framing bugs becomes
impossible rather than merely detectable.

Two validations the spec does not state explicitly are required:
the three bytes following the body **must** be `10=` (this is the real check that
`BodyLength` was honest), and tag 9's value must be unsigned decimal digits with
no sign, padding or excess leading zeros.

Implemented in M0.2. One streaming nuance surfaced while testing it and is
worth recording, because the obvious test for it asserts the wrong thing: when
`BodyLength` is **larger** than the real body, the framer must return
"need more data" rather than an error, because it does not yet hold the bytes at
the position it would have to inspect. Rejecting earlier would be a false
positive on a stream that is merely incomplete. A `BodyLength` that is too
*small* is rejected immediately, since the evidence is already in hand. Both
directions are covered by tests.

The implementation also enforces that MsgType(35) is the first body field, which
FIX 4.4 requires and QuickFIX always emits. This was verified against real
engine output rather than assumed.

## C6 — `SendNextExpectedMsgSeqNum` must stay `N`

Not mentioned in §6, but a single-flag kill switch for the primary experiment.
`Session.cpp:254`:

```cpp
if (isTargetTooHigh(msgSeqNum) && !resetSeqNumFlag) {
  if (m_sendNextExpectedMsgSeqNum) {
    m_state.queue(msgSeqNum, logon);
    m_state.resendRange(...);   // no ResendRequest is emitted
  } else {
    doTargetTooHigh(logon);     // ResendRequest originates here
  }
}
```

With the flag set, the gap is negotiated through Logon tag 789 and scenario B
would complete without ever producing a ResendRequest — a silently green run
that proves nothing. The default is `N`; M0 fixes it explicitly and asserts it.

## C7 — Broker `toApp` must never throw `DoNotSend`

§7.B.4 requires that a gap fill over the target sequence fails the scenario but
does not name the mechanism. `Session.cpp:645`:

```cpp
bool Session::resend(Message &message) {
  insertOrigSendingTime(header, sendingTime);   // 122 := original 52
  header.setField(PossDupFlag(true));           // 43=Y
  insertSendingTime(header);                    // fresh 52
  try { m_application.toApp(message, m_sessionID); return true; }
  catch (DoNotSend &) { return false; }         // becomes SequenceReset GapFill
}
```

`43=Y`, `122`, and the preserved `34` are native QuickFIX behaviour, exactly as
§7.B.4 expects. The only way to break it is an exception from our own `toApp`.

Related confirmations from the same source: `generateResendRequest` sets
`EndSeqNo=0` for FIX ≥ 4.2 (matching §7.B.4's open-ended expectation), and
`nextResendRequest` replays application messages verbatim while collapsing admin
messages into gap fills.

## C8 — Acceptor binds `INADDR_ANY` (accepted limitation)

§1.1 and §2 describe M0 as loopback-only. `socket_createAcceptor` in QuickFIX
hard-codes `INADDR_ANY`, and QuickFIX/C++ exposes no bind-address setting for
`SocketAcceptor` (only `SocketConnectHost`, which is initiator-side).

FaultHex's own proxy listener binds `127.0.0.1` explicitly. The **broker acceptor
does not and cannot**, so while every connection FaultHex initiates is loopback,
the acceptor's listening socket is reachable from any interface for the lifetime
of a run.

Owner decision: accepted for M0, must be resolved before any corporate pilot.
README states this plainly and makes no claim of network isolation. FaultHex must
not be run outside a trusted or isolated environment.

**Closed in M0.9.** QuickFIX is built with patch 0002 (`cmake/patches/quickfix`),
which adds the session setting `SocketAcceptAddress`, and the broker settings set it
to `127.0.0.1`. Integration tests (`tests/integration/test_listeners.cpp`) check
that the broker is reachable on loopback and refused on every non-loopback IPv4
address of the host. They also check that no second socket can take the
broker's or the relay's port, and that a stopped broker gives its port back. The
trusted-environment requirement stays: this is a bind address, not a security
review.

## C10 — Timeout scaling under sanitizers

§8's fixed 5 s / 15 s / 30 s budgets do not survive ASan+UBSan, where the run
slows by a large factor while `ReconnectInterval=1` and QuickFIX's ~1 s poll
granularity stay fixed. Fixed budgets there generate flaky reds, and flaky reds
create pressure to weaken the oracle — the exact failure mode §10 guards against.

`FAULTHEX_TIMEOUT_SCALE` multiplies every deadline and every CTest timeout;
default 1, set to 4 in the `clang-asan-ubsan` preset. M0.1 defines the preset
variable; it acquires meaning when the first timed experiment lands in M0.4.

## C14 — Archive pins instead of git clones

See ADR 0001 §4 for the measurements. Both the commit SHA (in the URL) and a
SHA-256 of the archive are pinned, satisfying §3's requirement that nothing
float. A clean configure drops from 447 s to 41 s.

## C15 — `-Wnull-dereference` excluded

See ADR 0001 §7. GCC raises it from the middle end after inlining, so `-isystem`
does not suppress it; at `-O2` it fires inside Asio's `scheduler.ipp` and at
`-O0` it does not fire at all. Kept out of the strict set rather than silently
disabled at the call site.


## C16 — EOF ends the pair, after flushing

§5.2 asks for half-close to be handled but does not say what "handled" means.
The implementation ends the pair on EOF from either side, after writing out
everything already decoded, and via `shutdown()` so the surviving peer sees a
clean FIN rather than a reset.

The reason is that TCP cannot distinguish `shutdown(SHUT_WR)` from a full
`close()`: both deliver EOF to the reader, and the difference only shows up when
a later write fails. Keeping the pair half-open therefore means waiting for a
second EOF that a fully closed peer can never send. An early draft did exactly
that and two lifecycle tests hung until their ten-second deadline — in an
experiment that would have surfaced as a timeout, i.e. an ERROR with no
diagnosis, which is precisely the outcome §9 says must be distinguishable from
a real result.

A FIX session is bidirectional in any case: once either peer stops sending, the
session connection is over and the relay has nothing useful left to do for it.
Nothing already decoded is lost; a test writes a frame and closes back-to-back
and asserts the frame still arrives, and another queues fifty frames before the
close and asserts all fifty do.

## C17 — A second connection supersedes the active pair

§5.2 says only one active pair is permitted in M0 but does not say what to do
with a second connection. Refusing it would be the literal reading, and it is
the wrong behaviour here: during the M0.5 reconnect the initiator may well
connect before the relay has finished tearing down the previous pair, and a
refusal would stall the recovery the experiment exists to demonstrate.

The new connection is accepted, the previous pair is closed with
`CloseReason::replaced`, and the replacement is reported. The event makes an
unexpected overlap visible instead of silent, which a refusal would not.

Scope. This is a policy for M0's controlled topology, where the only client is
the reference client the harness starts. It is **not** an admission policy. In
M1's external SUT mode the relay faces a connection it does not control, and
unconditional supersession would let any arriving connection displace a running
experiment. A separate admission and replacement policy is required before that
mode exists -- which peer may replace an active pair, and what happens to a
connection that may not. Not implemented in M0, and nothing here should be read
as a decision about it.

## C18 — Valid frames preceding a decode error are still forwarded

§5.1 requires a diagnosable close on malformed input but does not say what
happens to frames that were decoded from the *same* read before the bad bytes.

They are forwarded, and the pair then closes reporting the decode failure.
Those frames are complete, checksum-verified and already committed; discarding
them retroactively would make the relay misreport what crossed it, and the
wire trace would then disagree with what the peer actually received. Fault
injection is different and deliberately so: the suppressed frame is never
enqueued in the first place, so flushing cannot leak it.

"Forwarded" here means one thing only, and the distinction matters for reading
any M0.3 result: **decoded is not enqueued, and enqueued is not forwarded.**
`on_frame_forwarded` and `frames_forwarded` are emitted from a completed
`async_write` and from nowhere else. A frame that was decoded, accepted and
queued but never written -- because the pair closed first, or because the flush
deadline of C19 expired -- is counted as observed and never as forwarded. And a
completed write is still only a completed *local* write: it is not evidence that
the peer application received, parsed or acted on the message.

## C19 — The flush before a close is bounded

§5.2 requires queued data to be flushed before a close but sets no bound on
the flush. Without one there is none: a peer that stops reading holds the pair
open for as long as it likes. A probe queued 3 MB toward such a peer, sent EOF
from the other side, and the pair was still open ten seconds later. Teardown
was bounded only by someone calling `Proxy::stop()`, which in an experiment
reads as a hang with no diagnosis.

`ProxyConfig::flush_timeout` (default 5 s) bounds it. On expiry the remaining
bytes are abandoned and the pair closes, keeping its original `CloseReason` --
the EOF, fault or decode error is still *why* it ended -- with the truncation
recorded in the close detail and in a matching `on_error`:

```
peer_eof: b2c reached EOF (flush truncated, 2160423 bytes undelivered)
```

Undelivered frames are not reported as forwarded; see C18.

`stop()` during a stalled flush does not wait for the deadline. It closes at
once, which is the whole point of having both mechanisms.

## C20 — A throwing callback is a diagnosable close

§5.3 does not say what happens when an observer or predicate callback throws.
Measured, before this was handled: the exception unwound out of
`io_context::run()`, the io thread died, the listener and both sockets stayed
open, `running()` went false, and the next `stop()` sat out its full 5 s
acknowledgement deadline before giving up. No result, only a hang.

The contract is now explicit. Callbacks run on the single io thread, must not
block, and must not call `Proxy::stop()`. A callback that throws does not
corrupt the relay: the pair closes with `CloseReason::callback_error` carrying
what was thrown, an `on_error` reports it, and the io loop survives so the
listener keeps working. `on_connection_close` and `on_error` are terminal --
a throw from one is swallowed, since there is nothing left to report it to.

A throwing **predicate fails closed**: it has decided nothing, so the frame is
not forwarded, and neither `on_fault_decision` nor `on_fault_injected` is
emitted for it. Forwarding it would record a delivery no fault engine
sanctioned, which is the false-positive PASS §9 forbids.

Calling `stop()` from inside a callback remains unsupported and is reported
separately: the io thread cannot join itself. The listener and connections are
closed inline and the join is left to a call from another thread.

## C21 — A partially written frame has no honest label yet

Raised by the M0.5 review. The relay's evidence model has three outcomes for
a frame: observed, forwarded, suppressed. A write that fails part-way is none
of them.

What happens today is sound as far as it goes. `on_frame_forwarded` is
emitted only from a completed `async_write`, so a frame whose write failed is
never claimed as delivered, and the pair closes with `io_error`. Since M0.5
the close detail says how far the write got:

```
io_error: write b2c: Broken pipe after 96 of 221 bytes
```

That is enough to stop a wrong conclusion, and not enough to support a right
one. "Not forwarded" is the same signal the suppressed frame produces, and
the two are not the same thing at all: the suppressed frame was never
enqueued and not one byte of it was written, while a truncated frame put
real bytes on the peer's socket. A reader of the counters alone cannot tell
them apart.

This does not affect the M0.5 result. The fault path never enqueues the
target frame, so its suppression does not depend on any write outcome, and
that is asserted directly: at the instant `on_fault_injected` fires the
sink queue is empty and the forwarded count has not moved.

**Closed in M0.6.** A frame now carries an explicit outcome instead of being
described by the absence of an event. The observer reports each stage
separately:

```
on_frame_observed      a complete valid frame arrived
on_fault_decision      the predicate judged it
on_fault_injected      it was suppressed; it was never enqueued
on_frame_enqueued      it was committed to the peer's write queue
on_frame_forwarded     its write to the peer socket completed
on_frame_write_failed  its write failed, after N of M bytes, with a reason
on_frame_abandoned     it was dropped from the queue, never written
on_connection_close    the pair ended
```

Every frame that reaches the queue ends in exactly one of forwarded,
write_failed or abandoned, and a test asserts that count identity directly.
A suppressed frame produces none of the four, because it never entered the
queue -- which is now a positive statement rather than an inference.

Making that true required one structural change: the frame `async_write`
owns is held apart from the queue behind it. A close used to clear the whole
queue including the frame in flight, so the only party that knew how many
bytes had actually left -- that write's own completion handler -- found
nothing left to report against. The in-flight frame is now untouched by a
close; the socket shutdown aborts its write and the handler reports
`write_failed` with the real byte count and `aborted by close` as the reason.

Three tests cover the distinction: a clean write, a suppressed frame, and a
frame truncated by a peer that vanishes with a reset.


## C6 — Closed: the flag is stated, not inherited

Implemented in M0.6. `SendNextExpectedMsgSeqNum=N` is now written into both
engines' settings rather than left to QuickFIX's default, and the recovery
scenario asserts a ResendRequest actually crossed the wire
(`recovery.resend_requested`). With the flag set the gap is negotiated through
Logon tag 789 and no ResendRequest is ever emitted, so the scenario would
finish green without the mechanism it exists to demonstrate ever running.
Relying on a default for that is relying on nobody changing it.

## C7 — Closed: the broker's `toApp` cannot refuse a resend

Implemented in M0.4, demonstrated in M0.5. `BrokerEngine::toApp` copies what
it is given, records a `PossDupFlag=Y` sighting, and returns. It throws
nothing, so `Session::resend` never converts a stored ExecutionReport into a
SequenceReset-GapFill. The M0.5 recovery evidence shows the replayed
`35=8 34=3 43=Y 122=...` arriving intact, and a separate assertion rules out a
gap fill carrying the lost sequence number.

## C9 — Closed: manual MsgType dispatch

Implemented in M0.4. Both engines read `MsgType(35)` from the header and
dispatch on it; `FIX::MessageCracker` is not used. Only `35=8` is modelled on
the client side and only `35=D` on the broker side, and anything else is
recorded as an explicit fixture error rather than silently ignored -- which is
how a test that drifts off the fixture fails instead of quietly measuring
something else.

## C11 — Closed: every check says what kind it is

Implemented in M0.6. An experiment's checks carry a `CheckKind`:

- `evidence` -- something the run must have observed for its verdict to mean
  anything. A failed evidence check is an **ERROR**.
- `invariant` -- a business property of the system under test. A failed
  invariant check is a **FAIL**.

Missing evidence outranks a violated invariant, always. A run that could not
establish what happened has not proved a violation however suggestive its
numbers are, and reporting it as FAIL would be exactly the false positive §10
is written to prevent. The kind of every check is recorded in `summary.json`
alongside its verdict and the journal event ids behind it.

## C12 — Closed: a rejected run is not a quiet run

Implemented in M0.6 as the `protocol.nothing_was_rejected` check, applied to
every scenario. A `Reject(35=3)` or `BusinessMessageReject(35=j)` means a
message the experiment depends on was refused, and a run that ends in
rejections can still look tidy from the ledgers' side: nothing was applied
twice because nothing arrived at all.

Limitation, stated rather than glossed: no M0 scenario can produce a
rejection, so the check has no end-to-end positive control. What is tested is
the input it reads -- an integration test pushes a `35=3` frame through a
journalled relay and pins that the journal records it as `msg_type: "3"`,
with a negative control that an ordinary report is not mistaken for one.

## C22 — A GCC 16 false positive, worked around once

GCC 16.2.1 at `-O2` reports `-Wfree-nonheap-object` for a `std::vector<std::string>`
temporary built from a braced list and passed to a helper, inside one Catch2
test. The deallocation it objects to is the vector's own destructor; the
"nonzero offset" is an artefact of the inlining chain, and no such call exists.

Clang does not report it. The warning stays enabled project-wide -- it catches
real mistakes -- and the single site is written with a named local instead.
Silencing a whole warning class to accommodate one false positive would cost
more than it saves. Contrast C15, where the false positive was inside a
third-party header and could not be rewritten.


## C23 — CI builds on the floor, not on the development toolchain

FaultHex is developed against GCC 16.2.1 and Clang 23.1.7. GitHub's
`ubuntu-24.04` image carries neither, so the workflow builds on the floor
`CMakeLists.txt` states: **GCC 14 and Clang 19**.

What CI proves is that the project builds and passes **on the floor**. It does
not prove anything about GCC 16 or Clang 23; those are covered only by local
runs, and the M0.7 report says which results came from where. Warning gates
are not relaxed for CI -- `FAULTHEX_WERROR=ON` is passed explicitly in every
job -- so a warning only the older compiler emits fails the build rather than
being waved through.

### What running it the first time cost, and found

Until the repository was published this workflow had never executed. The first
run was red in all four jobs, and none of them had failed for the reason the
job was testing.

`CMakePresets.json` pins `CMAKE_CXX_COMPILER` to the unversioned `g++` and
`clang++`, and a preset cache variable outranks `CC` and `CXX` from the
environment, so the compiler each job installed was never used. On
`ubuntu-24.04` the unversioned names are **gcc 13.2.0** and **clang 18.1.3**,
both below the floor. Each job now names its compiler on the command line --
the one place that outranks a preset -- and then asserts against
`CMakeCache.txt` that CMake resolved the one it asked for. A job that cannot
say which compiler it used cannot support a claim about a floor.

With the right compilers, two real defects surfaced:

- **The stated Clang floor of 18 was wrong.** libstdc++ guards `<expected>`
  with `(__cplusplus >= 202100L) && (__cpp_concepts >= 202002L)`, and Clang
  reported `__cpp_concepts` as `201907L` until 19. Under Clang 18 the header
  is found, is included, and declares nothing. The floor is now 19. The macro
  is **not** redefined to work around this: a feature-test macro that lies
  hides an incompatibility instead of stating it.

- **A dangling pointer in `Journal::finish()`**, reported by GCC 14 as
  `-Wdangling-pointer`. Selecting between two `std::initializer_list` prvalues
  in the range of a range-based `for` extends the lifetime of the list object
  but not of the backing array it points into; the loop body then read through
  pointers into a destroyed temporary. GCC 16 and Clang do not diagnose it,
  which is why it passed every local gate, both sanitizer builds included --
  in practice the stack slot still held the right values. Fixed by giving the
  pointers a named array with automatic storage duration. No runtime test is
  relied on to catch it, for the same reason it went unnoticed; the GCC 14
  build is the gate.

- **The sanitizer gate was narrower than its name.** The preset asks for
  `-fsanitize=address,undefined`. On Clang 19 the `undefined` group contains
  the `vptr` check; on the Clang 23 development runs it does not. Verified on
  the development machine with a deliberate bad downcast: under
  `-fsanitize=undefined` it is not reported and the binary contains no `vptr`
  handlers at all, while under `-fsanitize=vptr` it is. Every local "ASan+UBSan,
  zero reports" was therefore true of the checks being performed and quieter
  than it sounded. The preset now names `vptr` explicitly, so the gate no
  longer changes meaning with the compiler. Enabling it surfaced **QF-02**,
  two type-confusion sites inside QuickFIX; see C25.

A version comparison alone could not have caught the Clang problem: it cannot
see a compiler paired with a standard library older than itself, which was the
actual failure mode. Configuration therefore compiles a program using
`std::expected`, `std::format` and `std::print` before building anything, and
stops with a diagnosis naming the compiler, its path and the standard. The
probe was checked both ways -- it compiles at C++23 and fails at C++17 -- so a
pass means something.

There is now one sanitizer exclusion, where before there were none:
`tests/data/ubsan-ignorelist.txt` excludes `*quickfix-src/*` from the `vptr`
check alone, under the policy already governing `tests/data/lsan.supp`. Its
scope was checked in both directions -- a deliberate violation in third-party
code is not reported, one in first-party code still is -- and QF-02 records
what it does not do. `tests/data/lsan.supp` remains empty.

### Combinations actually verified

| toolchain | standard library | where | result |
|---|---|---|---|
| GCC 14.2.0 | libstdc++ 14 | CI, `ubuntu-24.04` | builds, 144/144, both whole-binary gates, demo exit codes |
| Clang 19 | libstdc++ 14 (from `g++-14`) | CI, `ubuntu-24.04` | builds, 144/144, both whole-binary gates, demo exit codes |
| Clang 19 + ASan/UBSan | libstdc++ 14, `libclang-rt-19-dev` | CI, `ubuntu-24.04` | builds, 144/144, no sanitizer reports |
| GCC 16.2.1 | libstdc++ 16 | local | builds, 144/144 |
| Clang 23.1.7 | libstdc++ 16 | local | builds, 144/144, ASan+UBSan clean |

Known **not** to work, and refused at configure time: Clang ≤ 18 against
libstdc++, and GCC ≤ 13. The sanitizer runtimes are a separate Ubuntu package
(`libclang-rt-19-dev`); without it the configure probe fails rather than the
link, which is the earlier and clearer of the two.

That prediction has now been paid. This section recorded, before publication,
that the workflow had never executed and that its first run would be its first
test. It was, it was red four times over, and it found a real bug in shipped
code that every local gate had passed. The cost of a CI gate that has never
run is not that it might be broken; it is that nothing it was supposed to
prove has been proved.


## C24 — What the M0.7 control review found and did not fix

> **Carried forward.** Every item below is tracked in `docs/M1-backlog.md`
> with a priority and a closure criterion (B-01 … B-10). B-01 and B-02 are
> marked as blocking an external pilot.


The independent review of M0.7 produced more findings than the milestone
fixed. Everything that could produce a wrong verdict, a terminate, or a
record that disagrees with what happened was fixed, each in its own commit
with a regression test. The rest is written down here rather than quietly
carried, because a known limitation and an unknown one are different things.

**Not fixed, with reasons.**

*`Proxy::stop()` ends in an unbounded join.* The posted-handler
acknowledgement is bounded to five seconds and the failure is reported, but
the join below it has no deadline: an io thread that is genuinely wedged
would hang `stop()` for ever. The comment claiming the bounded wait guards
against a dead io thread overstated what the code does, and has been
corrected. Fixing it properly means what the journal's `finish()` needed --
shared ownership of the implementation so an abandoned thread cannot
outlive it -- which is a larger change than a control review warrants for a
state no in-tree path reaches. Every observer that ships is `noexcept` and
non-blocking; the header already forbids a blocking callback. A third-party
observer that blocks anyway would hang the process.

*A re-entrant `stop()` from inside an observer leaves frames unaccounted.*
`handle_frame` re-checks `closed_` only when a callback threw. An observer
that calls `Proxy::stop()` -- documented as unsupported, detected and
reported -- closes the pair inline and then returns normally, so the frames
decoded from the rest of that read are reported as enqueued and end in
nothing: not forwarded, not failed, not abandoned. That is the accounting
hole `on_frame_abandoned` exists to close. It is reachable only through the
usage the header already refuses.

*A transient accept error stops the listener permanently.* `EMFILE`,
`ENFILE` or `ECONNABORTED` on `accept` reports the error and does not
re-arm, so the proxy stays bound and deaf. The experiment then fails by
timeout, which is an ERROR and never a pass, but the diagnosis in hand is
not the diagnosis reported. Re-arming without a backoff would spin.

*`stats()` can report pending bytes for a closed connection.* The in-flight
write's aborted completion decrements the counter without republishing, so
the last published figure for that direction claims bytes are still queued.
The next connection republishes zeros, so it persists only if no further
connection arrives. Telemetry, not evidence: no check reads it.

*`on_frame_write_failed` can arrive after `on_connection_close`.*
`discard_and_close` deliberately leaves the in-flight write alone so its
completion reports what really went out, and `finish_close` emits the close
before that completion is dequeued. The event is never lost -- `stop()`
joins only after the loop returns -- but a consumer that treated
`connection_close` as the last event for a connection would miss it.
Nothing in `trace` or `experiment` does.

*`Proxy::stop()`'s timeout path reports through the observer from the
calling thread,* breaking the "every callback runs on the io thread" rule
exactly when the io thread is already unresponsive. The alternative is not
reporting the misuse at all.

*`Evidence::wait_until` holds its mutex while the predicate scans every
record.* Each notification re-runs a predicate that is linear in the number
of records, so the cost is quadratic in the length of a run and the relay's
io thread waits on that mutex to store its next event. At sixty events it
is unmeasurable; at the fifty-thousand-record bound it would not be. It is
the shape of bug the journal was fixed for in M0.6, one layer up.

*`record()` consumes an event id even when the event never reaches the
file.* Reachable only once the journal has already latched a failure, so
the run is already an ERROR; it makes a failed run's artifacts internally
inconsistent rather than merely incomplete.

*A `--out` naming an existing empty regular file exits 2, not 64.* The
emptiness test is true for a zero-byte file, so it is refused later, by the
run directory, as an error rather than earlier as a usage mistake.

**Related, and fixed:** `--timeout` bounds the scenario, not the process.
QuickFIX's initiator waits up to ten seconds for a logout during teardown,
so a run with `--timeout 5` can legitimately take about fifteen seconds of
wall clock. The help text said "the whole run" and now says what it means.


## C25 — QuickFIX's acceptor shutdown is not thread-safe, and can crash a run

> **Tracked as QF-01** in `docs/upstream/QF-01-quickfix-thread-safety.md`,
> with the reproducer plan and an estimate of the upstream fix. QF-01 is a
> blocking item before any external corporate pilot.
>
> **A second, unrelated defect class in the same dependency is tracked as
> QF-02** in `docs/upstream/QF-02-quickfix-type-confusion.md`: two sites where
> QuickFIX accesses an object through a type it does not have, found by
> UndefinedBehaviorSanitizer's `vptr` check on the first CI run. QF-02 is
> blocking on the same terms. The same section records that the check had
> never run locally, because `vptr` left the `undefined` group between Clang
> 19 and Clang 23 — so a gate reported as clean had not been performing it.


ThreadSanitizer reports 119 data races in the integration binary. Every one
of them has both conflicting accesses inside QuickFIX/C++ v1.16.0; none
involves FaultHex code on either side. The unit binary, which starts no FIX
session, runs clean: 75 cases, 20589 assertions, zero warnings.

The reports cluster into four upstream defects:

| Count | Site | What |
|---|---|---|
| 47 | `Mutex.h:57` | `FIX::Mutex::lock()` reads `m_count` and `m_threadID` *before* taking the pthread mutex, to detect recursive acquisition. Both are plain members, read and written with no synchronisation. |
| 26+24 | `SessionState.h`, `FieldTypes.h` | `lastSentTime`/`lastReceivedTime` assigned on one thread while `withinHeartBeat` reads them on another. |
| 13 | `SocketAcceptor.cpp:114-117` | `m_pServer->close(); delete m_pServer; m_pServer = 0;` on the acceptor thread, racing `SocketAcceptor::onStop()`'s `if (m_pServer) m_pServer->close();` on the stopping thread. |
| 9 | `SessionState.h:57,60` | `enabled(bool)` and `receivedLogon(bool)` write plain bools another thread reads. |

The third one is not theoretical. One whole-binary GCC run segfaulted during
teardown; the core's backtrace is

```
std::_Rb_tree_increment
std::_Rb_tree_iterator<std::pair<const int, FIX::SocketInfo>>::operator++
FIX::Acceptor::stop(bool)
faulthex::fixtures::BrokerEngine::stop()
faulthex::test::Experiment::~Experiment()
```

— the stopping thread iterating a `std::map` the acceptor thread has already
destroyed. A use-after-free, exactly where TSan pointed.

**Observed frequency**: once in six whole-binary runs under heavy load (a
parallel sanitiser build saturating all cores); not once in sixty consecutive
`faulthex demo baseline` runs, and not once under CTest, where each case gets
its own process and the run ends immediately after.

**Not fixable from here.** `Acceptor::stop()` sets `m_stop` and then calls
`onStop()`; the acceptor thread sees `m_stop`, runs its exit path and deletes
the server while `onStop()` is dereferencing it. No argument FaultHex can pass
-- including `force` -- changes that sequence. Fixing it means patching the
dependency, and dependency pins are not changed without agreement.

**Consequences, stated plainly.**

- TSan cannot serve as a gate for the integration binary. A real race in
  FaultHex code would be findable, but it would have to be picked out of 119
  upstream reports. Suppressing them would be a suppression of someone else's
  bug, which is not the same as a clean run, so none is written.
- A run can die at teardown with a signal rather than an exit code. That is an
  unhelpful failure, but not a wrong answer: the crash happens in
  `shut_down()`, before `summary.json` is written, so there is no artifact to
  mislead anyone and no exit code claiming a verdict. A crashed run looks
  crashed.
- Anything built on this engine inherits the defect. It belongs in any
  pre-pilot assessment, and upstream should be told.

**M0.9.** The use-after-free at shutdown (the third row) is patched by patch
0001, the unmodified text of upstream PR #740: `Acceptor::stop` calls `onStop()`
only after the acceptor thread has been joined. The other three rows are not
patched, so the TSan consequence above still holds.

## C26 — The fixture models partial fills, and says so

Raised by the M0.8 review as FH-R04.

`OrdStatus` in this model has three values: `PendingNew`, `New`,
`PartiallyFilled`. There is no `Filled`, because §6 asks for one synthetic
order and one partial fill, and nothing in M0 needs an order to complete.

Until M0.8 `BrokerLedger::record_trade` set `PartiallyFilled` unconditionally,
so a fill of the whole order went out as `LastQty 100, CumQty 100, LeavesQty
0, OrdStatus PartiallyFilled` -- a report that contradicts itself. Worse for a
tool whose job is comparing two sides: both ledgers would have agreed about
it, because both would have been wrong the same way, and the new
`ledgers.order_status_agrees` would have compared two identical lies.

**What the model does now.** A fill that would take the executed total to the
ordered quantity is refused, with `LedgerErrorKind::unsupported_fill`, before
any state moves. Both ledgers do it: the broker will not produce such a
report, and the client will not account for one. Of 100 ordered, 99 is a
partial fill and 100 is refused; the boundary moves as executions accumulate,
so consecutive partials work right up to the last unit.

**Why not add `Filled`.** It is not one enumerator. It is a new `OrdStatus` on
the wire, in the FIX 4.4 mapping both ways, in both ledgers, in the status
invariant and in the oracle -- and it would need its own scenarios to be worth
anything. That is M1 work. The alternative chosen here costs one error kind
and states a real limit of the fixture rather than hiding it behind a status
that does not mean what it says.

**The limit, stated.** FaultHex M0 cannot express a completed order. Any
experiment that needs one -- a fill-or-kill, a closing execution, an order
whose lifecycle ends -- is out of scope until `Filled` is modelled properly.

### Revision in P1.1 -- the order can be filled

The limit above is lifted. This is an agreed change to the business contract,
not a relaxation of a check.

**Contract.** `0 <= executed_qty <= original_qty` and
`leaves_qty = original_qty - executed_qty` on both ledgers. With nothing
executed the acknowledgement semantics are unchanged; with something executed
and something left the order is `PartiallyFilled`; with everything executed it
is `Filled` (`39=2`).

- An execution that would take the total past the ordered quantity is
  `quantity_out_of_bounds`, as before. 101 of 100 is still refused.
- A *new* execution against a `Filled` order is `order_closed`. `Filled` is
  terminal; trade corrections and cancellations are not modelled.
- `unsupported_fill` is removed: nothing is left that it could mean.

**Identity before state.** The client asks whether it has seen an execution
before it asks whether the order is closed. After `Filled`, a repeat of an
accepted trade or acknowledgement is still `duplicate_ignored`, a changed
story under a spent ExecID is still `conflicting_execution`, a first
acknowledgement arriving late still rolls nothing back, and only an execution
it has never accepted is `order_closed` -- and, being refused, it is not
remembered. The broker likewise checks a spent ExecID before the closed
order, and `reissue` keeps returning every report it issued, unchanged.

**The client's status is its own.** Like its quantity, which it accumulates
from `LastQty` rather than adopting `CumQty`, the client derives
`PartiallyFilled` / `Filled` from its own total instead of adopting the
report's `OrdStatus`. A client trade report must now carry `LastPx`
(`unsupported_report` otherwise), because the client also accumulates the
cost of its position.

**AvgPx.** Both ledgers keep the exact cost, `sum(LastQty * LastPx)` as an
int64 in hundredths (`Notional`). `AvgPx` is that cost divided by the executed
quantity, rounded once, half-up, to two decimals -- never recomputed from a
previously rounded average, and never replaced by `LastPx`. The division is
done by quotient and remainder with no wider type, so MSVC and GCC compute the
same thing. Every product and sum is checked; a cost outside the int64 range
(about 9.2e16 currency units) is `quantity_out_of_bounds` with nothing moved.

**FIX mapping.** Explicit in both directions: New `150=0 39=0`,
PartiallyFilled `150=F 39=1`, Filled `150=F 39=2`. The old fallback that sent
anything but PartiallyFilled as `39=0` is gone. Any other pair is refused on
the way out (`to_fix` returns an error, which `BrokerEngine::send` reports
before counting the message) and on the way in, as are `Filled` with leaves
left and `PartiallyFilled` with none.

The M0 demo scenarios fill 40 of 100 and never reach `Filled`; their
artifacts are unchanged.

## C27 — What the M0.8 review found, and what it did not change

The external review of `fc3e5ee` raised seven findings. Six were confirmed
against the source and fixed (FH-R01 … FH-R07, one of them -- FH-R05 -- an
insufficiency rather than a defect); the property tests written for M0.8 then
found a seventh case of FH-R01 that the review had not described. The full
account is in `docs/M0.8-review.md`.

Three things are deliberately not changed, and are recorded here so that they
are limitations rather than oversights.

**The `leaves == original - executed` identity is not a run check.** Both
ledgers compute `leaves_qty` by subtracting, so on a run it is arithmetic
rather than evidence and cannot fail. It is pinned as a property of the ledger
types in the unit tests, where it can.

**A frame whose `poss_dup` field is absent reads as an original.** The journal
always writes the field and the fault predicate requires it to be clear, so no
M0 path produces one; but `flag()` cannot tell "absent" from "false", and this
is the one place where that collapse fails open rather than closed. The
equivalent risk for numbers was already closed by `integer_at` (M0.7).

**`unique_exec_ids` still duplicates part of `issued_` in the broker.** After
FH-R03 the two cannot diverge -- both are written in one commit block under
one lock, and `issued_` alone decides whether an identity may be spent -- but
the broker does still hold the trade identities twice. Collapsing them is a
refactor M0.8 did not need and did not do.

## C28: Native Windows build with MSVC, against a patched QuickFIX

The specification names Linux and GCC/Clang. M0.9 adds Windows x64 with MSVC
19.44 or newer as a second supported platform. The decisions are in
`docs/adr/0003-windows-native-port.md`, and the patch stack in
`cmake/patches/quickfix/README.md`. This entry records what the port changed
in FaultHex's own code and tests, and what it found.

**Code made portable, behaviour unchanged.**

- The ledger's overflow check used `__builtin_add_overflow`. It is now a
  comparison against `std::numeric_limits`, with the same result.
- The ephemeral-port probe used POSIX sockets. It now uses Asio.
- The run directory name used `getpid`. It now uses `current_process_id()`,
  which is `_getpid` on Windows.
- The FIX dictionary is looked up beside the installed binary
  (`share/faulthex/FIX44.xml`) before the build-tree path. This lets an
  installed copy run outside the build tree. The manifest still names the
  file only.
- The relay listener sets `SO_EXCLUSIVEADDRUSE` on Windows instead of
  `SO_REUSEADDR`, and the broker sets `SocketReuseAddress=N` on Windows.
  ADR 0003, decision 6, gives the reason.

**Defects found and fixed.**

| Where | Class | What |
|---|---|---|
| `src/wire/proxy.cpp`, `on_write` | FaultHex defect, exposed by the platform | A write that completed after its pair had closed was dropped without a report, so the frame had no ending: neither forwarded nor abandoned nor failed. The fix does not depend on the platform: neither Asio nor the relay promises that a write's completion is delivered before a close that follows it, on any platform. On Windows this order was seen in ordinary runs, where a completion queued before the close arrived after it. On Linux it was not seen in ordinary runs, and was reproduced by holding the events in that order on purpose (M0.9 Linux review). The frame is now reported as forwarded, which is what happened to its bytes. |
| `src/wire/proxy.cpp`, `finish_close` | FaultHex defect, exposed by the platform | On Windows, `closesocket` does not end an overlapped send that a full peer window has stalled. It stayed pending for tens of seconds, and the relay's teardown waited for it. The relay now calls `cancel()` before closing, which ends the operation with `operation_aborted` at once. This is what `close()` already does on Linux. |
| `src/experiment/checks.cpp`, transport checks | FaultHex defect, not platform-specific | The checks read only the events before `scenario_complete`. The runner places that mark as soon as the client applies the last expected message. A frame the relay had decoded by then but not yet written, typically the GapFill that follows a resend, therefore had no ending inside the cut and was counted as lost. The run ended in ERROR, never in a wrong PASS or FAIL. Windows Release CLI recovery runs: 2 of 30 and 4 of 100. Waiting for the relay to go quiet before the mark was tried first and did not help (4 of 100), because the GapFill is decoded after the wait has already returned. The transport checks now look up the ending of each such frame among the events after the mark, matched by connection, direction and frame metadata. An abandoned or failed write found there still breaks the check. Unit tests pin both sides. After the fix: 100 of 100 recovery runs passed. The Linux review then found that the lookup counted endings in total and in order: a frame's second ending, or one that contradicted the first, was skipped after the mark, and inside the cut a frame that ended twice could balance one that never ended. Each frame decoded during the scenario is now held to exactly one ending, before or after the mark, judged from counts so the order the endings were recorded in changes nothing. A missing, repeated or contradicting ending leaves the check unheld, which makes the run an ERROR. A frame is known by connection, direction and decoded metadata, and nothing makes that unique: FIX repeats a sequence number on a PossDup resend, and SendingTime is to the millisecond. Uniqueness is therefore checked rather than assumed. An identity shared by two decoded frames, during the scenario or across the mark, cannot say which frame an ending belongs to, and leaves the check unheld too. No such identity occurred in 250 Linux runs (2480 identities); a relay-assigned frame index is B-15. |
| `src/experiment/checks.cpp`, recovery chain | FaultHex defect, not platform-specific | The transport checks above accepted an ending recorded after `scenario_complete`; `recovery.replay_was_delivered` did not. It looked for the replayed ExecutionReport's `frame_forwarded` before the mark only, so a replay decoded in time and written a moment later made the run an ERROR. Windows Release CLI runs: 1 of 390 on the reviewed build, 1 of 200 recovery runs on the build before it. Both checks now use one rule. The recovery chain is still found among the events before the mark alone: no message first seen after it can complete the chain. Only the replay that the chain identified may have its one ending after the mark, held to the same identity, uniqueness and exactly-one-ending conditions as the transport checks, and the evidence names that ending. A missing, failed, abandoned, repeated or contradicting ending, an ending on another connection or in the other direction, and an identity shared with another decoded frame all leave the check unheld. The `[n-1]` unit tests pin each case. |
| `tests/integration/test_proxy.cpp`, "teardown is bounded even when the peer stops reading" | test defect | The feeder thread was inside a blocking send when the test shut the send side down. On Windows that can abort the connection: the feeder's send fails with `WSAECONNABORTED` and the relay reads a reset, which it reports as `io_error`, as it should, instead of the `peer_eof` the test expects. Instrumented, 400 of 400 runs shut down mid-send, 12 of them saw the abort, and all 8 failures were among those 12. The batch now stays below the pause mark, so the relay never stops reading, and the test writes all of it, without blocking and under a deadline, before it sends EOF. The relay did not change. After the fix: 500 of 500 Release and 100 of 100 ASan runs closed with `peer_eof` and a truncated flush. With the flush deadline raised to 60 s, the test fails on its 5 s bound. |
| `tests/integration/test_proxy.cpp`, "a failed write reports how far it got" | test defect | The test assumed the write in flight at a reset must fail. With small frames it could already have completed, which Windows then reports late. The frames are now larger than any send buffer, so the write in flight cannot have completed. The feeder thread is a `jthread`, so a failed `REQUIRE` no longer terminates the process. |
| `tests/integration/test_proxy.cpp`, "a stalled reader bounds memory" | test defect | The feeder used blocking writes and stopped only between them. If the pause mark was reached while it was inside a write, the write never returned, and the join hung. On Windows that happened in most runs. The feeder now writes without blocking and is bounded by the test deadline. The test now also checks that the pause mark was reached at all. |
| `tests/integration/test_artifacts.cpp` (Windows branch) | test defect, introduced and fixed during the port | Windows ignores a directory's read-only attribute, so the test seals the directory with a deny ACL entry instead. The first version passed `SetEntriesInAclW` a SID pointer into a buffer that had already been freed. That failed intermittently, and leaked sealed scratch directories. |
| `cmake/FaultHexQuickfixPatches.cmake`, patched sources hash | build defect, introduced and fixed during the port | The check that runs on every configure hashed `src/C++/Allocator.h`, which QuickFIX's own configure writes as an empty stub off Windows. Every Linux configure was refused. The Windows build never has the file, so only the first Linux CI run showed it. The stub is now left out of the hash while it holds exactly the stub text; any other content still fails the check. |

**Tests that do not run on Windows.** Four journal unit tests stall or break
the sink with a POSIX FIFO: "a stalled writer blocks nobody and loses nothing
quietly", "a sink that fails mid-run is reported, not absorbed", "finish gives
up on a writer that cannot finish" and "bytes_written counts only bytes the
sink accepted". Windows has no FIFO the journal can open as a file, so on
Windows each one calls `SKIP` with that reason, and CTest lists them as
skipped. They still run on Linux. The code they cover has no platform branch.
