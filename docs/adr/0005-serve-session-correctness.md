# ADR 0005: Session correctness and observability of `faulthex serve`

- **Status:** accepted
- **Date:** 2026-12-24
- **Scope:** P1.1.1 (External Session Correctness & Observability). Builds on
  ADR 0004; nothing here changes the demo.

## Context

P1.1 gave an external initiator a broker to talk to. Its first version left
five questions open. When is a later order the same order? Which steps did a
run take, in which order? How is a refused order answered? How can session
handling be checked without an order? And how does text that is not UTF-8
reach a UTF-8 artifact? Each answer below keeps the P1.1 principle: `serve`
judges the simulator, the external business verdict stays NOT EVALUATED, and
missing evidence is an ERROR, never a verdict.

## Decisions

### 1. Business identity is content, compared on raw bytes, within one run

A later NewOrderSingle is compared with the first on its whole body as
received. That includes fields the model does not represent and repeating
groups at any depth. Matching `ClOrdID` alone proves nothing. Classification
(`identical`, `same_intent`, `content_differs`, `different_order`,
`unclassifiable`) and the decision taken on it (repeat or second order) are
separate functions. Only `identical` and `same_intent` (TransactTime alone
differs) are repeats, and the domain model's own view must agree as well.
Insufficient information is never taken for a repeat. The comparison covers
one run: nothing persists between runs or processes, and the documentation
says so. The evidence records the paths of the fields that differ, never
their values.

### 2. An explicit lifecycle checked against one table

The run's states are an enum with one table of allowed transitions per
profile (`serve/lifecycle.hpp`). Every transition is a `state_changed` event,
and `summary.json` → `lifecycle` references those events. A transition the
table does not allow is still recorded rather than hidden, and the evidence
check `serve.lifecycle_consistent` then fails, so the run is an ERROR.
States follow facts the engine latches (a Logon counted, the first session
over), never "logged on right now" alone.

### 3. A refused order is answered before the Logout

This is an intentional change of P1.1 behaviour. P1.1 refused an order with
a Logout alone. Now the broker first sends an `ExecutionReport` *Rejected*,
with OrderID `NONE`, zero quantities and an `OrdRejReason` mapped from the
violation code. It sends a `BusinessMessageReject` instead when the order
lacks the `ClOrdID`, `Symbol` or valid `Side` needed to correlate an
ExecutionReport. Only then does it log out, within a bounded time. The
answer's hand-off is recorded like the mandatory reports
(`handed_to_session` / `submission_unconfirmed`). Failing to send it at all
is an internal error, never a business refusal. Nothing is executed. The
simulator result for a refused order stays FAIL. FaultHex does not claim
anything about how an initiator handles the answer.

### 4. `session-only`: establishment, hold and close are separate facts

The second profile executes nothing. A PASS needs three things, each its own
evidence check: the session was established, held for the planned period,
and closed with the initiator's Logout. An application message is answered
with BusinessMessageReject `380=3` and makes the run a FAIL. An orderly
Logout from the initiator before the hold is over is an ERROR. A technical
failure after a completed hold is the termination, and the completed hold
remains in the evidence.

### 5. Text from the wire is escaped one-to-one

Values from the wire are written as UTF-8 when they are well-formed. Invalid
bytes, control characters and the backslash itself become `\xHH`. Escaping
the backslash makes the mapping injective, so no two values share a
rendering, and a lookalike escape or a genuine U+FFFD keeps its identity.
Values are bounded in length, and a cut is marked as losing identity.
`summary.json` → `text_encoding` lists what was escaped or cut. Identities
are compared on the original bytes, never on the rendering. This replaces
P1.1's behaviour, where such a value made the evidence unwritable.

### 6. Journal completeness has three values

`evidence.completeness` is `complete`, `incomplete` or `unknown`. `unknown`
covers a journal writer that did not finish in time: what reached the files
cannot be established then, and claiming either of the other two would be a
guess. No production hook was added to force that path in tests. The
classification is covered where it can be isolated, and the limitation is
recorded.

## Consequences

- `summary.json` gained `lifecycle`, `evidence`,
  `termination.session_ended_by`, `refusal`, `hold`, `order.structure`,
  `later_orders[].correspondence`, `text_encoding` and more
  `session.counters`. Existing fields keep their meaning.
- An initiator that relied on a refused order being followed directly by a
  Logout now receives one application message first.
- The stability of these behaviours is measured by one matrix shared by
  Linux and Windows (`tools/stability`), a development tool that is not part
  of the product.
