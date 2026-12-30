"""Runs a FaultHex scenario as the broker of a Python test.

    with faulthex.Broker("partial-fill.json") as broker:
        # connect your FIX client to broker.host, broker.port; act;
        # check your own state
        broker.wait().require_pass()

Copy this file into your project; it needs only the standard library (Python
3.9 or later) and knows nothing about FIX engines. With pytest, copy
pytest_faulthex.py too and use its fixture instead of the ``with`` block.

A test never passes over a broken scenario by accident. PASS is expected unless
the test names another outcome with require_fail or require_error. A block that
never calls wait(), or ignores its result, is checked when it ends.

A PASS is about the simulated broker. It says nothing about what your
application did with the reports: check that in your application, against
numbers of your own or against the broker's book:

    order = broker.wait().order("o1")
    assert (app.filled, app.avg_px) == (order.cum_qty, order.avg_px)
"""
import asyncio
import json
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass
from decimal import Decimal
from pathlib import Path
from typing import Optional, Tuple

__all__ = ["Broker", "Result", "Reject", "Order", "Version", "Trade", "CancelReject", "ScenarioError", "FaultHexError"]

_SHUTDOWN = 15  # seconds FaultHex gets to record an interrupted run


class ScenarioError(AssertionError):
    """The scenario ended otherwise than the test expects."""


class FaultHexError(Exception):
    """There is no trustworthy result: FaultHex did not start, crashed, did not
    end in time, or left missing or damaged evidence. Never an expected outcome."""


class Reject:
    """One message refused at the session or the business level."""

    def __init__(self, type, from_client, about, reason):
        self.type = type  # "Session Reject" or "BusinessMessageReject"
        self.from_client = from_client  # True: your client refused a message of the broker
        self.about = about  # the refused message's type
        self.reason = reason

    def __repr__(self):
        sender = "the client" if self.from_client else "the broker"
        return f"{self.type} sent by {sender} about {self.about}: {self.reason}"


@dataclass(frozen=True)
class Version:
    """Terms the broker accepted: the original order's, or a replace's."""
    cl_ord_id: str
    order_qty: int
    price: Optional[Decimal]


@dataclass(frozen=True)
class Trade:
    """One execution. However often it was reported, it is here once."""
    exec_id: str
    qty: int
    px: Decimal
    cl_ord_id: str  # of the version it executed under, not the order's latest


@dataclass(frozen=True)
class CancelReject:
    """A cancel or replace the broker refused (35=9). The order went on as it was."""
    cl_ord_id: str  # the refused request's: never the order's
    orig_cl_ord_id: str  # as the request named it; the broker's answer may carry another
    reason: int  # CxlRejReason


@dataclass(frozen=True, repr=False)
class Order:
    """One order in the broker's book at the end of the run: what the broker
    executed, not what your application received. Prices are exact Decimals.
    avg_px is rounded half up to six decimals: round yours alike, with
    quantize(Decimal("0.000001"), ROUND_HALF_UP), as round() rounds half to even."""
    script: str  # the order's id in the scenario
    order_id: str
    cl_ord_id: str  # the original's, the last accepted replace's, or that of the cancel that ended the order
    symbol: str
    side: str
    ord_type: str
    order_qty: int
    price: Optional[Decimal]  # None: a market order without one
    status: str  # "New", "PartiallyFilled", "Filled", "Canceled", "Rejected", "Expired"
    ord_status: str  # the same as the value of OrdStatus (39)
    cum_qty: int
    leaves_qty: int
    avg_px: Decimal
    versions: Tuple[Version, ...]  # the last one's terms are in force
    trades: Tuple[Trade, ...]
    cancel_rejects: Tuple[CancelReject, ...]

    def __repr__(self):
        return (f"<Order {self.script} {repr(self.cl_ord_id)[1:-1]}: {self.status}, {self.cum_qty} of {self.order_qty} "
                f"at {self.avg_px}, trades: {len(self.trades)}>")


