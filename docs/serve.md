# `faulthex serve` — a broker for your own initiator

`faulthex serve` runs FaultHex's simulated broker alone: a FIX 4.4 acceptor on
`127.0.0.1` that waits for **your** synthetic initiator to log on, takes one
order, answers it with an `ExecutionReport` *New* and an `ExecutionReport`
*Filled*, and waits for your Logout. It writes what it did, with evidence, to
a run directory.

Two profiles are available. `new-then-fill`, described first, takes one
order and fills it. `session-only` executes nothing: it establishes the
session, holds it for a planned period and closes it; see
[The session-only profile](#the-session-only-profile).

It is the counterpart of `faulthex demo`. A demo runs both sides itself — the
client engine, the relay with its fault, the broker — and can therefore judge
the client. `serve` runs the broker only. What your application did with the
reports happens in your process, where FaultHex cannot see it, so `serve`
judges **the simulator** and reports the business outcome as
**NOT EVALUATED**. See [Two verdicts](#two-verdicts).

> Synthetic, local and trusted only. `serve` listens on the loopback address
> and nowhere else. Use made-up identifiers, accounts and parties: everything
> exchanged is stored in the run directory. There is no authentication and no
> support for real credentials.

## Quick start

From a build:

```bash
./build/gcc/src/faulthex serve \
  --config examples/serve/new-then-fill.json \
  --out runs/serve-001
```

From an installed kit (`cmake --install … --component faulthex --prefix <dir>`):

```bash
<dir>/bin/faulthex serve \
  --config <dir>/share/doc/faulthex/examples/serve/new-then-fill.json \
  --out runs/serve-001
```

On Windows the binary is `faulthex.exe`, and both commands work the same way
from `cmd.exe` or PowerShell.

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
faulthex serve: configuration cfg.json: session.listen_port must be between 1 and 65535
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
| `session.listen_port` | 1–65535, on `127.0.0.1` only |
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
| `internal_error` | the simulator itself could not continue (port in use, a send refused, …) |
| `interrupted` | Ctrl+C or SIGTERM (on Windows also Ctrl+Break and closing the console window); artifacts are still written |

`summary.json` → `termination.session_ended_by` says separately how the FIX
session itself ended: `initiator_logout`, `broker_logout_answered`,
`broker_logout_unanswered`, `connection_lost` or `never_established`.

### The order

The first NewOrderSingle decides the run. It is accepted if:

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
  `CumQty` and `AvgPx` zero) carrying your `ClOrdID`, `Symbol` and `Side`,
  `OrdRejReason` (`103`) and the code as `Text` (`58`), when the order has a
  `ClOrdID`, a `Symbol` and a valid `Side`. `OrdRejReason` is `11`
  (unsupported order characteristic) for `unsupported_*`, `3` (exceeds limit)
  for `quantity_above_max`, `13` (incorrect quantity) for
  `quantity_not_positive` and `unsupported_quantity`, and `99` (other)
  otherwise;
- otherwise a `BusinessMessageReject` (`372=D`, `45` the order's MsgSeqNum,
  `380=5` for `missing_required_field`, `0` otherwise, and the code as `58`),
  since an `ExecutionReport` cannot be correlated without those fields.

Nothing is executed and nothing is echoed beyond the identifying fields. The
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

There is one order per run. A later NewOrderSingle is compared with the first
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

A **repeated delivery** is ignored, recorded and mentioned in a warning
(`PossDupFlag` and `PossResend` are recorded and do not change the outcome).
A **second order** is not executed, and it makes the run a FAIL
(`profile.single_order`). The event also lists `differing_fields` (the paths
of the fields that differ, never their values) and `transact_time_differs`.

The comparison covers one run only. Nothing is remembered between runs or
processes, so a run says nothing about an order seen by another one.

### Supported messages

| Inbound | Handling |
|---------|----------|
| Logon, Logout, Heartbeat, TestRequest, ResendRequest, SequenceReset | QuickFIX's standard session handling. A ResendRequest is answered from the run's store |
| Reject (`3`) | counted; the run is a FAIL |
| NewOrderSingle (`D`) | as above |
| BusinessMessageReject (`j`) | counted; the run is a FAIL |
| any other application message (cancel, replace, …) | answered with BusinessMessageReject `380=3` (unsupported message type) and counted; the run is a FAIL |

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
| an order (or any application message) arrives | `hold_completed` if held | FAIL: it is answered with BusinessMessageReject `380=3` and nothing is executed |
| Ctrl+C or SIGTERM | `interrupted` | ERROR; the broker logs out first |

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
| 2 | ERROR | no verdict: cannot listen, a timeout, a connection lost before both reports were sent, an internal or artifact failure |
| 64 | — | the command line, the configuration or the output directory is unusable; nothing listened |

ERROR outranks FAIL: when evidence is missing, the run gives no verdict at
all.

The terminal ends with every check that did not hold, the termination, any
warnings, both verdicts and the artifact path:

```
Termination: initiator_logout
Simulator result: PASS
External business verdict: NOT EVALUATED
serve: the simulator completed new-then-fill (ended by initiator_logout)

Artifacts: runs/serve-001
```

## Two verdicts

**Simulator result** is about FaultHex. PASS means that the broker listened,
the session was established, one compatible order was accepted, the New and
the Filled reports were both handed to a logged-on FIX session, the broker
ledger recorded exactly one full execution at the profile's price, nobody
rejected anything, and the artifacts were written.

"Handed to a logged-on session" is checked explicitly. QuickFIX's send also
succeeds while the session is logged off: it stores the message for a later
resend and transmits nothing. `serve` sees the session's state only before
and after the hand-off. A report therefore counts as submitted only if the
session was logged on at both points (`handed_to_session`). Otherwise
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

## Evidence

The directory given to `--out` must not exist or must be empty. A previous run
is never overwritten, and two runs cannot share one directory: the first takes
it, and the second is refused before it listens.

| File | Content |
|------|---------|
| `config.json` | the configuration as understood, normalised |
| `manifest.json` | `mode: serve`, the profile, the configuration's file name (not its path), the listen address, the pinned dependencies and the QuickFIX patch stack, the dictionary |
| `events.jsonl` | every step as a numbered event (see below) |
| `summary.json` | the verdicts; `termination` (`reason`, `session_ended_by`); `lifecycle`; `evidence.completeness`; the session (Logon details and `counters`); the order as received with its `structure` and `order_id`; `later_orders`; `refusal`; `hold`; `mandatory_reports` (ExecID and hand-off of New and Filled); every report issued with all its quantities and prices; the broker ledger; `text_encoding`; the warnings; every check with the events backing it |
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
`listening` or `listen_failed`, `state_changed` (every transition),
`session_established`, `logon_timeout`, `order_received`,
`order_accepted` or `order_not_accepted`, `profile_violation`,
`refusal_sent`, `refusal_not_sent` or `refusal_send_failed`, `report_sent`,
`report_not_sent` or `report_send_failed` (New, then Filled),
`execution_recorded` or `execution_not_recorded`, `later_order`,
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
Heartbeats, TestRequests, ResendRequests and SequenceResets each way.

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
| `serve.listening` | evidence | the acceptor bound the configured port |
| `serve.session_established` | evidence | the configured initiator logged on |
| `serve.order_received` | evidence | a NewOrderSingle reached the broker |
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

## Changes from the previous version

The configuration format, the exit codes, the `new-then-fill` profile and
every existing `summary.json` key keep their meaning. New keys are additive.
Four behaviours changed on purpose:

| | Change | Before | Now |
|-|--------|--------|-----|
| C1 | a later order with the same `ClOrdID` and the same modelled fields, but a different unmodelled field (for example `Account`, or a field inside a repeating group) | a repeated delivery | a second order: FAIL (`profile.single_order`) |
| C2 | a refused first order | Logout only | ExecutionReport *Rejected* (or BusinessMessageReject), then Logout |
| C3 | the journal | step events only | also a `state_changed` event at every transition; the step events and their order are unchanged |
| C4 | text from the wire that is not well-formed UTF-8 | the journal failed and no `summary.json` was written (ERROR) | escaped as `\xHH`, the run is classified normally, and `text_encoding` says which fields were escaped |

## Limits of this version

- One session, one order, two profiles, Buy only, Market and Limit, whole
  shares, one complete fill at a fixed price. No market, no matching, no
  partial fills, no cancel or replace.
- FIX 4.4 only, against the stock dictionary, with validation on.
- `127.0.0.1` only. No TLS, no authentication, no real credentials.
- Each run starts with a fresh session store in its own directory. Nothing
  persists from one run to the next, and orders are compared within one run
  only.
- On Windows, closing the console window gives the run a few seconds to end
  in order and write its artifacts; Windows does not wait longer. Prefer
  Ctrl+C.
- No relay and no fault injection in this mode: `serve` is the broker of a
  demo without the rest of it. See `docs/adr/0004-serve-broker-only.md`.

## Troubleshooting

| Symptom | Likely cause |
|---------|--------------|
| `cannot listen on 127.0.0.1:PORT` | the port is in use; choose another `listen_port` |
| exit 64, `already exists and is not empty` | `--out` names a previous run; choose a new directory |
| `logon_timeout` although the initiator connected | CompIDs or BeginString differ from the configuration: QuickFIX drops a Logon for an unknown session before the broker hears of it. See `quickfix/log/GLOBAL.event.current.log` |
| the session starts with a ResendRequest | the initiator's sequence numbers continue from an earlier session; start at 1 or send `ResetSeqNumFlag=Y` |
| a Reject `35=3` instead of reports | the order failed dictionary validation: a missing required field (`TransactTime`, `OrdType`, `Side`, …), a value the dictionary does not define, or a user-defined field with `allow_user_defined_fields: false`. `quickfix/log/*.messages.current.log` has the reason (`58=`) |
| a Reject for SendingTime accuracy | the clocks differ by more than QuickFIX's tolerance; set `check_latency: false` for a test machine with a skewed clock |
| `observation_window_elapsed` | the initiator did not log out within `logout` seconds of Filled. Not an error; a warning says so |
| `profile_violation` | `summary.json` → `order.violation` has the code and the detail; `refusal` has the answer that was sent |
| `session-only` ends in ERROR with `initiator_logout` | the initiator logged out before `hold_seconds` were over; it should wait for the broker's Logout |
