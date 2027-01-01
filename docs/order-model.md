# The order model: states, quantities, `Filled` and `AvgPx`

FaultHex keeps an order's state twice. The **broker ledger** is the truth of
what the simulated broker did. The **client ledger** is what a client
application should conclude from the reports it receives. They are derived
independently and compared, never copied from each other. This page
describes the model both share. It applies to `faulthex demo` and to
`faulthex serve` alike. `serve` keeps only the broker ledger (see
`docs/serve.md`).

## States

| `OrdStatus` | FIX `39` | Meaning |
|-------------|----------|---------|
| `PendingNew` | — | client side only: sent, not yet acknowledged. Never on the wire |
| `New` | `0` | acknowledged, nothing executed |
| `PartiallyFilled` | `1` | something executed, something left |
| `Filled` | `2` | everything executed. **Terminal** |

The reports the broker sends, and the only status pairs the FIX mapping
accepts in either direction:

| Report | `ExecType` (150) | `OrdStatus` (39) |
|--------|------------------|------------------|
| acknowledgement | `0` New | `0` New |
| execution, order not complete | `F` Trade | `1` PartiallyFilled |
| execution that completes the order | `F` Trade | `2` Filled |

Any other pair is refused on the way out and on the way in. So is a pair that
contradicts its own quantities: `Filled` with `LeavesQty > 0`, or
`PartiallyFilled` with `LeavesQty = 0`.

### In the `scenario` profile

The scripted broker of `faulthex serve --scenario` has more states and reports.
Its report check accepts these pairs, and no others. One report is built outside
that check, the rejection of a reused ClOrdID described below the table:

| Report | `ExecType` (150) | `OrdStatus` (39) |
|--------|------------------|------------------|
| acknowledgement | `0` New | `0` New, CumQty 0 |
| execution | `F` Trade | `1` or `2` as above; `6` or `E` while a cancel or replace is pending, whatever is left |
| reject | `8` Rejected | `8` Rejected, CumQty 0, with OrdRejReason |
| cancel of the rest, by the broker or on request | `4` Canceled | `4` Canceled, LeavesQty 0 |
| expiry | `C` Expired | `C` Expired |
| cancel request pending | `6` Pending Cancel | `6` Pending Cancel |
| replace request pending | `E` Pending Replace | `E` Pending Replace |
| replace accepted | `5` Replaced | the status under the new terms: `0`, `1` or `2` |

**A new order under a used ClOrdID** is rejected with `ExecType` `8` and OrdRejReason
6. When an order of the run has that ClOrdID, OrdStatus, OrderQty, CumQty and
LeavesQty are that order's: `150=8` with `39=0`, or with `39=1` and CumQty 40. The
report says that the new order was rejected and that the first one stands as shown.
When no order has it, the report is an ordinary rejection with `39=8` and zeros. See
[ClOrdIDs in a run](scenarios.md#clordids-in-a-run).

Pending Cancel and Pending Replace are statuses of a report, never of the
broker's book: the book keeps New or PartiallyFilled, and a trade while a request
is pending is reported with `6` or `E` under the order's current ClOrdID and old
terms. Canceled, Rejected and Expired are terminal, like Filled. The scenario
profile reports AvgPx at six decimals, half up, from the same exact cost (see
[scenarios.md](scenarios.md#comparing-prices-and-averages)).

## Quantity invariants

On both ledgers, at every moment:

```
0 <= executed_qty <= original_qty
leaves_qty = original_qty - executed_qty
```

and the status follows from the quantities: `New` while nothing is executed,
`PartiallyFilled` while `0 < executed_qty < original_qty`, `Filled` when
`executed_qty = original_qty`.

- An execution that would take `executed_qty` past `original_qty` is refused
  (`quantity_out_of_bounds`), before any state changes: 101 of 100 never
  happens.
- An execution with `LastQty <= 0` is refused.
- The client accumulates its total from `LastQty`, and its status from its
  own total. It never adopts the broker's `CumQty` or `OrdStatus`. A client
  that copied them would agree with the broker by construction.

## `Filled` is terminal

Once an order is `Filled`, a **new** execution against it is refused as
`order_closed`. Trade corrections, busts and cancellations are not modelled.

Identity is checked before state, so a terminal order still behaves correctly
under repeats:

- a repeat of an execution or acknowledgement already accepted is a
  duplicate, ignored without changing anything;
- a different story under an `ExecID` already used is a conflict;
- an acknowledgement that arrives late, after executions, rolls nothing back;
- only an execution never seen before is `order_closed`, and since it is
  refused it is not remembered.

The broker keeps every report it issued and can issue each one again
unchanged, for a session-level resend, after `Filled` as before it.

## `AvgPx` and rounding

Prices have two decimal places. A price received in an order or a replace
request may be written with more decimals when every digit beyond the second
is zero: `100.0000` is read as `100.00`, `100.1200` as `100.12`. A non-zero
digit beyond the second (`100.125`, `100.001`) is refused, never rounded; so is
a fraction longer than 15 digits. Scenario files and the configuration keep
the strict form, at most two decimals. Whether a later order repeats an
earlier one is still decided on the text as received, so the same ClOrdID with
`100.00` and then `100.0000` is not a repeat.

Each ledger keeps the **exact** cost of what it executed:

```
executed_cost = Σ LastQty × LastPx        (in hundredths, int64)
AvgPx         = executed_cost / executed_qty, rounded half-up to 0.01
```

- Rounding happens once, on the exact total. An average is never recomputed
  from an earlier, already rounded average, so it does not drift over many
  executions.
- Half-up on the last decimal place, which for these non-negative values is
  also half away from zero: 30 at 100.00 and 70 at 100.01 cost 1 000 070
  hundredths, and 1 000 070 / 100 = 10 000.7, so `AvgPx` is 100.01.
- The division uses quotient and remainder in `int64`, with no wider type,
  so it gives the same result with every compiler.
- A cost that would not fit in `int64` (about 9.2 × 10^16 currency units) is
  refused as `quantity_out_of_bounds`, not wrapped. The `serve` configuration
  refuses a `max_qty` whose cost at `fill_price` would not fit.
- The client computes its own `executed_cost` from `LastQty` and `LastPx`,
  and does not take the broker's `AvgPx`. A trade report without `LastPx` is
  refused.

With a single execution, as in `serve`'s `new-then-fill`, `AvgPx` equals
`LastPx` exactly.

The history of this model, and why `Filled` arrived only in 0.2.0-alpha.1,
is deviation C26 in `docs/M0-deviations.md`.

## ClOrdIDs

An order goes by one ClOrdID at a time: its own, then that of each request the
broker accepted. The broker's book never holds two orders that go, went, or with
an open request may go by the same one. A new order or a request under a ClOrdID the
run has seen is refused before it reaches the book; see
[ClOrdIDs in a run](scenarios.md#clordids-in-a-run).
