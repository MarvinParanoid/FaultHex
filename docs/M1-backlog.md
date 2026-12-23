# M1.0 backlog — carried from the M0.7 and M0.8 control reviews

Everything the M0.7 review found that could produce a wrong verdict, a
terminate or a record that disagrees with what happened was fixed in M0.7,
each in its own commit with a regression test. What is listed here is what was
deliberately **not** fixed, with the reason it was deferred, a priority, and
the condition under which it can be called closed.

This is a backlog, not a plan. Nothing here is started. Sequencing belongs to
M1 scoping.

Priorities: **P1** must be closed before an external pilot · **P2** should be
closed in M1 · **P3** worth doing when the surrounding code is open anyway.

---

## B-01 · P1 · `Proxy::stop()` is not bounded against a wedged io thread

*Source:* C24, first entry. *Where:* `src/wire/proxy.cpp`, `Proxy::stop()`.

The posted-handler acknowledgement is bounded to five seconds and the failure
is reported. The join below it has no deadline, so an io thread that never
returns hangs `stop()` for ever after `stop()` has announced that it is hung.
Every wait the relay reaches by its own doing *is* bounded; this is the one
that is not, and the header now says so instead of claiming otherwise.

Deferred because no in-tree path reaches it: every shipped observer is
`noexcept` and non-blocking, and the header forbids a blocking callback. It
becomes reachable the moment a third party writes an observer, which is
exactly what M1's external-SUT and scenario work invites.

*Fix shape:* the same one `Journal::finish()` needed -- `Impl` behind a
`shared_ptr` so an abandoned io thread cannot outlive the state it is still
touching, plus a `shared_ptr<std::promise>` for the acknowledgement, which
today is a stack object kept alive only by the unbounded join. **The two must
change together**: bounding the join while the promise is still on the stack
turns a hang into a write to a destroyed object.

*Closed when:* a test with an observer that blocks for ever shows `stop()`
returning within its deadline, reporting the stall, with no use-after-free
under ASan and no hang on process exit — and the header's claim matches.

## B-02 · P1 · A re-entrant `stop()` from an observer leaves frames unaccounted

*Source:* C24. *Where:* `src/wire/proxy.cpp`, `handle_frame`.

`handle_frame` re-checks `closed_` only when a callback threw. An observer
that calls `Proxy::stop()` -- documented as unsupported, detected and reported
-- closes the pair inline and returns normally, so the frames decoded from the
rest of that read are reported as `enqueued` and end in nothing: not
forwarded, not failed, not abandoned. That is precisely the hole
`on_frame_abandoned` exists to close, and the C21 accounting invariant with it.

Deferred because it is reachable only through usage the header already
refuses. P1 anyway: the fix is one line, and "every enqueued frame has exactly
one ending" is a property the evidence model is built on. A property that
holds only while nobody misuses the API is not a property.

*Fix shape:* `if (closed_ || closing_) { return false; }` after each `notify()`
in `handle_frame`.

*Closed when:* a test with a stop-calling observer shows every enqueued frame
reaching exactly one ending, and the existing evidence auditor finds no
unterminated frame in the resulting journal.

## B-03 · P2 · A transient accept error stops the listener permanently

*Source:* C24. *Where:* `src/wire/proxy.cpp`, `Impl::do_accept`.

`EMFILE`, `ENFILE` or `ECONNABORTED` reports the error and does not re-arm, so
the proxy stays bound and deaf. The experiment then fails by timeout -- an
ERROR, never a pass -- but the diagnosis already in hand is not the one
reported, and the process is left in an odd state: listening, and answering
nothing.

Deferred because re-arming naively spins: `EMFILE` persists, and an immediate
re-accept would burn a core reporting the same error.

*Fix shape:* classify the error. Fatal ones stop and say so; transient ones
re-arm behind a bounded backoff, with a cap after which the listener stops
*and the close reason says why*.

*Closed when:* a test exhausts the fd limit, shows the proxy recovering once
descriptors are returned, and shows a bounded number of error reports rather
than a storm.

## B-04 · P2 · `Evidence::wait_until` holds its mutex across a full scan

*Source:* C24. *Where:* `src/experiment/evidence.hpp`.

Every notification re-runs a predicate linear in the number of records, with
the mutex held, while the relay's io thread waits on that same mutex to store
its next event. Cost is quadratic in the length of a run. At the sixty events
a scenario produces it is unmeasurable; at the fifty-thousand-record bound it
would not be. It is the shape of bug the journal was fixed for in M0.6, one
layer up.

Deferred because M0 scenarios are three orders of magnitude below where it
matters. It matters as soon as scenarios get longer, which is M1's whole
direction.

