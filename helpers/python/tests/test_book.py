"""The broker's book: Result.order and Result.orders. The process is imitated;
the books are written here, as FaultHex writes them, and then damaged. Books of
the real FaultHex: test_real.py and examples/integration/python."""
import copy
import dataclasses
import json
from decimal import Decimal

import pytest

import faulthex
from faulthex import FaultHexError, ScenarioError
from test_core import fake  # noqa: F401  (a fixture)

CUT = "X" * 128 + "\u2026[+1 bytes]"


def an_order(script="o1", cl_ord_id="B", **change):
    """Filled in two versions, one trade in each; and a refused request."""
    first = "A" if cl_ord_id == "B" else cl_ord_id
    return {
        "script": script, "order_id": f"SIM-{script}", "cl_ord_id": cl_ord_id, "symbol": "SYNX", "side": "Buy",
        "ord_type": "Limit", "order_qty": 100, "price": "101.00", "status": "Filled", "cum_qty": 100, "leaves_qty": 0,
        "avg_px": "100.600000",
        "versions": [{"cl_ord_id": first, "order_qty": 100, "price": "100.00", "exec_id": None},
                     {"cl_ord_id": cl_ord_id, "order_qty": 100, "price": "101.00", "exec_id": "E3"}],
        "trades": [{"exec_id": "E2", "cl_ord_id": first, "qty": 40, "px": "100.00", "event_id": 7},
                   {"exec_id": "E4", "cl_ord_id": cl_ord_id, "qty": 60, "px": "101.00", "event_id": 9}],
        "cancel_rejects": [{"cl_ord_id": "R", "orig_cl_ord_id": first, "sent_orig_cl_ord_id": "not shown",
                            "cxl_rej_reason": 2, "text": "not shown"}],
        "exec_ids": ["E1", "E2", "E3", "E4"], "request": None, "reports": [], **change}


def a_summary(*orders, free=(), cut=()):
    return {"scripts": [{"id": o["script"], "order_id": o["order_id"]} for o in orders]
            + [{"id": f, "order_id": None} for f in free],
            "text_encoding": {"escaped_fields": [], "truncated_fields": list(cut)}}


@pytest.fixture
def book(fake, tmp_path):  # noqa: F811
    """book(orders...) is a Broker whose run left that book."""
    def make(*orders, verdict="pass", summary=None, state="", **options):
        file = tmp_path / "book.json"
        text = json.dumps({"schema": "faulthex.broker_state/1", "orders": orders}) if state == "" else state
        file.write_text(json.dumps({"summary": a_summary(*orders) if summary is None else summary, "state": text}))
        return fake(f"book {file} {verdict}", **options)
    make.kept = fake.kept
    return make


def test_an_order(book):
    with book(an_order()) as broker:
        order = broker.wait().order("o1")
    assert (order.script, order.order_id, order.cl_ord_id) == ("o1", "SIM-o1", "B")
    assert (order.symbol, order.side, order.ord_type, order.price) == ("SYNX", "Buy", "Limit", Decimal(101))
    assert (order.status, order.ord_status, order.order_qty, order.cum_qty, order.leaves_qty) == ("Filled", "2", 100, 100, 0)
    assert order.avg_px == Decimal("100.6")
    assert [(v.cl_ord_id, v.order_qty, v.price) for v in order.versions] == [("A", 100, 100), ("B", 100, 101)]
    assert [(t.exec_id, t.cl_ord_id, t.qty, t.px) for t in order.trades] == [("E2", "A", 40, 100), ("E4", "B", 60, 101)]
    assert [(r.cl_ord_id, r.orig_cl_ord_id, r.reason) for r in order.cancel_rejects] == [("R", "A", 2)]
    assert repr(order) == "<Order o1 B: Filled, 100 of 100 at 100.600000, trades: 2>"
    assert not any(isinstance(v, float) for v in dataclasses.astuple(order))


def test_orders_are_found_by_the_scenarios_id_only(book):
    one, two = an_order("o1", "X"), an_order("o2", "Y")  # alike but for their ids
    with book(two, one, summary=a_summary(one, two, free=["o3"])) as broker:
        result = broker.wait()
        assert [o.script for o in result.orders] == ["o2", "o1"]  # as they came
        assert (result.order("o1").cl_ord_id, result.order("o2").cl_ord_id) == ("X", "Y")
    for wrong, message in (("SYNX", "the scenario has no order 'SYNX'; it has 'o1', 'o2', 'o3'"),
                           ("X", "the scenario has no order 'X'"), ("o3", "no order for 'o3' reached the broker")):
        with pytest.raises(LookupError, match=message):
            with book(two, one, summary=a_summary(one, two, free=["o3"])) as broker:
                broker.wait().order(wrong)


