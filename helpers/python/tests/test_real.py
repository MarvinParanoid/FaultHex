"""The real FaultHex, without a FIX client. Needs FAULTHEX_BIN; without it these
are skipped, or fail if FAULTHEX_REQUIRED is set. For FIX clients see
examples/integration/python."""
import json
import os
import socket
from concurrent.futures import ThreadPoolExecutor

import pytest

from faulthex import Broker, FaultHexError, ScenarioError


@pytest.fixture
def scenario(tmp_path):
    if not os.environ.get("FAULTHEX_BIN"):
        assert not os.environ.get("FAULTHEX_REQUIRED"), "FAULTHEX_REQUIRED is set, but FAULTHEX_BIN is not"
        pytest.skip("FAULTHEX_BIN is not set")
    file = tmp_path / "path with spaces" / "scenario.json"
    file.parent.mkdir()
    file.write_text(json.dumps({"schema": "faulthex.scenario/1", "name": "one-order", "orders": [
        {"id": "buy", "match": {"qty": "100"}, "steps": [{"ack": {}}, {"trade": {"qty": "100", "px": "100.00"}}]}]}))
    return file


def test_no_client(scenario, faulthex):
    result = faulthex(scenario, logon_timeout=1).wait()
    result.require_error("logon_timeout")
    assert "No FIX session was established" in str(result)


def test_relative_path_from_another_directory(scenario, faulthex, monkeypatch):
    monkeypatch.chdir(scenario.parent)
    faulthex(scenario.name, logon_timeout=1).wait().require_error("logon_timeout")


def test_parallel(scenario):
    def one(_):
        with Broker(scenario, logon_timeout=1) as broker:
            broker.wait().require_error("logon_timeout")
            return broker.port

    with ThreadPoolExecutor(8) as pool:
        assert len(list(pool.map(one, range(8)))) == 8


def test_bad_scenario(scenario):
    scenario.write_text('{"schema":"faulthex.scenario/1","nonsense":1}')
    with pytest.raises(FaultHexError, match="(?s)ended before it listened.*nonsense"):
        Broker(scenario, dir=scenario.parent).start()


def test_busy_fixed_port(scenario):
    with socket.create_server(("127.0.0.1", 0)) as other:
        with pytest.raises(FaultHexError, match="(?s)ended before it listened.*Another process has this port"):
            Broker(scenario, port=other.getsockname()[1], dir=scenario.parent).start()


def test_forgotten_wait(scenario):
    with pytest.raises(ScenarioError, match="reason: logon_timeout"):
        with Broker(scenario, logon_timeout=1):
            pass