*Fix shape:* give predicates an incremental view -- a count or a cursor over
new records since the last wake -- rather than re-scanning, or maintain the
derived counts the predicates actually ask for.

*Closed when:* a run with 50 000 events shows the relay's store latency flat
rather than growing, measured, not asserted.

## B-05 · P2 · Teardown is outside `--timeout`

*Source:* C24, "Related, and fixed" — the help text was corrected in M0.7; the
behaviour was not.

`--timeout` bounds the scenario. QuickFIX's initiator then waits up to ten
seconds for a logout, so `--timeout 5` can legitimately take about fifteen
seconds of wall clock. The help text now says this. Saying it is not the same
as meaning it: a deadline a user sets should bound the thing they are waiting
for.

*Fix shape:* bound teardown separately and explicitly, and report an overrun
as part of the result rather than as silence. Interacts with QF-01 — the
acceptor stop is where the crash lives.

*Closed when:* a run with a deliberately stalled logout returns within a
stated teardown bound, with the overrun recorded as evidence.

## B-06 · P3 · `stats()` reports pending bytes for a closed connection

*Source:* C24. The in-flight write's aborted completion decrements the counter
without republishing, so the last published figure claims bytes are still
queued on a closed pair. The next connection republishes zeros, so it persists
only if no further connection arrives. Telemetry, not evidence; no check reads
it. *Fix:* publish after the aborted completion. *Closed when:* a test asserts
`pending_bytes == 0` after a close with a write in flight.

## B-07 · P3 · `on_frame_write_failed` can arrive after `on_connection_close`

*Source:* C24. `discard_and_close` deliberately leaves the in-flight write
alone so its completion reports what really went out; `finish_close` emits the
close before that completion is dequeued. The event is never lost. A consumer
treating `connection_close` as the last event for a connection would miss it;
nothing in `trace` or `experiment` does. *Fix:* either defer the close event
until the in-flight write resolves, or state the ordering in the observer
contract. *Closed when:* the chosen guarantee is written in the header and
pinned by a test.

## B-08 · P3 · `stop()` reports through the observer from the calling thread

*Source:* C24. On the five-second timeout path `notify_error` runs on the
caller's thread, breaking "every callback runs on the io thread" exactly when
the io thread is unresponsive. The alternative is not reporting the misuse at
all. *Resolve with B-01*, which changes that path anyway. *Closed when:* the
contract and the code agree.

## B-09 · P3 · `record()` consumes an event id even when the event never lands

*Source:* C24. Reachable only once the journal has latched a failure, so the
run is already an ERROR; it makes a failed run's artifacts internally
inconsistent rather than merely incomplete. *Fix:* reserve the id and release
it on a failed enqueue, or record the gap explicitly. *Closed when:* a forced
journal failure leaves `events.jsonl` with no gaps, or with gaps the manifest
accounts for.

## B-10 · P3 · An empty regular file at `--out` exits 2 rather than 64

*Source:* C24. The emptiness test is true for a zero-byte file, so it is
refused later by the run directory as an error rather than earlier as a usage
mistake. *Fix:* check the path is a directory or absent before checking
emptiness. *Closed when:* the case is a CLI test asserting 64.

---

## B-11 · P2 · `flag()` cannot tell an absent field from a false one

*Source:* M0.8 re-audit, deviation C27. *Where:*
`src/experiment/evidence.cpp`, `flag()`.

`integer_at` was added in M0.7 because `number()` reads an absent tag as 0 and
FIX writes an open-ended `EndSeqNo` as 0, so a check could pass without having
seen a range. The boolean reader has the same shape and no such counterpart: a
frame carrying no `poss_dup` field reads as a frame that is not a
retransmission.

Every direction this is used in fails closed except one. `recovery.replay_is_
well_formed` *requires* the flag, so an absent field fails the check.
`fault.suppressed_the_original` requires the flag to be *clear*, so an absent
field would let a retransmission be taken for an original — guarded today only
by the fact that the fault predicate must already have fired on that frame,
and by the journal always writing the field.

Deferred because no M0 path produces a frame without it, and closing it means
deciding what an absent boolean should mean for every reader, not just this
one. *Closed when* a `boolean_at` returning `std::optional<bool>` exists and
every site that reads a flag states which way it fails.

## B-12 · P2 · The model cannot express a completed order — closed (P1.1)

*Source:* deviation C26, raised as FH-R04. *Where:*
`include/faulthex/model/order.hpp`, `OrdStatus`.

`OrdStatus` has `PendingNew`, `New` and `PartiallyFilled`. A fill that would
close the order is refused by both ledgers rather than reported under a status
that does not mean what it says — honest, and a real limit: no M0 experiment
can involve an order whose lifecycle ends.

