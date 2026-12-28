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
    buy(broker, "7")""", ["FaultHex scenario: ERROR", "script o1: OrderQty (38) expected 100, observed 7", "reason: ended_by_policy"]),
    ("""
    as_(broker, "SOMEBODY", "SIM_BROKER")""", ["TimeoutError", "not the expected SenderCompID (49)"]),
    ("""
    as_(broker, "SIM_INITIATOR", "SOMEBODY")""", ["TimeoutError", "not the expected TargetCompID (56)"]),
    ("""
    broker.wait().require_pass()""", ["No FIX session was established before the Logon timeout.", "Check that the client connects"]),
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
    assert len(list(kept.glob("faulthex-*/run/summary.json"))) == 1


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


DEFECT = """
import asyncio
from decimal import Decimal
from test_broker_book import SCENARIOS, assert_same_order, replace_after_a_fill
from trader import FTag, Trader
def is_(msg, tag, value):
    return msg.get(tag, None) == value
class Misreader(Trader):
    'The application with a defect of its own: it takes a report for another.'
    async def on_message(self, msg):
        self.misread(msg)
        await super().on_message(msg)
"""


@pytest.mark.parametrize("body, want", [
    ("""
    def misread(self, msg):  # takes the last fill for a mere change of status
        if is_(msg, FTag.ExecType, "F") and is_(msg, FTag.OrdStatus, "2"):
            msg.set(FTag.ExecType, "0", replace=True)
def test(faulthex):
    broker = faulthex(SCENARIOS / "partial-then-replace-expected.json")
    order = replace_after_a_fill(broker, Misreader)
    assert_same_order(order, broker.wait().order("o1"))""", ["Decimal('40') != 150", "Order o1 A2: Filled, 150 of 150 at 100.733333"]),
    ("""
    def misread(self, msg):  # books a report that ends the order as an execution
        if is_(msg, FTag.ExecType, "8"):
            for tag, value in ((FTag.ExecType, "F"), (FTag.LastQty, "100"), (FTag.LastPx, "0")):
                msg.set(tag, value, replace=True)
def test(faulthex):
    broker = faulthex(SCENARIOS / "rejected.json")
    async def run():
        async with Misreader(broker.host, broker.port, broker.initiator, broker.broker_comp_id) as trader:
            await trader.buy("A1", "SYNX", Decimal(100))
            return await trader.wait_done("A1")
    assert_same_order(asyncio.run(run()), broker.wait().order("o1"))""", ["('A1', Decimal('100'), Decimal('0'))"]),
    ("""
    def misread(self, msg):  # never notices that A2 has replaced A1
        msg.set(FTag.ClOrdID, "A1", replace=True)
def test(faulthex):
    broker = faulthex(SCENARIOS / "partial-then-replace-expected.json")
    order = replace_after_a_fill(broker, Misreader)
    assert (order.status, order.filled, order.avg_px) == ("2", 150, Decimal("100.733333"))  # the money is right
    assert_same_order(order, broker.wait().order("o1"))""", ["'A1' != 'A2'"]),
], ids=["lost execution", "invented execution", "stale ClOrdID"])
def test_red_book(tmp_path, body, want):
    """The broker's PASS stands: only the comparison with its book finds these."""
    run_red(tmp_path, DEFECT, body, ["FaultHex scenario: PASS", "evidence: ", *want])
