# QF-01 — QuickFIX/C++ v1.16.0 is not thread-safe at acceptor shutdown

**Status:** open · **Severity:** high (crashes a run) · **Owner:** upstream
**Blocks:** any external corporate pilot
**Affects:** QuickFIX/C++ v1.16.0, pinned commit `2ce8a60667d95a55cdc57a210f165e19cb757126`

FaultHex pins QuickFIX and does not patch it. This file records what was
found, how it was found, what it costs, and what it would take to fix --
so the decision to pin, patch or wait is made on evidence rather than
when it next crashes.

## What was found

ThreadSanitizer reports **119 data races** in the integration binary. Every
one has both conflicting accesses inside QuickFIX; none involves FaultHex code
on either side. The unit binary, which starts no FIX session, runs clean: 75
cases, 20589 assertions, zero warnings.

| Count | Site | Defect |
|---|---|---|
| 47 | `Mutex.h:57` | `FIX::Mutex::lock()` reads `m_count` and `m_threadID` **before** taking the pthread mutex, to detect recursive acquisition. Both are plain members, read and written with no synchronisation and no atomics. |
| 26 + 24 | `SessionState.h:102`, `FieldTypes.h:64,503` | `SessionState::lastSentTime()` assigns a `UtcTimeStamp` on one thread while `withinHeartBeat()` reads it on another, via `operator-`. |
| 13 | `SocketAcceptor.cpp:114-117` | `onStart()` runs `m_pServer->close(); delete m_pServer; m_pServer = 0;` on the acceptor thread, racing `onStop()`'s `if (m_pServer) m_pServer->close();` on the stopping thread. |
| 9 | `SessionState.h:57,60` | `enabled(bool)` and `receivedLogon(bool)` write plain `bool` members another thread reads. |

## QF-01a — the one that crashes

The third row is not theoretical. One whole-binary GCC run died with SIGSEGV
during teardown. From the core:

```
#0  std::_Rb_tree_increment
#1  std::_Rb_tree_iterator<std::pair<const int, FIX::SocketInfo>>::operator++
#2  FIX::Acceptor::stop(bool)
#3  faulthex::fixtures::BrokerEngine::stop()
#4  faulthex::test::Experiment::~Experiment()
```

The stopping thread is iterating a `std::map<int, SocketInfo>` inside a
`SocketServer` that the acceptor thread has already deleted. A use-after-free,
exactly where TSan pointed.

**The sequence.** `Acceptor::stop()` sets `m_stop = true` and then calls
`onStop()`. The acceptor thread, parked in `SocketAcceptor::onStart()`, sees
`m_stop` through `isStopped()`, falls out of its loop, and runs
`m_pServer->close(); delete m_pServer; m_pServer = 0;`. Meanwhile `onStop()`
reads `m_pServer` -- non-null, because the store has not landed or has not been
observed -- and calls `close()` on freed memory. There is no lock and no
atomic between them.

**Observed frequency.** Once in six whole-binary test runs under a saturating
parallel build. Zero in sixty consecutive `faulthex demo baseline` runs. Zero
under CTest, where each case gets its own process and the run ends immediately
after. The window is widened by load and by many acceptors in one process.

**Why FaultHex cannot work around it.** No argument to `Acceptor::stop()`,
including `force`, changes that sequence; the race is between `onStop()` and
the acceptor thread's own exit path. Not starting the acceptor is not an
option, and leaking it instead of stopping it trades a crash for a leak and a
listening socket that outlives the run.

## Cost today

- **TSan cannot gate the integration binary.** A real race in FaultHex code
  would still be findable, but it would have to be picked out of 119 upstream
  reports. No ThreadSanitizer suppression file is written: suppressing
  someone else's bug is not a clean run, and a suppression that is never
  revisited becomes a lie. (A narrow exclusion was later adopted for one
  UndefinedBehaviorSanitizer check, for the reasons set out in
  [QF-02](QF-02-quickfix-type-confusion.md). It is a different sanitizer, a
  different defect class, and it is scoped to one check in one dependency with
  its reach verified in both directions. TSan here is untouched.)
- **A run can die with a signal instead of an exit code.** The crash is in
  `shut_down()`, before `summary.json` is written, so there is no artifact to
  mislead anyone and no exit code claiming a verdict. A crashed run looks
  crashed. That is the least bad place for it, not an acceptable one.
- **Anything built on this engine inherits it.** It belongs in any pre-pilot
  assessment of a system that embeds QuickFIX.

## Plan

**1. Minimal independent reproducer (no FaultHex).**

A single translation unit against stock QuickFIX, with no relay, no fixtures
and no Catch2, so the report cannot be deflected onto this project:

- one `SocketAcceptor` over a `SessionSettings` with one acceptor session, a
  `NullStore`/`MemoryStore` factory and a `NullLog` factory;
- `start()`, wait for the acceptor thread to be inside `onStart()`'s poll
  loop, then `stop()` from the main thread;
- repeat in a loop, with N background threads burning CPU to widen the window;
- expected: SIGSEGV inside `Acceptor::stop` within a few hundred iterations.

Build it twice -- plain, and with `-fsanitize=thread` -- so the report carries
both the crash and the TSan diagnosis of the same race. Target: fewer than 150
lines, reproducing in under a minute, with a recorded hit rate. Keep it under
`docs/upstream/` rather than in the build, so it is not a test and cannot gate
anything.

**2. Estimate of the upstream fix.**

- *QF-01a (acceptor lifecycle):* small and local. Make `m_pServer` an
  `std::atomic<SocketServer*>` and have exactly one of the two paths claim it
  with an exchange before closing and deleting. Roughly 10-20 lines in
  `SocketAcceptor.cpp` / `.h`. The same shape applies to `SocketInitiator`,
  which should be checked rather than assumed.
- *`SessionState` plain members:* mechanical -- the bool flags become atomics;
  the timestamps need a lock, since `UtcTimeStamp` is not atomically
  assignable. Wider blast radius, touches a hot path, needs a benchmark.
- *`FIX::Mutex`:* the fast path is wrong by construction. The honest fix is to
  drop the hand-rolled recursion counter for
  `pthread_mutexattr_settype(PTHREAD_MUTEX_RECURSIVE)`, or make `m_count` and
  `m_threadID` atomic. This is the most invasive of the three and the one most
  likely to meet resistance; it is also the one generating 47 of the 119
  reports.

**3. Submission and follow-up.**

Report QF-01a first, on its own, with the reproducer and the core backtrace --
it is a crash, it is small, and it is independently fixable. The other three
go in a second issue as a TSan survey, since they are latent and a maintainer
may reasonably weigh them differently. Record the issue numbers here.

**4. Decision points for FaultHex.**

Do not change the pin or carry a patch without agreement. If upstream declines
or stalls, the options, in increasing order of cost: accept and document (where
we are now); pin a later upstream release if one fixes it; carry a minimal
patch for QF-01a alone as a documented deviation; replace the engine. The first
is tenable for a prototype and is **not** tenable for a pilot.

## Links

- `docs/M0-deviations.md`, C25 -- the deviation record
- Release notes for v0.1.0-alpha.1 -- user-facing statement
