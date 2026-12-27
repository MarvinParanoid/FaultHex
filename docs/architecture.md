# How FaultHex works

This page explains the design behind the built-in experiments and the
evidence every run writes. For running FaultHex, start with the
[README](../README.md) and [quickstart.md](quickstart.md).

## Why

An order management system that is correct on a healthy network is not the
same thing as an OMS that is correct. The interesting failures in electronic
trading live in the gap between the FIX session layer and the application
above it:

- A message is lost in flight. The session engine recovers it by its own
  resend mechanism. Does the application end up with the right position, or
  does it double-count the recovered fill?
- The counterparty reports the same economic execution twice, as two distinct
  application messages with different sequence numbers. The session layer
  cannot filter that — it is not a retransmission, it is a second message. Does
  the application deduplicate on execution identity, or does it book the trade
  twice?

Testing that requires making the failure happen, not waiting for it, and it
requires being able to tell apart "the message never arrived" from "the message
arrived and the application mishandled it". That distinction is the whole
design.

FaultHex is a laboratory for those questions: a real TCP relay between two real
FIX engines, a fault that fires exactly once on a frame you describe, and a
journal that records what happened at each stage so a verdict can be audited
rather than believed.

## Architecture

```
  ┌────────────────┐        ┌───────────────────────┐        ┌────────────────┐
  │ client engine  │        │        relay          │        │ broker engine  │
  │   (QuickFIX    │◄──TCP──┤  frame decoder        ├──TCP──►│   (QuickFIX    │
  │   initiator)   │        │  one-shot fault       │        │   acceptor)    │
  │                │        │  byte-for-byte relay  │        │                │
  │  client ledger │        └───────────┬───────────┘        │ broker ledger  │
  └────────────────┘                    │                    └────────────────┘
                                        │ every stage
                                        ▼
                                  ┌───────────┐
                                  │  journal  │──► events.jsonl, wire.*.fix,
                                  └───────────┘    manifest.json, summary.json
```

Five pieces, deliberately separated:

**`wire`** — a streaming FIX 4.4 frame decoder and a bidirectional loopback TCP
relay. The decoder is length-driven: it reads `BodyLength(9)` and takes exactly
that many bytes, never scanning for `10=`, so a field whose value contains the
checksum pattern cannot split a frame. The relay forwards bytes it has decoded
*unchanged* — it never re-serialises — and bounds how much it will hold for a
peer that has stopped reading.

**`chaos`** — the fault. One predicate, matched against the decoded frame's
fields (direction, MsgType, ExecType, ExecID, CumQty, and whether PossDupFlag
is set), firing a bounded number of times. The fault outlives a connection, so
"suppress one transmission and let the engine recover" is expressible at all.

**`fixtures`** — two real QuickFIX engines with real FileStores, and the FIX
4.4 ⇄ domain mapping. No shortcuts: the client reaches the broker only through
two TCP connections and the relay between them.

**`model`** — the broker's and the client's ledgers, as pure domain code with
no FIX and no sockets. They are independent: the client's position is built
from `LastQty(32)` as executions arrive, never by copying the `CumQty(14)` the
broker reported. A client that copied `CumQty` would arrive at the right total
by accident, and the experiment would prove the opposite of what it claims.

**`trace` and `experiment`** — the journal, and the runner that composes
everything into a scenario and decides what the result means.

## The built-in experiments in detail

```
faulthex demo <scenario> --out DIR [--client healthy|buggy] [--timeout SECONDS]
```

| Scenario | What happens | Expected |
|---|---|---|
| `baseline` | an order is acknowledged and filled once; nothing is injected | PASS |
| `recovery` | the fill is suppressed on the wire; QuickFIX's own resend recovers it | PASS |
| `duplicate` | the same execution is reported twice, as two application messages | PASS |
| `duplicate --client buggy` | the same, against a client that omits business deduplication | **FAIL** |

The two clients differ in one thing only: whether the application checks
`ExecID` before applying an execution.

### recovery — a native FIX resend