Deferred because `Filled` is not one enumerator. It is a status on the wire, a
mapping in both directions, a branch in both ledgers, a case in the status
invariant, and scenarios that make it worth having. *Closed when* an order can
be filled completely, the FIX 4.4 mapping round-trips `39=2`, and at least one
scenario exercises it end to end.

*Status: closed in P1.1.* All three conditions are met. Both ledgers model
`Filled` as a terminal state and the mapping round-trips `39=2` (C26,
revised; `docs/order-model.md`). The end-to-end tests of `faulthex serve`
exercise a filled order over real loopback FIX against an independent
synthetic initiator. That initiator applies the *New* and *Filled* reports to
its own `ClientLedger` and agrees with the saved broker ledger, in process
(`tests/integration/test_serve_runner.cpp`, three order variants) and with
the CLI binary as a separate process (`cli.serve.e2e.*`).

## B-13 · P2 · Four journal tests do not run on Windows

*Source:* deviation C28 (M0.9). *Where:* `tests/unit/test_journal.cpp`.

The four tests that stall or break the journal's sink do it with a POSIX FIFO,
and Windows has none the journal can open as a file. On Windows they report
`SKIP` with that reason. The code under test has no platform branch, so Linux
coverage holds for it. A Windows-only defect in the same code would still go
unnoticed. *Closed when* the four tests produce the same stall and the same
failure on Windows, for example through a named pipe or an injectable sink,
and run there without `SKIP`.

## B-14 · P3 · The run manifest does not record the QuickFIX patch stack

*Source:* M0.9. *Where:* `src/experiment/`, `manifest.json`.

`faulthex --version` prints the patch range, the patch count and the stack id.
The manifest of a run records the QuickFIX commit only. Two runs against
different stacks can therefore not be told apart from their artifacts alone.
M0.9 left the JSON format unchanged on purpose. *Closed when* the manifest
carries the stack id, and a test pins it to the value `--version` reports.

## B-15 · P3 · A frame has no identity of its own in the journal

*Source:* M0.9 Linux review, F-2. *Where:* `src/wire/proxy.cpp`,
`src/trace/journal_observer.cpp`, `src/experiment/checks.cpp`.

The relay's events about a frame carry its connection, direction and decoded
metadata, and nothing else that names that one frame. `frame_observed` has a
`wire` span, which is unique, but no ending event refers to it. The transport
checks, and the recovery check's search for the replay's ending, therefore
know a frame by connection, direction and metadata, which
FIX does not make unique: a PossDup resend repeats a sequence number, and
SendingTime is to the millisecond. Since M0.9 the checks verify uniqueness and
treat a shared identity as evidence that cannot be attributed, an ERROR. That
closes the false PASS: a lost frame of the scenario can no longer be
"completed" by the ending of another frame with the same metadata. It costs
an ERROR on a run whose frames happen to share an identity, which no Linux run
of the M0 scenarios has produced (0 of 2480 identities in 250 runs).
Reproduced by the `[f-2]` unit tests. *Closed when* the relay numbers the
frames of each connection and direction, every event about a frame carries
that number, and the checks match on it. This adds a field to `events.jsonl`,
which M0.9 deliberately did not change.

## B-16 · P3 · N1-T11 starts its post-scenario event ids at 1

*Source:* M0.9 final Linux review, O-2. *Where:* `tests/unit/test_checks.cpp`,
test N1-T11.

N1-T11 builds the events recorded after the end of the scenario in a separate
journal, so their ids start at 1 rather than following the scenario's. A
mutant that widens the recovery chain's search window past the end of the
scenario therefore survives that test; with realistic ids the same test kills
it. The production code is correct -- this is a gap in the test, not a
defect. *Closed when* N1-T11 uses ids that continue the scenario's numbering,
and the widened-window mutant fails it. To be done with the next change to
recovery.

## Not in this backlog

**QF-02** — two UBSan `vptr` type-confusion sites inside QuickFIX. Upstream
work like QF-01, with its own file,
`docs/upstream/QF-02-quickfix-type-confusion.md`, and **blocking** for the
same reason. M0.8 did not touch the dependency.

**QF-01**: QuickFIX's own thread safety. The use-after-free that crashed a
run (QF-01a) is patched since M0.9 (patch 0001); the races are not. It is upstream work, not FaultHex work, and it has its own file:
`docs/upstream/QF-01-quickfix-thread-safety.md`. It is a **blocking** item for
an external corporate pilot.

**The detached journal writer.** `Journal::finish()` is bounded, the process
exits, and that is measured — the contract in `journal.hpp` states both what is
proven and what is not. What is not proven is that a detached writer waking
during static destruction is safe. Sixty runs did not provoke it; sixty runs
are not a proof. It becomes worth closing when a writer that can be *cancelled*
rather than only abandoned is on the table, which is the same change as B-01.
