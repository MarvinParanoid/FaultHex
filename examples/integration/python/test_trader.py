import asyncio
from concurrent.futures import ThreadPoolExecutor
from configparser import ConfigParser
from decimal import Decimal
from pathlib import Path

import pytest

import faulthex as fh
from trader import CANCELED, FILLED, REJECTED, Trader

HERE = Path(__file__).parent
SCENARIOS = HERE.parent / "scenarios"


def buy(broker, quantity):
    """Points the application at the broker and buys. A project writes this once."""
    async def run():
        async with Trader(broker.host, broker.port, broker.initiator, broker.broker_comp_id) as trader:
            await trader.buy("A1", "SYNX", Decimal(quantity))
            return await trader.wait_done("A1")
    return asyncio.run(run())


# The columns after the scenario are what the application must have booked. They
# are worked out by hand from the scenario, not read from FaultHex, whose PASS
# says nothing about them. Decimals compare by value: Decimal("100.6") equals
# Decimal("100.600000"), which the strings do not. A new scenario is a new JSON
# file and a line here.
@pytest.mark.parametrize("scenario, status, filled, avg_px, executions", [
    ("filled", FILLED, "100", "100", 1),
    ("partial-then-filled", FILLED, "100", "100.6", 2),  # (40*100 + 60*101) / 100
    ("partial-then-canceled", CANCELED, "40", "100.1", 1),
    ("rejected", REJECTED, "0", "0", 0),  # the broker did its part: still a PASS
])
def test_order_state(faulthex, scenario, status, filled, avg_px, executions):
    broker = faulthex(SCENARIOS / f"{scenario}.json")
    order = buy(broker, "100")
    assert (order.status, order.filled, order.avg_px, order.executions) == (
        status, Decimal(filled), Decimal(avg_px), executions)
    result = broker.wait()
    result.require_pass()
    result.require_no_warnings()


def test_wrong_quantity_is_refused(faulthex):
    """The scenario wants 100. This test is about sending something else, so it
    names the outcome it expects, with the reason."""
    broker = faulthex(SCENARIOS / "filled.json")
    buy(broker, "7")
    broker.wait().require_error("ended_by_policy")


def test_existing_configuration(faulthex):
    """The application's own configuration file, unchanged: the broker takes the
    port and the CompIDs the file names. Such tests cannot run in parallel."""
    config = ConfigParser()
    config.read(HERE / "app.ini")
    fix = config["fix"]
    broker = faulthex(SCENARIOS / "filled.json", port=15045, initiator="DESK1", broker_comp_id="VENUE")

    async def run():
        async with Trader(fix["host"], fix.getint("port"), fix["sender_comp_id"], fix["target_comp_id"]) as trader:
            await trader.buy("A1", "SYNX", Decimal(100))
            return await trader.wait_done("A1")

    order = asyncio.run(run())
    assert (order.status, order.filled, order.avg_px) == (FILLED, 100, 100)
    broker.wait().require_pass()


def test_inside_an_event_loop(faulthex):
    """wait() blocks; in asyncio code it belongs in a thread."""
    async def run():
        broker = faulthex(SCENARIOS / "filled.json")
        async with Trader(broker.host, broker.port, broker.initiator, broker.broker_comp_id) as trader:
            await trader.buy("A1", "SYNX", Decimal(100))
            order = await trader.wait_done("A1")
        assert (order.status, order.filled, order.avg_px) == (FILLED, 100, 100)
        (await asyncio.to_thread(broker.wait)).require_pass()
    asyncio.run(run())


def test_parallel():
    def one(_):
        with fh.Broker(SCENARIOS / "partial-then-filled.json") as broker:
            order = buy(broker, "100")
            assert (order.status, order.filled, order.avg_px) == (FILLED, 100, Decimal("100.6"))
            broker.wait().require_pass()

    with ThreadPoolExecutor(8) as pool:
        list(pool.map(one, range(8)))
