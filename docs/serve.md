# `faulthex serve` — a broker for your own initiator

`faulthex serve` runs FaultHex's simulated broker alone: a FIX 4.4 acceptor on
`127.0.0.1` that waits for **your** synthetic initiator to log on, takes one
order, answers it with an `ExecutionReport` *New* and an `ExecutionReport`
*Filled*, and waits for your Logout. It writes what it did, with evidence, to
a run directory.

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
| `profile.name` | `"new-then-fill"`, the only profile |
| `profile.accept.sides` | `["buy"]`; Buy is the only side |
| `profile.accept.ord_types` | any non-empty subset of `"market"`, `"limit"` |
| `profile.accept.max_qty` | whole shares, decimal string, 1 – 10^12 |
| `profile.fill_price` | positive decimal string, at most two decimals |
| `timeouts_seconds.logon` | 1–86400: from listening to the initiator's Logon |
| `timeouts_seconds.order` | 1–86400: from Logon to the first order |
| `timeouts_seconds.logout` | 1–86400: from the *Filled* report to the initiator's Logout |

The output directory is not part of the configuration. Each run gets its own
directory through `--out`.

## Lifecycle

```
initializing → listening → waiting for Logon → waiting for an order
  → order accepted → acknowledged (New) → filled (Filled) → waiting for Logout → done
```

Any state can end the run early, and every run ends with exactly one
termination reason:

| Termination | When |
|-------------|------|
| `initiator_logout` | you logged out after the reports: the normal end |
| `broker_initiated_logout` | the broker ended a session that was still logged on |
| `observation_window_elapsed` | no Logout within `logout` seconds of *Filled*; the broker logged out |
| `logon_timeout` | nobody logged on within `logon` seconds |
| `order_timeout` | logged on, but no order within `order` seconds; the broker logged out |
| `connection_lost` | the session ended without a Logout (reconnecting and logging on again does not resume it) |
| `profile_violation` | the first order is not one the profile takes; the broker logged out |
| `internal_error` | the simulator itself could not continue (port in use, a send refused, …) |
| `interrupted` | Ctrl+C or SIGTERM; artifacts are still written |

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

`ExecInst`, `Account`, a `Parties` group and user-defined fields are accepted
and recorded. They are not echoed in the reports.

An order outside the profile is refused under one code, in `summary.json` and
on the terminal. The code keeps four different situations apart:

| Kind | Example | Code |
|------|---------|------|
| correct FIX, not covered by the profile | `54=2` Sell, `40=3` Stop, `38=100.5` | `unsupported_side`, `unsupported_ord_type`, `unsupported_quantity` |
| correct FIX, outside the profile's limits | `38=0`, `38=1001` over `max_qty`, a limit below `fill_price`, TIF `6` | `quantity_not_positive`, `quantity_above_max`, `limit_not_marketable`, `unsupported_time_in_force`, `missing_limit_price` |
| a required tag absent, or a value that is not valid FIX | | `missing_required_field`, `malformed_value` |
| the simulator failed to read the order | | no code: `internal_error`, ERROR |

Most invalid messages never reach the broker. QuickFIX validates every message
against the FIX 4.4 dictionary and answers with a session-level Reject (`35=3`)
first; `serve` counts that as a rejection (see below).

### Later orders

There is one order per run. After it:

- **the same order again** (same `ClOrdID`, same content, a resend with
  `PossDupFlag` included) is a repeated delivery. It is ignored, recorded and
  mentioned in a warning;
- **anything else**, including the same `ClOrdID` with a different quantity,
  is a second order. It is not executed, and it makes the run a FAIL
  (`profile.single_order`).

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

## Exit codes and output

| Exit | Simulator result | Meaning |
|------|------------------|---------|
| 0 | PASS | the simulator completed its profile |
| 1 | FAIL | the initiator violated the profile or the protocol: an incompatible order, a second order, a reject |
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
| `events.jsonl` | every step as a numbered event: `listening`, `session_established`, `order_received`, `order_accepted`, `report_sent` (New), `execution_recorded`, `report_sent` (Filled), `later_order`, `serve_complete`, … |
| `summary.json` | the verdicts, the termination, the session (Logon details and counters), the order as received with its `order_id`, `mandatory_reports` (ExecID and hand-off of New and Filled), every report issued with all its quantities and prices, the broker ledger, the warnings, every check with the events backing it |
| `quickfix/` | the acceptor's own store and logs: the exact FIX messages exchanged |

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
| `serve.run_completed` | evidence | not interrupted, no internal error |
| `journal.complete` | evidence | every event was written |

A failed invariant is a FAIL; missing evidence is an ERROR. Checks for steps
the run never reached are left out rather than reported either way.

## Limits of this version

- One session, one order, one profile, Buy only, Market and Limit, whole
  shares, one complete fill at a fixed price. No market, no matching, no
  partial fills, no cancel or replace.
- FIX 4.4 only, against the stock dictionary, with validation on.
- `127.0.0.1` only. No TLS, no authentication, no real credentials.
- Each run starts with a fresh session store in its own directory. Nothing
  persists from one run to the next.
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
| `profile_violation` | `summary.json` → `order.violation` has the code and the detail |
