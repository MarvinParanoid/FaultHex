// P1.1 -- Filled, the terminal state, and the average price behind it.
//
// C26 is revised here: an execution that closes the order is Filled, and a
// filled order takes no new execution. These tests pin the order in which the
// ledgers ask their questions -- identity before state -- because the easy
// mistake is to refuse everything once the order is closed, which turns a
// harmless replay of the closing fill into an error.

#include "faulthex/model/ledger.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <limits>
#include <string>
#include <vector>

using namespace faulthex::model;

namespace {

NewOrder order_for(const FixtureOrder &fixture) {
  return NewOrder{
      .cl_ord_id = fixture.cl_ord_id,
      .symbol = fixture.symbol,
      .side = fixture.side,
      .order_qty = fixture.order_qty,
      .price = fixture.price,
  };
}

Price px(std::int64_t scaled) { return Price::from_scaled(scaled); }

/// A broker and a healthy client, both past the acknowledgement.
struct Pair {
  explicit Pair(FixtureOrder fixture = {}, ClientMode mode = ClientMode::Healthy)
      : broker(fixture), client(mode) {
    client.record_sent_order(order_for(fixture));
    const auto accepted = broker.accept(order_for(fixture));
    REQUIRE(accepted.has_value());
    ack = *accepted;
    REQUIRE(client.apply(ack) == ApplyOutcome::order_acknowledged);
  }

  /// Records an execution on the broker and hands the report to the client.
  ExecutionReport execute(const std::string &exec_id, Quantity qty, Price price) {
    const auto trade = broker.record_trade(exec_id, qty, price);
    REQUIRE(trade.has_value());
    REQUIRE(client.apply(*trade) == ApplyOutcome::trade_applied);
    return *trade;
  }

  BrokerLedger broker;
  ClientLedger client;
  ExecutionReport ack;
};

/// The order filled in two steps, 60 then 40, both at 10.00.
struct FilledPair : Pair {
  FilledPair() {
    first = execute("TRADE-001", 60, px(1000));
    closing = execute("TRADE-002", 40, px(1000));
    REQUIRE(client.snapshot().order_status == OrdStatus::Filled);
    REQUIRE(broker.snapshot().order_status == OrdStatus::Filled);
  }
  ExecutionReport first;
  ExecutionReport closing;
};

/// The client's snapshot with the delivery counter, which moves on every
/// trade report by design, set back -- so a refusal can be compared whole.
ClientSnapshot position(ClientSnapshot snapshot, const ClientSnapshot &reference) {
  snapshot.received_trade_report_count = reference.received_trade_report_count;
  return snapshot;
}

} // namespace

// ---------------------------------------------------------------------------
// The average price, as a function
// ---------------------------------------------------------------------------

