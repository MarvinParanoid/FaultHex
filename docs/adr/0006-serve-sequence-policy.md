# ADR 0006: FIX session sequence policy and order origin in `faulthex serve`

- **Status:** accepted
- **Date:** 2026-12-24
- **Scope:** P1.1.1, Stage I (session sequence correctness and persistent
  initiators). Builds on ADR 0004 and ADR 0005. Nothing here changes the demo.

## Context

Every `serve` run creates a new QuickFIX store, so the broker starts each run
expecting incoming MsgSeqNum 1 and sending outgoing MsgSeqNum 1. Initiators
do not always start there. One that keeps its store between runs logs on to
its second run with the next number from its own store. QuickFIX's standard
handling of such a Logon is to accept it, answer it, and send a
ResendRequest for the gap. The initiator then replays its earlier messages,
with `PossDupFlag=Y`, into a run that never saw the originals.

Measured on the previous version, with synthetic local sessions only:

- mismatched Logons were accepted, a ResendRequest was sent, and the run
  usually ended with an `order_timeout` that did not name the cause;
- a first order carrying `PossDupFlag=Y` or `PossResend=Y` was executed, and
  the run could PASS;
- an order sent in a second FIX session of the same process could be
  executed as the run's order;
- `session-only` confirmed a session whose Logon did not agree, so the run
  could PASS;
- the reason was visible only in QuickFIX's own logs.

Repeats inside the run's session were already handled correctly by the
content comparison of ADR 0005.

The QuickFIX review (Session.cpp of v1.16.0) found two facts. First,
`Session::nextLogon` passes the Logon to the application's `fromAdmin`
callback after its own checks (logon state, session time, CompIDs, MsgSeqNum
too low) and before it answers the Logon or checks for a gap. Second, a
`RejectLogon` thrown there makes QuickFIX send a Logout with the exception's
text and disconnect. Both belong to QuickFIX's public application
interface: `FIX::Application::fromAdmin` is declared as throwing
`FIX::RejectLogon`, which exists for exactly this purpose. No internal
QuickFIX state is changed; the session's numbers are only read, through
`Session::getExpectedTargetNum` and `getExpectedSenderNum`. None of the six
QuickFIX patches touch this code.

Because the callback runs before the gap check, a refused Logon never
reaches QuickFIX's sequence recovery: no ResendRequest is sent and no
message of the peer's is replayed.

## Decision

Option A of the architecture gate: a full contract inside the broker
application, with no change to QuickFIX and no second session engine.

### 1. One strict policy, decided in `fromAdmin`

A pure function (`fixtures/sequence_policy.hpp`) decides every Logon from
its MsgSeqNum, ResetSeqNumFlag and NextExpectedMsgSeqNum and the session's
current expected incoming and next outgoing numbers. Accepted: the expected
MsgSeqNum without a reset, or `ResetSeqNumFlag=Y` with MsgSeqNum 1.
NextExpectedMsgSeqNum, when present, must equal the broker's next outgoing
number. Everything else is refused, including anything unreadable, and
every Logon after the run has refused one. The broker engine throws
`RejectLogon` with the reason. QuickFIX therefore answers with a Logout
carrying the reason, and with nothing else: no Logon, no ResendRequest.

There is one policy (`strict`) and no permissive mode or configuration key.
The P1.1 configuration format is unchanged. The policy is enabled by
`serve` only (`BrokerEngine::enforce_run_session_policy`); the demos keep
QuickFIX's standard handling.

The policy compares with the session's current expectation, not with a
constant 1. A later reconnection that continues the numbers, or resets
properly, is QuickFIX's business and is accepted. Point 3 makes sure it
cannot affect the run.

### 2. A refused Logon is an ERROR with its own termination

A run whose first Logon was refused ends at once with `logon_rejected`. The
result is ERROR: no session was agreed on, so there is no verdict about the
initiator's order. The decision is an event and a summary section, and the
terminal names the reason. When QuickFIX itself refuses a Logon before the
broker sees it (MsgSeqNum too low), its Logout text is recorded, with
`decided_by: fix_engine`, and the Logon's values are recorded as
unavailable.

### 3. Only the run's own first order can be executed

Each inbound order is tagged with the ordinal of the FIX session it arrived
in. Its origin is `confirmed` only when it is the first order of the run's
first session and carries neither `PossDupFlag` nor `PossResend`. Otherwise
it is `poss_dup`, `poss_resend` or `outside_run_session`.

- A first order of unconfirmed origin is neither executed nor refused. The
  broker logs out, and the run ends with `unconfirmed_order_origin`, ERROR.
  Executing it could double an execution made elsewhere. Refusing it would
  judge an order the broker cannot place.
- An order from a later session is recorded as outside the run's session
  and never executed.
- The engine enforces the same rule in `acknowledge()`, so the ledger cannot
  take such an order even if the runner were wrong.

Later orders inside the run's session keep the ADR 0005 comparison. The
resend flags are recorded there and do not change the outcome.

### 4. Evidence with provenance

`summary.json` → `session.sequence` records the policy, the store's initial
numbers, the run's first Logon, the numbers at the decision, the decision,
its reason and detail, later Logons and the retransmission traffic. Each
value is configured, observed, derived or unavailable. An unavailable value
is `null` with a `source`, never 0. The same decision is in `events.jsonl`.
Two evidence checks, `session.sequence_policy` and
`serve.order_origin_confirmed`, gate the verdict. All additions are new
keys; no existing key changes meaning.

## Alternatives rejected

- **A permissive mode that accepts and resends.** It is the behaviour that
  let replayed orders into a run, and a second mode would double the
  contract to test. Rejected.
- **Persist the broker's store between runs.** It would make runs depend on
  each other and on the directory they ran in, against the P1.1 principle
  that a run is self-contained. Rejected.
- **Patch QuickFIX to refuse before `fromAdmin`.** Not needed: the callback
  already runs before the answer. A seventh patch needs a review of its own.
  Rejected.
- **Refuse an unconfirmed first order with an ExecutionReport *Rejected*.**
  That would claim the broker judged an order it cannot place. Rejected in
  favour of no execution and no refusal.

## Consequences

- A persistent initiator must reset on Logon, or clear its store, to run
  against `serve`. Continuing an earlier session is unsupported, and the
  documentation says so.
- Runs that used to PASS with a mismatched Logon, a flagged first order, or
  an order from a second session are now ERRORs. These are deliberate
  changes C5–C8 in `docs/serve.md`.
- A fresh order whose ClOrdID equals one from an earlier run is still
  executed: nothing is remembered between runs. That boundary is
  documented, not hidden.
- The stability matrix gains a `sequence` group (`tools/stability`).
