# Changelog

All notable changes to FaultHex. Versions follow `MAJOR.MINOR.PATCH` with an
optional prerelease suffix; while the major version is 0, any release may
change interfaces.

## [Unreleased]

### Fixed

- **A cancel or replace that names a request still open is refused about its
  order.** While a replace L3 of order L1 was unresolved, a request with
  OrigClOrdID L3 was answered as about an unknown order (OrderID `NONE`,
  OrdStatus 8, CxlRejReason 1). It is now refused with the order's OrderID and
  status, CxlRejReason 3 and OrigClOrdID L1, the last accepted ClOrdID.
- **So is one that names a refused request.** One refused because another was open,
  or because the order was done, was forgotten, and a request naming it was about
  an unknown order. It is now answered as stale (CxlRejReason 99), or 0 when the
  order is done. In a scenario without `expect` this held for every refused
  request; the answer there is now the order's OrderID and status, the last
  accepted ClOrdID, and CxlRejReason 99 or 0.
- **A ClOrdID used for two orders no longer sends a request to the wrong one.** A
  request could be answered about another order, depending on the sequence of the
  orders in the scenario. A ClOrdID in use now goes before an old or refused one,
  and one that two orders use is refused (CxlRejReason 1,
  `ambiguous_orig_cl_ord_id`) without touching either. A test that gives two orders
  the same ClOrdID can change its result, either way.
- **A used ClOrdID with other content is always answered.** With an OrigClOrdID
  that named no order, the client got no answer and the run ended as an ERROR. The
  answer is now CxlRejReason 1 when no order can be named, 6 when one can. The run
  goes on, to PASS or FAIL.
- **A reused ClOrdID no longer stops the script while a request is open.** The
  refusal failed the next `expect`, and the open request was never answered. It is
  now refused as before and listed in `unexpected`; the script goes on.
- **A new order can no longer take the ClOrdID of a cancel or replace request.**
  The order was taken while the request was open or after it was refused, and two
  orders could go by one ClOrdID: requests naming it reached the wrong order or
  none. After the request was accepted, the run ended as an ERROR of the broker
  itself (`ledger_refused`). Such an order is now rejected with OrdRejReason 6 and
  `duplicate_cl_ord_id`, at whatever moment it comes, and the scenario goes on.
- **`broker_state.json` → `cancel_rejects`** lists the refusals of a scenario
  without `expect` too, as `docs/scenarios.md` says.

### Added

- **`sent_orig_cl_ord_id`** in `requests`, `cancel_rejects` and the events of a
  refusal: the OrigClOrdID (41) the broker sent. `orig_cl_ord_id` stays the one
  the request carried. `refers_to` has the new values `pending` and `ambiguous`,
  `route` the new value `ambiguous_order`. The events `cancel_request_refused` and
  `replace_request_refused` also name the request (`cl_ord_id`, `orig_cl_ord_id`,
  `refers_to`).
- **`cl_ord_id_used_by`** in the event of a refused order that reused a ClOrdID, in
  `request_received` and in `requests`: the message type and event of the first
  message under that ClOrdID. `about_order` in `order_refused`: the OrderID whose
  status the refusal carried.
- **The terminal says why an expected request did not count:** a repeat of one
  already received, or one refused earlier, with its ClOrdID, time and reason.

### Changed

- **The rejection of an order that reuses an order's ClOrdID carries that order's
  status.** OrderID, OrdStatus, OrderQty, CumQty, LeavesQty, AvgPx, Symbol and Side
  are those of the order that has the ClOrdID, after the FIX 4.4 order state matrix
  F.1.a. They were OrderID `NONE`, OrdStatus 8 and zeros, which read as if the
  working order had been rejected. ExecType 8 and OrdRejReason 6 are unchanged.
- **An order the broker refused has used up its ClOrdID.** Another order under it is
  rejected with OrdRejReason 6; it could take a script before. The same order
  again gets the same refusal, as before. Send a corrected order under a new
  ClOrdID. A test whose client corrects an order under the same one can turn from PASS
  to ERROR, because the script never gets its order.