class Result:
    """FaultHex's own account of the scenario.

    verdict   "PASS", "FAIL" or "ERROR"
    reason    termination.reason for PASS and ERROR ("initiator_logout",
              "logon_timeout", ...), the kind of violation for FAIL
              ("broker_invariant", "client_expectation")
    summary   one sentence
    details   what happened, for an outcome other than PASS: FaultHex's own
              diagnosis; list of str
    warnings  list of str
    rejects   every Session Reject and BusinessMessageReject FaultHex observed
    dir       the run's evidence
    """

    def __init__(self, broker, verdict, reason, summary, warnings, rejects, details, unsound, recorded):
        self.verdict, self.reason, self.summary = verdict, reason, summary
        self.details, self.warnings, self.rejects, self.dir = details, warnings, rejects, broker.dir
        self._broker, self._unsound = broker, unsound
        self._recorded, self._book = recorded, None  # summary.json; the orders, once asked for

    @property
    def orders(self):
        """The orders the broker took, in the order they came: a tuple of Order.
        One it refused because no script was left for it is not among them.

        Like order(), it requires a PASS, unless the test has accepted another
        outcome with require_fail or require_error. After those the book shows
        what the broker executed until then; your application may rightly know
        less, if a report did not reach it."""
        if not self._broker._judged:
            self.require_pass()
        if self._book is None:
            try:
                self._book = _read_book(self.dir, self._recorded)
            except (OSError, ValueError) as e:
                gone = "" if self.dir.exists() else (" (temporary evidence is removed after a passed test: ask for the "
                                                     "order inside the with block, or keep the evidence with dir=)")
                self._broker._raise(FaultHexError(f"the broker's book cannot be used: {e}{gone}\n  evidence: {self.dir}"))
        return self._book

    def order(self, script):
        """The order the scenario calls `script`, such as "o1"."""
        for order in self.orders:
            if order.script == script:
                return order
        known = [s["id"] for s in self._recorded["scripts"]]
        self._broker._raise(LookupError(
            f"no order for {script!r} reached the broker" if script in known else
            f"the scenario has no order {script!r}; it has {', '.join(map(repr, known))}"))

    def require_pass(self):
        """Raises ScenarioError unless the broker completed the scenario."""
        self._require("PASS")

    def require_fail(self, reason):
        """For a scenario expected to be violated in a known way: `reason` is
        Result.reason, such as "client_expectation"."""
        self._require("FAIL", reason)

    def require_error(self, reason):
        """For a scenario expected not to finish for a known reason, such as
        "logon_timeout" or "ended_by_policy". An error of FaultHex itself, or a
        run with incomplete evidence, is never accepted."""
        self._require("ERROR", reason)

    def require_no_warnings(self):
        """Raises if FaultHex recorded a warning, a Session Reject or a
        BusinessMessageReject, in either direction. It covers what arrived while
        the scenario still observed the session, nothing later."""
        if self.warnings or self.rejects:
            self._broker._raise(ScenarioError(f"FaultHex recorded warnings or rejects\n{self}"))

    def _require(self, verdict, reason=None):
        why = self._mismatch(verdict, reason)
        if why:
            self._broker._raise(ScenarioError(f"FaultHex scenario: {why}\n{self}"))
        self._broker._judged = True

    def _mismatch(self, verdict, reason):
        if verdict == "PASS":
            return None if self.verdict == "PASS" else self.verdict
        if not reason:
            return f"an expected {verdict} needs its reason"
        if self.verdict != verdict:
            return f"{self.verdict}, want {verdict} ({reason})"
        if self.reason != reason:
            return f"{verdict} for another reason: {self.reason}, want {reason}"
        if self._unsound:
            return f"{verdict}, but this run cannot confirm it: {'; '.join(self._unsound)}"
        return None

    def __str__(self):
        lines = [self.summary, *self.details, f"reason: {self.reason}"]
        lines += [f"warning: {w}" for w in self.warnings]
        # the other rejects are among the warnings
        lines += [f"reject: {r}" for r in self.rejects if r.from_client and r.type == "Session Reject"]
        return "\n".join("  " + line for line in [*lines, f"evidence: {self.dir}"])


