# Observed FIX 4.4 exchange

The actual message sequence of the built-in experiments (`faulthex demo`),
captured from the QuickFIX message logs of a real run. Synthetic data
throughout: one order, one symbol, one counterparty, all on loopback.

SOH is rendered as `|`. The bytes themselves are never altered; this is a
view, not a transformation. Timestamps are from one run and will differ.

Evidence names in brackets are the test assertions that check each step, in
`tests/integration/test_recovery.cpp`.

## Session retransmission versus duplicate application report

These are different things and the experiment turns on not confusing them.

A **session retransmission** is the FIX session layer re-sending a message the
peer never acknowledged. It reuses the original `MsgSeqNum(34)`, sets
`PossDupFlag(43)=Y`, and carries the original `SendingTime` in
`OrigSendingTime(122)`. The business content is unchanged because it *is* the
original message. Applying it twice would be a client defect.

A **duplicate application report** is the counterparty sending a second,
genuinely new message that happens to describe the same execution. It has a
fresh `MsgSeqNum`, no `PossDupFlag`, and a new `SendingTime`. The session
layer is working correctly; the counterparty is not. Applying it twice is
still a client defect, and the FIX session layer will not protect against it.

Both are deduplicated by `ExecID(17)` in `ClientLedger`, which is why
`PossDupFlag` is deliberately excluded from execution identity: a replay has
to compare *equal* to the message it replays.

## Recovery: a suppressed fill, recovered natively

### First connection

```
-> 8=FIX.4.4|9=66|35=A|34=1|49=CLIENT|52=...24.909|56=BROKER|98=0|108=5|10=101|
<- 8=FIX.4.4|9=66|35=A|34=1|49=BROKER|52=...24.909|56=CLIENT|98=0|108=5|10=101|
-> 8=FIX.4.4|9=135|35=D|34=2|49=CLIENT|52=...24.909|56=BROKER|11=CLIENT-ORDER-001|
   21=1|38=100|40=2|44=10.00|54=1|55=TEST|60=...|10=182|
<- 8=FIX.4.4|9=172|35=8|34=2|49=BROKER|52=...24.909|56=CLIENT|6=0.00|
   11=CLIENT-ORDER-001|14=0|17=ACK-001|37=BROKER-001|38=100|39=0|54=1|55=TEST|
   60=...|150=0|151=100|10=023|
```

Logon, the single limit order, the acknowledgement. The acknowledgement
crossing is the positive control: a later absence cannot be blamed on a relay
that never worked.

The broker then records the execution in `BrokerLedger` and sends its report.
The relay sees it and suppresses it. The client never receives it:

```
XX 8=FIX.4.4|9=190|35=8|34=3|49=BROKER|52=20261221-07:59:24.909|56=CLIENT|
   6=10.00|11=CLIENT-ORDER-001|14=40|17=TRADE-001|31=10.00|32=40|37=BROKER-001|
   38=100|39=1|54=1|55=TEST|60=...|150=F|151=60|10=162|
```

`XX` marks the suppressed frame. It appears in the broker's log because the
broker sent it, and is absent from the client's log because not one byte of it
was written to the client's socket. The relay then closes both sides.

[`a suppressed fill is recovered by native FIX resend`, steps 1 and 2]

### Reconnect and recovery

The initiator reconnects on its own, with the same session, the same
CompIDs, the same FileStore and no sequence reset.

```
-> 8=FIX.4.4|9=66|35=A|34=3|49=CLIENT|52=...25.950|56=BROKER|98=0|108=5|10=100|
<- 8=FIX.4.4|9=66|35=A|34=4|49=BROKER|52=...25.951|56=CLIENT|98=0|108=5|10=102|
```

The broker's Logon carries `34=4`. The client expected `34=3`, and its engine
asks for the gap. Nothing in the harness sends administrative messages:

```
-> 8=FIX.4.4|9=64|35=2|34=4|49=CLIENT|52=...25.951|56=BROKER|7=3|16=0|10=231|
```

`BeginSeqNo(7)=3`, `EndSeqNo(16)=0` — open-ended, covering the lost message.
[step 3]

QuickFIX replays the stored message from the broker's FileStore:

```
<- 8=FIX.4.4|9=221|35=8|34=3|43=Y|49=BROKER|52=...25.951|56=CLIENT|
   122=20261221-07:59:24.909|6=10.00|11=CLIENT-ORDER-001|14=40|17=TRADE-001|
   31=10.00|32=40|37=BROKER-001|38=100|39=1|54=1|55=TEST|60=...|150=F|151=60|
   10=168|
```

- `34=3` — the original sequence number, not a new one.
- `43=Y` — PossDupFlag, set by `Session::resend`.
- `122=20261221-07:59:24.909` — exactly the `52` of the suppressed original.
- Business payload identical: `17=TRADE-001`, `150=F`, `14=40`, `151=60`.

[steps 4 and 5]

Then a gap fill for the administrative messages that were never missed:

```
<- 8=FIX.4.4|9=97|35=4|34=4|43=Y|49=BROKER|52=...25.952|56=CLIENT|
   122=...25.952|36=5|123=Y|10=136|
```

This is permitted and expected. A `SequenceReset-GapFill` **over sequence 3**
instead of the replay would have failed the experiment, and is checked for
explicitly: the frame carrying the lost sequence must be an ExecutionReport.

The client applies `TRADE-001` once. Broker and client both read
executed 40, leaves 60, one execution. [steps 6 and 7]

## What the fixture never does

- No `ResendRequest` is written by the harness; the only `35=2` on the wire
  came from the client's engine.
- No `ExecutionReport` is replayed by the fixture. The broker fixture issues
  exactly two sends -- the acknowledgement and the fill -- while the engine
  puts three application messages on the wire. The difference is the replay.
- No sequence number is reset, and `141` is never sent.
- The FileStore is not reinitialised between the disconnect and the recovery.

## Scenario C/D: a business duplicate, which is a different thing entirely

Recorded from `faulthex demo duplicate --client buggy`, SOH rendered as `|`.
Nothing is injected and nothing disconnects: this is a healthy transport
carrying one message too many.

```
-> 8=FIX.4.4|9=66|35=A|34=1|49=CLIENT|52=...57.880|56=BROKER|98=0|108=5|10=104|
<- 8=FIX.4.4|9=66|35=A|34=1|49=BROKER|52=...57.881|56=CLIENT|98=0|108=5|10=105|
-> 8=FIX.4.4|9=135|35=D|34=2|11=CLIENT-ORDER-001|21=1|38=100|40=2|44=10.00|
   54=1|55=TEST|60=...57|10=191|
<- 8=FIX.4.4|9=172|35=8|34=2|17=ACK-001|150=0|39=0|14=0|151=100|10=033|
<- 8=FIX.4.4|9=190|35=8|34=3|17=TRADE-001|150=F|39=1|14=40|32=40|31=10.00|
   151=60|10=172|
<- 8=FIX.4.4|9=190|35=8|34=4|17=TRADE-001|150=F|39=1|14=40|32=40|31=10.00|
   151=60|10=170|
```

Compare the last two frames with the replay in the recovery scenario above.
They say the same business thing, and they are not the same event:

| | session retransmission (B) | business duplicate (C/D) |
|---|---|---|
| MsgSeqNum (34) | the original, `3` | a new one, `4` |
| PossDupFlag (43) | `Y` | absent |
| OrigSendingTime (122) | the original 52 | absent |
| Who produced it | the sending engine's store | the application |
| Who may filter it | the session layer | nobody but the application |

That last row is the whole scenario. A repeat of `34=3` would be discarded by
QuickFIX before `fromApp` ever ran, and a test built on it would be measuring
the engine's sequence handling rather than the client's deduplication. The
duplicate here carries `34=4` and no `43`, so there is no session rule that
could touch it: it reaches the application, and what happens next is the
application's own doing.

Which is why the experiment proves delivery before it looks at any ledger —
two `frame_observed` events for `17=TRADE-001`, the second with a higher
sequence and no PossDupFlag, both written downstream, and two trade reports
counted by the client's `fromApp`. Only then does the outcome mean anything:

- healthy: applied once. 40 executed, 60 leaves, one execution identity, two
  reports received. Broker and client agree.
- buggy: applied twice. 80 executed, 20 leaves, still one execution identity,
  two reports received. The broker still says 40. `faulthex` exits 1.

The buggy client reaches 80 by adding `32=40` twice, not by copying `14=40`.
A client that assigned the reported `CumQty` to its own total would land on 40
and look correct, and the negative control would prove the opposite of what it
claims.