- **A refused request uses up its ClOrdID in more cases.** This follows from the
  first fix: a request that names an open one used to be about no order and could
  be sent again, unchanged, once the open one was accepted. It is now a repeat of
  a refused request, is not answered, and the scenario goes on waiting. Send a new
  ClOrdID. A test that relied on the old behaviour can change its result, either way. A
  repeat of a request refused for a reused ClOrdID is not answered either.
- **OrigClOrdID in a refusal about an order with a request open** is the last
  accepted ClOrdID, also when the request named an older one.
- **Fewer warnings about a second request.** One that names an open request adds no
  warning and no `unexpected` entry while an `expect` of the order is open or to
  come, as one naming the last accepted ClOrdID did before, so
  `RequireNoWarnings` / `require_no_warnings` no longer fail on it. Without such an
  `expect` the warning now says that an earlier request was still unresolved.
- **Long ClOrdIDs in a scenario without `expect`.** One over 128 bytes in a refused
  request is now recorded, cut, and named in `text_encoding`; the test helpers then
  refuse to read the book, as they do in a scenario with `expect`.
- **The documentation begins with the published Linux archive.** README, quickstart
  and the guides of the test helpers use it instead of a build from source, and the
  quickstart lists the exit codes of each command. The program is unchanged.
- **The documentation lists the differences from FIX 4.4** in `docs/scenarios.md`, each
  marked as a policy or a limitation. It also says how a request that crosses an answer
  is refused, which Text a scenario without `expect` sends, and when a run with a `hold`
  is a PASS. The program is unchanged.

### Known limitations

- **A client whose requests cross an answer can get a FAIL.** A cancel or replace
  that names a replace the broker has just refused is refused as stale, and the `expect` that waits for the
  next request fails, although FIX 4.4 allows the message. One that comes before that
  refusal is refused too, and the `expect` fails if no new request follows. Let the
  client wait for each answer.
- **An order first received with PossDupFlag or PossResend is not answered,** also when
  the client's FIX engine delivers it after a ResendRequest. (Under a ClOrdID already
  used it is rejected.) The run adds a warning and
  can still be a PASS.
- **Ctrl+C or SIGTERM after every script has finished** does not change the verdict: the
  run can end as a PASS, exit code 0 and without a warning, with `termination.reason`
  `interrupted`. The documentation of 0.2.0-alpha.1 promised 2.
- **Two gaps in the evidence.** The ExecID of a refused order that took no script is
  only in the FIX messages, and `requests` in `summary.json` shows `answer: none` for a
  request that a `reject_*` step refused. `broker_state.json` has that refusal.
- **The help text of `faulthex scenario` is not exact.** It says exit code 2 for any
  file that cannot be read. For a configuration it is 64.
- **A replace changes only OrderQty and Price.** One that changes another field,
  TimeInForce (59) or Account (1) for example, can be accepted. The broker then ignores
  the new value, and no report says so.
- **The `scenario` timeout can end during the observation window.** Scripts that have
  finished keep their verdict, so the run can be a PASS, exit code 0, without a warning.
  `termination.reason` is then `scenario_timeout`, and the terminal wrongly says that
  not every script had completed.
- **After the broker's own Logout, orders, cancels and replaces are not recorded**
  in `events.jsonl` or `summary.json`, and not answered. They are in `quickfix/log/`.
- **No warning for a session Reject (35=3) from the client, or for a Logout of the
  broker that the client does not answer.** `session.session_rejects` and
  `termination.session_ended_by` in `summary.json` show them.

## [0.2.0-alpha.1] - 2026-12-30

