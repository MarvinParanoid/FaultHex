"""Not an example to copy: these check what a user sees when a test must fail.
Each runs a pytest of its own and reads its output."""
import os
import subprocess
import sys
from pathlib import Path

import pytest

HERE = Path(__file__).parent
BEGIN = """
import asyncio, pytest
from test_trader import SCENARIOS, Trader, buy
def as_(broker, sender, target):
    async def run():
        async with Trader(broker.host, broker.port, sender, target): pass
    asyncio.run(asyncio.wait_for(run(), 2))
def test(faulthex):
    broker = faulthex(SCENARIOS / "filled.json", logon_timeout=5)
"""


@pytest.mark.parametrize("body, want", [
    ("""
    order = buy(broker, "100")
    broker.wait().require_pass()
    assert order.filled == 50""", ["== 50", "FaultHex scenario: PASS"]),
    ("""
    buy(broker, "7")""", ["FaultHex scenario: ERROR", "script o1: OrderQty expected 100, observed 7", "reason: ended_by_policy"]),
    ("""
    as_(broker, "SOMEBODY", "SIM_BROKER")""", ["TimeoutError", "possible session identifier mismatch"]),
    ("""
    as_(broker, "SIM_INITIATOR", "SOMEBODY")""", ["TimeoutError", "possible session identifier mismatch"]),
    ("""
    broker.wait().require_pass()""", ["No FIX session was established before the Logon timeout.", "check that your client connects"]),
], ids=["own assertion after a broker PASS", "forgotten wait", "wrong SenderCompID", "wrong TargetCompID", "no client"])
def test_red(tmp_path, body, want):
    run_red(tmp_path, BEGIN, body, want)


def run_red(tmp_path, begin, body, want):
    """Runs `begin + body` as a pytest of its own, which must fail and print `want`."""
    (tmp_path / "conftest.py").write_text((HERE / "conftest.py").read_text().replace("__file__", repr(str(HERE / "conftest.py"))))
    (tmp_path / "test_it.py").write_text(begin + body + "\n")
    kept = tmp_path / "tmp"
    kept.mkdir()
    env = {**os.environ, "PYTHONPATH": str(HERE), "TMPDIR": str(kept), "TEMP": str(kept), "TMP": str(kept)}
    env.pop("FAULTHEX_RUNS", None)
    done = subprocess.run([sys.executable, "-m", "pytest", "-p", "no:cacheprovider", "test_it.py"], cwd=tmp_path, env=env,
                          capture_output=True, text=True, timeout=60)
    assert done.returncode == 1, done.stdout + done.stderr
    print(done.stdout)
    for w in want:
        assert w in done.stdout
    assert len(list(kept.glob("faulthex-*/1/run/summary.json"))) == 1


EXPECT = """
from test_expectations import CANCEL_EXPECTED, crash, nothing, replace_instead, session
def test(faulthex):
    broker = faulthex(CANCEL_EXPECTED)
"""


@pytest.mark.parametrize("body, want", [
    ("""
    session(broker, replace_instead).require_pass()""",
     ["FaultHex scenario: FAIL", "expected OrderCancelRequest", "received an OrderCancelReplaceRequest",
      "reason: client_expectation"]),
    ("""
    session(broker, crash).require_fail("client_expectation")""",
     ["FaultHex scenario: ERROR, want FAIL (client_expectation)", "reason: connection_lost"]),
    ("""
    session(broker, nothing).require_fail("broker_invariant")""",
     ["FAIL for another reason: client_expectation, want broker_invariant"]),
    ("""
    session(broker, crash).require_error("initiator_logout")""",
     ["ERROR for another reason: connection_lost, want initiator_logout"]),
], ids=["wrong replace where a PASS is expected", "lost connection is no FAIL", "FAIL for another reason",
        "ERROR for another reason"])
def test_red_expectation(tmp_path, body, want):
    """F-I15 with M1.2: what a test of the client's cancel or replace prints when
    it must fail."""
    run_red(tmp_path, EXPECT, body, want)

