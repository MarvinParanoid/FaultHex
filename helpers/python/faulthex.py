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
application did with the reports: check that in your application.
"""
import asyncio
import json
import math
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

__all__ = ["Broker", "Result", "Reject", "ScenarioError", "FaultHexError"]

_SHUTDOWN = 15  # seconds FaultHex gets to record an interrupted run


class ScenarioError(AssertionError):
    """The scenario ended otherwise than the test expects."""


class FaultHexError(Exception):
    """There is no trustworthy result: FaultHex did not start, crashed, did not
    end in time, or left missing or damaged evidence. Never an expected outcome."""


class _PortTaken(FaultHexError):
    pass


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


class Result:
    """FaultHex's own account of the scenario.

    verdict   "PASS", "FAIL" or "ERROR"
    reason    termination.reason for PASS and ERROR ("initiator_logout",
              "logon_timeout", ...), the kind of violation for FAIL
              ("broker_invariant", "client_expectation")
    summary   one sentence
    details   which order did not match and why, or what is known about a missing
              Logon; list of str
    warnings  list of str
    rejects   every Session Reject and BusinessMessageReject FaultHex observed
    dir       the run's evidence
    """

    def __init__(self, broker, verdict, reason, summary, warnings, rejects, details, unsound):
        self.verdict, self.reason, self.summary = verdict, reason, summary
        self.details, self.warnings, self.rejects, self.dir = details, warnings, rejects, broker.dir
        self._broker, self._unsound = broker, unsound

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
        self.host, self.port, self.dir = "127.0.0.1", port, None
        self.initiator, self.broker_comp_id = initiator, broker_comp_id
        self._scenario, self._fixed, self._ready_timeout = os.fspath(scenario), port is not None, ready_timeout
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
        attempts = 1 if self._fixed else 5
        for attempt in range(1, attempts + 1):
            try:
                return self._launch(binary, self._root / str(attempt))
            except FaultHexError as e:
                if attempt == attempts or not isinstance(e, _PortTaken):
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
            s = json.loads((self.dir / "summary.json").read_text(encoding="utf-8"))
        except OSError:
            raise FaultHexError(f"it ended (exit code {code}) without summary.json") from None
        except ValueError as e:
            raise FaultHexError(f"summary.json is damaged ({e}); exit code {code}") from None
        try:
            status, reason = s["status"], s["termination"]["reason"]
            unsound = _unsound(s)
            rejects = [*_rejects("Session Reject", s["session"]["session_rejects"]),
                       *_rejects("BusinessMessageReject", s["session"]["business_message_rejects"])]
            details = [*_explain_unmatched(s.get("unmatched_orders", {}).get("listed", [])), *s.get("diagnosis", [])]
            summary, warnings = s["summary"], s["warnings"]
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
        if any(c["id"] == "serve.session_established" and not c["satisfied"] for c in s["checks"]):
            details += self._explain_no_logon(reason)
        return Result(self, verdict, reason, summary, warnings, rejects, details, unsound)

    # ---- the current command line: replaced when FaultHex offers listen_port 0 and ready.json ----

    def _launch(self, binary, directory):
        if not self._fixed:
            # Another process may take this port before FaultHex binds it. Then
            # FaultHex says so, and start() tries another one.
            with socket.socket() as probe:
                probe.bind((self.host, 0))
                self.port = probe.getsockname()[1]
        directory.mkdir()
        self.dir = directory / "run"
        config = directory / "serve.json"
        config.write_text(json.dumps({
            "session": {"begin_string": "FIX.4.4", "sender_comp_id": self.broker_comp_id,
                        "target_comp_id": self.initiator, "listen_port": self.port,
                        "allow_user_defined_fields": True, "check_latency": True},
            "profile": {"name": "scenario"},
            "timeouts_seconds": {k: math.ceil(v) for k, v in self._timeouts.items()},
        }, indent=2), encoding="utf-8")
        with open(directory / "faulthex.txt", "wb") as output:  # a file, not a pipe: nobody has to drain it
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
        """Waits for the line FaultHex prints after it has bound its port.
        Neither a TCP connection nor a file's existence would prove the same:
        the port may belong to somebody else."""
        deadline = time.monotonic() + self._ready_timeout
        while True:
            ended = self._process.poll() is not None
            line = re.search(r"^Listening: (\S+):(\d+)\r?\n", self._output(), re.M)
            if line:
                if (line[1], int(line[2])) != self.address:
                    raise FaultHexError(f"FaultHex listens on {line[1]}:{line[2]}, not on {self.host}:{self.port}")
                return
            if ended:
                if self._port_was_taken():
                    raise _PortTaken(f"the port is in use: {self.host}:{self.port}\n{self._output(tail=True)}")
                raise FaultHexError(f"FaultHex ended before it listened (exit code {self._process.returncode}):\n"
                                    f"{self._output(tail=True)}")
            if time.monotonic() > deadline:
                raise FaultHexError(f"FaultHex did not listen within {self._ready_timeout} s:\n{self._output(tail=True)}")
            time.sleep(0.005)

    def _port_was_taken(self):
        try:
            events = (self.dir / "events.jsonl").read_text(encoding="utf-8", errors="replace").splitlines()
        except OSError:
            return False
        in_use = re.compile(r"errno\[(98|48|10048|10013)\]")  # Linux, macOS, Windows (two codes)
        return any('"type":"listen_failed"' in e and in_use.search(e) for e in events)

    def _explain_no_logon(self, reason):
        """That no session was established is FaultHex's finding, and so is a refused
        Logon; the rest is a hint from the FIX engine's log text, never an outcome."""
        before = "the Logon timeout" if reason == "logon_timeout" else "the run ended"
        lines = [f"No FIX session was established before {before}.",
                 f"  expected from your client: FIX.4.4, SenderCompID {self.initiator}, TargetCompID {self.broker_comp_id}"]
        if reason == "logon_rejected":
            return [*lines, "  the broker refused the Logon: it does not begin a new session (MsgSeqNum 1, or ResetSeqNumFlag=Y);",
                    "  events.jsonl, logon_rejected, has the numbers"]
        try:
            log = (self.dir / "quickfix/log/GLOBAL.event.current.log").read_text(encoding="utf-8", errors="replace")
        except OSError:
            log = ""
        if "Session not found" in log:
            return [*lines, "  possible session identifier mismatch: a client connected, and its Logon named no known session"]
        if "Accepted connection" in log:
            return [*lines, "  a client connected, but no Logon was accepted; check the FIX engines' logs"]
        return [*lines, f"  check that your client connects to {self.host}:{self.port}, and its log"]

    def _output(self, tail=False):
        """The first 64 KiB of what FaultHex printed, or its last 4."""
        with open(self.dir.parent / "faulthex.txt", "rb") as f:
            if tail:
                f.seek(max(0, os.fstat(f.fileno()).st_size - 4096))
            return f.read(65536).decode("utf-8", "replace")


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


def _explain_unmatched(orders):
    """Compares each refused order with every script it could have matched. With
    several scripts, none is presented as the intended one."""
    lines = []
    for order in orders[:5]:
        candidates = order.get("candidates", [])
        lines.append("An order did not match the scenario:" if len(candidates) == 1
                     else f"An order matched none of the {len(candidates)} scripts:")
        for c in candidates:
            if not c.get("mismatches"):
                lines.append(f"  script {c['script']}: {c['result'].replace('_', ' ')}")
            lines += [f"  script {c['script']}: {m['name']} expected {m['expected']}, observed {m['observed']}"
                      for m in c.get("mismatches", [])]
    if len(orders) > 5:
        lines.append(f"... and {len(orders) - 5} more unmatched orders in summary.json")
    return lines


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