Prerelease, [published on GitHub](https://github.com/MarvinParanoid/FaultHex/releases/tag/v0.2.0-alpha.1)
with a ready-to-run archive for Linux x86-64. There is no archive for Windows; the
sources build there.

### Added

- **`repeat_report` in `faulthex.scenario/1`.** A step that sends a report the
  broker already sent in the run, again, as a new FIX message: the same
  ExecutionReport or OrderCancelReject, every body field and TransactTime (60)
  as first sent, a new MsgSeqNum and SendingTime, never PossDupFlag (43) or
  OrigSendingTime (122), and PossResend (97) = Y only with
  `"poss_resend": true`. It names an earlier step of the same order by its
  label, may follow the order's end, and changes nothing in the broker's book.
  The report is checked against the ledger and the copy first sent before it
  leaves; a repeat that is not sent makes the run an ERROR. New evidence, only in
  scenarios with repeats: events `report_repeated`, `repeat_not_sent` and
  `repeat_unconfirmed`, `summary.json` → `repeats`, the check
  `scenario.repeats_sent`, `broker_state.json` → `orders[].repeats`, and
  `transmission` on a BusinessMessageReject or Session Reject that names one
  message of the run. Two examples: `duplicate-partial-fill.json` and
  `stale-cancel-reject-then-client-cancel.json`. Reference in
  `docs/scenarios.md`, Repeating a report.
- **Application replay, step by step:** `docs/application-replay.md`. The Go
  example has a test with a repeated fill (`repeat_test.go`, scenario
  `duplicate-partial-fill.json`). With `DOUBLE_COUNT=1` the application books
  the repeat as a second trade: the test fails while the broker's run passes.
  The example application now skips a report whose ExecID it has already
  booked. In `examples/scenarios/duplicate-partial-fill.json` the rest is
  filled at 101.00, so a repeat booked twice also changes the average price.
- **`"listen_port": 0` in every `serve` profile** takes any free loopback port. A
  port taken between the choice and the bind is replaced by another, up to eight
  times, before the run is ready. A fixed port behaves as before.
- **`ready.json`** (`faulthex.ready/1`): address, port and CompIDs, written whole
  when the broker listens and before the line `Listening:`, which is unchanged. It
  never replaces a file; if it cannot be written, the run ends as an ERROR and does
  not say that it listens.
- **The requested and the effective port** in `manifest.json` and `summary.json`,
  next to the existing keys.
- **`What happened:` in the terminal, `diagnosis` in `summary.json`** now also
  explain an order that matched no script, field by field, a run that ended before
  its FIX session, and an expectation cut short. `summary.json` →
  `session.arrivals` counts the FIX messages that reached the FIX engine, for this
  session and for none, and names the identifiers that differed, not their values.
- **Cancel and replace on request in the `scenario` profile.** Seven new
  steps in `faulthex.scenario/1`: `expect` (a mandatory OrderCancelRequest or
  OrderCancelReplaceRequest about the order, within a window, optionally with
  the new quantity and limit), `pending_cancel`, `pending_replace`,
  `accept_cancel`, `accept_replace`, `reject_cancel`, `reject_replace`.
  Trades may come while a request is pending (reported with OrdStatus 6 or
  E); new terms apply from ExecType 5; a refused replace keeps the order's
  ClOrdID and terms. Every request is routed before the scenario sees it:
  repeated deliveries are ignored, and requests that name an unknown,
  finished or replaced order, or one that already has a request open, are
  refused with an OrderCancelReject and a stated CxlRejReason. A request
  that arrives before the report it should react to does not meet the
  expectation. Examples in `examples/scenarios/`; reference in
  `docs/scenarios.md`.
- **Client expectations in the result.** With `expect`, `summary.json`
  carries `client_expectations` (each expectation, what was observed, why it
  failed), `requests`, `failure.kind` and `diagnosis`; `status` and the exit
  code follow the overall result (1 when an expectation failed, 2 when it
  could not be evaluated), while `simulator.status` keeps the broker's own
  verdict. `broker_state.json` lists each order's versions and the
  OrderCancelRejects sent. A scenario without `expect` gives the same
  results and exit codes as before.
- **Presets `user-release` (Linux) and `msvc-user-release` (Windows)** build the
  program alone, without FaultHex's own tests. The other presets are unchanged.
- **Test helpers for Go and pytest** in `helpers/`: single files to copy into a
  project. They start `faulthex serve` for a test, fail the test unless the
  scenario had the expected outcome, and keep the evidence of a failure.
  Examples with QuickFIX/Go and asyncfix are in `examples/integration/`.
  Both example applications can cancel, and their tests check a client's own
  cancel after a partial fill, with what the application booked
  (`partial-then-cancel-expected.json`, the scenario shown in the README).
- **The broker's book in Go and Python tests.** `Result.Order` and `Result.Orders`
  (`order`, `orders` in Python) give the orders of `broker_state.json` with exact
  prices, to compare with the application's own. They require the PASS, or an outcome
  the test has named, and refuse a book that is damaged, comes from an older FaultHex,
  or belongs to a run with a cut ClOrdID. ClOrdIDs and the Symbol are as they were
  sent, without the escapes of the evidence files.
- **`cl_ord_id` in `broker_state.json` → `trades`:** the ClOrdID each trade was
  reported under, so after a replace that of the version it executed under. The schema
  stays `faulthex.broker_state/1`; no other field changes.
- **`scenario` profile of `faulthex serve`: a declarative broker.** A separate
  JSON file (`faulthex.scenario/1`) describes, per expected order, what the
  broker does: acknowledge, execute in parts at given prices, reject, hold,
  cancel the rest, expire, with delays. Buy and Sell, Market and Limit, many
  orders in one session. The broker computes CumQty, LeavesQty and AvgPx (six
  decimals, half up, from the exact notional) and checks every report before
  sending it. `faulthex serve --config FILE --scenario FILE --out DIR`.
  Reference: `docs/scenarios.md`; examples in `examples/scenarios/`.
- **`faulthex scenario validate FILE [--config FILE]`** checks a scenario
  without running it; every problem is reported with its JSON path.
- **`broker_state.json`**: the simulated broker's book at the end of a
  scenario run, with every trade and report of each order.
- **Scenario evidence in `summary.json`:** the scenario's outcome
  (`completed`, `ended_by_policy`, `not_completed`), which order each script
  took, how each application message from the initiator was classified, and
  every step's state and stages (business transition, pre-send check,
  submission; delivery is never observed).
