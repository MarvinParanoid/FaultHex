"""The application under test: a small FIX 4.4 initiator on asyncfix that sends
orders and keeps their state. It knows nothing about FaultHex."""
import asyncio
from collections import defaultdict
from dataclasses import dataclass, field
from datetime import datetime, timezone
from decimal import ROUND_HALF_UP, Decimal

from asyncfix import AsyncFIXClient, ConnectionState, FIXMessage, FMsg, FTag, Journaler
from asyncfix.protocol import FIXProtocol44

NEW, PARTIALLY_FILLED, FILLED, CANCELED, REJECTED = "0", "1", "2", "4", "8"
TRADE, PENDING_CANCEL, PENDING_REPLACE = "F", "6", "E"


@dataclass
class Order:
    """What the application believes about one of its orders."""
    status: str = ""
    filled: Decimal = Decimal(0)  # the sum of its executions
    cost: Decimal = Decimal(0)  # the sum of quantity times price
    trades: list = field(default_factory=list)  # its executions: (ClOrdID, quantity, price)
    cl_ord_id: str = ""  # the one in force: a cancel's or replace's from its acceptance on
    text: str = ""

    @property
    def executions(self) -> int:
        return len(self.trades)

    @property
    def avg_px(self) -> Decimal:
        """The average price of the executions, 0 without any."""
        if not self.filled:
            return Decimal(0)
        return (self.cost / self.filled).quantize(Decimal("0.000001"), ROUND_HALF_UP)


class Trader(AsyncFIXClient):
    def __init__(self, host, port, sender_comp_id, target_comp_id):
        super().__init__(protocol=FIXProtocol44(), sender_comp_id=sender_comp_id, target_comp_id=target_comp_id,
                         journaler=Journaler(None), host=host, port=port, heartbeat_period=30)
        self._orders, self._logged_on = defaultdict(Order), asyncio.Event()
        self._aliases = {}  # the ClOrdID of a cancel or replace -> the order's own
        self._booked = set()  # the ExecIDs of the reports already booked
        self._changed = asyncio.Condition()

    async def __aenter__(self):
        await self.connect()
        await asyncio.wait_for(self._logged_on.wait(), 10)
        return self

    async def __aexit__(self, *_):
        if self.connection_state == ConnectionState.ACTIVE:
            await self.disconnect(ConnectionState.DISCONNECTED_WCONN_TODAY, logout_message="done")

    async def buy(self, order_id, symbol, quantity: Decimal):
        now = datetime.now(timezone.utc).strftime("%Y%m%d-%H:%M:%S.%f")[:-3]
        await self.send_msg(FIXMessage(FMsg.NEWORDERSINGLE, {
            FTag.ClOrdID: order_id, FTag.Symbol: symbol, FTag.Side: "1", FTag.TransactTime: now,
            FTag.OrderQty: str(quantity), FTag.OrdType: "1"}))

    async def cancel(self, orig_id, order_id, symbol, quantity: Decimal):
        """Asks the broker to cancel the rest of a buy order. The reports that answer it
        carry the new id; the order stays under its own."""
        self._aliases[order_id] = self._aliases.get(orig_id, orig_id)
        now = datetime.now(timezone.utc).strftime("%Y%m%d-%H:%M:%S.%f")[:-3]
        await self.send_msg(FIXMessage(FMsg.ORDERCANCELREQUEST, {
            FTag.OrigClOrdID: orig_id, FTag.ClOrdID: order_id, FTag.Symbol: symbol,
            FTag.Side: "1", FTag.TransactTime: now, FTag.OrderQty: str(quantity)}))

    async def replace(self, orig_id, order_id, symbol, quantity: Decimal):
        """Asks the broker to change the quantity of a market order."""
        self._aliases[order_id] = self._aliases.get(orig_id, orig_id)
        now = datetime.now(timezone.utc).strftime("%Y%m%d-%H:%M:%S.%f")[:-3]
        await self.send_msg(FIXMessage(FMsg.ORDERCANCELREPLACEREQUEST, {
            FTag.OrigClOrdID: orig_id, FTag.ClOrdID: order_id, FTag.HandlInst: "1", FTag.Symbol: symbol,
            FTag.Side: "1", FTag.TransactTime: now, FTag.OrderQty: str(quantity), FTag.OrdType: "1"}))

    async def drop(self):
        """Closes the connection without a Logout, as a crash or a network failure would."""
        await self.disconnect(ConnectionState.DISCONNECTED_BROKEN_CONN)

    async def wait_status(self, order_id, status, timeout=5) -> Order:
        """The order once it has the status, or as it is after the timeout."""
        async with self._changed:
            try:
                await asyncio.wait_for(self._changed.wait_for(lambda: self._orders[order_id].status == status), timeout)
            except asyncio.TimeoutError:
                pass
        return self._orders[order_id]

    async def wait_done(self, order_id, timeout=5) -> Order:
        """The order once nothing more can happen to it, or as it is after the timeout."""
        async with self._changed:
            try:
                await asyncio.wait_for(self._changed.wait_for(
                    lambda: self._orders[order_id].status in (FILLED, CANCELED, REJECTED)), timeout)
            except asyncio.TimeoutError:
                pass
        return self._orders[order_id]

    async def on_connect(self):
        await self.send_msg(FIXMessage(FMsg.LOGON, {FTag.EncryptMethod: 0, FTag.HeartBtInt: 30}))

    async def on_state_change(self, state):
        if state == ConnectionState.ACTIVE:
            self._logged_on.set()

    async def on_message(self, msg):
        if msg.msg_type != FMsg.EXECUTIONREPORT:
            return
        async with self._changed:
            # ExecID names the report. One that arrives again is not a new
            # execution or a new status: it was booked the first time.
            if msg[FTag.ExecID] in self._booked:
                return
            self._booked.add(msg[FTag.ExecID])
            order_id = msg[FTag.ClOrdID]
            order = self._orders[self._aliases.get(order_id, order_id)]
            if msg[FTag.ExecType] == TRADE:
                quantity, price = Decimal(msg[FTag.LastQty]), Decimal(msg[FTag.LastPx])
                order.filled += quantity
                order.cost += quantity * price
                order.trades.append((order_id, quantity, price))
            if msg[FTag.ExecType] not in (PENDING_CANCEL, PENDING_REPLACE):
                order.cl_ord_id = order_id
            order.status = msg[FTag.OrdStatus]
            order.text = msg.get(FTag.Text, "")
            self._changed.notify_all()
