# `faulthex serve` — a broker for your own initiator

`faulthex serve` runs FaultHex's simulated broker alone: a FIX 4.4 acceptor on
`127.0.0.1` that waits for **your** synthetic initiator to log on, takes one
order, answers it with an `ExecutionReport` *New* and an `ExecutionReport`
*Filled*, and waits for your Logout. It writes what it did, with evidence, to
a run directory.

Two profiles are described here. `new-then-fill`, described first, takes one
order and fills it. `session-only` executes nothing: it establishes the
session, holds it for a planned period and closes it; see
[The session-only profile](#the-session-only-profile). A third, `scenario`,
follows a script you write (many orders, partial fills, rejects, cancels,
delays), and can wait for your application to cancel or replace an order
and answer it; it has its own reference, [scenarios.md](scenarios.md).

It is the counterpart of `faulthex demo`. A demo runs both sides itself — the
client engine, the relay with its fault, the broker — and can therefore judge
the client. `serve` runs the broker only. What your application did with the
reports happens in your process, where FaultHex cannot see it, so `serve`
judges **the simulator** and reports the business outcome as
**NOT EVALUATED**. See [Two verdicts](#two-verdicts).

To script partial fills, rejects, several orders or your application's own cancel
and replace for automated tests, start with [quickstart.md](quickstart.md) and
[scenarios.md](scenarios.md) instead.

> Synthetic, local and trusted only. `serve` listens on the loopback address
> and nowhere else. Use made-up identifiers, accounts and parties: everything
> exchanged is stored in the run directory. There is no authentication and no
> support for real credentials.

## Quick start

`FAULTHEX_BIN` and `FAULTHEX_EXAMPLES` name the program and its example files, from
the archive or from your build: [quickstart.md](quickstart.md#1-get-the-program) sets
them.

```bash
"$FAULTHEX_BIN" serve \
  --config "$FAULTHEX_EXAMPLES/serve/new-then-fill.json" \
  --out runs/serve-001
```

`serve` is the broker only, so this needs a FIX 4.4 initiator of yours. The archive has
none; the [example projects](https://github.com/MarvinParanoid/FaultHex/blob/main/examples/integration/README.md)
have two small ones.

On Windows the binary is `faulthex.exe`; the commands for PowerShell are in
[quickstart.md](quickstart.md#run-it-on-windows).

The terminal then reads:

```
FaultHex
Mode: serve
Profile: new-then-fill

Listening: 127.0.0.1:19876
Waiting for FIX Logon
```

Point your initiator at it:

| Setting        | Value (from the example configuration) |
|----------------|-----------------------------------------|
| Host, port     | `127.0.0.1`, `19876`                    |
| BeginString    | `FIX.4.4`                               |
| SenderCompID   | `SIM_INITIATOR` (your side)             |
| TargetCompID   | `SIM_BROKER` (the simulator)            |
| Sequence numbers | start at 1, or send `ResetSeqNumFlag=Y` on Logon |

and send one NewOrderSingle, for example Market Buy 100 `SYNX`. The exchange
is:

```
initiator                                  serve
   | --- Logon (35=A) ------------------------> |
   | <------------------------ Logon (35=A) --- |   Session established
   | --- NewOrderSingle (35=D) ---------------> |   Order accepted
   | <--- ExecutionReport 150=0 39=0 (New) ---- |   Acknowledgement issued
   | <--- ExecutionReport 150=F 39=2 (Filled) - |   Execution issued
   | --- Logout (35=5) -----------------------> |
   | <----------------------- Logout (35=5) --- |   Termination: initiator_logout
```

The *Filled* report carries `LastQty`, `LastPx`, `CumQty`, `LeavesQty 0` and
`AvgPx`, all at the profile's `fill_price`. Both reports share one `OrderID`
and have different `ExecID`s; `ClOrdID` is yours.

## Configuration

One JSON file, checked completely before anything listens. Every key is
required, unknown keys are refused, every value has exactly one type, and a
mistake is reported with the parameter it is in:

```
faulthex serve: configuration cfg.json: session.listen_port must be between 0 and 65535
```

Decimal values are strings, so they convert exactly.

```json
{
  "session": {
    "begin_string": "FIX.4.4",
    "sender_comp_id": "SIM_BROKER",
    "target_comp_id": "SIM_INITIATOR",
    "listen_port": 19876,
    "allow_user_defined_fields": true,
    "check_latency": true
  },
  "profile": {
    "name": "new-then-fill",
    "accept": {
      "sides": ["buy"],
      "ord_types": ["market", "limit"],
      "max_qty": "1000"
    },
    "fill_price": "100.00"
  },
  "timeouts_seconds": {
    "logon": 600,
    "order": 600,
    "logout": 60
  }
}
```

| Parameter | Meaning and limits |
|-----------|--------------------|
| `session.begin_string` | `"FIX.4.4"`; nothing else is supported |
| `session.sender_comp_id` | the simulated broker's CompID; 1–32 characters of `A-Z a-z 0-9 _ . -` |
| `session.target_comp_id` | your initiator's CompID; same rules, and different from the sender |
| `session.listen_port` | 1–65535: this port, or the run fails. `0`: any free port, see [The port and readiness](#the-port-and-readiness). Always on `127.0.0.1` |
| `session.allow_user_defined_fields` | `true`: user-defined tags (5000 and above) are accepted without dictionary entries. `false`: an order carrying one is rejected at session level (`35=3`) |
| `session.check_latency` | QuickFIX's `SendingTime` accuracy check (default tolerance 120 s) |
| `profile.name` | `"new-then-fill"` here; `"session-only"` takes a different `profile` object (see below) |
| `profile.accept.sides` | `["buy"]`; Buy is the only side |
| `profile.accept.ord_types` | any non-empty subset of `"market"`, `"limit"` |
| `profile.accept.max_qty` | whole shares, decimal string, 1 – 10^12 |
| `profile.fill_price` | positive decimal string, at most two decimals |
| `timeouts_seconds.logon` | 1–86400: from listening to the initiator's Logon |
| `timeouts_seconds.order` | 1–86400: from Logon to the first order |
| `timeouts_seconds.logout` | 1–86400: from the *Filled* report to the initiator's Logout |

For `session-only` the `profile` object and the timeouts are:

```json
  "profile": { "name": "session-only", "hold_seconds": 30 },
  "timeouts_seconds": { "logon": 600, "logout": 10 }
```

| Parameter | Meaning and limits |
|-----------|--------------------|
| `profile.hold_seconds` | 1–86400: how long the established session is held before the broker ends it |
| `timeouts_seconds.logon` | as above |
| `timeouts_seconds.logout` | 1–86400: from the broker's Logout to the initiator's answer |

`accept`, `fill_price` and `timeouts_seconds.order` are refused in a
`session-only` configuration. `examples/serve/session-only.json` is a complete
example.

The output directory is not part of the configuration. Each run gets its own
directory through `--out`.

## Lifecycle

Every run moves through an explicit set of states. Each transition is
recorded as a `state_changed` event (`from`, `to`, `allowed`), and
`summary.json` → `lifecycle` lists the states in order, each with the id of
the event that entered it:

```
new-then-fill:
  initializing → listening → waiting_logon → session_established
    → waiting_order → order_accepted → acknowledged → filled
    → waiting_logout → [closing] → done
  waiting_order → refused → closing → done

session-only:
  initializing → listening → waiting_logon → session_established
    → holding → hold_completed → closing → done

both, a refused Logon:
  initializing → listening → waiting_logon → done
new-then-fill, a first order of unconfirmed origin:
  … → waiting_order → closing → done
```

`closing` is the broker ending the session itself. `done` may follow any
state. States are driven by facts the engine records (a Logon counted, the
first session over), not by whether the session happens to be logged on at
one instant. A transition the table does not allow is still recorded, and it
fails the evidence check `serve.lifecycle_consistent`: the run is then an
ERROR, never a PASS.

Every run ends with exactly one termination reason:

| Termination | When |
|-------------|------|
| `initiator_logout` | you logged out after the reports: the normal end |
| `broker_initiated_logout` | the broker ended a session that was still logged on |
| `observation_window_elapsed` | no Logout within `logout` seconds of *Filled*; the broker logged out |
| `logon_timeout` | nobody logged on within `logon` seconds |
| `order_timeout` | logged on, but no order within `order` seconds; the broker logged out |
| `connection_lost` | the session ended without a Logout (reconnecting and logging on again does not resume it) |
| `profile_violation` | the first order is not one the profile takes; the broker refused it and logged out |
| `hold_completed` | `session-only`: the session was held for the whole period and the initiator answered the broker's Logout |
| `logon_rejected` | the run's first Logon did not agree with the new session state; refused before it was answered. See [FIX session sequence numbers](#fix-session-sequence-numbers) |
| `unconfirmed_order_origin` | `new-then-fill`: the run's first order carried `PossDupFlag=Y` or `PossResend=Y`; not executed, not refused; the broker logged out |
| `internal_error` | the simulator itself could not continue (port in use, a send refused, …) |
| `interrupted` | Ctrl+C or SIGTERM (on Windows also Ctrl+Break); artifacts are still written. Closing the console window on Windows also ends the run, but [may not leave it time](#limits-of-this-version) to write them |

`summary.json` → `termination.session_ended_by` says separately how the FIX
session itself ended: `initiator_logout`, `broker_logout_answered`,
`broker_logout_unanswered`, `connection_lost` or `never_established`.

### The order

The first NewOrderSingle decides the run. It is accepted if:

- it is the run's own: it arrived in the run's first FIX session, without
  `PossDupFlag` or `PossResend` (see
  [Order origin](#order-origin-and-the-idempotency-boundary)). This is
  checked first; an order that fails it is neither checked against the
  profile nor refused;
- `ClOrdID` and `Symbol` are present and not empty;
- `Side` is Buy (`54=1`);
- `OrdType` is Market (`40=1`) or Limit (`40=2`) and is listed in `ord_types`;
- `OrderQty` is a whole number, at least 1 and at most `max_qty`;
- a Limit order carries `Price`, and `fill_price` is at or below it (a buy
  limit is satisfied by any price at or below it). A Market order may carry
  `Price`; it is recorded and not used;
- `TimeInForce`, if present, is Day `0`, GTC `1`, IOC `3` or FOK `4`. All four
  are satisfied by an immediate complete fill.

`ExecInst`, `Account`, a `Parties` group and user-defined fields are accepted.
`ExecInst` is recorded with its value; the others appear by tag only (see
[What the artifacts contain](#what-the-artifacts-contain-and-what-they-do-not)).
None of them is echoed in the reports.

An order outside the profile is refused under one code, in `summary.json` and
on the terminal. The code keeps four different situations apart:

| Kind | Example | Code |
|------|---------|------|
| correct FIX, not covered by the profile | `54=2` Sell, `40=3` Stop, `38=100.5` | `unsupported_side`, `unsupported_ord_type`, `unsupported_quantity` |
| correct FIX, outside the profile's limits | `38=0`, `38=1001` over `max_qty`, a limit below `fill_price`, TIF `6` | `quantity_not_positive`, `quantity_above_max`, `limit_not_marketable`, `unsupported_time_in_force`, `missing_limit_price` |
| a required tag absent, or a value that is not valid FIX | | `missing_required_field`, `malformed_value` |
| the simulator failed to read the order | | no code: `internal_error`, ERROR |

A refused order is answered, then the session is ended. The broker sends one
terminal answer and only then its Logout:

- an `ExecutionReport` *Rejected* (`150=8`, `39=8`, `OrderID NONE`, `LeavesQty`,
  `CumQty` and `AvgPx` zero) carrying your `ClOrdID`, `Symbol`, `Side` and
  `OrderQty` (`38`, as you sent it), `OrdRejReason` (`103`) and the code as
  `Text` (`58`), when the order has a `ClOrdID`, a `Symbol`, a valid `Side`
  and a valid `OrderQty`, or a `CashOrderQty` (`152`) instead, in which case
  the report has no `38`. `OrdRejReason` is `11`
  (unsupported order characteristic) for `unsupported_*`, `3` (exceeds limit)
  for `quantity_above_max`, `13` (incorrect quantity) for
  `quantity_not_positive` and `unsupported_quantity`, and `99` (other)
  otherwise;
- otherwise a `BusinessMessageReject` (`372=D`, `45` the order's MsgSeqNum,
  `380=5` for `missing_required_field` or a missing or invalid `OrderQty`,
  `0` otherwise, `379` your `ClOrdID` if the order had one, and the code as
  `58`), since a valid `ExecutionReport` cannot be built without those
  fields.

Nothing is executed and nothing is echoed beyond the fields named above. The
answer is recorded as `refusal_sent` (or `refusal_not_sent` when the session
was not logged on throughout the hand-off) and in `summary.json` → `refusal`.
The evidence check `serve.refusal_sent` requires it to have been handed to a
logged-on session. The simulator result is FAIL, unchanged. If the answer
could not be sent at all, that is the simulator's failure: `internal_error`,
ERROR.

> Changed in this version: earlier versions refused an order with a Logout
> alone. The order is now answered first, with the reason in the answer.
> Whether the initiator receives or processes it is not observed.

Most invalid messages never reach the broker. QuickFIX validates every message
against the FIX 4.4 dictionary and answers with a session-level Reject (`35=3`)
first; `serve` counts that as a rejection (see below).

### Later orders

In this profile there is one order per run. A later NewOrderSingle is compared with the first
on its whole body as received, in raw bytes: every field, fields the
simulator does not otherwise model, and repeating groups at any depth. An
identifier alone proves nothing. The comparison has five outcomes, recorded
as `correspondence` in the `later_order` event:

| `correspondence` | Meaning | Decision |
|------------------|---------|----------|
| `identical` | every body field agrees | repeated delivery |
| `same_intent` | only `TransactTime` (`60`) differs: a resend may stamp it again | repeated delivery |
| `content_differs` | the same `ClOrdID` with any other difference | second order |
| `different_order` | a different or absent `ClOrdID` | second order |
| `unclassifiable` | a body could not be read | second order: lack of information is never taken for a repeat |

A **repeated delivery** is ignored, recorded and mentioned in a warning.
For a later order, `PossDupFlag` and `PossResend` are recorded and do not
change the outcome. On the run's **first** order they do: see
[Order origin](#order-origin-and-the-idempotency-boundary).
A **second order** is not executed, and it makes the run a FAIL
(`profile.single_order`). The event also lists `differing_fields` (the paths
of the fields that differ, never their values) and `transact_time_differs`.

The comparison covers one run only. Nothing is remembered between runs or
processes, so a run says nothing about an order seen by another one. An
order from a later FIX session of the same process is never compared: it is
not the run's (see
[The run's lifecycle](#the-runs-lifecycle-and-the-fix-sessions)).

### Supported messages

| Inbound | Handling |
|---------|----------|
| Logon | checked against the [sequence policy](#the-sequence-policy) before QuickFIX answers it |
| Logout, Heartbeat, TestRequest, ResendRequest, SequenceReset | QuickFIX's standard session handling. A ResendRequest is answered from the run's store |
| Reject (`3`) | counted; the run is a FAIL |
| NewOrderSingle (`D`) | as above |
| BusinessMessageReject (`j`) | counted; the run is a FAIL |
| any other application message (cancel, replace, …) | answered with BusinessMessageReject `380=3` (unsupported message type) and counted; the run is a FAIL |

Some messages never reach the broker: QuickFIX checks every incoming message
against the FIX 4.4 dictionary first, and answers one it refuses with a
session-level Reject (`35=3`) of its own, for example an `AcctIDSource`
(`660`) outside its enumeration (`373=5`). Every Reject the broker's engine
sends or receives is listed in `summary.json` → `session.session_rejects`
(and as a `session_message` event): its `RefSeqNum`, `RefMsgType`,
`RefTagID` and `SessionRejectReason`, with the reason's FIX name. `Text`
(`58`) is never copied. When the refused message was your order, the run's
warnings and the `serve.order_received` check say so, rather than leaving a
missing order unexplained. A Reject is evidence that QuickFIX handed it to
the session, not that it was delivered. A message refused before Logon, or
one that cannot be parsed at all, leaves no such record.

### BusinessMessageRejects from your initiator

Your application may refuse a report with a BusinessMessageReject (`35=j`).
Every run, in every profile, lists the BusinessMessageRejects of both
directions in `summary.json` → `session.business_message_rejects`, and as
`business_message_reject` events in `events.jsonl`: `RefSeqNum` (`45`),
`RefMsgType` (`372`), `BusinessRejectReason` (`380`) with its FIX name,
whether `BusinessRejectRefID` (`379`) and `Text` (`58`) were present. The
values of `379` and `58` come from your application and are never copied.
When your initiator sent any, the run's warnings say how many and what the
first one refers to.

For each one your initiator sent, `reference` says whether it could be tied
to a message this broker sent:

| `reference` | meaning |
|---|---|
| `confirmed` | `45` names an application message the broker handed to the same FIX session, its MsgType equals `372`, and `379`, if present, equals that message's ExecID, OrderID or ClOrdID. `referenced` gives the MsgType, MsgSeqNum and, for a report, its ExecID and OrderID |
| `conflicting` | `45` names a message the broker sent, but `372` or `379` does not agree with it |
| `unknown` | no `45`, no such message in this session, or the broker's record of what it sent no longer reaches that far (`reference_detail` says which) |

`reference` is only about which message was meant. A BusinessMessageReject
is your application's statement; it does not prove that the report was
wrong, and the broker does not judge it. In `new-then-fill` and
`session-only` any reject still makes the run a FAIL. In `scenario` it does
not change the result: a PASS means the broker did what the scenario says,
and the warning says that your application's acceptance of the reports is
not established. `external_business` stays `not_evaluated`. A message that
arrives after the run has closed its session is not seen.

Cancel, replace, partial fills and multi-order workflows are not part of
`new-then-fill`.

Repeating groups on the order (for example `Parties` with nested
`PartySubIDs`, or `NoTradingSessions`) and optional FIX 4.4 fields such as
`Currency`, `SecurityID`, `ExDestination`, `OrderCapacity`, `HandlInst`,
`SettlType` and `Text` are accepted when the dictionary allows them.
`summary.json` → `order.structure` describes the order as received: the
top-level tags, which of them the simulator does not model, the number of
entries of each group and the fields used in groups. Only the modelled fields
have their values recorded.

## FIX session sequence numbers

Every run starts a **new FIX session state**, and the broker accepts a Logon
only if it agrees with that state. This section is the contract an initiator
has to meet. The design is in `docs/adr/0006-serve-sequence-policy.md`.

### The fresh-store contract

Each run creates its own QuickFIX store under `<out>/quickfix/`. Nothing is
carried over from an earlier run or another process. When the acceptor
starts, the broker therefore expects incoming MsgSeqNum 1 and will send
outgoing MsgSeqNum 1. Both numbers are read from the session before the
first connection is taken and recorded in
`summary.json` → `session.sequence.initial`.

There is no way to configure a run to continue an earlier session, and no
permissive mode. A run that has to resume numbers from an earlier session
is outside what `serve` supports.

### The sequence policy

The policy is named `strict`. It is applied to every Logon of the run, in
the broker's `fromAdmin` callback. That is after QuickFIX's own session
checks and before QuickFIX answers the Logon, so before it could send a
ResendRequest. The Logon is compared with the session's **current**
expectation. For the run's first Logon that is the fresh store's 1/1.

| Logon | Decision | `reason` |
|-------|----------|----------|
| `34=1`, no `141` (or `141=N`) | accepted | `matches_expected` |
| `34=1`, `141=Y` | accepted: an agreed reset, both sides start at 1 | `reset_with_seq_num_1` |
| `34` above the expected number, no reset | **refused** | `msg_seq_num_mismatch` |
| `141=Y` with any `34` other than 1 | **refused** | `reset_requires_seq_num_1` |
| `789` (NextExpectedMsgSeqNum) present and not the broker's next outgoing number | **refused** | `next_expected_mismatch` |
| `789` present and equal to it | accepted if `34`/`141` are | as above |
| `34` absent or unreadable | **refused**; never assumed | `msg_seq_num_unreadable` |
| the session's numbers could not be read | **refused** | `session_state_unavailable` |
| any Logon after the run has already refused one | **refused**, even a good one | `run_already_refused` |

Two kinds of Logon never reach the policy:

- **`34` below the expectation.** QuickFIX refuses it itself ("MsgSeqNum too
  low"). On a fresh store this can only be `34=0`. It is recorded as
  `decided_by: fix_engine`, `reason: rejected_by_fix_engine`, with
  QuickFIX's Logout text as the detail. The Logon's own values are then
  `unavailable`, not invented.
- **CompIDs or BeginString that do not match the configuration.** QuickFIX
  closes the connection without telling the broker. The run ends with
  `logon_timeout` and names the identifiers that differ; see
  [When no session was established](#when-no-session-was-established).

A refused Logon is answered with one Logout (`35=5`), MsgSeqNum 1, whose
`Text` (`58`) is QuickFIX's `Rejected Logon Attempt: ` followed by the
reason, for example:

```
Rejected Logon Attempt: MsgSeqNum 5 does not match the expected 1: each run
starts a new FIX session state; log on with MsgSeqNum 1 or with
ResetSeqNumFlag=Y and MsgSeqNum 1
```

Then the connection is closed. No Logon answer, no ResendRequest and no
SequenceReset are sent, and nothing of the session is accepted. The run ends
at once with termination `logon_rejected` and result **ERROR**, and the
terminal says `Logon rejected: <reason>`. The FIX session was never
established (`session_ended_by: never_established`), so nothing can have
been executed. Every profile behaves the same: in `session-only` the hold
never starts, in `scenario` no script runs and the broker's book stays empty.

A refused Logon is not the same as no session. `logon_timeout` means that no
Logon was decided on within `timeouts_seconds.logon`: nobody connected, a
connection sent nothing, it closed before logging on, or QuickFIX dropped its
Logon by itself. `logon_rejected` means a
Logon arrived and was refused; the run does not wait out the logon timeout
after it. A Logon that was accepted stays accepted, even if the connection
drops at once and a later Logon is refused: that run ends as a session that
was lost, not as a refused one.

### When no session was established

The terminal and `summary.json` → `diagnosis` then say what is known. After a
Logon with another SenderCompID, for example:

```
What happened:
  No FIX session was established before the Logon timeout. Check the FIX engine logs for additional diagnostics.
  Expected from the client: FIX.4.4, SenderCompID SIM_INITIATOR, TargetCompID SIM_BROKER, on 127.0.0.1:49152
  A FIX message arrived for another session: not the expected SenderCompID (49)
```

The last line is one of these, from `summary.json` → `session.arrivals`:

| Last line | Observed |
|---|---|
| `A FIX message arrived for another session: not the expected ...` | a message whose BeginString or CompIDs are not the configured ones. Which ones differ is named; the values are not |
| `A FIX message for this session arrived, but the FIX engine did not accept it as a Logon` | for example a SendingTime that is malformed or far from this machine's clock. The reason is in `quickfix/log/` |
| `Check that the client connects to this address ...` | no complete FIX message was seen. That is not proof that nobody connected: a connection that sent nothing, or did not begin with a Logon, is not counted |

### Reset semantics

`ResetSeqNumFlag=Y` (`141=Y`) is honoured only together with `34=1`. That is
the only form in which both sides agree on the new numbers without anything
being retransmitted. QuickFIX resets the session state, the policy confirms
it, and the session continues from 1/1. `141=Y` is not accepted
unconditionally: with any other MsgSeqNum it is refused. A reset requested
later, by a SequenceReset (`35=4`), is QuickFIX's standard handling and is
counted in `session.sequence.observed`.

`serve` never resets its own numbers on Logon (`ResetOnLogon=N`). An
initiator that wants a clean start sends the reset itself.

### Persistent initiators

An initiator that keeps its store between runs (for example QuickFIX with a
`FileStore` and `ResetOnLogon=N`) logs on to its second run with the next
number from its own store. That Logon does not agree with the new run's
state and is refused, as above. Before this version, such a Logon was
accepted, the broker asked for a resend, and the initiator's replayed
messages could reach the run.

The three cases, for an initiator whose store would continue at N > 1:

| Case | Logon sent | Decision | Run |
|------|------------|----------|-----|
| persistent initiator **with an agreed reset** (`ResetOnLogon=Y`, or the engine's equivalent) | `34=1`, `141=Y` | accepted, `reset_with_seq_num_1` | the session starts at 1/1; the order is executed as usual |
| persistent initiator **without a reset** | `34=N`, no `141` | refused, `msg_seq_num_mismatch` | ERROR, `logon_rejected`; no ResendRequest, nothing executed |
| **reset requested with incompatible numbers** | `34=N`, `141=Y` | refused, `reset_requires_seq_num_1` | ERROR, `logon_rejected`; no ResendRequest, nothing executed |

A store cleared before the run sends `34=1` without `141`, which is the
plain `matches_expected` case.

Supported ways to run a persistent initiator against `serve`:

- reset on Logon (`ResetOnLogon=Y` in QuickFIX, or `141=Y` with `34=1` in
  any engine). The Logon is accepted with `reset_with_seq_num_1`;
- clear the initiator's store before each run, so it logs on with `34=1`.

Not supported: continuing an earlier session's numbers, a gap filled by
resend at Logon, and Logons that rely on NextExpectedMsgSeqNum to skip
numbers.

### Order origin and the idempotency boundary

Sequence numbers decide which session the broker takes. The **origin** of
the run's first order decides whether that order may be executed. It is
recorded in `summary.json` → `order.origin`:

| `origin` | When | Outcome |
|----------|------|---------|
| `confirmed` | the first order of the run's first session, without `PossDupFlag` or `PossResend` | checked against the profile as usual |
| `poss_dup` | the first order carries `43=Y` | **not executed, not refused**: ERROR |
| `poss_resend` | the first order carries `97=Y` | **not executed, not refused**: ERROR |
| `outside_run_session` | the order arrived in a later session (see below) | never the run's order; never executed |

An order marked as a possible duplicate, arriving before any fresh order, is
a copy of something this run never saw. Executing it could double an
execution made elsewhere. Refusing it would judge an order the broker cannot
place. So it is neither executed nor refused. The event
`order_origin_unconfirmed` records it, `order.origin_detail` says why, the
broker logs out, and the termination is `unconfirmed_order_origin` with
result **ERROR**. The broker engine enforces the same rule on its own: an
order whose origin is not confirmed cannot be accepted into its ledger.

After a confirmed order has been accepted, later orders in the same session
are handled as in [Later orders](#later-orders). A repeat with the same
content leaves one execution, whatever its flags. A different order is a
second order, never a second execution.

The boundary is the run:

- Within the run, an order already executed is never executed again, with
  or without `43`/`97`.
- An order from another run cannot reach this one through a resend: the
  persistent initiator's Logon is refused before any resend could be asked
  for.
- A **fresh** order (`34=1` Logon, no `43`/`97`) whose ClOrdID happens to
  equal one from an earlier run is a new order to this run and is executed.
  Nothing is remembered between runs, and `serve` cannot know about it.

### The run's lifecycle and the FIX session's

A run is one process with one store. The **run's session** is the first FIX
session established in it: the session between the run's first accepted
Logon and its end. Only that session carries the run's order. The run ends
when its session ends. That remains true when the initiator reconnects and
logs on again before the process has exited.

QuickFIX may accept such a later Logon if it agrees with the session's
current numbers (the policy compares with the current expectation, so a
reconnection continuing the numbers is accepted). The later session has no
meaning for the run. Its Logons are counted in
`session.sequence.later_logons`. Any order it sends is recorded in
`summary.json` → `orders_outside_run_session` and as an
`order_outside_run_session` event, with a warning, and is never executed.
That holds even if the run had not yet looked for an order when the later
order arrived. If the run's session ended without an order, the run is an
ERROR as before.

### Sequence evidence

`summary.json` → `session.sequence` records the policy and the state the
decision was made on. Every value is one of:

- **configured**: set by `serve` itself;
- **observed**: read from the session or the Logon;
- **derived**: computed by the policy from observed values;
- **unavailable**: not known. Written as `null`, never as 0, with `source`
  saying so.

| Key | Kind | Meaning |
|-----|------|---------|
| `policy` | configured | `strict` |
| `store` | configured | `new_per_run` |
| `initial.expected_incoming`, `initial.next_outgoing` | observed | the store's numbers before the first connection; `initial.source` is `observed` or `unavailable` |
| `logon.status` | derived | `accepted`, `rejected_by_policy`, `rejected_by_fix_engine` or `not_observed` |
| `logon.msg_seq_num`, `logon.reset_seq_num_flag`, `logon.next_expected_msg_seq_num` | observed | the run's first Logon as received; `null` when absent, or when the Logon never reached the broker (`logon.source: unavailable`) |
| `at_decision.expected_incoming`, `at_decision.next_outgoing` | observed | the session's numbers when the policy decided |
| `decision` | derived | `accepted`, `rejected` or `none` (no Logon) |
| `decided_by` | derived | `sequence_policy` or `fix_engine` |
| `reason` | derived | one of the reasons above, `rejected_by_fix_engine`, or `no_logon_observed` |
| `detail` | derived | the reason in words: the same text as the Logout's; bounded like other diagnostic text |
| `session_accepted` | derived | whether the run's session was established |
| `decision_event_id` | derived | the event that records the decision: `session_established` (whose context carries `sequence`), `logon_rejected`, or `null` |
| `later_logons.accepted`, `later_logons.rejected` | observed | Logons after the run's first |
| `observed.resend_requests_in/out`, `sequence_resets_in/out`, `gap_fills_in/out` | observed | the session's retransmission traffic over the whole run |
| `meaning` | configured | these rules, in one sentence |

`session.counters` also has `gap_fills_in` and `gap_fills_out`. The same
decision is written to `events.jsonl`: in the `session_established` event's
`sequence` context when accepted, as a `logon_rejected` event when refused.
Two evidence checks report it. `session.sequence_policy` holds when the
run's first Logon agreed with the new session state; it is present whenever
a Logon was decided on. `serve.order_origin_confirmed` holds when the run's
first order came from the run's own session without resend flags. The keys
hold numbers, flags and reason codes. `detail` is text written by `serve` or
by QuickFIX, never a value copied from the initiator, and it follows the
same bounds as other diagnostic text.

### Reproducing it

All of this can be reproduced locally with the test suite's own synthetic
initiators. Nothing outside `127.0.0.1` is involved:

```bash
ctest --test-dir build/gcc -R 'cli\.serve\.e2e\.(sequence-mismatch|persistent-reset|resend-first|session-only-mismatch)'
build/gcc/tests/integration/faulthex_integration_tests '[sequence]'
```

With an initiator of your own, start a run and log on once. Stop the
initiator without clearing its store, start a second run on the same port,
and log on again: the second Logon is refused with `msg_seq_num_mismatch`
and the run ends as an ERROR. Set `ResetOnLogon=Y` (or send `141=Y` with
`34=1`) and the same initiator is accepted.

## The session-only profile

`session-only` checks the session and nothing else: your initiator logs on,
the broker holds the session for `hold_seconds`, then sends its own Logout
and waits up to `logout` seconds for the answer.

```
initiator                                  serve
   | --- Logon (35=A) ------------------------> |
   | <------------------------ Logon (35=A) --- |   Session established
   |        heartbeats for hold_seconds         |   Holding the session for N s
   | <----------------------- Logout (35=5) --- |   Hold completed
   | --- Logout (35=5) -----------------------> |   Termination: hold_completed
```

Establishment, the hold and the close are three separate checks:

| Check | Kind | Holds when |
|-------|------|------------|
| `serve.session_established` | evidence | the configured initiator logged on |
| `session.hold_completed` | evidence | the session stayed established for the whole planned period |
| `session.closed_orderly` | evidence | the session ended with a Logout from the initiator, not a lost connection |
| `session.no_application_messages` | invariant | the initiator sent no application message |
| `protocol.nothing_was_rejected` | invariant | as for `new-then-fill` |

Outcomes:

| What happens | Termination | Result |
|--------------|-------------|--------|
| held, then the initiator answers the Logout | `hold_completed` | PASS |
| your own Logout before the hold is over | `initiator_logout` | ERROR: the hold was not completed, even though the Logout was orderly |
| the connection drops during the hold | `connection_lost` | ERROR |
| held, but the Logout is not answered | `broker_initiated_logout` | ERROR; `summary.json` → `hold.completed` still records the completed hold |
| no Logon in time | `logon_timeout` | ERROR |
| the Logon does not agree with the new session state | `logon_rejected` | ERROR: the session is never established and the hold never starts |
| an order (or any application message) arrives | `hold_completed` if held | FAIL: it is answered with BusinessMessageReject `380=3` and nothing is executed |
| Ctrl+C or SIGTERM | `interrupted` | ERROR; the broker first logs out, if a session is established |

`summary.json` → `hold` has `planned_seconds`, `held_ms` and `completed`;
`mandatory_reports` is empty. A PASS carries a warning: it shows that a FIX
session was established, held and closed, and nothing about the external
application's business logic. The external business verdict stays NOT
EVALUATED.

## Exit codes and output

| Exit | Simulator result | Meaning |
|------|------------------|---------|
| 0 | PASS | the simulator completed its profile |
| 1 | FAIL | the initiator violated the profile or the protocol: an incompatible order, a second order, an application message in `session-only`, a reject |
| 2 | ERROR | no verdict: cannot listen, a timeout, a refused Logon, a first order of unconfirmed origin, a connection lost before both reports were sent, an internal or artifact failure. In the `scenario` profile also a scenario file that cannot be read; then nothing listened |
| 64 | — | the command line, the configuration, the scenario's content or the output directory is unusable; nothing listened |

The other commands use the same numbers with small differences, for an `--out` directory
that cannot be created for example:
[exit codes by command](quickstart.md#exit-codes-by-command).

ERROR outranks FAIL: when evidence is missing, the run gives no verdict at
all.

In the `scenario` profile, a scenario with `expect` steps also judges your
application's cancel and replace requests. The exit code then follows the
overall **Result**: 1 when a client expectation failed (the request did not
come, came different, or came before the scenario's expected point), even
though the simulator passed; 2 when the run could not establish whether it
came (the session was lost during the window, the run was stopped). A run stopped
by a signal after every script has finished keeps the verdict it had, so it can end
with 0 and termination `interrupted`: see
[The observation window](scenarios.md#the-observation-window). The
terminal then also prints `Client expectations:`, a short diagnosis and
`Result:`. See [scenarios.md](scenarios.md#cancel-and-replace-on-request).

What the three results mean:

- **PASS**: the simulator did its whole part with a session it agreed on,
  and with an order that was the run's own. Nothing about your application.
- **FAIL**: the run's own session and order were established, and the
  initiator then did something the profile or the protocol does not allow.
- **ERROR**: no verdict about the initiator's order could be reached. A
  refused Logon and a first order of unconfirmed origin are ERRORs, not
  FAILs. The session was never agreed on, or the order cannot be placed, so
  there is nothing to judge.

The terminal ends with every check that did not hold, the termination, any
warnings, both verdicts and the artifact path:

```
Termination: initiator_logout
Simulator result: PASS
External business verdict: NOT EVALUATED
serve: the simulator completed new-then-fill (ended by initiator_logout)

Artifacts: runs/serve-001
```

## The port and readiness

A person connecting by hand wants a fixed port. A test wants any free one:

```json
"listen_port": 0
```

The operating system names a free port and FaultHex binds it. If another process
takes it in between, FaultHex tries the next one, up to eight times. All of this
is over before the run is ready; a run never changes its port later, and never
starts a scenario again. A fixed port is tried once and never replaced: if it is
taken, the run ends with exit code 2 and says so.

When the broker accepts connections, FaultHex does two things, in this order:

1. It writes `ready.json` into the output directory:

   ```json
   {
     "schema": "faulthex.ready/1",
     "address": "127.0.0.1",
     "port": 49152,
     "broker_comp_id": "SIM_BROKER",
     "initiator_comp_id": "SIM_INITIATOR"
   }
   ```

2. It prints one line, `Listening: 127.0.0.1:49152`, and flushes it, also into a
   file or a pipe.

Either is the signal to connect; no pause is needed after it. If the run cannot
listen or cannot write `ready.json`, there is no `Listening` line, and the run
ends with exit code 2.

- **Ready is not logged on.** Nobody has connected yet. Whether a session came
  about is in the result.
- **`ready.json` appears whole or not at all**, and never replaces a file. It
  stays after the run, as evidence that the run became ready. It does not say that
  the process still lives: watch the process too.
- **Wait for a signal of your own process.** A run into a used directory is
  refused, but an earlier run's `ready.json` is still there. Read the line from
  the process you started, or give `--out` a directory you have just made. Do not
  probe the port: somebody else may be listening on it.

`config.json` keeps the 0 you asked for. The port in use is in `ready.json`, in
`manifest.json` → `listen` (`requested_port`, `effective_port`, `attempts`) and in
`summary.json` → `session` (`requested_listen_port`, `effective_listen_port`). The
older `port` and `listen_port` there hold the port in use, or, if the run never
listened, the one that was asked for.

### From a test, without a helper

There are [helpers for Go and
pytest](https://github.com/MarvinParanoid/FaultHex/blob/main/helpers/README.md).
From anything else that can start a process, the whole of it is this, here in plain
Python:

```python
import json, os, subprocess

run = "runs/test-1"  # a new directory for each run
broker = subprocess.Popen(
    [os.environ["FAULTHEX_BIN"], "serve", "--config", "serve.json", "--scenario", "filled.json", "--out", run],
    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
output = ""
for line in broker.stdout:
    output += line
    if line.startswith("Listening: "):
        break
else:
    raise SystemExit(output)  # it ended before it listened, and says why

port = int(line.rsplit(":", 1)[1])
# connect your client to 127.0.0.1:port; let it trade and log out; check its own state

broker.communicate(timeout=60)  # above the time limits in serve.json
with open(f"{run}/summary.json") as file:
    summary = json.load(file)
assert broker.returncode == 0, [summary["summary"], *summary.get("diagnosis", [])]
```

If your test fails first, end the process with SIGTERM or Ctrl+C: it then writes
its evidence, with termination `interrupted`. Its exit code is 2, or the scenario's own
if every script had already finished. A process that is killed writes no
`summary.json`.

FaultHex does not watch the process that started it. If your test is killed, the
broker runs until its own time limits, or until the connection breaks, which is at
once if the FIX client lived in the test process.

## Two verdicts

**Simulator result** is about FaultHex. PASS means that the broker listened,
the session was established, one compatible order was accepted, the New and
the Filled reports were both handed to a logged-on FIX session, the broker
ledger recorded exactly one full execution at the profile's price, nobody
rejected anything, and the artifacts were written.

"Handed to a logged-on session" is checked explicitly. QuickFIX's send also
succeeds while the session is logged off: it stores the message for a later
resend and transmits nothing. `serve` takes the session's state before the
hand-off and as the FIX engine handed that very report over, while QuickFIX
held the session's lock for it. A report therefore counts as submitted only if
the session was logged on at both points (`handed_to_session`). A Logout your
initiator sends once it has the report does not change that. Otherwise
whether it was transmitted cannot be established either way. It is then
recorded as `submission_unconfirmed`, and the run is an ERROR, not a PASS.

Neither value is a delivery receipt. `handed_to_session` means that the FIX
engine accepted the report for a logged-on session. It does not mean that the
initiator received, accepted or applied it.

**External business verdict** is about your application, and in this mode it
is always **NOT EVALUATED**. `serve` does not see whether your application
received the reports, booked one fill or two, or ended with the right
position. A PASS is not evidence of any of that, and an elapsed observation
window is not either. There is no client ledger in a `serve` run, and none is
invented: `summary.json` has no `client_ledger` and no client or wire checks.

### Warnings

A run that did not end with your own Logout says so, even when the simulator
passed:

```
Termination: connection_lost
Warning: the session ended without a Logout: the connection was lost after both
reports were handed to the session; that the initiator received them is not established
Simulator result: PASS
```

Warnings are also written for an elapsed observation window and for repeated
deliveries. They are in `summary.json` under `warnings`.

The `scenario` profile has fewer of them: of the ways a session can end, only a lost
connection after a PASS adds a warning there. See
[Verdicts and artifacts](scenarios.md#verdicts-and-artifacts).

## Evidence

The directory given to `--out` must not exist or must be empty. A previous run
is never overwritten, and two runs cannot share one directory: the first takes
it, and the second is refused before it listens.

| File | Content |
|------|---------|
| `ready.json` | the address, port and CompIDs of a run that became ready; see [The port and readiness](#the-port-and-readiness) |
| `config.json` | the configuration as understood, normalised |
| `manifest.json` | `mode: serve`, the profile, the configuration's file name (not its path), the listen address with the requested and the effective port, the pinned dependencies and the QuickFIX patch stack, the dictionary |
| `events.jsonl` | every step as a numbered event (see below) |
| `summary.json` | the verdicts; `diagnosis`, the lines printed under `What happened:`, if there is something to explain; `termination` (`reason`, `session_ended_by`); `lifecycle`; `evidence.completeness`; the session (Logon details, `counters`, `sequence` and `arrivals`); the order as received with its `structure`, `order_id`, `origin` and `origin_detail`; `later_orders`; `orders_outside_run_session`; `refusal`; `hold`; `mandatory_reports` (ExecID and hand-off of New and Filled); every report issued with all its quantities and prices; the broker ledger; `text_encoding`; the warnings; every check with the events backing it |
| `quickfix/` | the acceptor's own store and logs: the exact FIX messages exchanged |

### What the artifacts contain, and what they do not

The structured artifacts (`config.json`, `manifest.json`, `events.jsonl`,
`summary.json`) and the terminal follow one policy:

- **Only modelled fields have their values recorded.** For the order these
  are `ClOrdID`, `Symbol`, `Side`, `OrdType`, `OrderQty`, `Price`,
  `TimeInForce` and `ExecInst`. Any other field (`Account` and
  `TransactTime` included), and every field in a repeating group, appears
  only as a tag number or a path in `order.structure` and
  `differing_fields`, never with its value. An optional modelled field that
  is absent is recorded as `null`, never as an empty value. One exception:
  when an order cannot be read, `order.unreadable` names the offending tag
  and quotes its value, bounded and escaped, because that value is the
  reason.
- **Nothing is masked, because nothing secret is accepted.** The
  configuration has no credential, password or key parameter. Unknown keys
  are refused, so none can be smuggled in. `manifest.json` names the
  configuration file, not its path.
- **Text is bounded and escaped** as described under
  [Text from the wire](#text-from-the-wire). Diagnostic text, such as a
  violation detail or an error, is bounded at 512 bytes. A refusal's `Text`
  (`58`) is the violation code, never wire text.
- **Events are bounded** at 16 KiB of context.

`quickfix/` is different. It is QuickFIX's own session store and message log:
every FIX message exchanged, byte for byte, including every field and value
your initiator sent. None of the guarantees above apply to it: it is neither
escaped, bounded nor reduced. It is kept because it is the only record of the
exact wire exchange. Treat a run directory as containing everything your
initiator sent, and send only synthetic data.

Events, in the order a run can record them: `serve_initializing`,
`port_taken` (an automatic port that was taken before it was bound),
`listening` or `listen_failed`, `ready_failed`, `state_changed` (every transition),
`session_established`, `logon_timeout`, `logon_rejected`, `order_received`,
`order_origin_unconfirmed`,
`order_accepted` or `order_not_accepted`, `profile_violation`,
`refusal_sent`, `refusal_not_sent` or `refusal_send_failed`, `report_sent`,
`report_not_sent` or `report_send_failed` (New, then Filled),
`execution_recorded` or `execution_not_recorded`, `later_order`,
`order_outside_run_session`,
`order_timeout`, `session_ended_before_order`, `observation_window_elapsed`,
`hold_started`, `hold_completed`, `hold_cut_short`, `hold_interrupted`,
`broker_logout_requested` or `broker_logout_failed`, `logout_unanswered`,
`session_closed` and `serve_complete`.

Each line of `events.jsonl` is one JSON object with exactly these keys:
`event_id` (1, 2, 3, … in the order written), `type` (one of the names
above), `utc` (`YYYYMMDD-HH:MM:SS.sss`), `elapsed_ms` (since the run
started) and `context` (an object whose keys depend on the type, for
example `from`, `to` and `allowed` for `state_changed`). Every event id that a
check (`checks[].evidence`) or `lifecycle` refers to exists in the journal
exactly once. An event context larger than 16 KiB is replaced by
`{"oversized": true, "context_bytes": N}`.

`summary.json` → `session.counters` counts what the engine saw and sent:
Logons and Logouts (each direction), application messages in, out, requested
and resent, session and business rejects each way, unsupported messages,
Heartbeats, TestRequests, ResendRequests, SequenceResets and GapFills
(SequenceResets with `123=Y`) each way. `session.sequence` is described
under [Sequence evidence](#sequence-evidence).

`summary.json` → `evidence.completeness` is `complete` (every event was
written and the journal closed), `incomplete` (an event or the journal itself
failed; `journal.complete` fails and the run is an ERROR) or `unknown` (the
journal writer did not finish in time, so what reached the files is not
known). A process that was killed leaves no summary at all.

### Text from the wire

FIX values are bytes; the artifacts are UTF-8 JSON. A value taken from the
wire is written as it is when it is well-formed UTF-8, and otherwise with
visible escapes:

- a byte that is not part of well-formed UTF-8 (strict: no overlong forms, no
  surrogates, nothing above U+10FFFF) → `\xHH`;
- a C0 control character or DEL → `\xHH`;
- the backslash itself → `\x5C`.

Escaping the backslash keeps the representation one-to-one: two different
values never produce the same text, a value that merely looks like an escape
keeps its identity, and a genuine U+FFFD stays distinct from an invalid byte.
A value longer than 128 bytes (512 for diagnostic detail) is cut at a
character boundary and marked with the number of bytes left out. A cut value
no longer identifies anything, and the summary says which fields were cut.
`summary.json` → `text_encoding` states the rule and lists `escaped_fields`
and `truncated_fields`; a warning is written when any field was escaped or
cut. Business identities are always compared on the original bytes, never on
this text.

The checks:

| Check | Kind | Holds when |
|-------|------|------------|
| `serve.listening` | evidence | the acceptor bound the configured port, or a free one for port 0, and `ready.json` was written |
| `session.sequence_policy` | evidence | the run's first Logon agreed with the new session state (present when a Logon was decided on) |
| `serve.session_established` | evidence | the configured initiator logged on |
| `serve.order_received` | evidence | a NewOrderSingle reached the broker |
| `serve.order_origin_confirmed` | evidence | the run's first order came from the run's own session, without `PossDupFlag` or `PossResend` |
| `profile.order_compatible` | invariant | the first order satisfies the profile |
| `serve.order_accepted` | evidence | the broker ledger accepted it |
| `serve.acknowledgement_sent` | evidence | the FIX engine accepted New for a logged-on session (submission, not delivery) |
| `serve.execution_recorded` | evidence | the ledger recorded the full execution |
| `serve.execution_sent` | evidence | the FIX engine accepted Filled for a logged-on session (submission, not delivery) |
| `broker.execution_consistent` | invariant | one execution, in full, at `fill_price` |
| `profile.single_order` | invariant | no second order |
| `protocol.nothing_was_rejected` | invariant | no session or business reject either way, no unsupported message |
| `serve.refusal_sent` | evidence | a refused order: the FIX engine accepted the terminal answer for a logged-on session |
| `serve.run_completed` | evidence | not interrupted, no internal error |
| `serve.lifecycle_consistent` | evidence | every lifecycle transition is one the profile allows |
| `journal.complete` | evidence | every event was written |

A failed invariant is a FAIL; missing evidence is an ERROR. Checks for steps
the run never reached are left out rather than reported either way.

## Changes during development

`serve` is new in 0.2.0-alpha.1. This section is for readers of development
builds of this branch before the release; it lists the behaviours that changed
on the way.

The configuration format, the exit codes, the `new-then-fill` profile and
every existing `summary.json` key keep their meaning. New keys are additive.
Eight behaviours changed on purpose. C5–C8 come with the sequence policy:

| | Change | Before | Now |
|-|--------|--------|-----|
| C1 | a later order with the same `ClOrdID` and the same modelled fields, but a different unmodelled field (for example `Account`, or a field inside a repeating group) | a repeated delivery | a second order: FAIL (`profile.single_order`) |
| C2 | a refused first order | Logout only | ExecutionReport *Rejected* (or BusinessMessageReject), then Logout |
| C3 | the journal | step events only | also a `state_changed` event at every transition; the step events and their order are unchanged |
| C4 | text from the wire that is not well-formed UTF-8 | the journal failed and no `summary.json` was written (ERROR) | escaped as `\xHH`, the run is classified normally, and `text_encoding` says which fields were escaped |
| C5 | a Logon above the expected MsgSeqNum without a reset, or `141=Y` with MsgSeqNum other than 1 (for example a persistent initiator's second run) | accepted; the broker sent a ResendRequest; the run often ended with a misleading `order_timeout` | refused before it is answered: Logout with the reason, no ResendRequest, `logon_rejected`, ERROR |
| C6 | the run's first order carries `PossDupFlag=Y` or `PossResend=Y` | executed; PASS possible | not executed, not refused: `unconfirmed_order_origin`, ERROR |
| C7 | an order from a later FIX session of the same process | could be taken as the run's order and executed | never executed; recorded in `orders_outside_run_session` with a warning |
| C8 | `session-only` with a Logon that does not agree | the session was confirmed; PASS possible | `logon_rejected`, ERROR |

## Limits of this version

Of the two profiles described here; the `scenario` profile has
[its own](scenarios.md#limits-of-this-version).

- One session, one order, two profiles, Buy only, Market and Limit, whole
  shares, one complete fill at a fixed price. No market, no matching, no
  partial fills, no cancel or replace.
- FIX 4.4 only, against the stock dictionary, with validation on.
- `127.0.0.1` only. No TLS, no authentication, no real credentials.
- Each run starts with a fresh session store in its own directory. Nothing
  persists from one run to the next, and orders are compared within one run
  only. A run cannot continue an earlier session's sequence numbers. An
  initiator that keeps its store must reset on Logon. See
  [Persistent initiators](#persistent-initiators).
- On Windows, closing the console window gives the run a few seconds to end
  in order and write its artifacts; Windows does not wait longer. Prefer
  Ctrl+C.
- No relay and no fault injection in this mode: `serve` is the broker of a
  demo without the rest of it. See `docs/adr/0004-serve-broker-only.md`.

## Troubleshooting

| Symptom | Likely cause |
|---------|--------------|
| `cannot listen on 127.0.0.1:PORT` | the port is in use; stop the other process, choose another `listen_port`, or use 0 |
| `ready.json could not be written` | the output directory is not writable, the disk is full, or another program put a file of that name there |
| exit 64, `already exists and is not empty` | `--out` names a previous run; choose a new directory |
| `logon_timeout` although the initiator connected | the lines under `What happened:` name CompIDs or a BeginString that differ, or say that QuickFIX dropped the Logon; then `quickfix/log/` has the reason. See [When no session was established](#when-no-session-was-established) |
| `logon_rejected`, `MsgSeqNum N does not match the expected 1` | the initiator's store continues from an earlier session. Clear it, or reset on Logon (`ResetOnLogon=Y`, or `141=Y` with `34=1`). `summary.json` → `session.sequence` has the numbers |
| `logon_rejected`, `ResetSeqNumFlag=Y requires MsgSeqNum 1` | the initiator sends the reset flag but keeps its old MsgSeqNum; a reset Logon must carry `34=1` |
| `logon_rejected`, `next_expected_mismatch`, `NextExpectedMsgSeqNum 2 does not match the broker's next MsgSeqNum 1` | the initiator's Logon carries `789` one above the broker's next outgoing number. On a fresh session that number is 1. Some initiators send 2 there when told to send NextExpectedMsgSeqNum; that is the initiator's setting to check |
| `logon_rejected`, `rejected_by_fix_engine`, `MsgSeqNum too low` | the Logon's MsgSeqNum is below the expected one (on a fresh store: 0). QuickFIX refused it before the broker saw it |
| `unconfirmed_order_origin` | the initiator marked its first order as a possible duplicate or resend (`43=Y` or `97=Y`). Send a fresh order without either flag |
| a warning that an order arrived after the run's session had ended | the initiator logged on again after its session ended and sent an order. That order is not the run's; start a new run |
| a Reject `35=3` instead of reports | the order failed dictionary validation: a missing required field (`TransactTime`, `OrdType`, `Side`, …), a value the dictionary does not define, or a user-defined field with `allow_user_defined_fields: false`. `quickfix/log/*.messages.current.log` has the reason (`58=`) |
| a Reject for SendingTime accuracy | the clocks differ by more than QuickFIX's tolerance; set `check_latency: false` for a test machine with a skewed clock |
| `observation_window_elapsed` | the initiator did not log out within `logout` seconds of Filled. Not an error; a warning says so |
| `profile_violation` | `summary.json` → `order.violation` has the code and the detail; `refusal` has the answer that was sent |
| `session-only` ends in ERROR with `initiator_logout` | the initiator logged out before `hold_seconds` were over; it should wait for the broker's Logout |
