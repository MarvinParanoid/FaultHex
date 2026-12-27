# Scenarios: a declarative broker for `faulthex serve`

The `scenario` profile of `faulthex serve` makes the simulated broker follow
a script you write: which orders it expects, and what it does with each one,
step by step: acknowledge, execute in parts, reject, hold, cancel, expire,
with delays between steps. The broker works out every FIX field itself:
order and execution ids, CumQty, LeavesQty, AvgPx and the statuses. A
scenario never writes FIX fields.

Everything about the session (the loopback acceptor, CompIDs, sequence
numbers, Logon checks, artifacts) is as described in [serve.md](serve.md).
Only synthetic sessions on the local machine are in scope.

## Running one

A scenario run takes two files: a configuration whose profile is
`scenario`, and the scenario itself.

```sh
faulthex scenario validate new-partial-filled.json --config serve-scenario.json
faulthex serve --config serve-scenario.json --scenario new-partial-filled.json --out run1
```

`faulthex` stands for the program you [built](quickstart.md#1-get-the-program);
from another directory, use its path and the files' paths. In an automated test
a helper starts it for you: see
[quickstart.md](quickstart.md#5-write-an-automated-test).

The configuration of the scenario profile names the profile only, and has
three timeouts:

```json
"profile": { "name": "scenario" },
"timeouts_seconds": { "logon": 600, "scenario": 600, "logout": 60 }
```

| Timeout    | Counts from                     | Ends when                                  |
|------------|---------------------------------|--------------------------------------------|
| `logon`    | the start                       | the initiator's Logon is accepted          |
| `scenario` | the accepted Logon              | every script has finished its last step    |
| `logout`   | the broker's Logout             | the initiator answers it                   |

`faulthex scenario validate` checks a file without listening or writing
anything. With `--config` it also checks the timeouts. Every problem is
reported with its JSON path, for example
`$.orders[0].steps[2].trade.qty: error: trades add up to 120, above the
matched order qty 100`. Exit codes: 0 valid (warnings may be printed), 2 a
file cannot be read, 64 invalid. `faulthex serve --scenario` runs the same
validation before it listens.

## Examples

The examples are in `examples/scenarios/` in the sources and in
`share/doc/faulthex/examples/scenarios/` in a kit. `serve-scenario.json` is
a configuration for them; change `listen_port`, `sender_comp_id` and
`target_comp_id` to what your initiator uses. Take the one closest to your case
and change it.

| File | The broker | Send | Check in your application |
|---|---|---|---|
| `market-buy-fill.json` | fills in full at 100.00 | a market buy | Filled, one execution |
| `limit-sell-fill.json` | fills in full at the order's limit | a limit sell | Filled at your limit price, position reduced |
| `new-partial-filled.json` | fills 40 @ 100.00, then the rest @ 101.00 | an order for 100 | Filled 100, average 100.6, two executions |
| `partials-different-prices.json` | fills three times 100, at 100.00, 100.01 and 100.02 | an order for 300 | Filled 300, average 100.01, three executions |
| `explicit-reject.json` | rejects the order, with a text | any order | Rejected, nothing booked, the text kept. The run is a PASS |
| `partial-then-venue-cancel.json` | fills 40 @ 10.00, then cancels the rest by itself | a limit buy for 100 | Canceled with 40 booked, and no second execution |
| `new-hold.json` | acknowledges and never fills | any order, then your Logout | the order stays open; what your application does about it |
| `delayed-execution.json` | fills 5 seconds after the acknowledgement | any order | the state in between, your own timeouts |
| `two-sequential-orders.json` | fills the first order, fills 10 of the second and leaves it open | two orders, the second for more than 10 | the two orders do not mix |
| `cross-sequence.json` | fills four orders in full | buy 100, buy 100, sell 50, sell 150 | the position after each fill; 0 at the end |
| `fast-ci.json` | fills in full at 100.00 and waits for your Logout | any buy, then your Logout | Filled, one execution. For automated clients: see [Short runs in CI](#short-runs-in-ci) |

There is no example file for an expiry; the step is
[`{ "expire": {} }`](#steps), in the place of `cancel`.

Four more, already set up for automated tests, are in the repository with
[complete Go and Python tests](https://github.com/MarvinParanoid/FaultHex/blob/main/examples/integration/README.md).

## The file

```json
{
  "schema": "faulthex.scenario/1",
  "name": "new-partial-filled",
  "description": "New, then 40 @ 100.00, then the rest @ 101.00.",
  "orders": [
    { "id": "o1",
      "match": { "qty": "100" },
      "steps": [
        { "ack": {} },
        { "trade": { "qty": "40", "px": "100.00" }, "after_ms": 500 },
        { "trade": { "qty": "rest", "px": "101.00" }, "after_ms": 500 }
      ] }
  ],
  "unmatched_orders": "reject",
  "on_unexpected": "reject",
  "end": { "after_last_step_ms": 1000, "logout": "broker" }
}
```

Unknown keys are refused, and so are duplicate keys. Quantities and prices
are decimal strings (`"100"`, `"100.50"`), never JSON numbers, so nothing is
rounded on the way in.

| Key                | Required | Meaning                                                              |
|--------------------|----------|----------------------------------------------------------------------|
| `schema`           | yes      | `"faulthex.scenario/1"`                                              |
| `name`             | yes      | 1–64 characters: letters, digits, `-`, `_`, `.`                      |
| `description`      | no       | text for people, printable ASCII, up to 1024 characters              |
| `orders`           | yes      | 1–64 scripts, one per order the broker expects                       |
| `unmatched_orders` | no       | `reject` (default) or `end_run`: an order no free script takes      |
| `on_unexpected`    | no       | `reject` (default) or `end_run`: an application message the scenario does not handle |
| `end`              | no       | `after_last_step_ms` (default 1000) and `logout`: `broker` (default) or `await_initiator` |

### Scripts

Each script has an `id` (up to 32 characters), an optional `match`, and
1–32 `steps`.

A received NewOrderSingle is bound to the **first** script, in file order,
that has no order yet and whose `match` it satisfies. `match` takes any of
`side` (`buy`, `sell`), `ord_type` (`market`, `limit`), `symbol`, `qty`,
`limit_px` and `tif` (`day`, `gtc`, `ioc`, `fok`; an order without
TimeInForce is `day`). A missing criterion matches any value. When an
earlier script would take every order a later one takes, validation warns:
put narrower scripts first.

An order no free script takes is answered with an ExecutionReport Rejected
(OrdRejReason 99, Text `no_matching_script`). With
`"unmatched_orders": "end_run"` the broker then also ends the run.

### Steps

Each step is one action, with an optional `after_ms` (0–600000) and an
optional `label`. `after_ms` counts from the moment the previous step
completed; the first step counts from the order's arrival.

| Step                                    | Report sent                                   |
|-----------------------------------------|-----------------------------------------------|
| `{ "ack": {} }`                         | ExecType New, OrdStatus New                   |
| `{ "trade": { "qty": Q, "px": P } }`    | ExecType Trade, Partially Filled or Filled    |
| `{ "reject": { "reason": R, "text": T } }` | ExecType Rejected; only as the first step  |
| `{ "cancel": { "text": T } }`           | ExecType Canceled: an unsolicited cancel of the rest |
| `{ "expire": {} }`                      | ExecType Expired                              |
| `{ "hold": {} }`                        | none: the order stays working until the run ends |

- `qty` is a quantity or `"rest"` (what is left of the order). `px` is a
  price or `"limit"` (the order's limit price, for limit orders only).
- `reason` is one of `broker_option` (0), `unknown_symbol` (1),
  `exchange_closed` (2), `order_exceeds_limit` (3), `too_late_to_enter` (4),
  `duplicate_order` (6), `unsupported_order_characteristic` (11),
  `incorrect_quantity` (13), `other` (99, the default). The number is the
  OrdRejReason (103) sent.
- `text` (up to 128 characters) goes into Text (58).

The rules of a script, checked before anything runs:

- an order is acknowledged once, by the first step, before any trade; a
  reject replaces the acknowledgement;
- trades never add up to more than the matched `qty`;
- nothing follows a reject, cancel or expire;
- a script ends the order: with a fill of the rest, or with hold, cancel or
  expire;
- the delays fit in the configured `scenario` timeout.

### Short runs in CI

After the last step the broker keeps the session open for
`after_last_step_ms`, one second unless the scenario says otherwise, and then
logs out. That window is there for what your client may still send: a
BusinessMessageReject, another order, its own Logout. It is part of every
run's duration.

A controlled client that logs out by itself, once it has every report it
expects, does not need the window. `fast-ci.json` is written for it:

```json
"end": { "after_last_step_ms": 0, "logout": "await_initiator" }
```

- The client sends the Logout. The broker answers it and the run ends with
  `initiator_logout`.
- Until then the broker waits, for up to `timeouts_seconds.logout`. If no
  Logout comes, the broker logs out itself, and the run ends with
  `observation_window_elapsed` as its termination; the verdict does not change
  for that. A client that never logs out therefore makes the run longer, not
  shorter.
- What the client sends before its Logout is still recorded, a
  BusinessMessageReject included. A client that has something to say about the
  last report has to say it before it logs out.

The three ways to end a run:

| `end` | Use it for | Cost |
|---|---|---|
| default: a window of 1000 ms, then the broker logs out | a client that does not log out by itself, or when you want to see what arrives late | a second per run |
| `fast-ci.json`: window 0, `await_initiator` | an automated client that logs out once it has its reports | a client that forgets to log out waits for `timeouts_seconds.logout` |
| window 0, `"logout": "broker"` | **avoid it in tests.** The broker logs out right after its last report | a Reject or BusinessMessageReject your client sends about that report may come too late to be seen |

How long a whole run takes also depends on the client: some FIX engines act on
a one-second timer of their own, and then `fast-ci.json` saves less.

## What the broker computes

- **CumQty, LeavesQty** from the trades. A cancel or an expire sets
  LeavesQty to 0 and keeps CumQty and AvgPx; its report carries no LastQty.
- **AvgPx** at six decimals, rounded half up, from the exact executed
  notional, in integers only: 40 @ 100.00 and 60 @ 101.00 give
  `100.600000`. Quantities up to 10^12.
- **OrderQty, Side, Symbol, ClOrdID** as the order gave them, on every
  report. Price (44) is echoed when the order carried one.

Every report is checked before it is sent (identities, quantities, status
and ExecType agree, AvgPx present, LastQty and LastPx on trades only). A
report that fails the check is not sent, and the run ends with ERROR.

## Other messages

- A cancel request (F) or a cancel/replace request (G) is answered with an
  OrderCancelReject (35=9): CxlRejResponseTo 1 or 2, CxlRejReason 1 for an
  unknown order, 0 for one that is already done. Orders are never canceled
  or replaced on request in this version.
- Any other application message is answered with a BusinessMessageReject,
  and handled as `on_unexpected` says.
- A repeated ClOrdID for an order the broker already holds is ignored when
  it is the same order, and rejected (OrdRejReason 6) when it differs.
- PossDup and PossResend orders are recorded and not acted on.

## Verdicts and artifacts

A scenario run reports, as every serve run does:

- **Simulator result**: PASS when every script completed and every report
  was handed to the session; ERROR when the run could not finish (timeout,
  lost connection, a report not sent); FAIL when the broker's own book
  broke an invariant.
- **External business verdict**: always NOT EVALUATED. serve sees what it
  sent, not what your application did with it.

An explicit `reject` in a script is the scenario's outcome, not a FAIL.

Besides the artifacts of [serve.md](serve.md), the run directory holds:

| File                | Contents                                                      |
|---------------------|---------------------------------------------------------------|
| `scenario.json`     | the scenario as understood, defaults made explicit            |
| `broker_state.json` | every order the broker held at the end: quantities, AvgPx, executed notional, status, its trades (ExecID, quantity, price) and its reports (ExecID, ExecType, hand-off), each with the event that recorded it. Written also when a run ends early |

`summary.json` adds:

- under `scenario`: the scenario's name, schema and SHA-256, and its
  `outcome`: `completed` (every script finished), `ended_by_policy` (an
  `end_run` policy ended the run) or `not_completed`;
- `scripts`: each script's state and every step, `executed`, `failed` or
  `not_reached`, with its planned and actual time and how late it was;
- for every step that sends a report, its `stages`: `business_transition`
  (`committed`, `refused`, or `not_attempted` when the step never reached
  the broker's book), `report_constructed`, `pre_send` (`passed`, `failed`),
  `submission` (`handed_to_session`, `submission_unconfirmed`, `refused`,
  `not_attempted`) and `delivery`, always `not_observed`: serve sees what it
  handed to its FIX engine, never what your initiator received. A committed
  transition is never rolled back: when its report cannot be sent, the book
  keeps it, the step is `failed` and the run ends with ERROR. The same
  `stages` appear in `broker_state.json` and in the step's event in
  `events.jsonl`;
- `bindings`: which order each script took;
- `client_input`: how each application message from your initiator was
  classified: `conformant`, `fix_violation` (for example a different order
  under a ClOrdID already used), `unsupported_by_scenario` (a valid message
  the scenario does not handle, such as a cancel request, or an order no
  script takes), `unexpected_in_scenario` (a possible duplicate of an order
  the run never saw) or `outside_run_session`. A classification describes
  the input; it is not a verdict on your application;
- `unmatched_orders` and `unexpected`, with the events behind them;
- under `session`, the `session_rejects`: every session-level Reject the
  broker's FIX engine sent or received, with its reason, the tag and the
  message it refers to. When the engine refuses an incoming order before the
  broker sees it, the run says so instead of reporting a missing order;
- under `session`, the `business_message_rejects`: every BusinessMessageReject
  your initiator sent, with whether it could be tied to a report the broker
  sent (`reference`: `confirmed`, `conflicting` or `unknown`). Any of them
  adds a warning; none changes the scenario's result. See
  [serve.md](serve.md#businessmessagerejects-from-your-initiator).

## Limits of this version

- No assertions on the initiator's behaviour: a scenario drives the broker,
  it does not judge the client.
- No cancel or replace on request, no trade corrections, no market data.
- One initiator, one session, loopback only.