- The kit's README and the quickstart describe the scenario profile and its
  examples.
- **Session Rejects are reported** in every serve run: `summary.json`
  `session.session_rejects` lists each session-level Reject the broker's FIX
  engine sent or received, with its reason, tag and message, and an order
  the engine refused is named as such instead of looking like an order that
  never came. Additive; exit codes are unchanged.
- **BusinessMessageRejects from the initiator are reported** in every serve
  run: `summary.json` `session.business_message_rejects` lists each one, with
  whether its RefSeqNum and RefMsgType tie it to a message the broker sent
  (`confirmed`, `conflicting` or `unknown`), and the run's warnings name it.
  Text and BusinessRejectRefID are never copied. A scenario's result and the
  exit codes are unchanged; `new-then-fill` and `session-only` still FAIL on
  any reject.
- **`faulthex scenario validate` warns about an observation window of zero** when the
  broker logs out by itself: it can then log out right after the last step, and what the
  client sends later may not be recorded. The scenario stays valid. See The observation
  window in `docs/scenarios.md`.
- **Example `fast-ci.json`** for automated clients that log out by themselves:
  the scenario has no window after the last report and waits for the client's
  Logout. The default window of one second is unchanged. See "Short runs in
  CI" in `docs/scenarios.md`.
- **`faulthex --version` names the commit** the program was built from, and its
  platform, in two new lines. Every build asks Git again, so a program built after a
  commit or checkout never shows an older one. Sources without Git say `unknown`,
  unless `-DFAULTHEX_SOURCE_REVISION` names the commit.
- **`executable` in `BUILD-INFO.txt`:** the SHA-256 of the program in the kit.
- **`tools/release/build-linux-kit.sh`** builds, tests and packages the Linux kit in
  AlmaLinux 8, for x86_64 systems from glibc 2.28;
  `tools/release/check-linux-kit.sh` and `check-windows-kit.ps1` try an extracted kit
  on a system.