class Broker:
    """One simulated broker, running inside the ``with`` block. It takes one FIX
    session.

    scenario          the scenario file
    port              default: any free port. A given port is never replaced by another
    initiator         your client's SenderCompID
    broker_comp_id    your client's TargetCompID
    binary            default: $FAULTHEX_BIN, then faulthex on PATH
    dir               where run directories are kept; default: $FAULTHEX_RUNS, else temporary
    ready_timeout     seconds until the broker listens
    logon_timeout     seconds the broker waits for a Logon
    scenario_timeout  seconds the broker allows for the scenario
    logout_timeout    seconds the broker waits for a Logout
    """

    def __init__(self, scenario, *, port=None, initiator="SIM_INITIATOR", broker_comp_id="SIM_BROKER",
                 binary=None, dir=None, name="run", ready_timeout=15, logon_timeout=20,
                 scenario_timeout=60, logout_timeout=10):
        self.host, self.port, self.dir = "127.0.0.1", port or 0, None
        self.initiator, self.broker_comp_id = initiator, broker_comp_id
        self._scenario, self._ready_timeout = os.fspath(scenario), ready_timeout
        self._timeouts = {"logon": logon_timeout, "scenario": scenario_timeout, "logout": logout_timeout}
        self._binary, self._base, self._name = binary, dir or os.environ.get("FAULTHEX_RUNS"), name
        self._root = self._process = self._result = self._problem = self._stopped = None
        self._raised = None  # the last exception given to the test
        self._judged = False  # the test has named the outcome it expects, and got it

    @property
    def address(self):
        """(host, port) for your FIX client."""
        return self.host, self.port

    def wait(self):
        """The Result, once the broker has ended by itself. Let your client log
        out first if the scenario waits for that ("logout": "await_initiator").
        In asyncio code: ``await asyncio.to_thread(broker.wait)``.

        Reading the result does not accept it: an outcome other than PASS fails
        the test unless require_fail or require_error names it. Raises
        FaultHexError if there is no trustworthy result, whatever is expected.
        """
        self._finish()
        if self._problem:
            self._raise(FaultHexError(self._describe()))
        return self._result

    # ---- the beginning and the end of a run ----

    def __enter__(self):
        self.start()
        return self

    def __exit__(self, kind, error, trace):
        failed = kind is not None
        try:
            note = self.close(failed)
            if note:
                print(note, file=sys.stderr)
        except BaseException:
            failed = True
            raise
        finally:
            if not failed:
                self.remove_temporary_evidence()

    def start(self):
        """Used by ``with`` and the pytest fixture; whoever calls it calls close()."""
        if self._process:
            raise RuntimeError("a Broker runs once")
        binary = _find_binary(self._binary)
        if self._base:
            os.makedirs(self._base, exist_ok=True)
        name = re.sub(r"[^A-Za-z0-9_.-]+", "_", self._name)[:60]
        self._root = Path(tempfile.mkdtemp(prefix=f"faulthex-{name}-", dir=self._base)).resolve()
        try:
            self._launch(binary)
        except FaultHexError as e:
            raise FaultHexError(f"{e}\nevidence: {self._root}") from None

    def close(self, failed=False):
        """Ends the run. It is wait().require_pass() for whatever the test did
        not check itself. After a failure of the test it only ends the process,
        and returns FaultHex's view of the run."""
        if not self._process:
            return None
        if failed:
            self._finish(0.5, "the test had already failed")
            return None if self._raised else self._describe()
        self._finish()
        if self._raised:  # and swallowed by the test
            raise self._raised
        if self._problem:
            raise FaultHexError(self._describe())
        if not self._judged:
            self._result.require_pass()
        return self._describe() if self._result.warnings or self._result.rejects else None

    def stop(self, why="stopped by the test"):
        """Ends this broker's own process, and nothing else: first by asking, so
        that the evidence is written, then by force. The run then has no result.
        On Windows the process is killed at once."""
        if not self._process or self._process.poll() is not None:
            return
        self._stopped = why
        self._process.terminate()
        try:
            self._process.wait(_SHUTDOWN)
        except subprocess.TimeoutExpired:
            self._stopped += "; it had to be killed"
            self._process.kill()
            self._process.wait()

    def remove_temporary_evidence(self):
        """Removes the run's directory, unless the user named where to keep it."""
        if self._root and not self._base:
            shutil.rmtree(self._root, ignore_errors=True)

    def _finish(self, limit=None, why="it did not end within its time limit"):
        if self._result or self._problem:
            return
        if limit is None:
            limit = sum(self._timeouts.values()) + 30  # above FaultHex's own limits, which normally end the run
            if _in_event_loop():
                limit, why = 0.5, ("waiting here blocks the event loop your client may need; "
                                   "use: await asyncio.to_thread(broker.wait)")
        try:
            self._process.wait(limit)
        except subprocess.TimeoutExpired:
            self.stop(why)
        try:
            result = self._read_result()
        except FaultHexError as e:
            result, self._problem = None, e
        if self._stopped:
            recorded = f"\n{result}" if result else ""
            self._problem = FaultHexError(f"stopped by the helper: {self._stopped}{recorded}")
        else:
            self._result = result

    def _describe(self):
        if self._problem:
            text = f"FaultHex gave no result: {self._problem}"
            return text if f"evidence: {self.dir}" in text else f"{text}\n  evidence: {self.dir}"
        return f"FaultHex scenario: {self._result.verdict}\n{self._result}"

    def _raise(self, error):
        self._raised = error
        raise error

    # ---- the result: summary.json and the exit code ----

    def _read_result(self):
        code = self._process.returncode
        try:
            s = json.loads(_read(self.dir / "summary.json"))
        except FileNotFoundError:
            raise FaultHexError(f"it ended (exit code {code}) without summary.json") from None
        except OSError as e:
            raise FaultHexError(f"it ended (exit code {code}), but summary.json could not be read: {e}") from None
        except ValueError as e:
            raise FaultHexError(f"summary.json is damaged ({e}); exit code {code}") from None
        try:
            status, reason = s["status"], s["termination"]["reason"]
            unsound = _unsound(s)
            rejects = [*_rejects("Session Reject", s["session"]["session_rejects"]),
                       *_rejects("BusinessMessageReject", s["session"]["business_message_rejects"])]
            summary, details, warnings = s["summary"], s.get("diagnosis", []), s["warnings"]
        except (KeyError, TypeError, AttributeError) as e:
            raise FaultHexError(f"summary.json lacks what this helper needs ({e!r}); "
                                "the FaultHex binary and the helper do not fit together") from None
        verdict = {0: "PASS", 1: "FAIL", 2: "ERROR"}.get(code)
        if verdict is None or verdict.lower() != status:
            raise FaultHexError(f"exit code {code} contradicts the status {status!r} in summary.json")
        if verdict == "PASS" and unsound:
            raise FaultHexError(f"PASS with unreliable evidence: {'; '.join(unsound)}")
        if verdict == "FAIL":
            reason = (s.get("failure") or {}).get("kind") or "broker_invariant"
        return Result(self, verdict, reason, summary, warnings, rejects, details, unsound, s)

    # ---- the beginning of a run ----

    def _launch(self, binary):
        self.dir = self._root / "run"
        config = self._root / "serve.json"
        config.write_text(json.dumps({
            "session": {"begin_string": "FIX.4.4", "sender_comp_id": self.broker_comp_id,
                        "target_comp_id": self.initiator,
                        "listen_port": self.port,  # 0: FaultHex takes any free port and names it
                        "allow_user_defined_fields": True, "check_latency": True},
            "profile": {"name": "scenario"},
            "timeouts_seconds": {k: math.ceil(v) for k, v in self._timeouts.items()},
        }, indent=2), encoding="utf-8")
        with open(self._root / "faulthex.txt", "wb") as output:  # a file, not a pipe: nobody has to drain it
            try:
                self._process = subprocess.Popen(
                    [binary, "serve", "--config", str(config), "--scenario", self._scenario, "--out", str(self.dir)],
                    stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT)
            except OSError as e:
                raise FaultHexError(f"FaultHex cannot be started: {e}") from None
        try:
            self._wait_ready()
        except BaseException:
            self.stop("it was not ready")
            self._process = None
            raise

    def _wait_ready(self):
        """Waits for the line this very process prints after it has bound its
        port. Neither a TCP connection nor a file's existence would prove the
        same: the port may belong to somebody else."""
        deadline = time.monotonic() + self._ready_timeout
        while True:
            ended = self._process.poll() is not None
            line = re.search(r"^Listening: (\S+):(\d+)\r?\n", self._output(), re.M)
            if line:
                return self._take_endpoint(line[1], int(line[2]), deadline)
            if ended:
                code, output = self._process.returncode, self._output(tail=True)
                if not self.port and code == 64 and "session.listen_port" in output:
                    raise FaultHexError("this FaultHex is older than this helper and cannot choose a free port: "
                                        f"use a newer FaultHex, or give it a port with port=:\n{output}")
                raise FaultHexError(f"FaultHex ended before it listened (exit code {code}):\n{output}")
            if time.monotonic() > deadline:
                raise FaultHexError(f"FaultHex did not listen within {self._ready_timeout} s:\n{self._output(tail=True)}")
            time.sleep(0.005)

    def _take_endpoint(self, host, port, deadline):
        """Takes the port from the line, provided that ready.json names the same
        run. An older FaultHex, which needs a given port, does not write it."""
        asked, self.port = self.port, port
        if host != self.host or not port or asked not in (0, port):
            raise FaultHexError(f"FaultHex listens on {host}:{port}, not on {self.host}:{asked}")
        try:
            ready = json.loads(_read(self.dir / "ready.json", deadline, self._process))
        except (OSError, ValueError) as e:
            if asked and isinstance(e, FileNotFoundError):
                return
            if isinstance(e, OSError) and not isinstance(e, FileNotFoundError):
                raise FaultHexError(f"FaultHex listens, but its ready.json could not be read: {e}") from None
            raise FaultHexError(f"FaultHex listens, but its ready.json is missing or damaged: {e}") from None
        want = {"schema": "faulthex.ready/1", "address": host, "port": port,
                "broker_comp_id": self.broker_comp_id, "initiator_comp_id": self.initiator}
        if not isinstance(ready, dict) or any(ready.get(k) != v for k, v in want.items()):
            raise FaultHexError(f"ready.json does not describe this run: {ready}, want {want}")

    def _output(self, tail=False):
        """The first 64 KiB of what FaultHex printed, or its last 4."""
        with open(self._root / "faulthex.txt", "rb") as f:
            if tail:
                f.seek(max(0, os.fstat(f.fileno()).st_size - 4096))
            return f.read(65536).decode("utf-8", "replace")


