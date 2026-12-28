"""faulthex.py without pytest's fixture.

imitated process   everything that uses fake()
pure functions     test_rejects...
the real FaultHex  test_real.py
"""
import asyncio
import shlex
import sys
import time
from pathlib import Path

import pytest

import faulthex
from faulthex import Broker, FaultHexError, ScenarioError


@pytest.fixture
def fake(tmp_path, monkeypatch):
    """fake("mode") is a Broker that runs imitation.py."""
    binary = tmp_path / "imitated faulthex"
    script = Path(__file__).with_name("imitation.py")
    binary.write_text(f'#!/bin/sh\nexec {shlex.quote(sys.executable)} {shlex.quote(str(script))} "$@"\n')
    binary.chmod(0o755)
    temporary = tmp_path / "tmp"
    temporary.mkdir()
    monkeypatch.setattr("tempfile.tempdir", str(temporary))
    monkeypatch.delenv("FAULTHEX_RUNS", raising=False)

    def make(mode, **options):
        scenario = tmp_path / "mode"
        scenario.write_text(mode)
        return Broker(scenario, **{"binary": binary, **options})

    make.kept = lambda: list(temporary.iterdir())
    return make


@pytest.mark.parametrize("mode, message", [
    ("exit-early", "(?s)ended before it listened.*something is wrong"),
    ("no-file", "ready.json is missing or damaged"),
    ("broken-file", "ready.json is missing or damaged"),
    ("stale-file", "ready.json does not describe this run"),
    ("foreign-file", "ready.json does not describe this run"),
    ("old", "(?s)older than this helper.*port="),
    ("no-summary", "without summary.json"),
    ("damaged", "summary.json is damaged"),
    ("contradiction", "contradicts the status 'pass'"),
    ("foreign-format", "do not fit together"),
    ("crash", "contradicts the status 'pass'"),
    ("crash-in-error", "contradicts the status 'error'"),
    ("pass-incomplete", "PASS with unreliable evidence"),
])
def test_infrastructure_problem_is_never_the_expected_error(fake, mode, message):
    with pytest.raises(FaultHexError, match=message):
        with fake(mode) as broker:
            broker.wait().require_error("logon_timeout")
    assert len(fake.kept()) == 1


@pytest.mark.parametrize("mode", ["never-ready", "file-only"])
def test_never_ready(fake, mode):
    with pytest.raises(FaultHexError, match="did not listen within"):
        with fake(mode, ready_timeout=0.5):
            pass


def test_held_files(fake):
    """WIN-02: a file that another program holds for a moment is read when it is
    free. Stands in for a sharing violation on Windows; it does not prove one."""
    begin = time.monotonic()
    with fake("held") as broker:
        assert time.monotonic() - begin > 0.3 and broker.port == 40000
        broker.wait().require_pass()


@pytest.mark.parametrize("mode, why", [("unreadable-file", "Is a directory"), ("held-exit", "Permission denied")])
def test_a_file_that_stays_unreadable(fake, mode, why):
    begin = time.monotonic()
    with pytest.raises(FaultHexError, match=f"ready.json could not be read: .*{why}"):
        fake(mode, ready_timeout=1).start()
    assert time.monotonic() - begin < 5


def test_endpoint(fake):
    with fake("pass") as broker:
        assert broker.address == ("127.0.0.1", 40000)  # the one FaultHex names
    for mode in ("pass", "old"):  # an older FaultHex works with a given port
        with fake(mode, port=40002) as broker:
            assert broker.port == 40002
    with pytest.raises(FaultHexError, match="listens on 127.0.0.1:1, not on 127.0.0.1:40002"):
        fake("wrong-endpoint", port=40002).start()


@pytest.mark.parametrize("mode, why", [("error-incomplete", "evidence is incomplete"), ("error-journal", "disk full"),
                                       ("error internal_error", "FaultHex ended by internal_error")])
def test_expected_error_needs_a_sound_run(fake, mode, why):
    with pytest.raises(ScenarioError, match=f"cannot confirm it: .*{why}"):
        with fake(mode) as broker:
            result = broker.wait()
            result.require_error(result.reason)