TEST_CASE("the average price is rounded once, half-up, from the exact cost",
          "[model][avgpx][p1.1]") {
  CHECK(average_price(10'000, 1) == px(10'000));
  CHECK(average_price(1'006'000, 100) == px(10'060));
  // Exactly half a cent rounds up; just below half rounds down.
  CHECK(average_price(3, 2) == px(2));
  CHECK(average_price(4'001, 4) == px(1'000));  // 1000.25 -> 1000
  CHECK(average_price(4'002, 4) == px(1'001));  // 1000.50 -> 1001
  CHECK(average_price(4'003, 4) == px(1'001));  // 1000.75 -> 1001
  CHECK(average_price(0, 5) == px(0));

  // No quantity, or a negative cost, has no average.
  CHECK_FALSE(average_price(100, 0).has_value());
  CHECK_FALSE(average_price(100, -1).has_value());
  CHECK_FALSE(average_price(-1, 1).has_value());

  // The extremes of the range do not overflow on the way to the answer.
  constexpr auto max = std::numeric_limits<Notional>::max();
  CHECK(average_price(max, 1) == px(max));
  CHECK(average_price(max, 2) == px(max / 2 + 1)); // max is odd: x.5 rounds up
  CHECK(average_price(max, max) == px(1));
  CHECK(average_price(max - 1, max) == px(1)); // just under 1, rounds up
  CHECK(average_price(1, max) == px(0));
}

TEST_CASE("a notional that does not fit is refused, not wrapped", "[model][avgpx][p1.1]") {
  constexpr auto max = std::numeric_limits<Notional>::max();
  CHECK(notional(100, px(10'000)) == 1'000'000);
  CHECK(notional(0, px(max)) == 0);
  CHECK(notional(1, px(max)) == max);
  CHECK_FALSE(notional(2, px(max / 2 + 1)).has_value());
  CHECK_FALSE(notional(max, px(2)).has_value());
  CHECK_FALSE(notional(-1, px(1)).has_value());
}

// ---------------------------------------------------------------------------
// The four required AvgPx cases, through both ledgers
// ---------------------------------------------------------------------------

TEST_CASE("A: one execution of the whole order", "[model][avgpx][p1.1]") {
  Pair fx{FixtureOrder{.price = px(10'000)}};
  const auto trade = fx.execute("TRADE-001", 100, px(10'000));
  CHECK(trade.cum_qty == 100);
  CHECK(trade.leaves_qty == 0);
  CHECK(trade.last_px == px(10'000));
  CHECK(trade.avg_px.to_string() == "100.00");
  CHECK(trade.ord_status == OrdStatus::Filled);
  CHECK(fx.broker.snapshot().executed_cost == 1'000'000);
  CHECK(fx.client.snapshot().executed_cost == 1'000'000);
}

TEST_CASE("B: 40 @ 100.00 then 60 @ 101.00 averages 100.60", "[model][avgpx][p1.1]") {
  Pair fx{FixtureOrder{.price = px(10'100)}};
  const auto first = fx.execute("TRADE-001", 40, px(10'000));
  CHECK(first.avg_px.to_string() == "100.00");
  CHECK(first.ord_status == OrdStatus::PartiallyFilled);
  const auto second = fx.execute("TRADE-002", 60, px(10'100));
  CHECK(second.cum_qty == 100);
  CHECK(second.leaves_qty == 0);
  CHECK(second.last_px->to_string() == "101.00");
  CHECK(second.avg_px.to_string() == "100.60");
  CHECK(second.ord_status == OrdStatus::Filled);
  // AvgPx is not LastPx.
  CHECK(second.avg_px != *second.last_px);
  CHECK(fx.broker.snapshot().executed_cost == fx.client.snapshot().executed_cost);
}

TEST_CASE("C: a fractional average is rounded at the model's precision",
          "[model][avgpx][p1.1]") {
  // 1 @ 10.00 + 2 @ 10.01 = 30.02 over 3 = 10.00666...  -> 10.01
  Pair fx{FixtureOrder{.order_qty = 3, .price = px(1'001)}};
  const auto first = fx.execute("TRADE-001", 1, px(1'000));
  CHECK(first.avg_px.to_string() == "10.00");
  const auto second = fx.execute("TRADE-002", 2, px(1'001));
  CHECK(second.avg_px.to_string() == "10.01");
  CHECK(second.ord_status == OrdStatus::Filled);
  CHECK(fx.broker.snapshot().executed_cost == 3'002);

  // And one that rounds down: 2 @ 10.00 + 1 @ 10.01 = 30.01 / 3 = 10.0033 -> 10.00
  Pair down{FixtureOrder{.order_qty = 3, .price = px(1'001)}};
  REQUIRE(down.execute("TRADE-001", 2, px(1'000)).avg_px.to_string() == "10.00");
  CHECK(down.execute("TRADE-002", 1, px(1'001)).avg_px.to_string() == "10.00");
}

TEST_CASE("D: rounding the running average would give the wrong total", "[model][avgpx][p1.1]") {
  // 1 @ 10.00, 1 @ 10.01, 2 @ 10.00.
  // Exact:   (10.00 + 10.01 + 20.00) / 4 = 10.0025 -> 10.00
  // Drifted: after two fills 10.005 rounds to 10.01, and (10.01*2 + 10.00*2)/4
  //          = 10.005 -> 10.01. One cent wrong, from rounding twice.
  Pair fx{FixtureOrder{.order_qty = 4, .price = px(1'001)}};
  CHECK(fx.execute("TRADE-001", 1, px(1'000)).avg_px.to_string() == "10.00");
  const auto second = fx.execute("TRADE-002", 1, px(1'001));
  CHECK(second.avg_px.to_string() == "10.01"); // the displayed intermediate
  const auto third = fx.execute("TRADE-003", 2, px(1'000));
  CHECK(third.avg_px.to_string() == "10.00");
  CHECK(third.ord_status == OrdStatus::Filled);
  CHECK(fx.broker.snapshot().executed_cost == 4'001);
  CHECK(fx.client.snapshot().executed_cost == 4'001);
}

// ---------------------------------------------------------------------------
// Overflow on the cost path leaves everything where it was
// ---------------------------------------------------------------------------

TEST_CASE("a cost that would overflow is refused before anything moves",
          "[model][avgpx][p1.1]") {
  constexpr auto max = std::numeric_limits<Notional>::max();

  SECTION("the product of one execution") {
    Pair fx{FixtureOrder{.order_qty = 4, .price = px(1)}};
    const auto broker_before = fx.broker.snapshot();
    const auto refused = fx.broker.record_trade("TRADE-001", 2, px(max / 2 + 1));
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().kind == LedgerErrorKind::quantity_out_of_bounds);
    CHECK(fx.broker.snapshot() == broker_before);

    const auto client_before = fx.client.snapshot();
    auto report = fx.ack;
    report.exec_id = "TRADE-001";
    report.exec_type = ExecType::Trade;
    report.ord_status = OrdStatus::PartiallyFilled;
    report.last_qty = 2;
    report.last_px = px(max / 2 + 1);
    report.cum_qty = 2;
    report.leaves_qty = 2;
    const auto outcome = fx.client.apply(report);
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().kind == LedgerErrorKind::quantity_out_of_bounds);
    CHECK(position(fx.client.snapshot(), client_before) == client_before);
    // The refused identity was not spent: a corrected report applies.
    report.last_px = px(1);
    CHECK(fx.client.apply(report) == ApplyOutcome::trade_applied);
  }

  SECTION("the running total of several") {
    Pair fx{FixtureOrder{.order_qty = 4, .price = px(1)}};
    fx.execute("TRADE-001", 2, px(max / 3));
    const auto broker_before = fx.broker.snapshot();
    const auto client_before = fx.client.snapshot();
    const auto refused = fx.broker.record_trade("TRADE-002", 2, px(max / 3));
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().kind == LedgerErrorKind::quantity_out_of_bounds);
    CHECK(fx.broker.snapshot() == broker_before);

    auto report = fx.broker.reissue("TRADE-001").value();
    report.exec_id = "TRADE-002";
    report.cum_qty = 4;
    report.leaves_qty = 0;
    report.ord_status = OrdStatus::Filled;
    const auto outcome = fx.client.apply(report);
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().kind == LedgerErrorKind::quantity_out_of_bounds);
    CHECK(position(fx.client.snapshot(), client_before) == client_before);
  }
}

// ---------------------------------------------------------------------------
// Filled is terminal, and identity is still asked first
// ---------------------------------------------------------------------------

TEST_CASE("after Filled the client still answers identity before state",
          "[model][client][terminal][p1.1]") {
  FilledPair fx;
  const auto filled = fx.client.snapshot();
  CHECK(filled.executed_qty == 100);
  CHECK(filled.leaves_qty == 0);
  CHECK(filled.last_reported_cum_qty == 100);

  SECTION("a repeat of the closing fill is a duplicate") {
    CHECK(fx.client.apply(fx.closing) == ApplyOutcome::duplicate_ignored);
    CHECK(position(fx.client.snapshot(), filled) == filled);
  }

  SECTION("a session replay of an earlier fill is a duplicate") {
    auto replay = fx.first;
    replay.poss_dup = true;
    CHECK(fx.client.apply(replay) == ApplyOutcome::duplicate_ignored);
    CHECK(position(fx.client.snapshot(), filled) == filled);
  }

  SECTION("a repeat of the acknowledgement is a duplicate and rolls nothing back") {
    CHECK(fx.client.apply(fx.ack) == ApplyOutcome::duplicate_ignored);
    CHECK(fx.client.snapshot() == filled);
  }

  SECTION("a changed story under a spent ExecID is a conflict, not order_closed") {
    auto conflicting = fx.closing;
    conflicting.last_px = px(1'001);
    const auto outcome = fx.client.apply(conflicting);
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().kind == LedgerErrorKind::conflicting_execution);
    CHECK(position(fx.client.snapshot(), filled) == filled);
  }

  SECTION("a new execution is order_closed, and is not remembered") {
    // T4's companion: refused twice the same way, and leaving no identity
    // behind it, so it is not a duplicate the second time.
    auto fresh = fx.closing;
    fresh.exec_id = "TRADE-003";
    fresh.last_qty = 1;
    fresh.cum_qty = 101;
    const auto first = fx.client.apply(fresh);
    const auto second = fx.client.apply(fresh);
    REQUIRE_FALSE(first.has_value());
    REQUIRE_FALSE(second.has_value());
    CHECK(first.error().kind == LedgerErrorKind::order_closed);
    CHECK(second.error().kind == LedgerErrorKind::order_closed);
    const auto after = fx.client.snapshot();
    CHECK(after.received_trade_report_count == filled.received_trade_report_count + 2);
    CHECK(position(after, filled) == filled);
    CHECK(after.unique_exec_ids == std::vector<std::string>{"TRADE-001", "TRADE-002"});
  }
}

TEST_CASE("a first acknowledgement that arrives after Filled does not reopen the order",
          "[model][client][terminal][p1.1]") {
  BrokerLedger broker;
  ClientLedger client;
  const FixtureOrder fixture;
  client.record_sent_order(order_for(fixture));
  const auto ack = broker.accept(order_for(fixture));
  REQUIRE(ack.has_value());
  const auto trade = broker.record_trade("TRADE-001", 100, fixture.price);
  REQUIRE(trade.has_value());

  REQUIRE(client.apply(*trade) == ApplyOutcome::trade_applied);
  REQUIRE(client.snapshot().order_status == OrdStatus::Filled);

  REQUIRE(client.apply(*ack) == ApplyOutcome::order_acknowledged);
  const auto state = client.snapshot();
  CHECK(state.order_status == OrdStatus::Filled);
  CHECK(state.executed_qty == 100);
  CHECK(state.leaves_qty == 0);
  CHECK(state.last_reported_cum_qty == 100);
  CHECK(state.order_id == "BROKER-001");
  CHECK(client.apply(*ack) == ApplyOutcome::duplicate_ignored);
  CHECK(client.snapshot() == state);
}

TEST_CASE("after Filled the broker refuses new executions and repeats old ones",
          "[model][broker][terminal][p1.1]") {
  FilledPair fx;
  const auto filled = fx.broker.snapshot();
  CHECK(filled.executed_qty == 100);
  CHECK(filled.leaves_qty == 0);
  CHECK(filled.applied_execution_count == 2);

  const auto fresh = fx.broker.record_trade("TRADE-003", 1, px(1000));
  REQUIRE_FALSE(fresh.has_value());
  CHECK(fresh.error().kind == LedgerErrorKind::order_closed);
  // A spent identity is still a conflict, closed order or not.
  CHECK(fx.broker.record_trade("TRADE-002", 1, px(1000)).error().kind
        == LedgerErrorKind::conflicting_execution);
  CHECK(fx.broker.snapshot() == filled);

  // Every report it issued is still the report it issued, and repeating them
  // does not move the books.
  CHECK(fx.broker.reissue("ACK-001") == fx.ack);
  CHECK(fx.broker.reissue("TRADE-001") == fx.first);
  const auto closing_again = fx.broker.reissue("TRADE-002");
  REQUIRE(closing_again.has_value());
  CHECK(*closing_again == fx.closing);
  CHECK(closing_again->ord_status == OrdStatus::Filled);
  CHECK(closing_again->leaves_qty == 0);
  CHECK(fx.broker.snapshot() == filled);

  // And the client takes the reissue for what it is.
  CHECK(fx.client.apply(*closing_again) == ApplyOutcome::duplicate_ignored);
}

TEST_CASE("an over-fill on an open order is out of bounds, not order_closed",
          "[model][terminal][p1.1]") {
  Pair fx;
  fx.execute("TRADE-001", 60, px(1000));
  CHECK(fx.broker.record_trade("TRADE-002", 41, px(1000)).error().kind
        == LedgerErrorKind::quantity_out_of_bounds);

  auto over = fx.broker.reissue("TRADE-001").value();
  over.exec_id = "TRADE-002";
  over.last_qty = 41;
  const auto outcome = fx.client.apply(over);
  REQUIRE_FALSE(outcome.has_value());
  CHECK(outcome.error().kind == LedgerErrorKind::quantity_out_of_bounds);
}

TEST_CASE("the client's status is its own, not the counterparty's claim",
          "[model][client][p1.1]") {
  // A report that closes the order but calls itself PartiallyFilled: the
  // client's position is Filled, because its own total says so -- the same
  // reason it counts LastQty rather than adopting CumQty.
  Pair fx;
  auto closing = fx.broker.record_trade("TRADE-001", 100, px(1000)).value();
  closing.ord_status = OrdStatus::PartiallyFilled;
  REQUIRE(fx.client.apply(closing) == ApplyOutcome::trade_applied);
  CHECK(fx.client.snapshot().order_status == OrdStatus::Filled);
}

TEST_CASE("a trade without LastPx is refused, and leaves nothing behind",
          "[model][client][p1.1]") {
  Pair fx;
  auto trade = fx.broker.record_trade("TRADE-001", 40, px(1000)).value();
  const auto before = fx.client.snapshot();
  trade.last_px.reset();
  const auto outcome = fx.client.apply(trade);
  REQUIRE_FALSE(outcome.has_value());
  CHECK(outcome.error().kind == LedgerErrorKind::unsupported_report);
  CHECK(position(fx.client.snapshot(), before) == before);
}