def test_an_empty_book(book):
    with book(summary=a_summary(free=["o1"]), verdict="error logon_timeout") as broker:
        result = broker.wait()
        result.require_error("logon_timeout")
        assert result.orders == ()


def test_the_book_cannot_be_changed(book):
    with book(an_order()) as broker:
        result = broker.wait()
        order = result.order("o1")
        with pytest.raises(dataclasses.FrozenInstanceError):
            order.cum_qty = 7
        with pytest.raises(dataclasses.FrozenInstanceError):
            order.trades[0].qty = 7
        assert result.order("o1") == order
        assert isinstance(order.trades, tuple)


# ---- the outcome first (F-I43) ----

@pytest.mark.parametrize("verdict, message", [
    ("fail", "FaultHex scenario: FAIL"), ("client-expectation", "reason: client_expectation"),
    ("error connection_lost", "reason: connection_lost")])
@pytest.mark.parametrize("read", [lambda r: r.order("o1"), lambda r: r.orders], ids=["order", "orders"])
def test_no_book_of_an_unexpected_outcome(book, verdict, message, read):
    with pytest.raises(ScenarioError):  # the end of the block fails too
        with book(an_order(), verdict=verdict) as broker:
            result = broker.wait()
            with pytest.raises(ScenarioError, match=message):
                read(result)


@pytest.mark.parametrize("verdict, accept", [
    ("client-expectation", lambda r: r.require_fail("client_expectation")),
    ("error connection_lost", lambda r: r.require_error("connection_lost"))])
def test_the_book_of_an_expected_outcome(book, verdict, accept):
    with book(an_order(), verdict=verdict) as broker:
        result = broker.wait()
        accept(result)
        assert result.order("o1").cum_qty == 100


@pytest.mark.parametrize("verdict, accept", [
    ("fail", lambda r: r.require_fail("client_expectation")),
    ("error order_timeout", lambda r: r.require_error("connection_lost")),
    ("error internal_error", lambda r: r.require_error("internal_error")),
    ("error-incomplete", lambda r: r.require_error("logon_timeout")),
    ("error connection_lost", lambda r: r.require_fail("connection_lost"))])
def test_an_outcome_not_accepted_opens_nothing(book, verdict, accept):
    with pytest.raises(ScenarioError):
        with book(an_order(), verdict=verdict) as broker:
            result = broker.wait()
            for ask in (accept, lambda r: r.order("o1"), lambda r: r.order("o1"), lambda r: r.orders):
                with pytest.raises(ScenarioError):
                    ask(result)


def test_asking_first_and_accepting_later_still_fails(book):
    with pytest.raises(ScenarioError, match="FaultHex scenario: ERROR"):
        with book(an_order(), verdict="error connection_lost") as broker:
            result = broker.wait()
            try:
                result.order("o1")
            except AssertionError:
                pass
            result.require_error("connection_lost")


@pytest.mark.parametrize("verdict", ["contradiction", "no-summary", "damaged", "crash"])
def test_no_result_no_book(book, verdict):
    with pytest.raises(FaultHexError):
        with book(an_order(), verdict=verdict) as broker:
            broker.wait().order("o1")


# ---- then the evidence (F-I44): also after an accepted outcome ----

def without(entry, field):
    return {k: v for k, v in entry.items() if k != field}


def damaged(where, field, value):
    order = copy.deepcopy(an_order())
    entry = order if where is None else order[where][0]
    if value is KeyError:
        del entry[field]
    else:
        entry[field] = value
    return order


@pytest.mark.parametrize("where, field, value", [
    *[(None, f, KeyError) for f in ("script", "order_id", "cl_ord_id", "symbol", "side", "ord_type", "order_qty", "price", "status",
                                    "cum_qty", "leaves_qty", "avg_px", "versions", "trades", "cancel_rejects")],
    *[(None, f, None) for f in ("script", "cl_ord_id", "status", "cum_qty", "avg_px", "versions", "trades")],
    *[(None, "cum_qty", v) for v in ("100", 100.0, 150.4, -1, True, 2**63)],
    *[(None, "avg_px", v) for v in (100.6, 100, "", "1e2", "NaN", "Infinity", "-1.00", "100,6", " 100.6", "\u0661")],
    (None, "price", 101.0), (None, "status", "Replaced"), (None, "cl_ord_id", ""), (None, "versions", []), (None, "trades", {}),
    ("trades", "qty", KeyError), ("trades", "qty", None), ("trades", "qty", "40"), ("trades", "px", KeyError), ("trades", "px", 100.0),
    ("trades", "exec_id", KeyError), ("trades", "cl_ord_id", KeyError), ("trades", "cl_ord_id", None), ("trades", "cl_ord_id", "R"),
    ("versions", "cl_ord_id", KeyError), ("versions", "order_qty", None), ("versions", "price", KeyError),
    ("cancel_rejects", "cl_ord_id", KeyError), ("cancel_rejects", "cxl_rej_reason", "2")])
