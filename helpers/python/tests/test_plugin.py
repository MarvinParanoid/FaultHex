"""The pytest fixture, with an imitated process: each test runs a pytest of its own."""
import shlex
import sys
from pathlib import Path

import pytest

HERE = Path(__file__).parent


@pytest.fixture
def run(pytester, monkeypatch):
    """run(source) runs it as a test file; returns (output, outcomes, kept evidence)."""
    binary = pytester.path / "imitated faulthex"
    binary.write_text(f'#!/bin/sh\nexec {shlex.quote(sys.executable)} {shlex.quote(str(HERE / "imitation.py"))} "$@"\n')
    binary.chmod(0o755)
    temporary = pytester.path / "tmp"
    temporary.mkdir()
    for name, value in {"FAULTHEX_BIN": binary, "PYTHONPATH": HERE.parent, "TMPDIR": temporary}.items():
        monkeypatch.setenv(name, str(value))
    monkeypatch.delenv("FAULTHEX_RUNS", raising=False)
    pytester.makeconftest('pytest_plugins = ["pytest_faulthex"]')
    pytester.makefile("", **{"pass": "pass", "broken": "error order_timeout", "waiting": "until-asked", "crash": "crash"})

    def go(source):
        pytester.makepyfile(source)
        result = pytester.runpytest_subprocess("-p", "no:cacheprovider")
        return result.stdout.str(), result.parseoutcomes(), len(list(temporary.glob("faulthex-*")))

    return go


def test_success_removes_the_evidence(run):
    out, outcomes, kept = run("def test(faulthex): faulthex('pass').wait().require_pass()")
    assert (outcomes, kept) == ({"passed": 1}, 0), out


@pytest.mark.parametrize("body", [
    "faulthex('broken')", "faulthex('broken').wait()", "_ = faulthex('broken').wait()",
    "b = faulthex('broken')\n    if b.port: return\n    b.wait().require_pass()",
])
def test_broken_scenario_is_never_forgotten(run, body):
    out, outcomes, kept = run(f"def test(faulthex):\n    {body}")
    assert outcomes.get("errors") == 1 and kept == 1, out
    assert "reason: order_timeout" in out


def test_users_assertion_after_a_broker_pass(run):
    out, outcomes, kept = run("""
        def test(faulthex):
            faulthex("pass").wait().require_pass()
            assert 60 == 100
    """)
    assert (outcomes, kept) == ({"failed": 1}, 1), out
    assert "assert 60 == 100" in out and "FaultHex scenario: PASS" in out and "evidence:" in out


def test_users_assertion_while_the_broker_waits(run):
    out, outcomes, kept = run("""
        def test(faulthex):
            faulthex("waiting")
            assert 60 == 100
    """)
    assert (outcomes, kept) == ({"failed": 1}, 1), out
    assert "stopped by the helper: the test had already failed" in out


def test_teardown_failure_keeps_the_evidence(run):
    out, outcomes, kept = run("""
        import pytest
        @pytest.fixture
        def before():
            yield
            assert 0, "teardown of another fixture"
        def test(before, faulthex): faulthex("pass").wait().require_pass()
    """)
    assert (outcomes, kept) == ({"passed": 1, "errors": 1}, 1), out


def test_setup_failure_keeps_the_evidence(run):
    out, outcomes, kept = run("""
        import pytest
        @pytest.fixture
        def client(faulthex):
            faulthex("pass")
            raise RuntimeError("client setup")
        def test(client): pass
    """)
    assert (outcomes, kept) == ({"errors": 1}, 1), out
    assert "client setup" in out


def test_several_brokers(run):
    out, outcomes, kept = run("""
        def test_good(faulthex):
            for b in [faulthex("pass"), faulthex("pass")]: b.wait().require_pass()
        def test_bad(faulthex):
            faulthex("broken"), faulthex("crash"), faulthex("pass")
    """)
    assert outcomes == {"passed": 2, "errors": 1} and kept == 3, out
    assert "reason: order_timeout" in out and "FaultHex gave no result" in out


def test_skip_and_expected_failure(run):
    out, outcomes, kept = run("""
        import pytest
        def test_skip(faulthex):
            faulthex("waiting")
            pytest.skip("later")
        @pytest.mark.xfail(strict=True)
        def test_xfail(faulthex):
            faulthex("pass")
            assert 0
        @pytest.mark.xfail
        def test_xpass_still_checks_the_broker(faulthex): faulthex("broken")
    """)
    assert outcomes == {"skipped": 1, "xfailed": 2, "xpassed": 1} and kept == 2, out
