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
    (tmp_path / "conftest.py").write_text((HERE / "conftest.py").read_text().replace("__file__", repr(str(HERE / "conftest.py"))))
    (tmp_path / "test_it.py").write_text(BEGIN + body + "\n")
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