The relay suppresses one `ExecutionReport` on its way to the client and closes
the connection. Nothing in FaultHex writes a `ResendRequest`, replays a report,
resets a sequence number or touches a FileStore. The client's engine reconnects,
notices the gap, asks for it, and the broker's engine replays the report from
its own store with `PossDupFlag(43)=Y` and `OrigSendingTime(122)` set. The
client applies it once.

What the relay actually saw, with `SOH` shown as `|`:

```
c2b  35=A|34=1|…                      logon
c2b  35=D|34=2|11=CLIENT-ORDER-001|…  the order
b2c  35=8|34=2|17=ACK-001|150=0|…     acknowledged
b2c  35=8|34=3|17=TRADE-001|150=F|14=40|32=40|31=10.00|151=60     SUPPRESSED
     ── connection closed: fault_injected ──
c2b  35=A|34=4|…                      reconnect
c2b  35=2|7=3|16=0|…                  ResendRequest, sent by the client's engine
b2c  35=8|34=3|43=Y|122=…|17=TRADE-001|150=F|14=40|32=40|…        the replay
```

The verdict is a chain, and each link is established against the one before
it — because "the two ledgers agree" is worth nothing on its own. Ledgers also
agree when the fault never fired, when the client reconnected for an unrelated
reason, and when the replay the relay decoded was never written to anyone.

```console
  [ok] evidence  fault.suppressed_the_original            fault_injected events for TRADE-001: 1
  [ok] evidence  fault.nothing_was_written                connection=1 seq=3 forwarded_b2c=4 partial_writes=0
  [ok] evidence  session.reconnected                      connection 1 closed: fault_injected; reconnected as 2
  [ok] evidence  recovery.resend_requested                ResendRequests: 1 (conn 2 [3,0]); gap at seq 3, connections opened after the loss: 2
  [ok] evidence  recovery.replay_is_well_formed           ExecutionReport(TRADE-001) frames observed b2c: 2; retransmission after the request on connection 2: seq 3
  [ok] evidence  recovery.replay_was_delivered            ExecutionReport(TRADE-001) frames forwarded b2c: 1; the retransmission was written downstream
  [ok] evidence  recovery.native_replay                   requested=2 sent=3 resent=1 replayed_seq=3 lost_seq=3
  [ok] evidence  transport.only_expected_disruption       observed=9 forwarded=8 suppressed=1 abandoned=0 write_failed=0 errors=0 closes=[fault_injected]
```

The fault took frame 3 on connection 1; connection 1 closed *after that*, and
the close says `fault_injected`; a *different* connection opened after that
close; the `ResendRequest` covering sequence 3 was seen on a connection that
opened after the loss, *after* it opened; the retransmission arrived on that
same connection *after* the request; and it was written downstream, not
merely decoded.

Only orderings the network already guarantees are asserted — a client cannot
ask for a gap on a connection that does not exist yet, and a broker cannot
answer a request it has not received. *Which* connection carries the recovery
is not one of them: an initiator may open a connection and drop it before
sending anything, so the connection that matters is found from where the
`ResendRequest` arrived rather than assumed to be the first reopen.

### duplicate — a business duplicate, which is a different thing

The broker sends the *same execution* a second time: same `ExecID`, same
`LastQty`, same price, but a fresh `MsgSeqNum` and no `PossDupFlag`.

```
b2c  35=8|34=3|17=TRADE-001|150=F|39=1|14=40|32=40|31=10.00|151=60
b2c  35=8|34=4|17=TRADE-001|150=F|39=1|14=40|32=40|31=10.00|151=60
```

This is not a retransmission and the session layer must not treat it as one:

| | session retransmission | business duplicate |
|---|---|---|
| `MsgSeqNum(34)` | the original's | a new one |
| `PossDupFlag(43)` | `Y` | absent |
| `OrigSendingTime(122)` | present | absent |
| produced by | the FIX engine, from its store | the application |
| may be filtered by the engine | yes | **no** |

So the second message reaches the client's application callback, and whether
the execution is counted once is a question about the application, not about
the session. That is what makes it the interesting test.