@pytest.mark.parametrize("mode, check, why", [
    ("error order_timeout", lambda r: r.require_error("logon_timeout"), "ERROR for another reason: order_timeout"),
    ("error order_timeout", lambda r: r.require_error(""), "needs its reason"),
    ("pass", lambda r: r.require_error("logon_timeout"), "PASS, want ERROR"),
    ("fail", lambda r: r.require_fail("client_expectation"), "FAIL for another reason: broker_invariant"),
    ("rejects", lambda r: r.require_no_warnings(), "Session Reject sent by the client about ExecutionReport"),
])
def test_other_outcome_than_expected(fake, mode, check, why):
    with pytest.raises(ScenarioError, match=why):
        with fake(mode) as broker:
            check(broker.wait())


def test_expected_outcomes(fake):
    with fake("client-expectation") as broker:
        broker.wait().require_fail("client_expectation")
    with fake("fail") as broker:
        broker.wait().require_fail("broker_invariant")
    with fake("error logon_timeout") as broker:
        broker.wait().require_error("logon_timeout")
    assert fake.kept() == []


@pytest.mark.parametrize("use", [
    lambda b: None,
    lambda b: b.wait(),
    lambda b: b.wait().verdict == "PASS",
], ids=["no wait", "result ignored", "verdict compared but not asserted"])
def test_broken_scenario_is_never_forgotten(fake, use):
    with pytest.raises(ScenarioError, match="(?s)ERROR.*reason: order_timeout"):
        with fake("error order_timeout") as broker:
            use(broker)
    assert len(fake.kept()) == 1


def test_swallowed_error_is_raised_again(fake):
    with pytest.raises(ScenarioError, match="PASS, want ERROR"):
        with fake("pass") as broker:
            try:
                broker.wait().require_error("logon_timeout")
            except AssertionError:
                pass


def test_users_own_error_comes_first(fake, capsys):
    with pytest.raises(AssertionError, match="^filled 60, want 100$"):
        with fake("pass") as broker:
            broker.wait().require_pass()
            raise AssertionError("filled 60, want 100")
    assert len(fake.kept()) == 1
    with pytest.raises(AssertionError, match="^filled 60, want 100$"):
        with fake("error order_timeout"):
            raise AssertionError("filled 60, want 100")
    assert "reason: order_timeout" in capsys.readouterr().err


def test_time_limit(fake):
    with pytest.raises(FaultHexError, match="stopped by the helper: it did not end within its time limit"):
        with fake("until-asked") as broker:
            broker._timeouts = {"logon": -29.9}
            broker.wait().require_error("interrupted")


def test_forced_end_is_not_a_pass(fake, monkeypatch):
    monkeypatch.setattr(faulthex, "_SHUTDOWN", 0.3)
    with pytest.raises(FaultHexError, match="it had to be killed"):
        with fake("hang") as broker:
            broker._timeouts = {"logon": -29.9}
            broker.wait()
    assert broker._process.returncode is not None


@pytest.mark.parametrize("mode", ["pass", "crlf", "split", "late", "large-output"])
def test_readiness(fake, mode):
    with fake(mode) as broker:
        broker.wait().require_pass()
        assert (broker.dir / "summary.json").exists()
    assert fake.kept() == []


def test_named_directories_are_kept(fake, tmp_path, monkeypatch):
    for how in ("dir", "FAULTHEX_RUNS"):
        named = tmp_path / f"path with spaces {how}"
        if how == "dir":
            broker = fake("pass", dir=named)
        else:
            monkeypatch.setenv(how, str(named))
            broker = fake("pass")
        with broker:
            broker.wait().require_pass()
        assert len(list(named.glob("*/run/summary.json"))) == 1


def test_wait_in_an_event_loop(fake):
    async def blocking():
        with fake("until-asked") as broker:
            broker.wait()

    async def in_a_thread():
        with fake("slow") as broker:
            (await asyncio.to_thread(broker.wait)).require_pass()

    with pytest.raises(FaultHexError, match="blocks the event loop"):
        asyncio.run(blocking())
    asyncio.run(in_a_thread())


def test_explicit_binary_must_exist(fake, tmp_path, monkeypatch):
    monkeypatch.setenv("FAULTHEX_BIN", sys.executable)
    with pytest.raises(FaultHexError, match="not found: binary is"):  # no fallback to another one
        fake("pass", binary=tmp_path / "absent").start()
    monkeypatch.delenv("FAULTHEX_BIN")
    monkeypatch.setenv("PATH", str(tmp_path))
    with pytest.raises(FaultHexError, match="set FAULTHEX_BIN"):
        fake("pass", binary=None).start()


def test_rejects_beyond_the_list_are_counted():
    assert len(faulthex._rejects("BusinessMessageReject", {"inbound": 2, "outbound": 1})) == 3