# ---- the broker's book: broker_state.json ----

_ORD_STATUS = {"New": "0", "PartiallyFilled": "1", "Filled": "2", "Canceled": "4", "Rejected": "8", "Expired": "C"}


def _read_book(directory, summary):
    """The orders of broker_state.json, or a ValueError. FaultHex has checked its
    own book; this refuses what it could read only by guessing."""
    try:
        cut = [f for f in summary["text_encoding"]["truncated_fields"] if f.endswith("cl_ord_id")]
        taken = {x["id"]: x["order_id"] for x in summary["scripts"] if x["order_id"]}
    except (KeyError, TypeError, AttributeError) as e:
        raise ValueError(f"summary.json does not say which ClOrdIDs were cut, or which orders came ({e!r}); "
                         "the FaultHex binary and the helper do not fit together") from None
    if cut:
        raise ValueError("a ClOrdID of this run is longer than 128 bytes, and FaultHex cut it in its evidence "
                         f"({', '.join(cut)}). Two cut ones could look the same, so no order of the run can be "
                         "compared. The scenario's result stands. Use ClOrdIDs of at most 128 bytes in this test")
    try:
        book = _Entry("broker_state.json", json.loads(_read(directory / "broker_state.json")))
    except ValueError as e:
        raise ValueError(f"broker_state.json is damaged: {e}") from None
    if book.text("schema") != "faulthex.broker_state/1":
        raise ValueError(f"broker_state.json has the unknown schema {book.text('schema')!r}")
    orders = tuple(_order(o) for o in book.entries("orders", "order", "script"))
    if len(orders) != len(taken) or {o.script: o.order_id for o in orders} != taken:
        raise ValueError("broker_state.json and summary.json disagree about the orders: "
                         f"{[(o.script, o.order_id) for o in orders]}, {list(taken.items())}")
    return orders