- **`faulthex serve`: a simulated broker for your own FIX 4.4 initiator.** A
  QuickFIX acceptor on `127.0.0.1`, configured by a strict JSON file
  (CompIDs, port, accepted sides and order types, maximum quantity, fill price,
  timeouts). It judges the simulated broker with the same PASS / FAIL / ERROR
  and exit codes as `demo`, and reports the external application's business
  outcome as `not_evaluated`. Reference: `docs/serve.md`.
- **`new-then-fill` profile:** one NewOrderSingle (Buy, Market or Limit, whole
  quantity up to `max_qty`) answered with an ExecutionReport *New* and an
  ExecutionReport *Filled* at the configured price.
- **`session-only` profile:** establishes the session, holds it for a planned
  period and closes it, without any order.
- **Refused orders are answered:** an order outside the profile receives an
  ExecutionReport *Rejected* (or a BusinessMessageReject when it cannot be
  correlated) under one documented refusal code, before the broker logs out.
- **Order identity by content:** a later order is a repeat of the first only
  when its content agrees, not merely its `ClOrdID`; a repeat never causes a
  second execution.
- **FIX session sequence policy:** every `serve` run starts a fresh FIX
  session with sequence numbers at 1. A Logon that does not agree is refused
  with a Logout giving the reason, before any resend could be requested. An
  agreed reset (`ResetSeqNumFlag=Y` with MsgSeqNum 1) is accepted.
- **Order origin:** only the run's own first order can be executed; a first
  order flagged `PossDupFlag` or `PossResend`, or one from a later session, is
  never executed.
- **Structured evidence for `serve`:** an explicit lifecycle of state
  transitions, sequence decisions with the numbers behind them, the order as
  received, every report issued, and `evidence.completeness` in
  `summary.json`.
- **Stronger `demo` verdicts:** quantity invariants, order identity and status
  agreement between ledgers, recovery proven as an ordered chain of events,
  and a check that the injected fault was the only disruption.
- **`faulthex --version`** reports the QuickFIX patch stack identity next to
  every dependency pin.
- **Distribution kits** for Linux x86_64 (`.tar.gz`) and Windows x64 (`.zip`),
  built by `cmake/FaultHexPackage.cmake` from a Release build, with a README
  of their own, the licence texts of every component in the binary
  (`THIRD_PARTY_NOTICES.md`), and a `BUILD-INFO.txt` that names the source
  revision and the toolchain. This release publishes the Linux one, and its
  `SHA256SUMS` has that one line. `docs/building.md` says what is reproducible about them.
- `docs/quickstart.md`, `docs/architecture.md`, `docs/building.md`,
  `docs/order-model.md`.

### Changed

- **Packaging refuses an executable that was not built from the current sources**, or
  is not the one the build linked, and leaves an earlier archive alone when it fails.
  Every file extracted from the archive is compared with the one that was checked.
  `SOURCE_REVISION` is now a condition, not a text to write into `BUILD-INFO.txt`.
  `RELEASE=ON` accepts only an unmodified checkout of exactly the named commit.
- **README and quickstart begin with the release archives**; the build from source
  comes second.
- **The test helpers read a published file again while another program holds it**, as
  a virus scanner can on Windows: `ready.json` until the time limit for the start, the
  results for up to two seconds. A missing file is still an error at once.
- **The warning for a second cancel or replace while one is unresolved** gives that
  reason. It said that the scenario does not handle the request. The answer
  (CxlRejReason 3), the verdict and `summary.json` → `unexpected` are unchanged.
- **A Logon timeout no longer says that no Logon came.** The FIX engine can drop one
  without telling the broker, so the message is now "No FIX session was established
  before the Logon timeout", with what was expected and what arrived. Termination,
  verdict and exit code are unchanged.
