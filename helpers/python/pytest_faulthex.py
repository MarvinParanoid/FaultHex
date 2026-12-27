"""The pytest fixture for faulthex.py. Enable it in your top conftest.py:

    pytest_plugins = ["pytest_faulthex"]

and use it in a test:

    def test_partial_fill(faulthex):
        broker = faulthex("partial-fill.json")
        ...
        broker.wait().require_pass()

A test may start several brokers. Each ends, and is checked, no later than the
test. The evidence is removed only after a test that passed in every phase,
teardown included.
"""
import pytest

from faulthex import Broker

_brokers = pytest.StashKey()
_ended_badly = pytest.StashKey()


@pytest.fixture
def faulthex(request):
    """faulthex("scenario.json", **options) starts a Broker."""
    item = request.node
    brokers = item.stash.setdefault(_brokers, [])

    def start(scenario, **options):
        broker = Broker(scenario, name=item.name, **options)
        broker.start()
        brokers.append(broker)
        return broker

    yield start

    how = item.stash.get(_ended_badly, None)
    if how == "skipped":
        for broker in brokers:
            broker.stop("the test was skipped")
        return
    errors = []
    for broker in brokers:
        try:
            note = broker.close(failed=how is not None)
            if note:
                item.add_report_section("teardown", "FaultHex", note)
        except Exception as e:
            errors.append(e)
    if len(errors) == 1:
        raise errors[0]
    if errors:
        raise type(errors[0])("\n".join(str(e) for e in errors))


@pytest.hookimpl(hookwrapper=True)
def pytest_runtest_makereport(item, call):
    report = (yield).get_result()
    if report.failed or report.skipped and hasattr(report, "wasxfail"):  # an expected failure is one
        item.stash[_ended_badly] = "failed"
    elif report.skipped:
        item.stash.setdefault(_ended_badly, "skipped")
    if report.when == "teardown" and item.stash.get(_ended_badly, None) != "failed":
        for broker in item.stash.get(_brokers, []):
            broker.remove_temporary_evidence()