def _order(o):
    of = f" of {o.name}"
    if "versions" not in o.fields:
        raise ValueError(f"{o.name} has no versions: this FaultHex is older than this helper")
    versions = tuple(Version(v.wire("cl_ord_id"), v.quantity("order_qty"), v.price("price", optional=True))
                     for v in o.entries("versions", "version", "cl_ord_id", of))
    status = o.text("status")
    if status not in _ORD_STATUS:
        raise ValueError(f"{o.name} has the unknown status {status!r}")
    if not versions:
        raise ValueError(f"{o.name} has no versions")
    trades = o.entries("trades", "trade", "exec_id", of)
    for t in trades:
        if "cl_ord_id" not in t.fields:
            raise ValueError(f"{t.name} has no cl_ord_id: this FaultHex is older than this helper")
        if t.wire("cl_ord_id") not in [v.cl_ord_id for v in versions]:
            raise ValueError(f"{t.name} has the cl_ord_id {t.text('cl_ord_id')!r}, which is no version of the order")
    return Order(
        o.text("script"), o.text("order_id"), o.wire("cl_ord_id"), o.wire("symbol"), o.text("side"), o.text("ord_type"),
        o.quantity("order_qty"), o.price("price", optional=True), status, _ORD_STATUS[status],
        o.quantity("cum_qty"), o.quantity("leaves_qty"), o.price("avg_px"), versions,
        tuple(Trade(t.text("exec_id"), t.quantity("qty"), t.price("px"), t.wire("cl_ord_id")) for t in trades),
        tuple(CancelReject(r.wire("cl_ord_id", empty=True), r.wire("orig_cl_ord_id", empty=True), r.quantity("cxl_rej_reason"))
              for r in o.entries("cancel_rejects", "cancel reject", "cl_ord_id", of)))