- **A wrong `serve` or `scenario` command line** prints a short message that points to
  `--help`, not the whole help text. Exit code 64, as before.
- **The test helpers leave the port to FaultHex** and print its diagnosis. Their
  interface is unchanged; the evidence is in `<directory>/run`, no longer in
  `<directory>/1/run`. They need a FaultHex with `listen_port` 0, or a given port.
- **The documentation starts from what you can use FaultHex for**: a scripted
  broker for tests of your own FIX client. README and quickstart lead to a first
  automated test. New: a table of `serve` and `demo` features, an index of the example
  scenarios, troubleshooting, daily use and CI, and `go get` for the Go helper.
- **The example tests check what the application booked** (status, quantity,
  average price, number of executions), not the broker's PASS alone.
- **`faulthex serve` no longer waits for the FIX engine's one-second poll** to
  send its Logout or to stop listening, so runs end sooner. QuickFIX patch
  0007 lets the acceptor's thread be woken; the patch stack is now 0001-0007.
- `faulthex serve` sets TCP_NODELAY on its connection, so consecutive reports
  are not held back by Nagle's algorithm.
- **FIX 4.4 conformance of refusals:** an ExecutionReport *Rejected* carries
  OrderQty (38) as the order gave it (or omits it for an order sized by
  CashOrderQty); an order with neither is answered with a
  BusinessMessageReject (380=5). A BusinessMessageReject about an order
  carries BusinessRejectRefID (379) = its ClOrdID.
- Reports carry the order's own Side. The `new-then-fill` profile still
  accepts Buy only and refuses a Sell as before (`unsupported_side`).
- **The binary reports its real version.** v0.1.0-alpha.1 printed `0.0.1`;
  the version is now defined once in the build and checked by tests.
- **The FIX 4.4 dictionary is found only beside the executable**, at
  `share/faulthex/FIX44.xml` under the directory above `bin/`. The binary no
  longer carries, or falls back to, a path of the machine that built it, and
  never reads a `FIX44.xml` from the working directory. A kit can be moved as
  a whole; without its dictionary, `demo` and `serve` stop with exit code 2
  and name the missing file.
- **QuickFIX is built with a patch stack** of seven patches on v1.16.0,
  verified by SHA-256 and shipped in the kit: listeners bind `127.0.0.1` only,
  acceptor shutdown no longer races its own thread, and failed starts release
  their sockets.
  The acceptor shutdown change is QuickFIX pull request #740 by Nikolay
  Bolgurtsev (credited in `THIRD_PARTY_NOTICES.md`).
- README rewritten for first-time users.
- `NOTICE` describes where the bundled `FIX44.xml` comes from (QuickFIX,
  generated from the FIX Repository of FIX Protocol Limited) instead of
  attributing its terms to QuickFIX's `spec/COPYRIGHT.xml`;
  `THIRD_PARTY_NOTICES.md` gives the details.

### Fixed

- **A ZIP kit can be packaged with CMake 3.28 to 3.31.** They refused the time stamp
  the script passed to `cmake -E tar`; CMake 4 accepts it.
- **`visual_studio` in `BUILD-INFO.txt`** no longer repeats an incomplete version of
  the developer prompt, such as `17.0`; it then has the year and edition alone.
- **`THIRD_PARTY_NOTICES.md` counts seven QuickFIX patches**, not six, and says more
  about the origin of `FIX44.xml` and the runtime in the Linux kit.
