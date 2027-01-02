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

This page describes the version it comes with. On `main` it can be ahead of the last
release; the changes are in the
[changelog](https://github.com/MarvinParanoid/FaultHex/blob/main/CHANGELOG.md) under
*Unreleased*, and each archive has its own copy of this page.

## Running one

A scenario run takes two files: a configuration whose profile is
`scenario`, and the scenario itself.

```sh
"$FAULTHEX_BIN" scenario validate "$FAULTHEX_EXAMPLES/scenarios/new-partial-filled.json" \
  --config "$FAULTHEX_EXAMPLES/scenarios/serve-scenario.json"
"$FAULTHEX_BIN" serve --config "$FAULTHEX_EXAMPLES/scenarios/serve-scenario.json" \
  --scenario "$FAULTHEX_EXAMPLES/scenarios/new-partial-filled.json" --out run1
```

`FAULTHEX_BIN` and `FAULTHEX_EXAMPLES` name the program and its example files, from the
archive or from your build: see [quickstart.md](quickstart.md#1-get-the-program).
`serve` then waits for your FIX client. In an automated test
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
| `scenario` | the accepted Logon              | the observation window has ended    |
| `logout`   | the broker's Logout             | the initiator answers it                   |

`faulthex scenario validate` checks a file without listening or writing
anything. With `--config` it also checks the timeouts. Every problem is
reported with its JSON path, for example
`$.orders[0].steps[2].trade.qty: error: trades add up to 120, above the
matched order qty 100`. Exit codes: 0 valid (warnings may be printed), 2 the
scenario file cannot be read, 64 the scenario is invalid, or the configuration is
invalid or cannot be read. `faulthex serve --scenario` runs the same validation before
it listens, with the same exit codes.

## Examples

The examples are in `examples/scenarios/` in the sources and in
`share/doc/faulthex/examples/scenarios/` in a kit. `serve-scenario.json` is
a configuration for them; change `listen_port` (0 takes [any free
port](serve.md#the-port-and-readiness)), `sender_comp_id` and `target_comp_id` to
what your initiator uses. Take the one closest to your case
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

Nine more wait for your application to cancel or replace the order
([Cancel and replace on request](#cancel-and-replace-on-request)). Each has an
`expect`: when your application does not send the request in time, or sends
another one, the run ends FAIL.

| File | The broker | Send | Check in your application |
|---|---|---|---|
| `client-cancel-new.json` | acknowledges, waits for a cancel, confirms it | a buy for 100, then a cancel | Canceled, nothing executed |
| `partial-then-client-cancel.json` | fills 40 @ 100.00, waits for a cancel, confirms it | a buy for 100; a cancel after the fill | Canceled, 40 booked at 100.00 |
| `client-cancel-rejected.json` | acknowledges, refuses the cancel, then fills the order | a limit buy for 100, then a cancel | the order stays working under its ClOrdID, then Filled |
| `trade-during-pending-cancel.json` | fills 40, waits for a cancel, reports Pending Cancel, fills 20 more, confirms the cancel | a market buy for 100; a cancel after the fill | the trade during Pending Cancel is booked: 60, then Canceled |
| `filled-during-pending-cancel.json` | fills part, waits for a cancel, reports Pending Cancel, fills the rest, refuses the cancel as too late | a buy for 100; a cancel after the fill | Filled 100; the refusal does not change that |
| `client-replace-price.json` | acknowledges, waits for a new limit, confirms it, fills | a limit buy for 100 at 100.00, then a replace of the price | the new price applies only from Replaced |
| `partial-then-replace-qty.json` | fills 40, waits for a replace to 150, confirms it, fills the rest | a limit buy for 100; a replace after the fill | a total of 150, not 100 + 150 |
| `trade-during-pending-replace.json` | fills 40, reports Pending Replace, fills 20 on the old terms, confirms the replace, fills the rest | a limit buy for 100; a replace after the fill | the trade on the old terms is booked |
| `replace-rejected-order-continues.json` | fills part, refuses the replace, fills the rest on the old terms | a limit buy for 100; a replace after the fill | the old terms and the old ClOrdID stay in force |

Two more send a report again ([Repeating a report](#repeating-a-report)):

| File | The broker | Send | Check in your application |
|---|---|---|---|
| `duplicate-partial-fill.json` | fills 40 @ 100.00, sends that fill again, fills the rest @ 101.00 | a limit buy for 100 at 101.00 | Filled 100 at an average of 100.6, two executions; not 140 at 100.428571 |
| `stale-cancel-reject-then-client-cancel.json` | refuses a cancel, sends the refusal again while your replace is pending, confirms the replace, waits for a cancel | a limit buy, a cancel, a replace to 101.00, a cancel | your last cancel names the replace in OrigClOrdID (41) |

The files' own `description` gives the quantities and prices.

The repository has a second `duplicate-partial-fill.json`, in
`examples/integration/scenarios/`. The Go and Python example tests use that one. It
takes any buy order for 100 and waits for your Logout; the one above, in
`examples/scenarios/`, takes only a limit order at 101.00, pauses 200 ms before each of
the last two reports, and the broker logs out.

There is no example file for an expiry; the step is
[`{ "expire": {} }`](#steps), in the place of `cancel`.

Nine more, already set up for automated tests, are in the repository with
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
| `on_unexpected`    | no       | `reject` (default) or `end_run`: an application message the scenario does not handle ([which ones](#verdicts-and-artifacts)) |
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
| `{ "repeat_report": { "step": L } }`    | the report of the step labelled L, again: [Repeating a report](#repeating-a-report) |

- `qty` is a quantity or `"rest"` (what is left of the order). `px` is a
  price or `"limit"` (the order's limit price, for limit orders only).
- `reason` is one of `broker_option` (0), `unknown_symbol` (1),
  `exchange_closed` (2), `order_exceeds_limit` (3), `too_late_to_enter` (4),
  `duplicate_order` (6), `unsupported_order_characteristic` (11),
  `incorrect_quantity` (13), `other` (99, the default). The number is the
  OrdRejReason (103) sent.
- `hold` does not keep the session open: see
  [The observation window](#the-observation-window).
- `text` (up to 128 characters) goes into Text (58).

The rules of a script, checked before anything runs:

- an order is acknowledged once, by the first step, before any trade; a
  reject replaces the acknowledgement;
- trades never add up to more than the matched `qty`;
- nothing follows a reject, cancel or expire, except `repeat_report`;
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
- The same `end` suits a scenario with `expect`: the client logs out once it has
  the broker's answer to its cancel or replace. `fast-ci.json` itself expects no
  request. A Logout while an `expect` is still waiting ends the run with ERROR,
  not FAIL: the window was not watched to its end.

The three ways to end a run:

| `end` | Use it for | Cost |
|---|---|---|
| default: a window of 1000 ms, then the broker logs out | a client that does not log out by itself, or when you want to see what arrives late | a second per run |
| `fast-ci.json`: window 0, `await_initiator` | an automated client that logs out once it has its reports | a client that forgets to log out waits for `timeouts_seconds.logout` |
| window 0, `"logout": "broker"` | **avoid it in tests** | what your client sends after the last report can be missed: [The observation window](#the-observation-window) |

To check that your client **does** something, cancel or replace, write an
[`expect`](#cancel-and-replace-on-request) with a window: the request is then
part of the verdict, and a missing one is a FAIL. The end-of-run window is no
substitute. With `"logout": "broker"`, a request that reaches the broker after
the window, while it is logging out, is neither answered nor recorded; do not
read its absence from the evidence as proof that the client sent nothing. A
client that sends a request after the last scripted step and waits for the
answer needs `"logout": "await_initiator"`. Adding sleeps or a longer window
instead only moves the race.

### The observation window

- **When it starts.** When every script has settled: completed, stopped at a
  failed expectation, or holding. `events.jsonl` records `scenario_settled`
  with the window's length. A `hold` settles its script at once, so it keeps
  the order working for the window and no longer; it does not keep the
  session open.
- **A `hold` is complete only when its window has passed.** A Logout of your client
  before that interrupts the script, and the run is an ERROR, also with
  `"await_initiator"`. Stay logged on for the whole window, 30 seconds in
  `new-hold.json`, and then log out. For a client that logs out as soon as it has
  seen the order open, set `"after_last_step_ms": 0` with `"await_initiator"`: the
  run is then a PASS.
- **When it ends.** After `after_last_step_ms`, with
  `observation_window_elapsed`. Then the broker logs out (`"logout":
  "broker"`), or waits up to `timeouts_seconds.logout` for your client's
  Logout (`"await_initiator"`).
- **What it covers.** Requests that arrive inside it are answered by the
  usual rules and recorded. A new order no script takes, or a message the
  scenario does not handle, also adds a warning to `summary.json`, so a test
  that calls `require_no_warnings` / `RequireNoWarnings` fails on it. This is
  how to watch for something your client should *not* do after the last step:
  give the window enough time for it, and require no warnings.
- **A window of 0 with `"logout": "broker"`.** The broker may start its
  Logout right after the last step, so what your client sends later may be
  neither answered nor recorded: a request it should not have sent, or a
  BusinessMessageReject about the last report. The run's verdict does not
  change for that. A PASS is about the checks that were made, and nothing was
  watched here. Give such a scenario a window, or let the client log out.
  `faulthex scenario validate` warns about this combination. It is still a
  valid scenario. With `await_initiator` the window does not matter. An `expect`
  covers only the request it waits for, not what comes after the last step.
- **Ctrl+C or SIGTERM after the window has started,** while the broker watches it or,
  with `await_initiator`, waits for your client's Logout, ends the run with termination `interrupted`, but the verdict stays what the scripts gave, PASS and exit code 0
  for example. The rest of the window was not watched. A script that stops a broker
  early should read `termination.reason` and not only the exit code. While a script
  is still running or in its `hold`, a signal makes the run an ERROR, exit code 2.
- **The `scenario` timeout can cut the window short.** It runs from the Logon, so a
  client that sends its order late leaves less time for the window. When it ends
  inside the window, the broker logs out at once with termination `scenario_timeout`.
  Scripts that have finished keep their verdict: the run can be a PASS, exit code 0,
  without a warning. A script in its `hold` is interrupted, and the run is an ERROR.
  The terminal says `The scenario timeout elapsed before every script completed` in
  each case, also when every script had. If your test depends on the window, check
  that `termination.reason` is not `scenario_timeout`, or set a longer timeout.
- **After its own Logout the broker answers and records no order, cancel or replace.** This
  holds for every Logout the broker begins: after the window, a timeout, an `end_run`
  policy or a signal. An order, cancel or replace that arrives before your client
  answers that Logout gets no answer and no warning, and is not among the orders and
  requests in `events.jsonl` and `summary.json`; only counts of messages, such as
  `app_messages_in` under `session.counters`, include it. The message itself is in
  `quickfix/log/`. A BusinessMessageReject or session Reject from your client is still
  recorded then, and the first still adds its warning. A message type the broker does not
  support still gets its BusinessMessageReject, but adds no warning.
- **Did the window cover what you test?** Compare the time of
  `scenario_settled` plus the window with the time of your client's request in
  `events.jsonl`, or look for the request in `summary.json`: `requests`,
  `unmatched_orders` or `unexpected`, depending on what the scenario made of
  it. A request the broker never received is in none of them, whatever your
  client did.

To require something your client does some time after a report, put it in the
script, where a missing request is a FAIL, and not in the window. A client that
must cancel a partial fill within five seconds:

```json
{ "id": "o1",
  "steps": [
    { "ack": {} },
    { "trade": { "qty": "40", "px": "100.00" } },
    { "expect": { "request": "cancel", "within_ms": 5000 } },
    { "accept_cancel": {} }
  ] }
```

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

### Comparing prices and averages

AvgPx is often not exact. 20 @ 100.00, 30 @ 101.00 and 100 @ 102.00 make a
notional of 15230 for a CumQty of 150: the exact average is 15230 / 150 =
101.5333…, a repeating decimal. FaultHex reports it rounded to six decimals,
half up: `101.533333`. So:

- compare decimals **by value**: `100.6`, `100.600000` and `100.60` are the same
  number; compare decimal types, never text and never floating point;
- compare **AvgPx at six decimals**: round your own exact average half up to six
  decimals first (Python `quantize(Decimal("0.000001"), ROUND_HALF_UP)`, Go
  `shopspring/decimal` `DivRound(qty, 6)`), or compare what is exact: the
  executed notional and CumQty. An exact 15230/150 is not equal to 101.533333;
- quantities are whole numbers; prices have two decimals in a scenario file and
  may carry zeros beyond them on the wire.

## Cancel and replace on request

A scenario can also wait for your application to cancel or replace an
order, check that it does so, and answer the request the way a broker
would. This is the interactive order lifecycle: the broker reports, your
application reacts, and the broker answers the reaction. It exercises the
code in your application that cancel and replace go through, which a
script of fills alone never reaches: pending states, trades that arrive
while a request is pending, ClOrdID chains and refusals.

### The steps

| Step | What the broker does |
|------|----------------------|
| `{ "expect": { "request": "cancel", "within_ms": W } }` | waits up to W ms (1–600000) for an OrderCancelRequest (35=F) about this order |
| `{ "expect": { "request": "replace", "within_ms": W, "qty": Q, "limit_px": P } }` | waits for an OrderCancelReplaceRequest (35=G); `qty` (the new total OrderQty) and `limit_px` are optional and, when given, must match |
| `{ "pending_cancel": {} }` | ExecutionReport ExecType 6, OrdStatus 6 (Pending Cancel) |
| `{ "pending_replace": {} }` | ExecutionReport ExecType E, OrdStatus E (Pending Replace) |
| `{ "accept_cancel": {} }` | ExecutionReport ExecType 4, OrdStatus 4 (Canceled), under the request's ClOrdID |
| `{ "accept_replace": {} }` | ExecutionReport ExecType 5 (Replaced), with the new terms |
| `{ "reject_cancel": { "reason": R, "text": T } }` | OrderCancelReject (35=9), CxlRejResponseTo 1 |
| `{ "reject_replace": { "reason": R, "text": T } }` | OrderCancelReject (35=9), CxlRejResponseTo 2 |

- An `expect` is always mandatory: the run fails when the request does not
  come, or comes different. There is no optional expect.
- The steps after an `expect` answer the request it took: optionally a
  `pending_*`, then `accept_*` or `reject_*`. Trades may come in between,
  as they do at a real venue.
- `reason` of `reject_*` is `too_late` (CxlRejReason 0), `broker_option`
  (2, the default) or `other` (99). When the order filled while the
  request was pending, the only refusal is `too_late` (and it is the
  default then).
- `accept_replace` applies the request as received: OrderQty is the new
  total, executed quantity included; a total below CumQty fills the order
  at CumQty. Price (44) is the new limit. ExecType 5 is the first report
  with the new terms; until then every report, trades included, carries
  the old ones.
- A trade during Pending Cancel or Pending Replace is reported with
  OrdStatus 6 or E, even when it fills the order, under the order's current
  ClOrdID.

The rules, checked before anything runs: an answer needs an open `expect`
of its kind; one request at a time per order; `cancel`, `expire` and `hold`
cannot leave a request unanswered; nothing follows `accept_cancel`; an
`expect` is not allowed on IOC or FOK scripts; the windows fit in the
`scenario` timeout. After an `accept_replace` whose `expect` pins `qty`
(and `limit_px` for a limit order), the rest of the script is checked
against the new terms before the run; without them a numeric trade
quantity after the replace gets a warning, and is checked when the request
arrives. A step that no longer fits then ends the run with ERROR
(`not_applicable_after_replace`).

### A complete example

Goal: check that your application cancels the rest of a buy order after a
partial fill. `partial-then-client-cancel.json`:

```json
{
  "schema": "faulthex.scenario/1",
  "name": "partial-then-client-cancel",
  "description": "Buy 100: 40 @ 100.00, then the client cancels the rest. CumQty 40 stays executed; the Canceled report carries no trade.",
  "orders": [
    { "id": "o1",
      "match": { "side": "buy", "qty": "100" },
      "steps": [
        {"ack": {}},
        {"trade": {"qty": "40", "px": "100.00"}, "after_ms": 200},
        {"expect": {"request": "cancel", "within_ms": 10000}},
        {"accept_cancel": {}}
      ] }
  ]
}
```

Run it:

```sh
faulthex scenario validate partial-then-client-cancel.json --config serve-scenario.json
faulthex serve --config serve-scenario.json --scenario partial-then-client-cancel.json --out run1
```

What your initiator does: log on, send a buy order for 100 (a limit at
100.00, for example), and, on the report of the partial fill (40,
OrdStatus 1), send an OrderCancelRequest with OrigClOrdID = the order's
ClOrdID and a new ClOrdID.

What it receives: New; Trade 40 @ 100.00 (OrdStatus 1); Canceled (ExecType
4, ClOrdID = the request's, OrigClOrdID = the order's, CumQty 40, LeavesQty
0, AvgPx 100.000000, no LastQty). The run ends PASS, exit code 0, with
`client_expectations.status` = `pass`. To have the broker report Pending
Cancel first, put `{"pending_cancel": {}}` between the `expect` and the
`accept_cancel`.

If the application sends a replace instead, the broker answers it with an
OrderCancelReject (CxlRejReason 2, Text `scenario_expectation_mismatch`),
stops the script there, and the run ends FAIL, exit code 1:

```text
Simulator result: PASS
Client expectations: FAIL
  Script 'o1', step 2: expected OrderCancelRequest within 10000 ms
  Observed: a replace request at 1053 ms, qty 100, limit_px 101.00
  Why: expected an OrderCancelRequest, received an OrderCancelReplaceRequest (request differs)
  Order then: status PartiallyFilled, cum 40, leaves 60
  Broker answered: OrderCancelReject, CxlRejReason 2 (scenario_expectation_mismatch), handed_to_session
  Details: summary.json client_expectations, events.jsonl
Result: FAIL
```

More examples, one per case: a cancel of a new order
(`client-cancel-new.json`), a refused cancel
(`client-cancel-rejected.json`), a trade during Pending
Cancel (`trade-during-pending-cancel.json`), a fill during
Pending Cancel (`filled-during-pending-cancel.json`), a replace of
the price (`client-replace-price.json`), a partial fill then a
replace of the quantity (`partial-then-replace-qty.json`), a trade during
Pending Replace (`trade-during-pending-replace.json`) and a refused
replace (`replace-rejected-order-continues.json`).

### When the expectation is decided

- **Met**: a valid request of the expected kind (and terms) about this
  order arrives while the window is open.
- **Mismatch** (FAIL at once): the first new request about this order is
  the other kind, other terms, or one the broker must refuse (stale
  OrigClOrdID, a ClOrdID already used, wrong Side or Symbol, unusable quantity or
  price). It is
  answered with an OrderCancelReject and the script stops. A later, correct
  request does not undo it. A request that comes while an earlier one of the
  order is open does not decide anything, and neither does one that names a request
  refused because another was open, or one about an unknown or ambiguous order.
- **Not received** (FAIL): the window passed whole, with the session logged
  on, and no request came that could decide it. A repeat of an earlier request,
  or one refused because another was open, does not count; the terminal lists
  them.
- **Not evaluated** (ERROR): the window could not be observed to its end:
  the session was lost or logged out, the run was stopped or ended by
  policy. Nothing is said about your application.

**Causality.** A request counts only when your application could have sent
it in reaction to what the script puts before the `expect`. A request that
arrives after the broker began handing over the report just before the
`expect`, but before the `expect` became active, is held for it and decided
when it activates: sending the cancel as soon as the partial fill arrives
works, with no timing margin. A request that arrives earlier (for example,
right after New when the script expects it after a partial fill) is
**premature**: it is answered with an OrderCancelReject (CxlRejReason 2,
Text `scenario_request_before_expected_point`) and the expectation fails.
Only the one request that could belong to the next `expect` is held; the
broker never queues requests.

**What does not count.** A repeated delivery of a request already received
(same ClOrdID, same content, with or without PossDup/PossResend) is
recorded and ignored: it neither meets nor fails an expectation, and it is
never acted on twice. A request about another order never decides this
order's expectation. Session messages (Heartbeat, TestRequest, Resend,
Logout) are not requests.

**After the scenario settles.** Once every script has completed or stopped
at a failed expectation, requests are still answered during the
`after_last_step_ms` window. With `"logout": "broker"`, a request that
reaches the broker after the window, while it is logging out, is neither
answered nor recorded. If your test sends a request after the last scripted
step and waits for the answer, use `"logout": "await_initiator"` and log out
when you have it.

`"after_last_step_ms": 0` does not promise the opposite, that such a request
stays unanswered: one that the broker was already handling when the window
closed can still get its answer. Do not build a test on either outcome.

### How requests are answered

Every request is routed before the scenario sees it. The first rule that
applies decides. In a scenario with an `expect`, the Text (58) of an
OrderCancelReject is the fixed code below, so a test can match it. In a scenario
without one the same rules find the order, but the Text is always
`cancel_requests_not_supported` or `replace_requests_not_supported`, and the
CxlRejReason is 1 when no order can be named, 0 when the order is finished and 99
otherwise.

| Situation | Answer | Text | Status of the rule |
|-----------|--------|------|--------------------|
| no ClOrdID or OrigClOrdID | recorded, not answered | | FIX requirement (the FIX engine normally refuses it first) |
| repeated delivery: same ClOrdID, same content (TransactTime aside) | ignored, recorded as `duplicate_delivery`; but a request refused as `unknown_order` is routed anew each time | | FaultHex policy, as for orders |
| OrigClOrdID names no order of the run | 35=9, CxlRejReason 1, OrderID `NONE`, OrdStatus 8 | `unknown_order` | FIX requirement |
| more than one order goes by the OrigClOrdID | 35=9, CxlRejReason 1, OrderID `NONE`, OrdStatus 8 | `ambiguous_orig_cl_ord_id` | FaultHex policy: no order is touched on a guess, and OrderID (37) in the request is not used to choose. It can happen only when the client has used a ClOrdID twice, which FIX forbids |
| a ClOrdID already used, different content | 35=9, CxlRejReason 6 | `duplicate_cl_ord_id` | FIX: ClOrdID is unique within a trading day; FaultHex checks the run |
| the order already has a request open | 35=9, CxlRejReason 3, OrdStatus = the pending status, or the order's status if no Pending report was sent | `request_already_pending` | **FaultHex policy**: one unresolved request per order. FIX allows a broker to accept more |
| the order is filled, canceled, rejected or expired | 35=9, CxlRejReason 0 | `order_already_done` | FIX: too late to cancel. For a replace, FaultHex policy: FIX lets the parties agree that a larger OrderQty reopens a filled order |
| OrigClOrdID is an earlier or a refused ClOrdID | 35=9, CxlRejReason 99 | `stale_orig_cl_ord_id` | **FaultHex policy**: a request names the last ClOrdID the broker accepted. FIX differs when messages cross: see [Requests that cross an answer](#requests-that-cross-an-answer) |
| OrderID, Side or Symbol differ from the order | 35=9, CxlRejReason 99 | `order_id_mismatch`, `side_mismatch`, `symbol_mismatch` | FIX: the instrument must not change, and Side only within limits. Limitation: no change of Side. FaultHex policy: an OrderID, if sent, must be the order's |
| replace changes OrdType | 35=9, CxlRejReason 99 | `ord_type_change_not_supported` | **Limitation**: FIX allows it; this version does not |
| replace quantity not a positive whole number, or unusable price | 35=9, CxlRejReason 99 | `invalid_order_qty`, `unsupported_price` | Limitation: whole quantities, two decimals |
| limit replace without Price | BusinessMessageReject, reason 5 | | FIX: Price is conditionally required |
| otherwise | the scenario decides, below | | |

**Which order a request is about.** OrigClOrdID is looked up among all orders
of the run; their sequence, in the scenario or in the session, makes no
difference. `refers_to` in the artifacts says how it was found:

1. a ClOrdID in use: the last one the order took (`current`), or the one of its
   request still open (`pending`);
2. one the order had before (`earlier`);
3. one of a request the broker refused (`refused`).

A ClOrdID in use therefore never loses its order to an old or refused one of
another order. Two orders in the same group are `ambiguous`; a ClOrdID nobody
used is `unknown`. As no ClOrdID is taken twice (see
[ClOrdIDs in a run](#clordids-in-a-run)), only one refused for two orders can be
`ambiguous`.

**A second request while the first is open.** Your application may send L4
with OrigClOrdID L3 while the replace L3 of order L1 is still pending. FaultHex
keeps one open request per order, so L4 is refused, about the order it is on:

```text
35=9  37=<OrderID of the order>  11=L4  41=L1  39=E  102=3  434=2  58=request_already_pending
```

- OrigClOrdID is **L1**, the last ClOrdID the broker accepted, not the L3 your
  request named. So it is in every refusal about an order that has a request
  open. Match the answer to your request by ClOrdID (11).
- OrdStatus is `E` (Pending Replace) or `6` (Pending Cancel) after a `pending_*`
  step, and the order's own status before it, or without one.
- L3 goes on as the scenario says, whatever is wrong with the requests that
  come meanwhile. The chain of open requests that FIX 4.4 also
  allows is not supported.
- L4 is spent. When L3 is accepted or refused, send a new request with a **new
  ClOrdID** and, as OrigClOrdID, the ClOrdID then in force.

**A refused request sent again.** A request that was refused has used up its
ClOrdID. The same message again, with PossResend, PossDupFlag or neither, is a
repeated delivery: recorded, not answered, and not carried out, even if it could
be by then. It adds no warning. A new TransactTime does not make it a new request. The
same ClOrdID with other content is refused with CxlRejReason 6. Only a request about an
unknown order (Text `unknown_order`) leaves its ClOrdID free. One refused as
`ambiguous_orig_cl_ord_id` uses it up. A scenario without `expect` refuses every request
anyway: it does not check a request's ClOrdID for reuse and answers a repeated
request again.

**OrigClOrdID in the other refusals** is the one your request named, of a stale
request too. That is FaultHex policy: FIX 4.4 (message 35=9) puts the last accepted
ClOrdID there, except for an unknown order, though its text on 35=G also names the
request's own value. In a scenario without `expect` it is the last accepted one.

#### Requests that cross an answer

Your application sends the replace L4 naming L3 while L3 is open, and the scenario
refuses L3 with `reject_replace`. FIX 4.4 lets a client send L4 (order state matrix
D.2.c), though a broker need not support such chains (D.2.d). FaultHex refuses L4, and
how depends on which comes first. A cancel that names L3 gets the same answers:

| L4 reaches the broker | Answer to L4 | A later `expect` of the order |
|---|---|---|
| before L3 is refused | CxlRejReason 3, `request_already_pending` | goes on waiting; FAIL (`not_received`) if no new request comes in its window |
| after L3 is refused | CxlRejReason 99, `stale_orig_cl_ord_id` | FAIL (`mismatch`) at once |

FaultHex cannot tell the second case from an application that ignored the refusal,
so **this FAIL does not prove a defect in your client**. With `summary.json` →
`requests` and your client's log you can see whether L4 left before the refusal
arrived. To keep a test free of this, let the client wait for the answer to one
request before it sends the next.

#### What the scenario decides

For a request the rules above let through:

| Situation | Answer | Text |
|-----------|--------|------|
| an `expect` takes it | the steps after the `expect`: `pending_*`, `accept_*`, or `reject_*` | `reject_*`: `too_late` (CxlRejReason 0), `broker_option` (2), `other` (99), or the step's own `text` |
| the `expect` waits for something else (the other kind, other terms) | 35=9, CxlRejReason 2; the expectation fails (mismatch) | `scenario_expectation_mismatch` |
| it comes before the report the `expect` reacts to | 35=9, CxlRejReason 2; the expectation fails (premature) | `scenario_request_before_expected_point` |
| no `expect` of that order is left | 35=9, CxlRejReason 99 | `cancel_requests_not_supported` or `replace_requests_not_supported` |

**An OrderCancelReject is not a FAIL by itself.** A refused second request
while one is pending (CxlRejReason 3), a request on a finished order
(CxlRejReason 0), a `reject_*` step and a request the scenario does not handle
leave the verdict as it was. All of them except the `reject_*` step also add a
warning and are listed in `summary.json` under `unexpected`, unless an `expect`
of that order is still open or to come. One refused for its used ClOrdID
(CxlRejReason 6) while another is open adds a warning in any case. For a second request the warning says
that an earlier one was still unresolved. A refusal fails the run only when it
answers the request an open or next `expect` was waiting for: a wrong,
premature or unusable request (stale OrigClOrdID, used ClOrdID, wrong Side or Symbol,
unusable quantity or price) about that order. Two do not: any request that comes while
another of that order is open, and the late link of a chain sent ahead, a request
naming one that was refused because another was open.

**Broker refusal and session refusal are different things.** An
OrderCancelReject (35=9) is the broker's answer to a valid FIX message. A
session Reject (35=3) is the FIX engine refusing a message that breaks the FIX
4.4 dictionary, a missing required field for example, before the broker sees
it; such a request is not routed at all, and is listed in `summary.json` under
`session` → `session_rejects`.

Every OrderCancelReject about an order is in `broker_state.json` (`cancel_rejects`
of the order), and all of them are in `events.jsonl`. One that names no order, or
more than one, is in no order's `cancel_rejects`. When the scenario has an `expect`,
`summary.json` lists every request under `requests`, with its answer, except for one
gap: for a request that a `reject_*` step refused, `answer` is `none` there. Read
that refusal in `cancel_rejects`.

Counterparty options, not FIX requirements: whether to report Pending
Cancel or Pending Replace at all (`pending_*` is optional), whether to
accept or refuse, and the CxlRejReason of a refusal. Unsupported in this
version: replacing Side, Symbol or OrdType; requests on an order before
its `ack`; mass cancel (35=q); order status requests (35=H); accepting a
request while another of the same order is open.

### What FaultHex checks, and what you check

FaultHex checks its own side: every report it sends is checked before it
leaves (ExecType and OrdStatus agree, ClOrdID and OrigClOrdID follow the
request chain, OrderQty = CumQty + LeavesQty, terms change only on
Replaced); its book stays consistent; your application sent the requests
the scenario expects, when it expects them. It cannot see what your
application did with the reports: whether it moved the order to Canceled,
kept the old ClOrdID after a refused replace, counted a trade during
Pending Cancel, or showed the new limit after Replaced. Check those in your
application, against `broker_state.json`, which lists every order version
and every OrderCancelReject the broker sent.

### Artifacts

A scenario with `expect` adds to `summary.json`:

- `status`: the overall result, PASS, FAIL or ERROR; `simulator.status`
  stays the broker's own verdict, without the client's expectations;
- `client_expectations`: `status` (`pass`, `fail`, `not_evaluated`, or
  `none` for a scenario without `expect`) and, for every `expect`, its
  `result`, what was expected, what was observed, why it failed, the
  order's quantities and status at that point, and the broker's answer;
- `requests`: every cancel and replace request, with its route, how it was
  decided and how it was answered. `orig_cl_ord_id` is the OrigClOrdID your
  application sent, `sent_orig_cl_ord_id` the one in the broker's
  OrderCancelReject, `null` when the FIX engine took none in answer to the
  request. The answer of a `reject_*` step is not here (`answer` is `none`) but in
  `broker_state.json`;
- `failure`: on FAIL, `kind` = `client_expectation` (the broker did
  not get the request the scenario expects) or `broker_invariant` (the broker broke
  its own rules);
- `diagnosis`: the lines the CLI prints;
- `scenario.outcome`: `completed_with_failed_expectations` when every
  script ended and at least one stopped at a failed expectation.

`broker_state.json` adds, per order, its `versions` (each accepted
ClOrdID with its quantity and price), the `request` still open at the end,
if any, and its `cancel_rejects`. A scenario without `expect` has these too;
the requests it refused are not in `summary.json` under `requests`.

### The broker's book: `broker_state.json`

The broker's own account of every order it held, written at the end of the
run (also when the run ends early). It describes the broker, never your
application. An excerpt from `trade-during-pending-replace.json`: the client
sent order A (100 at 100.00), replace B (150 at 101.00) after the first fill,
and cancel C while B was pending; the broker refused C, filled 20 on the old
terms, confirmed B and filled the rest:

```json
{
  "script": "o1",
  "order_id": "SIM-ORD-20261227082629180-1",
  "cl_ord_id": "B",
  "status": "Filled",
  "order_qty": 150,
  "price": "101.00",
  "cum_qty": 150,
  "leaves_qty": 0,
  "avg_px": "100.600000",
  "executed_notional": 1509000,
  "executions": 3,
  "exec_ids": ["SIM-EXEC-20261227082629180-1", "SIM-EXEC-20261227082629180-2",
               "SIM-EXEC-20261227082629180-3", "SIM-EXEC-20261227082629180-4",
               "SIM-EXEC-20261227082629180-5", "SIM-EXEC-20261227082629180-6"],
  "versions": [
    { "cl_ord_id": "A", "exec_id": null, "order_qty": 100, "price": "100.00" },
    { "cl_ord_id": "B", "exec_id": "SIM-EXEC-20261227082629180-5", "order_qty": 150, "price": "101.00" }
  ],
  "trades": [
    { "cl_ord_id": "A", "event_id": 11, "exec_id": "SIM-EXEC-20261227082629180-2", "px": "100.00", "qty": 40 },
    { "cl_ord_id": "A", "event_id": 18, "exec_id": "SIM-EXEC-20261227082629180-4", "px": "100.00", "qty": 20 },
    { "cl_ord_id": "B", "event_id": 20, "exec_id": "SIM-EXEC-20261227082629180-6", "px": "101.00", "qty": 90 }
  ],
  "cancel_rejects": [
    { "cl_ord_id": "C", "orig_cl_ord_id": "A", "sent_orig_cl_ord_id": "A", "cxl_rej_reason": 3,
      "ord_status": "E", "text": "request_already_pending", "event_id": 17, "hand_off": "handed_to_session" }
  ],
  "request": null
}
```

What each field says:

- `script` is the scenario's order id (`o1`), `order_id` the OrderID (37) the
  broker gave it.
- `cl_ord_id` is the last ClOrdID the order took: the order's own, the last
  accepted replace, or, for an order canceled on request, the cancel's ClOrdID
  (the Canceled report carries it).
- `versions` are the order's terms, oldest first: the original order, then each
  accepted replace with the ExecID of its Replaced report. A cancel is not a
  version, and a refused replace never becomes one. The last entry holds the
  terms in force; `order_qty` and `price` at the top level say the same.
- `trades` are the executions, in order, with ExecID, quantity, price and, in
  `cl_ord_id`, the ClOrdID the trade was reported under: that of the version it
  executed under, never a later one. Above, the 20 at 100.00 executed while B was
  pending, so under A, on the old terms.
  `executions` counts them, `cum_qty` adds them up, `executed_notional` is the
  sum of quantity × price in hundredths (1509000 = 15090.00), and `avg_px` is
  that sum divided by `cum_qty`, at six decimals, half up.
- `exec_ids` are the ExecIDs of all the order's reports, in the order they were
  sent; `reports` (not shown) gives each one's ExecType and hand-off.
- `cancel_rejects` are the OrderCancelRejects sent about the order, with the
  ClOrdID and OrigClOrdID (`orig_cl_ord_id`) of the request they answered, and
  the OrigClOrdID they carried (`sent_orig_cl_ord_id`; `null` if the FIX engine
  did not take the message). The two can differ when a request of the order was
  open, and in a scenario without `expect`: the broker then sends the last
  accepted ClOrdID.
- `request` is a cancel or replace still pending at the end, `null` when none.

What it cannot tell you:

- It shows what the broker handed to its FIX engine (`hand_off`), not what your
  application received.
- It says nothing about your application's book.

To check your application, compare its own figures with these: status,
`cum_qty`, `avg_px` (at six decimals, see
[Comparing prices and averages](#comparing-prices-and-averages)), the number of
executions, and the ClOrdID it holds the order under. Your application has to
expose those for the test to read; FaultHex cannot read them.

In a Go or Python test you need not parse the file: the helpers give you an order
as `result.Order(t, "o1")` or `result.order("o1")`. See
[Comparing with the broker's book](https://github.com/MarvinParanoid/FaultHex/blob/main/helpers/README.md#comparing-with-the-brokers-book).

The file shows a backslash, a control character and a byte that is not UTF-8 as
`\xHH` ([Text from the wire](serve.md#text-from-the-wire)): `A\1` is written
`A\x5C1`. The helpers undo that; if you read the file yourself, undo it once.

A ClOrdID longer than 128 bytes is cut in the evidence, and two of them could then
look the same. `summary.json` names every cut field in `text_encoding` →
`truncated_fields`; do not compare ClOrdIDs of a run in which one of them is there.

## Repeating a report

`repeat_report` sends a report the broker already sent, again, as a new FIX
message: the same ExecutionReport or OrderCancelReject, under a new MsgSeqNum.
The broker's book does not change. Use it to test that your application:

- books a fill it receives twice once, by its ExecID;
- keeps a Canceled or Filled order where it is when the report comes again;
- does not take an old OrderCancelReject for the answer to a later request,
  for example a replace that is pending when the old refusal arrives.

Nothing here is a session-level retransmission (PossDupFlag 43=Y, answered by
your FIX engine below your application). A repeat reaches your application's
message handler as any other report does.

For a walk-through with a test that fails, see
[Application replay](https://github.com/MarvinParanoid/FaultHex/blob/main/docs/application-replay.md).

### The step

```json
{ "trade": { "qty": "40", "px": "100.00" }, "label": "fill1" },
{ "repeat_report": { "step": "fill1" }, "after_ms": 200 },
{ "repeat_report": { "step": "fill1", "poss_resend": true }, "after_ms": 200 }
```

- `step`: the `label` of the step whose report is sent again.
- `poss_resend`: `true` or `false`, optional, `false` by default. `true` sends
  the repeat with PossResend (97) = Y.
- `after_ms` and `label` as for any step.

The rules, checked before anything runs (a scenario that breaks one is refused
with exit code 64, and the message names the JSON path, the value and what to
change):

- `step` names an earlier step of the same order, by a label no other step of
  that order carries. Labels that no repeat names may still repeat, as before.
- That step sends a report of its own: `ack`, `trade`, `reject`, `cancel`,
  `expire`, `pending_cancel`, `pending_replace`, `accept_cancel`,
  `accept_replace`, `reject_cancel` or `reject_replace`. Not `expect`, `hold`
  or another `repeat_report`: to send a report a third time, name the original
  step again.
- A repeat may come after the order has ended (filled, canceled, rejected or
  expired); it is the only step that may. It must come before a `hold`.
- A repeat answers no request and moves no quantity: it does not count as the
  answer to an `expect`, and a request still open stays open.
- A repeat does not move the causal point of an `expect` (see Causality
  above): a request sent after the report a repeat copies is held, whether it
  arrives before or after the repeat. With repeats in the scenario, the
  `request_held` event names in `after_step` the step whose report the request
  came after; that is never a repeat.
- Repeats count towards the 32 steps of a script and towards the `scenario`
  timeout.

### What is sent

| Field | In the repeat |
|---|---|
| Every field of the body, each present or absent as in the first report: ClOrdID (11), OrigClOrdID (41), ExecID (17), OrderID (37), ExecType (150), OrdStatus (39), Side (54), Symbol (55), OrderQty (38), Price (44), CumQty (14), LeavesQty (151), AvgPx (6), LastQty (32), LastPx (31), TransactTime (60), OrdRejReason (103), Text (58); for an OrderCancelReject also CxlRejResponseTo (434) and CxlRejReason (102) | unchanged |
| MsgSeqNum (34), SendingTime (52), BodyLength (9), CheckSum (10) | new |
| PossDupFlag (43), OrigSendingTime (122) | never present |
| PossResend (97) | `Y` with `"poss_resend": true`; absent otherwise |

The broker keeps a copy of the message as it first handed it to the FIX
session, and the repeat sends that copy. It is never rebuilt from the order as
it stands at the time of the repeat: a fill reported under ClOrdID A keeps A
after the order was replaced by B, and an OrderCancelReject keeps the OrdStatus
it gave when it was first sent.

**With or without PossResend.** In FIX 4.4, PossResend (97) = Y marks a message
that may already have been sent under another MsgSeqNum, and asks the receiver
to check its own records. The default, without 97, sends the report as a plain
new message, the way a duplicate reaches a client when a report goes out twice.
It models a duplicate your application may meet; FaultHex does not claim that a
counterparty following the standard sends a repeat this way. Test both forms if
your application treats them differently.

### What FaultHex checks, and what you check

Before a repeat leaves, FaultHex checks that its ledger still holds the report
as first sent, that the kept copy is the message that report gives, and that
the message QuickFIX is about to send is that copy under a new header. A repeat
that fails one of these is not sent, and the run is an ERROR. After the hand-off
it records the MsgSeqNum the repeat went out under, in the same FIX session as
the first report, and later than it.

FaultHex does not see what your application did with the repeat: whether it
booked the fill once, left the Canceled order canceled, or kept the replace in
force. Nothing in the artifacts says so either: an empty `unexpected` list
means that the broker received nothing it did not expect, not that your
application handled the repeat. Check your application's own state.

### Artifacts

Only a scenario with `repeat_report` writes these; a scenario without one
writes what it wrote before.

- `events.jsonl`: `report_repeated` for each repeat handed to the session, with
  the step and its label, the source step, its label and action, the MsgType,
  the ExecID (null for an OrderCancelReject), the MsgSeqNum of the repeat and of
  the first report, `poss_resend`, the hand-off and the stages
  `business_transition: none`, `report_constructed: reused`,
  `pre_send: identity_checked`, `submission: handed_to_session`,
  `delivery: not_observed`. A repeat that was not sent gives
  `repeat_not_sent`; one handed over without the confirmation above gives
  `repeat_unconfirmed`.
- `summary.json` → `repeats`: `planned` (the `repeat_report` steps), `sent`,
  `not_sent`, `unconfirmed` and `not_reached`; the four add up to `planned`.
  `scripts[].steps[]` of a repeat has a `repeat` object with the same fields as
  below. The check `scenario.repeats_sent` is listed with the other checks.
- `broker_state.json` → `orders[].repeats`: one entry per `repeat_report` step,
  in order, with its `state`. The order's `trades`, `reports`, `exec_ids`,
  `executions`, `versions` and `cancel_rejects` are what they would be without
  the repeats: a repeat is a transmission, not an event of the book.
- A BusinessMessageReject from your application whose reference is confirmed,
  or a Session Reject whose RefSeqNum (45) and RefMsgType (372) both name a
  message of the run, gets `transmission`: `kind` (`original` or
  `application_replay`), `script`, `step` and `event_id`. A repeat and its
  source carry the same ExecID; only the MsgSeqNum tells them apart.

An excerpt from `broker_state.json` after `duplicate-partial-fill.json`: two
trades and three reports, as without the repeat, and the repeat of step 1 (the
fill, MsgSeqNum 3) sent as MsgSeqNum 4 under the same ExecID:

```json
{
  "status": "Filled",
  "cum_qty": 100,
  "avg_px": "100.600000",
  "executions": 2,
  "trades": [
    { "cl_ord_id": "SYN-E-D1", "event_id": 11, "exec_id": "SIM-EXEC-20261228171242959-2", "px": "100.00", "qty": 40 },
    { "cl_ord_id": "SYN-E-D1", "event_id": 13, "exec_id": "SIM-EXEC-20261228171242959-3", "px": "101.00", "qty": 60 }
  ],
  "repeats": [
    { "step": 2, "label": "", "state": "sent", "msg_type": "8",
      "exec_id": "SIM-EXEC-20261228171242959-2", "poss_resend": false,
      "msg_seq_num": 4, "event_id": 12,
      "source_step": 1, "source_label": "fill1", "source_action": "trade",
      "source_msg_seq_num": 3, "source_event_id": 11 }
  ]
}
```

### Verdicts

- PASS also needs every repeat the run reached to be sent as above
  (`scenario.repeats_sent`).
- A repeat that was not sent or not confirmed, for example because the session
  had ended, makes the run an ERROR, as an unsent report does.
- An `expect` that fails before a repeat is due ends its script there: the run
  is FAIL, and the repeat is `not_reached`. A FAIL is never turned into a PASS
  or an ERROR by a repeat that was not reached.
- A run that ends before a repeat it should have sent (an `on_unexpected:
  end_run` policy, a timeout, a disconnect) is never a PASS.
- A BusinessMessageReject of a repeat is a warning, as for any other report.
- **A PASS does not say how your application booked the repeat.** A client that books
  it twice gets the same PASS. Compare its position with `broker_state.json`.

### Examples

| File | The broker | Send | Check in your application |
|---|---|---|---|
| `duplicate-partial-fill.json` | fills 40 @ 100.00, sends that fill again, fills the rest @ 101.00 | a limit buy for 100 at 101.00 | Filled 100 at an average of 100.6, two executions; not 140 at 100.428571 |
| `stale-cancel-reject-then-client-cancel.json` | refuses your cancel; while your replace is Pending Replace, sends that refusal again; confirms the replace; waits for a cancel | a limit buy for 100 at 100.00 (X), a cancel (Y), a replace to 101.00 (W), then a cancel | the order is held under W at 101.00 after Replaced; your last cancel names W in OrigClOrdID (41). A cancel that names X fails the run |

`stale-cancel-reject-then-client-cancel.json` waits up to 10 seconds for each
of your three requests, so a run can take about 31 seconds. The `scenario`
timeout of `serve-scenario.json` (600) and the helpers' default (60 seconds)
allow for that; a timeout of your own must be above 31 seconds.

In a test with the pytest helper, `connect`, `buy` and `wait_done` standing for
your application's own code, as in the [helper's
example](https://github.com/MarvinParanoid/FaultHex/blob/main/helpers/python/README.md):

```python
import json
from decimal import Decimal

def test_a_repeated_fill_is_booked_once(faulthex):
    broker = faulthex("scenarios/duplicate-partial-fill.json")
    with connect(broker.host, broker.port, broker.initiator, broker.broker_comp_id) as app:
        app.buy("A1", "SYNX", "100", limit="101.00")
        order = app.wait_done("A1")

    # Your application's books: the test.
    assert order.cum_qty == Decimal("100")
    assert order.avg_px == Decimal("100.6")
    assert order.executions == 2

    result = broker.wait()
    result.require_pass()
    state = json.loads((result.dir / "broker_state.json").read_text(encoding="utf-8"))
    assert [r["state"] for r in state["orders"][0]["repeats"]] == ["sent"]
```

Without a helper, after the process has ended
([From a test, without a helper](serve.md#from-a-test-without-a-helper)):

```python
with open(f"{run}/broker_state.json") as file:
    order = json.load(file)["orders"][0]
assert order["status"] == "Filled" and order["executions"] == 2
assert [r["state"] for r in order["repeats"]] == ["sent"]
```

### Limits

- A repeat sends a report of the same order that the broker already sent in
  this run. It cannot change a field, leave a report out, or send a report the
  broker never sent.
- Session-level faults (gaps, resends with 43=Y, sequence resets) are not part
  of it.
- Whether your application received the repeat is not observed: `sent` is a
  hand-off to the FIX session.

## Other messages

- In a scenario without `expect`, a cancel request (F) or a cancel/replace
  request (G) is answered with an OrderCancelReject (35=9): CxlRejResponseTo
  1 or 2, CxlRejReason 1 for an unknown order, 0 for one that is already
  done, 99 otherwise. With `expect`, see
  [Cancel and replace on request](#cancel-and-replace-on-request).
- Any other application message is answered with a BusinessMessageReject,
  and handled as `on_unexpected` says.
- An order whose ClOrdID the run has seen is a repeat or is refused: see
  [ClOrdIDs in a run](#clordids-in-a-run).
- An order with PossDupFlag or PossResend that the run has not seen before, under a
  ClOrdID nothing has used, is recorded, not executed and not answered, with a warning. This includes an order
  your client's FIX engine delivers for the first time in answer to a
  ResendRequest, after a gap in the sequence numbers. If a script waits for that
  order and no other order takes it, the run ends as an ERROR; otherwise it can be a
  PASS. A cancel or replace
  with one of these flags is handled like any other.

## ClOrdIDs in a run

FIX 4.4 asks for a ClOrdID that is unique within a trading day, for orders, cancel
requests and replace requests together. FaultHex checks one run. The first message the
broker takes or refuses under a ClOrdID uses it up, whatever becomes of the order or the
request later: filled, canceled, replaced, refused. A scenario without `expect` refuses
every cancel and replace, and does not check whether their ClOrdIDs were used.

These messages do not use up their ClOrdID:

- a request whose OrigClOrdID names no order of the run (CxlRejReason 1, Text
  `unknown_order` in a scenario with `expect`): correct the OrigClOrdID and send it
  again, under the same ClOrdID if you like. A request refused as
  `ambiguous_orig_cl_ord_id`, also with CxlRejReason 1, does use up its ClOrdID;
- a message the FIX engine itself rejects (35=3): the scenario never sees it;
- an order with PossDupFlag or PossResend that the run has not seen before: it gets
  no answer. The order can still come under that ClOrdID without the flag. A request
  cannot use it: it is refused, and from then on the ClOrdID is used up.

What a **new order** (35=D) under a used ClOrdID gets:

| The ClOrdID was used by | Answer |
|---|---|
| the same order (TransactTime aside), and the run took it | none; recorded as a repeated delivery, with or without PossDupFlag or PossResend |
| the same order, and the run refused it | the same refusal again; none if marked PossDupFlag or PossResend |
| another order, a cancel request or a replace request | ExecutionReport ExecType 8, OrdRejReason 6, Text `duplicate_cl_ord_id`, also if the new order is marked PossDupFlag or PossResend |

An order without Symbol, Side or OrderQty cannot be answered with an
ExecutionReport. Without Side the FIX engine itself refuses it (35=3). Without Symbol or
OrderQty it gets a BusinessMessageReject, whatever its ClOrdID, or no answer if it is
marked PossDupFlag or PossResend.

The refused order takes no script and changes nothing in the book. FIX 4.4 Vol 4,
order state matrix F.1.a, shows a second order under the ClOrdID of a working one:
the report combines the reject with **the first order's status**. FaultHex does so
whenever an order of the run goes by that ClOrdID, did before a replace, or has an
open request under it. F.1.a covers only the ClOrdID of an order; for that of an
open request, answering in the same form is FaultHex policy:

```text
35=8  37=<OrderID of the order that has L3>  11=L3  150=8  39=0  38=100  14=0  151=100  103=6  58=duplicate_cl_ord_id
```

ExecType 8 says that the new order was rejected. OrdStatus, OrderQty, CumQty,
LeavesQty, AvgPx, Symbol and Side are those of the order that has the ClOrdID, which
the reject does not change. In the example it is still working: do not take ExecType
8 for the end of it. When no order goes by the ClOrdID (a refused request used it, or
an order no script took), OrderID is `NONE`, OrdStatus is 8 and CumQty, LeavesQty and
AvgPx are zero, as in other rejections.

If the ClOrdID is that of your cancel or replace still open, this report is not the
answer to the request. The request stays open and can still be accepted or refused;
a refusal of it is always an OrderCancelReject (35=9). OrdStatus is `6` or `E` if the
broker has reported the request as pending, and the order's own status if not.

FaultHex differs from FIX 4.4 here in several ways, for orders marked PossResend or
PossDupFlag above all: see [Differences from FIX 4.4](#differences-from-fix-44).

`events.jsonl` records a refused reuse as `order_conflicts_with_held_clordid`, with
`cl_ord_id_used_by`: the message type (`D`, `F` or `G`) and the event of the first
message under that ClOrdID. `request_received` and `requests` in `summary.json`
carry the same field, `null` when no message has used the ClOrdID up before. `order_refused` has
`about_order`, the OrderID whose status the refusal carried, or `null`. The terminal
names the ClOrdID and the kind of message that used it. The ExecID (17) of a
refused order that took no script is in none of these files, only in the FIX messages in `quickfix/`.

## Verdicts and artifacts

A scenario run reports, as every serve run does:

- **Simulator result**: PASS when every script completed and every report
  was handed to the session; ERROR when the run could not finish (timeout,
  lost connection, a report not sent); FAIL when the broker's own book
  broke an invariant.
- **Client expectations** (only with `expect`): FAIL when your application
  sent another request than the scenario expects, or the broker received
  none in the window; the overall **Result** is then FAIL even though the
  simulator passed. ERROR wins over FAIL: when the run could not finish, the
  result is ERROR, and a failed expectation stays recorded in
  `client_expectations`.

- **External business verdict**: always NOT EVALUATED. serve sees what it
  sent, not what your application did with it.

FAIL means that the broker's book broke a rule, or that the broker did not receive the
request the scenario expects, when and as it expects it. ERROR means the run could not
establish a verdict. Exit codes: 0 PASS, 1 FAIL, 2 ERROR, 64 usage; details in
[exit codes by command](quickstart.md#exit-codes-by-command).

An explicit `reject` in a script is the scenario's outcome, not a FAIL.

What each situation of an interactive scenario gives. The reason is
`summary.json` `failure.kind` for a FAIL and `termination.reason` otherwise, as
the helpers report it:

| Situation | Result | Reason | What it says about your client |
|---|---|---|---|
| the expected request came in time | PASS | how the run ended, e.g. `initiator_logout` | it sent the request; not how it booked the answer |
| no request in a window watched to its end | FAIL | `client_expectation` (`not_received`) | the broker received none that counted; whether your client sent one is not known |
| the other kind, other terms, or a request the broker must refuse | FAIL | `client_expectation` (`mismatch`) | it sent a request the scenario does not accept; [not always a defect](#requests-that-cross-an-answer) |
| the request came before the report it should react to | FAIL | `client_expectation` (`premature`) | it did not wait for the report |
| connection lost while an `expect` waits | ERROR | `connection_lost` | nothing: the window was not watched to its end |
| the client logged out while an `expect` waits | ERROR | `initiator_logout` | nothing, as above |
| the scenario refuses the replace (`reject_replace`) | PASS | how the run ended | the refusal was the script; check that your client kept the old terms |
| a second request while one is pending | refused (CxlRejReason 3); the verdict does not change | | it sent a second request before the first was resolved; the first goes on. A warning, unless another `expect` of the order is still to come |
| the scenario never got its order | ERROR | `ended_by_policy`, `scenario_timeout` or `order_timeout` | the order did not match; the lines under `What happened:` (`diagnosis`) name the field, `unmatched_orders` has every candidate |
| a report could not be handed to the session | ERROR | `report_not_sent` | nothing about your client |
| a `repeat_report` the run reached was not sent, or not confirmed | ERROR | how the run ended | nothing about your client; `summary.json` → `repeats` and the check `scenario.repeats_sent` say which |
| a request after the end-of-run window | not part of the verdict | | with `await_initiator` it is answered and recorded; with `"logout": "broker"` it may be neither |

ERROR outranks FAIL: an expectation can fail for a missing request only when
the broker watched its whole window, and no higher-ranking error happened.

**Not received is not the same as not sent.** FaultHex sees what reaches its
broker, not what your client did:

- **The broker received none that counted** (`not_received`). If the terminal
  lists "Requests about this order that did not count", start there. Your client may not have sent
  the request, may have sent it after the window, or the FIX engine may have
  refused it before the broker saw it (`session` → `session_rejects`). Your
  client's own log says which.
- **The broker received it and refused it.** The request and the reason are in
  `summary.json` under `requests`, when the scenario has an `expect`, and your
  client got an OrderCancelReject, or a BusinessMessageReject for a limit
  replace without Price.

A PASS says the broker did its part and your client sent the requests the
scenario expects. **It does not prove that your client received, processed or
booked every execution correctly.** Your test checks that.

**A PASS can go together with messages the broker refused or did not answer.** Once
the scripts have their orders, these change no verdict by default:

- further orders, refused with `no_matching_script`, `duplicate_cl_ord_id` or for a value
  the broker does not support;
- an order with PossDupFlag or PossResend that was not answered;
- a cancel or replace the scenario does not handle;
- a BusinessMessageReject from your client about a report.

Each of these kinds adds a warning to `summary.json`, with a count, and `RequireNoWarnings` /
`require_no_warnings` fails on it. In a scenario with `expect`, these add none; look
for them in `summary.json` under `requests`:

- while an `expect` of the order is open or still to come: a second request refused with
  CxlRejReason 3, one that names such a refused request, and the request that fails the
  `expect` (the run is then a FAIL);
- a repeat of a request already received;
- a limit replace without Price, answered with a BusinessMessageReject.

Some things change neither the verdict nor the warnings. Check them yourself if your
test depends on them:

- a session Reject (35=3) from your client, about a report for example:
  `session.counters.session_rejects_received`, and the Reject in
  `session.session_rejects`;
- a Logout of the broker that was not answered: `termination.session_ended_by` is
  `broker_logout_unanswered`;
- a client that does not log out by itself with `"await_initiator"`:
  `termination.reason` is `observation_window_elapsed`;
- a window cut short by the `scenario` timeout or a signal, and an order, cancel or
  replace that arrives after the broker's Logout: [The observation window](#the-observation-window).

With `"unmatched_orders": "end_run"`, an order no script takes ends the run at once.
With `"on_unexpected": "end_run"`, so does a message type the broker does not support,
or a cancel or replace refused as `cancel_requests_not_supported` or
`replace_requests_not_supported`. The run is then an ERROR if a script was not finished;
otherwise it keeps its verdict, PASS or FAIL. These do not end it: an order refused with
`duplicate_cl_ord_id`, an unanswered order with PossDupFlag or PossResend, a
BusinessMessageReject from your client, and, in a scenario with `expect`, a request
refused with another Text.

**A FAIL is about the scenario, not always about a defect.** `client_expectation`
says that the broker did not get the request the scenario asks for. A client can also
get this FAIL for a second request that FIX 4.4 lets it send early: see
[Requests that cross an answer](#requests-that-cross-an-answer).

Besides the artifacts of [serve.md](serve.md), the run directory holds:

| File                | Contents                                                      |
|---------------------|---------------------------------------------------------------|
| `scenario.json`     | the scenario as understood, defaults made explicit            |
| `broker_state.json` | every order the broker held at the end: quantities, AvgPx, executed notional, status, its trades (ExecID, ClOrdID, quantity, price) and its reports (ExecID, ExecType, hand-off), each with the event that recorded it. Written also when a run ends early |

`summary.json` adds:

- under `scenario`: the scenario's name, schema and SHA-256, and its
  `outcome`: `completed` (every script finished), `ended_by_policy` (an
  `end_run` policy ended the run) or `not_completed`;
- `scripts`: each script's state and every step, `executed`, `failed` or
  `not_reached`, with its planned and actual time and how late it was. An
  `expect` sends nothing: it is `executed` when its expectation was met and
  `failed` when the script reached it and it was not met, for whatever reason;
  `client_expectations` says which;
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
  [serve.md](serve.md#businessmessagerejects-from-your-initiator). In a
  scenario with `repeat_report`, a confirmed one also names the
  `transmission` it refers to;
- `repeats`, only in a scenario with `repeat_report`: see
  [Repeating a report](#repeating-a-report).

## One scenario, several clients

A scenario file describes the broker only. It names no CompIDs, port or
language: the same file works with any FIX 4.4 initiator, through the Go
helper, the pytest helper or a plain `faulthex serve`. What stays with each
client:

- its configuration: host, port and CompIDs (the helpers set these);
- the code that makes it act: when to send the cancel or replace, with which
  ClOrdID;
- the assertions on its own state, in its own language;
- whether its FIX library can send the message at all. A library or an
  application without an OrderCancelReplaceRequest, or that refuses a second
  request while one is pending, cannot play every scenario, and FaultHex does
  not change that.

## Differences from FIX 4.4

The `scenario` profile implements a part of FIX 4.4 and does not claim to conform to
all of it. This list has the differences a client developer is likely to meet.
**Policy** is a choice of FaultHex where FIX leaves room or says otherwise;
**limitation** is something FIX allows or asks for and this version does not do. D.2.c
and the like are the order state change matrices of FIX 4.4, Volume 4. A message can
have more than one thing wrong with it. The tables give the answer for the one they
name; which goes first is in [ClOrdIDs in a run](#clordids-in-a-run) for orders and in
[How requests are answered](#how-requests-are-answered) for requests.

Orders and ClOrdIDs:

| Situation | FIX 4.4 | FaultHex | Kind |
|---|---|---|---|
| a ClOrdID is used twice | must be unique within a trading day | checked within one run, with [exceptions](#clordids-in-a-run); nothing is remembered between runs | limitation |
| the same order again, unmarked | rejected, OrdRejReason 6 (F.1.b shows it with another OrderQty) | a repeat of an order the run took: no answer. Of one it refused: the same refusal | policy |
| the same order again, PossResend=Y | answered with the order's status (F.1.b); a session test case of Volume 2 ignores it with a warning | no answer; a warning | policy |
| an order not seen before, PossResend=Y | a new order (F.1.b) | not executed and not answered, unless its ClOrdID is used (OrdRejReason 6); a warning | limitation |
| an order not seen before, PossDupFlag=Y, for example after a ResendRequest | processed as usual | not executed and not answered, unless its ClOrdID is used (OrdRejReason 6); a warning | limitation |
| a new order under the ClOrdID of an open cancel or replace | not described; F.1.a covers the ClOrdID of an order | rejected, OrdRejReason 6, with the status of the order that request is about; this is no answer to the request | policy |

Cancel and replace requests:

| Situation | FIX 4.4 | FaultHex | Kind |
|---|---|---|---|
| a cancel or replace that reaches the broker before it has acknowledged the order | a cancel may be taken: Pending Cancel, then Canceled (B.1.d); no matrix shows a replace | refused with OrdStatus `A`: CxlRejReason 2 and a failed `expect` if one is still to come, 99 if not | limitation |
| a second request, with a new ClOrdID, while one is open | a broker may process several (D.2.a to D.2.c) or refuse the second with CxlRejReason 3 (D.2.d) | refused, CxlRejReason 3, if its OrigClOrdID names the order | policy |
| a cancel or replace naming a replace the scenario has meanwhile refused | a replace is processed against the order as it stands (D.2.c) | refused as stale, CxlRejReason 99; an `expect` of the order that is open or still to come fails | policy |
| OrigClOrdID (41) in an OrderCancelReject | the last accepted ClOrdID, except for an unknown order (35=9); the text on 35=G also names the request's own | the last accepted one while a request is open, and in a scenario without `expect`; otherwise, and always for an unknown order, the request's own | policy |
| OrigClOrdID names no order, or more than one, and the ClOrdID was used before | not described | CxlRejReason 1; in a scenario with `expect` the reuse is recorded | policy |
| a request about an unknown order | not settled: B.1.f says only that the OrigClOrdID is not used up | its ClOrdID stays free | policy |
| the same request again, marked or not | unmarked: its ClOrdID must be unique, CxlRejReason 6; PossResend: the application checks whether it has seen it | no answer in a scenario with `expect`, except that one about an unknown order is refused again; answered again in a scenario without `expect` | policy |
| a replace that raises OrderQty of a filled order | may reopen it, if the parties agree | refused, CxlRejReason 0 | policy |
| a replace that changes OrdType or Side | OrdType may change, Side within limits; a broker that does not support it answers CxlRejReason 2 | refused, CxlRejReason 99 | limitation |
| a replace that changes another field, TimeInForce (59) or Account (1) for example | applied, or refused with CxlRejReason 2 | can be accepted, but the new value is ignored and no report says so; only OrderQty and Price change | limitation |
| Pending Cancel, Pending Replace | recommended unless the answer is immediate | sent only when the scenario has the step | policy |
| OrderStatusRequest (35=H), OrderMassCancelRequest (35=q) | defined | answered with a BusinessMessageReject | limitation |

After a replace that names another TimeInForce, `broker_state.json` still has the one the
order came with. It has no Account, HandlInst or ExecInst at all.

The session:

| Situation | FIX 4.4 | FaultHex | Kind |
|---|---|---|---|
| reconnecting after a lost connection | the session goes on | the run has ended; neither it nor its orders are continued | limitation |
| continuing the sequence numbers of an earlier run | usual within a trading day | refused; each run starts at MsgSeqNum 1 ([why](serve.md#fix-session-sequence-numbers)) | policy |

## Limits of this version

- Assertions on the initiator only through `expect`: whether it sends the
  cancel or replace the scenario expects, in time. What it does with the
  reports is not observed.
- One unresolved request per order; no replace of OrdType, Side or Symbol;
  no mass cancel, order status request, trade corrections or market data.
- Idempotency covers one run: a repeated request is recognised within the
  run that received it, not across runs or processes.
- One initiator, one session, loopback only.
- `repeat_report` repeats reports of the broker's own; no omitted reports,
  changed fields or session-level faults.
