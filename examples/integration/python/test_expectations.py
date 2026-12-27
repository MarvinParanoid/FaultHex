"""A scenario that waits for the application to cancel its order (an `expect`
step). FaultHex decides whether the request came, came in time and was the
right one; the test names the outcome it expects, with the reason."""
import asyncio
from decimal import Decimal

from test_trader import SCENARIOS
from trader import CANCELED, NEW, PARTIALLY_FILLED, Trader

CANCEL_EXPECTED = SCENARIOS / "cancel-expected.json"


def session(broker, act):
    """Buys, waits for the acknowledgement, runs `act(trader)` and stays logged on
    until FaultHex has finished: the broker logs out by itself."""
    async def run():
        async with Trader(broker.host, broker.port, broker.initiator, broker.broker_comp_id) as trader:
            await trader.buy("A1", "SYNX", Decimal(100))
            assert (await trader.wait_status("A1", NEW)).status == NEW
            await act(trader)
            return await asyncio.to_thread(broker.wait)
    return asyncio.run(run())


async def nothing(trader):
    """The application does not cancel."""


async def replace_instead(trader):
    """The application sends a replace where the scenario expects a cancel."""
    await trader.replace("A1", "A2", "SYNX", Decimal(50))


async def crash(trader):
    """The application goes away while the broker waits for its cancel."""
    await trader.drop()


def test_cancel_after_a_partial_fill(faulthex):
    """The application cancels the rest after a partial fill, as the scenario
    expects. FaultHex checks that the request came; the test checks what the
    application booked, which FaultHex cannot see."""
    broker = faulthex(SCENARIOS / "partial-then-cancel-expected.json")

    async def run():
        async with Trader(broker.host, broker.port, broker.initiator, broker.broker_comp_id) as trader:
            await trader.buy("A1", "SYNX", Decimal(100))
            await trader.wait_status("A1", PARTIALLY_FILLED)
            await trader.cancel("A1", "A2", "SYNX", Decimal(100))
            return await trader.wait_done("A1")
    order = asyncio.run(run())  # the application logs out, which ends the scenario
    assert (order.status, order.filled, order.avg_px, order.executions) == (
        CANCELED, Decimal(40), Decimal(100), 1)
    broker.wait().require_pass()


def test_a_missing_cancel_is_the_expected_fail(faulthex):
    session(faulthex(CANCEL_EXPECTED), nothing).require_fail("client_expectation")


def test_a_lost_connection_is_an_error_not_a_fail(faulthex):
    session(faulthex(CANCEL_EXPECTED), crash).require_error("connection_lost")
