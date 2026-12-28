"""The application's orders against the broker's own book. The numbers of
test_trader.py are worked out by hand; here FaultHex tells what it executed, so
a new scenario needs no new numbers. A comparison finds what the application
lost, invented or booked wrongly, not what a scenario fails to do: keep some
tests with numbers of your own."""
import asyncio
from decimal import Decimal

import pytest

from test_expectations import CANCEL_EXPECTED, crash, nothing, session
from test_trader import SCENARIOS, buy
from trader import FILLED, NEW, PARTIALLY_FILLED, Trader


def assert_same_order(order, book):
    """`order` is the application's, `book` the broker's. Not part of the helper:
    a project writes this once, for the order model it has."""
    assert (order.status, order.cl_ord_id, order.filled, order.avg_px, order.trades) == (
        book.ord_status, book.cl_ord_id, book.cum_qty, book.avg_px,
        [(t.cl_ord_id, t.qty, t.px) for t in book.trades])


@pytest.mark.parametrize("scenario", ["filled", "partial-then-filled", "partial-then-canceled", "rejected",
                                      "duplicate-partial-fill"])
def test_one_order(faulthex, scenario):
    """duplicate-partial-fill sends one fill twice: the broker's book has it once,
    and so must the application."""
    broker = faulthex(SCENARIOS / f"{scenario}.json")
    order = buy(broker, "100")
    assert_same_order(order, broker.wait().order("o1"))  # order() requires the PASS


def test_replace(faulthex):
    """A trade belongs to the version it executed under: the first stays A1's
    after A2 has replaced it."""
    broker = faulthex(SCENARIOS / "partial-then-replace-expected.json")
    order = replace_after_a_fill(broker)
    book = broker.wait().order("o1")
    assert_same_order(order, book)
    assert [(t.cl_ord_id, t.qty) for t in book.trades] == [("A1", 40), ("A2", 110)]


def replace_after_a_fill(broker, application=Trader):
    async def run():
        async with application(broker.host, broker.port, broker.initiator, broker.broker_comp_id) as trader:
            await trader.buy("A1", "SYNX", Decimal(100))
            await trader.wait_status("A1", PARTIALLY_FILLED)
            await trader.replace("A1", "A2", "SYNX", Decimal(150))
            return await trader.wait_status("A1", FILLED)
    return asyncio.run(run())


def test_two_orders(faulthex):
    """Each is found by its id in the scenario, whichever came or ended first."""
    broker = faulthex(SCENARIOS / "two-orders.json")

    async def run():
        async with Trader(broker.host, broker.port, broker.initiator, broker.broker_comp_id) as trader:
            await trader.buy("L", "SYNX", Decimal(100))
            await trader.buy("S", "SYNX", Decimal(50))
            return await trader.wait_done("L"), await trader.wait_done("S")
    large, small = asyncio.run(run())
    result = broker.wait()
    assert_same_order(large, result.order("large"))
    assert_same_order(small, result.order("small"))


@pytest.mark.parametrize("act, accept", [
    (nothing, lambda result: result.require_fail("client_expectation")),
    (crash, lambda result: result.require_error("connection_lost")),
], ids=["expected FAIL", "expected ERROR"])
def test_the_book_after_another_outcome(faulthex, act, accept):
    """The book opens once the test has named the outcome. It shows what the
    broker did until then."""
    result = session(faulthex(CANCEL_EXPECTED), act)
    accept(result)
    book = result.order("o1")
    assert (book.ord_status, book.cum_qty, book.trades) == (NEW, 0, ())