class _Entry:
    """One object of the file. A field that is missing or of another type is an
    error that names it, never a zero or an empty text. Unknown fields are ignored."""

    def __init__(self, name, fields):
        if not isinstance(fields, dict):
            raise ValueError(f"{name} is not an object")
        self.name, self.fields = name, fields

    def _get(self, field, valid, what):
        value = self.fields.get(field)
        if field not in self.fields or not valid(value):
            found = repr(value) if field in self.fields else "missing"
            raise ValueError(f"{self.name}: {field} is {found}, not {what}")
        return value

    def text(self, field, empty=False):
        return self._get(field, lambda v: isinstance(v, str) and (v or empty), "a text")

    def wire(self, field, empty=False):
        """A text from the wire, as it was there. FaultHex writes a backslash, a
        control character and a byte that is not UTF-8 as \\xHH, and nothing else
        so. Undone once, and written again to prove that nothing was guessed.
        Such a byte becomes what errors="surrogateescape" makes of it."""
        written = self.text(field, empty)
        value = re.sub(rb"\\x([0-9A-F]{2})", lambda m: bytes([int(m[1], 16)]), written.encode()).decode("utf-8", "surrogateescape")
        if written != re.sub(r"[\x00-\x1f\x7f\\\udc80-\udcff]", lambda m: f"\\x{ord(m[0]) & 0xFF:02X}", value):
            raise ValueError(f"{self.name}: {field} is {written!r}, which FaultHex does not write")
        return value

    def quantity(self, field):
        return self._get(field, lambda v: type(v) is int and 0 <= v < 2**63, "a quantity")

    def price(self, field, optional=False):
        """Prices are strings in the file, so that no parser makes floats of them."""
        value = self._get(field, lambda v: v is None and optional or
                          isinstance(v, str) and re.fullmatch(r"[0-9]+(\.[0-9]+)?", v), "a price")
        return None if value is None else Decimal(value)

    def entries(self, field, kind, key, of=""):
        """Each named by its own `key`: "order 'o1'"."""
        return [_Entry(f"{kind} {e.get(key) if isinstance(e, dict) else e!r}{of}", e)
                for e in self._get(field, lambda v: isinstance(v, list), "a list")]