def test_a_damaged_field_is_named(book, where, field, value):
    order = damaged(where, field, value)
    with pytest.raises(FaultHexError) as error:
        with book(order, summary=a_summary(an_order()), verdict="error connection_lost") as broker:
            result = broker.wait()
            result.require_error("connection_lost")  # accepting the outcome does not accept the evidence
            result.order("o1")
    text = str(error.value)
    assert field in text and "evidence: " in text
    if field != "script":
        assert "order 'o1'" in text


@pytest.mark.parametrize("state, message", [
    (None, "broker_state.json"), ("", "broker_state.json is damaged"), ('{"schema":"faul', "broker_state.json is damaged"), ("[]", "is not an object"),
    ('{"schema":"faulthex.broker_state/2","orders":[]}', "unknown schema 'faulthex.broker_state/2'"),
    ('{"orders":[]}', "schema is missing"), ('{"schema":"faulthex.broker_state/1"}', "orders is missing"),
    ('{"schema":"faulthex.broker_state/1","orders":[7]}', "order 7 is not an object"),
    ('{"schema":"faulthex.broker_state/1","orders":[]}', "disagree about the orders")])
def test_a_damaged_file(book, state, message):
    with pytest.raises(FaultHexError, match=message):
        # not even the empty text stands for "no orders"
        with book(summary=a_summary(an_order()), state=state if state != "" else " ") as broker:
            broker.wait().orders


@pytest.mark.parametrize("orders", [
    [an_order(order_id="SIM-another-run")], [an_order(), an_order()], [an_order(), an_order("o2")], [an_order("o2")]],
    ids=["another run's", "twice", "one too many", "another order"])
def test_book_and_summary_must_agree(book, orders):
    with pytest.raises(FaultHexError, match="disagree about the orders"):
        with book(*orders, summary=a_summary(an_order())) as broker:
            broker.wait().order("o1")


def test_an_older_faulthex(book):
    old = an_order(trades=[without(t, "cl_ord_id") for t in an_order()["trades"]])
    with pytest.raises(FaultHexError, match="trade 'E2' of order 'o1' has no cl_ord_id: this FaultHex is older than this helper"):
        with book(old) as broker:
            broker.wait().order("o1")
    with pytest.raises(FaultHexError, match="order 'o1' has no versions: this FaultHex is older than this helper"):
        with book(without(an_order(trades=[]), "versions")) as broker:  # older still
            broker.wait().order("o1")
    with book(old) as broker:  # what does not ask for the book works as before
        broker.wait().require_pass()
    with book(an_order(trades=[], cum_qty=0, leaves_qty=100, avg_px="0.000000", status="New")) as broker:
        assert broker.wait().order("o1").trades == ()  # nothing in it is unknown


def test_unknown_fields_are_ignored(book):
    newer = an_order(repeats=[{"exec_id": "E2", "state": "sent"}], another={"field": 1})
    with book(newer) as broker:
        order = broker.wait().order("o1")
    assert (len(order.trades), len(order.versions), order.cum_qty) == (2, 2, 100)


# ---- a ClOrdID cut in the evidence (F-I41, F-I52) ----

@pytest.mark.parametrize("field", ["broker_state.cl_ord_id", "reports.cl_ord_id", "reports.orig_cl_ord_id",
                                   "requests.cl_ord_id", "requests.orig_cl_ord_id", "some_new.cl_ord_id"])
def test_a_cut_cl_ord_id_closes_the_whole_book(book, field):
    long, other = an_order("o1", CUT), an_order("o2", "Y")
    with pytest.raises(FaultHexError, match=f"longer than 128 bytes.*{field}.*Use ClOrdIDs of at most 128 bytes"):
        with book(long, other, summary=a_summary(long, other, cut=["orders.text", field])) as broker:
            broker.wait().order("o2")


