# ADR 0004: `faulthex serve` runs the broker alone

- **Status:** accepted
- **Date:** 2026-12-23
- **Scope:** P1.1 (External Initiator Mode). Closes B-12 together with C26 as
  revised in P1.1.

## Context

Until P1.1 every FaultHex run was a closed system. `faulthex demo` starts a
client engine, a relay with a one-shot fault and a broker engine, and judges
the client because it owns the client's ledger. A developer with their own FIX
initiator had nothing to connect it to.

P1.1 opens one side: a local, synthetic broker that an external initiator
can log on to, send one order to, and receive *New* then *Filled* from. That
needs an order that can complete, which is C26 as revised in P1.1, and
decisions about topology and about what such a run can claim.

## Decisions

### 1. Broker-only topology

`serve` starts one QuickFIX acceptor on `127.0.0.1` over the existing
`BrokerEngine` and `BrokerLedger`. The initiator connects to it directly.
There is no relay and no fault in the path, and no client engine.

The broker is the demo's broker, not a second implementation. Acceptance
policy is a separate admission rule (`serve::admission`) handed to the
ledger, so the ledger's bookkeeping — identities, quantities, `AvgPx`, the
terminal state — stays one implementation for both modes.

### 2. The demo runner stays separate

`serve` has its own runner (`src/serve/runner.cpp`) and does not extend
`experiment::run`. Two lifecycles that look alike are written twice rather
than one being parameterised into the other. A demo drives both sides and
waits for its own client; `serve` waits for someone else, under timeouts,
and must survive anything that someone does. The demo commands, their
arguments, their exit codes and their artifacts are unchanged. The shared
part is reused as it is: the journal, the check type, and the PASS / FAIL /
ERROR classification (`experiment::classify`, where ERROR outranks FAIL).

### 3. No ClientLedger in a serve run

The external application's state is not observable, so it is not modelled.
`serve` does not reconstruct a client ledger from the reports it sent. That
ledger would agree with the broker by construction and would prove nothing.
`summary.json` has no client ledger, and there are no client, ledger
comparison or wire checks in this mode.

The tests do apply the reports to a `ClientLedger`, as an independent client
with its own FIX parsing (`tests/integration/independent_client.hpp`). That
client is a test fixture standing in for an external application. It is not
part of `serve`.

### 4. Two verdicts, kept apart

A run reports the **simulator result** (PASS / FAIL / ERROR, with the demo's
exit codes 0 / 1 / 2) and, separately, the **external business verdict**,
which in P1.1 is always `not_evaluated`. The second is its own type
(`serve::ExternalBusiness`), not a fourth `experiment::Status`. It therefore
cannot be folded into, or mistaken for, the simulator's verdict.

Sending is judged conservatively. QuickFIX's send succeeds while the session
is logged off, storing the message instead of transmitting it. A mandatory
report counts as submitted only if the session was logged on before and
after the hand-off. Otherwise the submission is unconfirmed, because
transmission cannot be proved either way from what the run observes, and
the run gives no verdict (ERROR). Nothing the simulator records claims that
the initiator received or processed a report. A run that ends without the initiator's own
Logout keeps its verdict and says so in a warning.

### 5. Room for a relay later

Nothing in the topology rules out putting the existing relay and its fault
between the external initiator and the broker in a later milestone. The
broker engine, the journal and the run directory layout are the demo's. A
relayed `serve` would add the relay's events and wire captures to the same
artifacts. P1.1 does not do this: it would put faults in front of an
application whose handling of them `serve` cannot judge, which is the
question decision 4 leaves open.

## Consequences

- An external initiator can be developed and smoke-tested against a known
  broker, locally, with evidence of exactly what the broker did.
- `serve` cannot say whether that initiator is correct. The documentation and
  every output state this.
- One order per run, Buy only, Market and Limit, one complete fill: deliberate
  limits of the `new-then-fill` profile, not of the topology.