# ---- the evidence of an expected outcome ----

def _unsound(s):
    """What makes a run useless as proof of an expected outcome: FaultHex's own
    failure, or evidence it could not record."""
    about_the_scenario = {
        "serve.session_established", "scenario.all_scripts_completed", "scenario.reports_handed_off",
        "client.expectations_met", "broker.ledger_consistent", "serve.lifecycle_consistent"}
    why = []
    if s["evidence"]["completeness"] != "complete":
        why.append(f"evidence is {s['evidence']['completeness']}")
    if s["termination"]["reason"] in ("internal_error", "interrupted"):
        why.append(f"FaultHex ended by {s['termination']['reason']}")
    return why + [f"{c['id']}: {c['observed']}" for c in s["checks"]
                  if not c["satisfied"] and c["id"] not in about_the_scenario]


def _rejects(kind, section):
    counted = {True: section.get("inbound", 0), False: section.get("outbound", 0)}
    found = []
    for e in section.get("events", []):
        inbound = e["direction"] == "inbound"
        counted[inbound] -= 1
        found.append(Reject(kind, inbound, e.get("ref_msg_type_name") or "a message",
                            e.get("reason_description") or "no reason given"))
    for inbound, n in counted.items():  # counted by FaultHex, but not listed one by one
        found += [Reject(kind, inbound, "a message", "details not recorded")] * n
    return found


def _read(path, deadline=None, process=None):
    """A file FaultHex has published whole. On Windows another program, such as a
    virus scanner, can hold a new file for some milliseconds. So an error other
    than a missing file is tried again: until the deadline, by default for two
    seconds, but no longer than `process` runs."""
    deadline = deadline or time.monotonic() + 2
    while True:
        last = time.monotonic() > deadline or process and process.poll() is not None
        try:
            return path.read_text(encoding="utf-8")
        except FileNotFoundError:
            raise
        except OSError:
            if last:
                raise
        time.sleep(0.005)


def _find_binary(explicit):
    name, source = (explicit, "binary") if explicit else (os.environ.get("FAULTHEX_BIN"), "FAULTHEX_BIN")
    path = shutil.which(os.fspath(name or "faulthex"))
    if path:
        return os.path.abspath(path)
    if name:
        raise FaultHexError(f"FaultHex not found: {source} is {os.fspath(name)!r}")
    raise FaultHexError("FaultHex not found: set FAULTHEX_BIN to its binary, or add its directory to PATH")


def _in_event_loop():
    try:
        asyncio.get_running_loop()
        return True
    except RuntimeError:
        return False
