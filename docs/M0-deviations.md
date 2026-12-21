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
| C8 | L | §1.1, §2 | QuickFIX acceptor binds `INADDR_ANY`; loopback-only is not enforceable | **accepted** |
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
| C23 | L | §10 | CI builds on GCC 14 / Clang 18, not the GCC 16 / Clang 23 the project is developed against | **accepted (M0.7)** |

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
`ubuntu-24.04` image carries neither and can install neither, so the workflow
builds with the newest it can get: GCC 14 and Clang 18.

That is the floor `CMakeLists.txt` now states, and the floor is set by
`<print>`, which libstdc++ gained in GCC 14. A toolchain below it fails at
configure time with one sentence instead of several hundred lines of template
diagnostics from the first missing header.

What CI therefore proves is that the project builds and passes **on the
floor**. It does not prove anything about GCC 16 or Clang 23; those are
covered only by local runs, and the M0.7 report says which results came from
where. Warning gates are not relaxed for CI -- `FAULTHEX_WERROR=ON` is passed
explicitly in every job -- so a warning that only GCC 14 emits will fail the
build rather than being waved through.

Known consequence, stated rather than discovered later: the workflow has
never executed, because publication is not yet authorised. Its first run will
be its first test.