### healthy versus buggy

The two clients differ in exactly one thing: whether the application checks
`ExecID` before applying an execution. Nothing else — not the transport, not
the engine, not the ledger arithmetic.

```console
$ faulthex demo duplicate --out runs/healthy ; echo "exit=$?"
  [ok] invariant client.counts_execution_once             applied=1 executed_qty=40 leaves_qty=60 received_reports=2 unique_exec_ids=1
  [ok] invariant client.reported_cum_qty_agrees           the broker's last claimed CumQty was 40; the client accumulated 40 from LastQty
  [ok] invariant client.accounting_is_self_consistent     applied=1 distinct execution ids=1
PASS: duplicate: every invariant held
exit=0

$ faulthex demo duplicate --client buggy --out runs/buggy ; echo "exit=$?"
  [XX] invariant client.counts_execution_once             applied=2 executed_qty=80 leaves_qty=20 received_reports=2 unique_exec_ids=1
  [XX] invariant ledgers.agree                            broker executed=40 leaves=60 | client executed=80 leaves=20
  [XX] invariant client.reported_cum_qty_agrees           the broker's last claimed CumQty was 40; the client accumulated 80 from LastQty
  [XX] invariant client.accounting_is_self_consistent     applied=2 distinct execution ids=1
FAIL: duplicate: invariant client.counts_execution_once does not hold -- expected that the client application counted the execution exactly once; observed applied=2 executed_qty=80 leaves_qty=20 received_reports=2 unique_exec_ids=1
exit=1
```

`received_reports=2` in both: the duplicate reached the application either way.
`unique_exec_ids=1`: there was only ever one economic execution. The healthy
client ends at 40 and the buggy one at 80, on identical input.

`--client buggy` is the negative control, and it is accepted only for
`duplicate` — offering it elsewhere would be a switch that silently changes
nothing. Every evidence check is green in the failing run: the FAIL is a proven
invariant violation, not a timeout or a disconnection wearing its clothes.

## The evidence model

Every run writes, into `--out`:

```
events.jsonl   every evidence event, in id order, with connection ids
wire.c2b.fix   raw bytes, client → broker, byte for byte as they crossed
wire.b2c.fix   raw bytes, broker → client
manifest.json  what was run, against which pinned dependencies
summary.json   the verdict, and every check behind it with the events it cites
quickfix/      both engines' own FileStore and FileLog
```

The journal keeps the stages of a frame's life apart, because conflating any
two of them produces a confident claim nobody checked:

| Event | What it means, and what it does not |
|---|---|
| `frame_observed` | the relay decoded a complete frame. Not that it will be delivered. |
| `fault_decision` | the predicate was evaluated. Not that anything was suppressed. |
| `fault_injected` | the frame was dropped and not one byte was written downstream. |
| `frame_enqueued` | queued for writing. Not written. |
| `frame_forwarded` | the local write completed. **Not** that the peer application received anything. |
| `frame_write_failed` | with how many of how many bytes actually went out. A partial write is neither delivery nor suppression. |
| `frame_abandoned` | queued, then discarded on close. |
| `connection_close` | with the reason it ended — the first reason, not the last thing to happen. |

Application-level facts — a report reaching the client's callback, an execution
being applied to a ledger — are separate events again. A completed socket write
is not evidence that an application received anything; only the ledger is.

Every `frame_observed` event carries the offset and length of that frame in its
raw stream file, so any claim can be checked against the original bytes:

```bash
python3 - <<'PY'
import json
e = [json.loads(l) for l in open("runs/buggy/events.jsonl")]
raw = {"c2b": open("runs/buggy/wire.c2b.fix","rb").read(),
       "b2c": open("runs/buggy/wire.b2c.fix","rb").read()}
for ev in e:
    if ev["type"] == "frame_observed":
        w = ev["context"]["wire"]
        print(ev["event_id"], raw[w["stream"]][w["offset"]:w["offset"]+w["length"]])
PY
```

Each check in `summary.json` cites the event ids behind it. A claim with no
citation is a claim nobody can check.