@pytest.mark.parametrize("cl_ord_id", ["P" * 127, "P" * 128, CUT], ids=["127", "128", "whole, but looks cut"])
def test_a_whole_cl_ord_id_is_not_taken_for_a_cut_one(book, cl_ord_id):
    order = an_order("o1", cl_ord_id)
    with book(order, summary=a_summary(order, cut=["broker_state.symbol", "session.sequence.detail"])) as broker:
        assert broker.wait().order("o1").trades[1].cl_ord_id == cl_ord_id


@pytest.mark.parametrize("encoding", [KeyError, None, {}, {"truncated_fields": None}, {"escaped_fields": []}, {"truncated_fields": [1]}])
def test_not_said_to_be_whole_is_not_whole(book, encoding):
    summary = a_summary(an_order())
    if encoding is KeyError:
        del summary["text_encoding"]
    else:
        summary["text_encoding"] = encoding
    with pytest.raises(FaultHexError, match="does not say which ClOrdIDs were cut"):
        with book(an_order(), summary=summary) as broker:
            broker.wait().order("o1")


# ---- a text from the wire, written with \\xHH where it is not plain (F-I54) ----

@pytest.mark.parametrize("written, sent", [
    (r"A\x5C1", r"A\1"), (r"A\x5Cx5C1", r"A\x5C1"), (r"A\x5C\x5C1", r"A\\1"), (r"A\x5Cx5Cx5C1", r"A\x5Cx5C1"),
    (r"\x5C", "\\"), (r"\x5Cx", r"\x"), (r"\x5Cx41", r"\x41"), (r"\x5Cx5c", r"\x5c"), (r"\x5Cu0041", r"\u0041"),
    (r"A\x021", "A\x021"), (r"A\x5Cx021", r"A\x021"), (r"\x7F", "\x7f"),
    (r"\xE9", "\udce9"), (r"\x5CxE9", r"\xE9"), (r"\xE2\x82", "\udce2\udc82"), ("\u00e9", "\u00e9"),
    ("\ufffd\u20ac\U0001F600", "\ufffd\u20ac\U0001F600"), (r"\x5C" * 128, "\\" * 128), ("x5C", "x5C")], ids=ascii)
def test_a_text_from_the_wire(book, written, sent):
    """Every pair looks like another one."""
    refused = {"cl_ord_id": written, "orig_cl_ord_id": written, "cxl_rej_reason": 2}
    with book(an_order("o1", written, symbol=written, cancel_rejects=[refused])) as broker:
        order = broker.wait().order("o1")
        print(order)  # whatever is in it
    assert {order.cl_ord_id, order.symbol, order.versions[1].cl_ord_id, order.trades[0].cl_ord_id,
            order.cancel_rejects[0].cl_ord_id, order.cancel_rejects[0].orig_cl_ord_id} == {sent}


@pytest.mark.parametrize("damaged", [r"A\1", "\\", r"\x", r"\x5", r"\x5c", r"\x41", r"\xC3\xA9", "\\x5C\\", "A\x02", "A\x7f"], ids=ascii)
def test_a_text_faulthex_does_not_write(book, damaged):
    with pytest.raises(FaultHexError, match="cl_ord_id is .* which FaultHex does not write"):
        with book(an_order("o1", damaged)) as broker:
            broker.wait().order("o1")


# ---- when the book is read ----

def test_the_book_is_read_only_when_asked_for(book, monkeypatch):
    monkeypatch.setattr(faulthex, "_read_book", lambda *_: pytest.fail("read"))
    with book(state=None) as broker:
        broker.wait().require_pass()


def test_after_the_block(book, tmp_path):
    with book(an_order()) as broker:
        result = broker.wait()
        result.order("o1")
    assert result.order("o1").cum_qty == 100  # read while the evidence was there
    with book(an_order()) as broker:
        result = broker.wait()
    with pytest.raises(FaultHexError, match="inside the with block"):
        result.order("o1")
    with book(an_order(), dir=tmp_path / "kept") as broker:
        result = broker.wait()
    assert result.order("o1").cum_qty == 100


def test_a_red_assertion_about_the_book_keeps_the_evidence(book):
    with pytest.raises(AssertionError, match="60"):
        with book(an_order()) as broker:
            order = broker.wait().order("o1")
            assert 60 == order.cum_qty
    assert len(book.kept()) == 1


def test_each_run_has_its_own_book(book):
    with book(an_order("o1", "X")) as one:
        with book(an_order("o1", "Y")) as two:
            assert two.wait().order("o1").cl_ord_id == "Y"
        # `one` had read its scenario file before it was written anew
        assert one.wait().order("o1").cl_ord_id == "X"