- **A refused Logon ends a `scenario` run at once.** The run used to wait out
  `timeouts_seconds.logon` and then report `logon_timeout` ("No Logon before
  the logon timeout") although the Logon had been refused, with the reason in
  `session.sequence`. It now ends with `logon_rejected` and the reason, as the
  other profiles did. The refusal's Logout is still sent first.
- **A price with zeros beyond two decimals is accepted as that price.** An
  order with `Price` `100.0000` used to be refused as `unsupported_price`,
  like `100.125`; initiators that format prices to four decimals (QuickFIX/Go,
  QuickFIX/n) could place no limit order. It is now read as exactly `100.00`.
  A non-zero digit beyond the second is still refused and never rounded.
  Scenario files and the configuration keep the strict two-decimal form.
- **A report the client logged out in answer to is no longer unconfirmed.**
  Whether a report was handed to a logged-on session was decided from a logon
  state read once the send had returned. A client that logs out as soon as it
  has the report (or the repeat) could have its Logout processed first, and a
  correct run ended as an ERROR, `submission_unconfirmed`. The state is now the
  one the engine saw for that very message while QuickFIX held the session's
  lock for it. A message QuickFIX only stores, with the session logged off, is
  still unconfirmed, and handed over still does not mean delivered. Evidence,
  verdicts and exit codes are otherwise unchanged.
- **An intermittent ERROR in the built-in demo**, mostly on a busy machine. It came when
  the last execution was delivered before the relay had recorded that it had written it.
  A report that is not written, or written twice, still fails the check.
- **Unicode paths on Windows.** The program, its configuration and its output can be in
  directories with any letters, on Windows 10 version 1903 and newer.
- **A met `expect` is an `executed` step in `summary.json`.** Every `expect`
  step the script reached was listed in `scripts[].steps[]` as `failed`, also
  in a run that passed, because the state was taken from a report hand-off and
  an `expect` sends none. It now follows the expectation: `executed` when met,
  `failed` when reached and not met (`client_expectations` says why). Verdicts,
  exit codes, `client_expectations` and `broker_state.json` are unchanged.
- The demo client's ledger no longer acts on a report it has not accepted,
  refuses a fill it has no order status for, and applies one report per
  `ExecID`.
- Demo transport checks count a frame written after the scenario ended,
  attribute an ending only to a frame whose identity is unique, and account
  for a replay that completes late.

### Platform support

- **Windows x64**, built with MSVC (Visual Studio 2022 17.14+), with the C
  runtime linked statically. Ctrl+C and Ctrl+Break end a `serve` run in
  order; closing the console window gives it only the few seconds Windows
  allows. CI builds and tests Windows natively, including an
  AddressSanitizer build.
- Linux x86_64 with GCC ≥ 14 or Clang ≥ 19, as before.

### Compatibility

- `demo` commands, scenarios, verdicts and exit codes are unchanged.
- Dependency pins are unchanged: QuickFIX/C++ v1.16.0 (now patched), Asio
  1.39.0, nlohmann/json 3.12.0, Catch2 v3.16.1 (tests only).
- An installed tree must keep `share/faulthex/FIX44.xml` next to `bin/`; the
  build-tree fallback is gone.

### Known limitations

- Alpha: interfaces, configuration and artifact formats may change.
- FIX 4.4 only. The `new-then-fill` profile takes one order per run, Buy only, with
  one complete fill at a fixed price; the `scenario` profile does more.
- `serve` does not evaluate the external application's business state, and
  nothing is remembered between runs.
- Loopback only, no TLS, no authentication, no security review.
- Data races inside QuickFIX reported by ThreadSanitizer remain.
- The Linux archive needs x86_64 and glibc 2.28 or newer.

## [0.1.0-alpha.1] - 2026-12-21

First tagged prerelease (tag only, no GitHub Release): a loopback TCP relay between two QuickFIX engines,
a one-shot fault, independent broker and client ledgers, three experiments
(`baseline`, `recovery`, `duplicate`, with a `buggy` client as negative
control), and PASS / FAIL / ERROR verdicts backed by a journal. Linux x86_64
only. See `docs/release-notes-v0.1.0-alpha.1.md`.

[Unreleased]: https://github.com/MarvinParanoid/FaultHex/compare/v0.2.0-alpha.1...HEAD
[0.2.0-alpha.1]: https://github.com/MarvinParanoid/FaultHex/compare/v0.1.0-alpha.1...v0.2.0-alpha.1
[0.1.0-alpha.1]: https://github.com/MarvinParanoid/FaultHex/tree/v0.1.0-alpha.1
