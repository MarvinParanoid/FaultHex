// M1.1 -- the scenario profile's book in BrokerLedger, and AvgPx at six
// decimals (F-M10). The expected averages come from an independent oracle
// with exact rational arithmetic (tests/tools/avg6_oracle.py), not from the
// algorithm under test.

#include "faulthex/model/ledger.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <limits>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using faulthex::model::average_price_6;
using faulthex::model::BookSnapshot;
using faulthex::model::BrokerLedger;
using faulthex::model::ExecType;
using faulthex::model::LedgerErrorKind;
using faulthex::model::NewOrder;
using faulthex::model::Notional;
using faulthex::model::notional;
using faulthex::model::OrdStatus;
using faulthex::model::OrdType;
using faulthex::model::Price;
using faulthex::model::PriceE6;
using faulthex::model::Quantity;
using faulthex::model::Side;

namespace {

Price px(std::string_view text) {
  const auto parsed = Price::parse(text);
  REQUIRE(parsed.has_value());
  return *parsed;
}

NewOrder order(std::string cl_ord_id, Side side, Quantity qty) {
  return NewOrder{.cl_ord_id = std::move(cl_ord_id),
                  .symbol = "SYNTH",
                  .side = side,
                  .order_qty = qty,
                  .price = px("101.00"),
                  .ord_type = OrdType::Limit,
                  .time_in_force = std::nullopt,
                  .exec_inst = std::nullopt};
}

struct Fill {
  Quantity qty;
  std::string px;
};

/// The six-decimal average of `fills`, through the model's own arithmetic,
/// or "overflow" when any step leaves the range.
std::string model_average(const std::vector<Fill> &fills) {
  Notional cost = 0;
  Quantity qty = 0;
  for (const auto &fill : fills) {
    const auto parsed = Price::parse(fill.px);
    if (!parsed) {
      return "unparsable";
    }
    const auto step = notional(fill.qty, *parsed);
    if (!step || cost > std::numeric_limits<Notional>::max() - *step
        || qty > std::numeric_limits<Quantity>::max() - fill.qty) {
      return "overflow";
    }
    cost += *step;
    qty += fill.qty;
  }
  const auto average = average_price_6(cost, qty);
  return average ? average->to_string() : std::string{"overflow"};
}

} // namespace

TEST_CASE("AvgPx at six decimals agrees with the exact oracle on every vector", "[m1.1][avg6]") {
  const std::filesystem::path file = std::filesystem::path{FAULTHEX_SOURCE_DIR} / "tests" / "data" / "avg6_vectors.txt";
  std::ifstream in(file);
  REQUIRE(in.good());
  std::string line;
  std::size_t vectors = 0;
  while (std::getline(in, line)) {
    if (line.empty()) {
      continue;
    }
    const auto arrow = line.find(" => ");
    REQUIRE(arrow != std::string::npos);
    const std::string expected = line.substr(arrow + 4);
    std::istringstream fills_text(line.substr(0, arrow));
    std::vector<Fill> fills;
    std::string item;
    while (fills_text >> item) {
      const auto at = item.find('@');
      REQUIRE(at != std::string::npos);
      fills.push_back(Fill{.qty = std::stoll(item.substr(0, at)), .px = item.substr(at + 1)});
    }
    INFO(line);
    CHECK(model_average(fills) == expected);
    ++vectors;
  }
  CHECK(vectors >= 20);
}

TEST_CASE("average_price_6 refuses what it is not defined for", "[m1.1][avg6]") {
  CHECK_FALSE(average_price_6(100, 0).has_value());
  CHECK_FALSE(average_price_6(100, -1).has_value());
  CHECK_FALSE(average_price_6(-1, 1).has_value());
  CHECK_FALSE(average_price_6(1, 1'000'000'000'001).has_value()); // above 10^12
  CHECK(average_price_6(1, 1'000'000'000'000).has_value());
  CHECK(average_price_6(0, 5)->to_string() == "0.000000");
  CHECK(PriceE6{}.to_string() == "0.000000");
}

TEST_CASE("S03 in the book: New, 40 @ 100.00, 60 @ 101.00", "[m1.1][book]") {
  BrokerLedger ledger{BrokerLedger::Book{}};
  REQUIRE(ledger.open(order("C1", Side::Buy, 100), "O1").has_value());
  const auto ack = ledger.acknowledge("O1", "E1");
  REQUIRE(ack.has_value());
  CHECK(ack->exec_type == ExecType::New);
  CHECK(ack->ord_status == OrdStatus::New);
  CHECK(ack->leaves_qty == 100);
  CHECK(ack->avg_px6->to_string() == "0.000000");

  const auto first = ledger.execute("O1", "E2", 40, px("100.00"));
  REQUIRE(first.has_value());
  CHECK(first->ord_status == OrdStatus::PartiallyFilled);
  CHECK(first->cum_qty == 40);
  CHECK(first->leaves_qty == 60);
  CHECK(first->avg_px6->to_string() == "100.000000");

  const auto second = ledger.execute("O1", "E3", 60, px("101.00"));
  REQUIRE(second.has_value());
  CHECK(second->ord_status == OrdStatus::Filled);
  CHECK(second->cum_qty == 100);
  CHECK(second->leaves_qty == 0);
  CHECK(second->avg_px6->to_string() == "100.600000");
  CHECK(second->last_qty == 60);
  CHECK(second->price == px("101.00")); // the order's limit, echoed

  const auto book = ledger.book();
  REQUIRE(book.orders.size() == 1);
  CHECK(book.orders[0].executions == 2);
  CHECK(book.orders[0].exec_ids == std::vector<std::string>{"E1", "E2", "E3"});
}

TEST_CASE("orders in the book keep independent states, Buy and Sell", "[m1.1][book]") {
  BrokerLedger ledger{BrokerLedger::Book{}};
  REQUIRE(ledger.open(order("B", Side::Buy, 100), "O1").has_value());
  REQUIRE(ledger.open(order("S", Side::Sell, 50), "O2").has_value());
  REQUIRE(ledger.acknowledge("O2", "E1").has_value());
  const auto sell = ledger.execute("O2", "E2", 50, px("99.00"));
  REQUIRE(sell.has_value());
  CHECK(sell->side == Side::Sell);
  CHECK(sell->ord_status == OrdStatus::Filled);
  const auto book = ledger.book();
  CHECK(book.orders[0].status == OrdStatus::PendingNew);
  CHECK(book.orders[0].cum_qty == 0);
  CHECK(book.orders[1].status == OrdStatus::Filled);
}

TEST_CASE("a rejected order reports zero CumQty, LeavesQty and AvgPx", "[m1.1][book]") {
  BrokerLedger ledger{BrokerLedger::Book{}};
  REQUIRE(ledger.open(order("C1", Side::Sell, 100), "O1").has_value());
  const auto rejected = ledger.reject("O1", "E1", 3, "order_exceeds_limit");
  REQUIRE(rejected.has_value());
  CHECK(rejected->exec_type == ExecType::Rejected);
  CHECK(rejected->ord_status == OrdStatus::Rejected);
  CHECK(rejected->cum_qty == 0);
  CHECK(rejected->leaves_qty == 0);
  CHECK(rejected->avg_px6->to_string() == "0.000000");
  CHECK(rejected->ord_rej_reason == 3);
  CHECK(rejected->order_qty == 100);
  CHECK(rejected->side == Side::Sell);
  CHECK(ledger.execute("O1", "E2", 1, px("1.00")).error().kind == LedgerErrorKind::order_closed);
}

TEST_CASE("a venue cancel after a partial keeps CumQty and AvgPx, LeavesQty 0", "[m1.1][book]") {
  BrokerLedger ledger{BrokerLedger::Book{}};
  REQUIRE(ledger.open(order("C1", Side::Buy, 100), "O1").has_value());
  REQUIRE(ledger.acknowledge("O1", "E1").has_value());
  REQUIRE(ledger.execute("O1", "E2", 40, px("10.00")).has_value());
  const auto canceled = ledger.cancel("O1", "E3", "venue cancel");
  REQUIRE(canceled.has_value());
  CHECK(canceled->exec_type == ExecType::Canceled);
  CHECK(canceled->ord_status == OrdStatus::Canceled);
  CHECK(canceled->cum_qty == 40);
  CHECK(canceled->leaves_qty == 0);
  CHECK(canceled->avg_px6->to_string() == "10.000000");
  CHECK_FALSE(canceled->last_qty.has_value());
  CHECK(ledger.book().orders[0].executions == 1);
  CHECK(ledger.execute("O1", "E4", 1, px("10.00")).error().kind == LedgerErrorKind::order_closed);
  CHECK(ledger.expire("O1", "E5").error().kind == LedgerErrorKind::order_closed);
}

TEST_CASE("expire closes a working order", "[m1.1][book]") {
  BrokerLedger ledger{BrokerLedger::Book{}};
  REQUIRE(ledger.open(order("C1", Side::Buy, 10), "O1").has_value());
  REQUIRE(ledger.acknowledge("O1", "E1").has_value());
  const auto expired = ledger.expire("O1", "E2");
  REQUIRE(expired.has_value());
  CHECK(expired->ord_status == OrdStatus::Expired);
  CHECK(expired->leaves_qty == 0);
}

TEST_CASE("a refused action leaves the whole book exactly as it was", "[m1.1][book]") {
  BrokerLedger ledger{BrokerLedger::Book{}};
  REQUIRE(ledger.open(order("C1", Side::Buy, 100), "O1").has_value());
  CHECK(ledger.execute("O1", "E0", 1, px("1.00")).error().kind == LedgerErrorKind::invalid_transition);
  REQUIRE(ledger.acknowledge("O1", "E1").has_value());
  REQUIRE(ledger.execute("O1", "E2", 60, px("100.00")).has_value());
  const BookSnapshot before = ledger.book();

  CHECK(ledger.execute("O1", "E3", 41, px("100.00")).error().kind == LedgerErrorKind::quantity_out_of_bounds);
  CHECK(ledger.execute("O1", "E2", 1, px("100.00")).error().kind == LedgerErrorKind::conflicting_execution);
  CHECK(ledger.execute("O1", "E1", 1, px("100.00")).error().kind == LedgerErrorKind::conflicting_execution);
  CHECK(ledger.execute("O1", "E4", 0, px("100.00")).error().kind == LedgerErrorKind::quantity_out_of_bounds);
  CHECK(ledger.acknowledge("O1", "E5").error().kind == LedgerErrorKind::invalid_transition);
  CHECK(ledger.reject("O1", "E6", 99, "").error().kind == LedgerErrorKind::invalid_transition);
  CHECK(ledger.execute("O9", "E7", 1, px("1.00")).error().kind == LedgerErrorKind::unknown_order);
  // A cost that cannot be represented is refused before anything moves.
  CHECK(ledger.execute("O1", "E8", 40, px("999999999999999.99")).error().kind
        == LedgerErrorKind::quantity_out_of_bounds);
  CHECK(ledger.book() == before);
}

TEST_CASE("the book refuses duplicate identities and out-of-range orders", "[m1.1][book]") {
  BrokerLedger ledger{BrokerLedger::Book{}};
  REQUIRE(ledger.open(order("C1", Side::Buy, 100), "O1").has_value());
  CHECK(ledger.open(order("C1", Side::Buy, 100), "O2").error().kind == LedgerErrorKind::duplicate_order);
  CHECK(ledger.open(order("C2", Side::Buy, 100), "O1").error().kind == LedgerErrorKind::duplicate_order);
  CHECK(ledger.open(order("C3", Side::Buy, 0), "O3").error().kind == LedgerErrorKind::quantity_out_of_bounds);
  CHECK(ledger.open(order("C4", Side::Buy, 1'000'000'000'001), "O4").error().kind
        == LedgerErrorKind::quantity_out_of_bounds);
  CHECK(ledger.book().orders.size() == 1);
}

TEST_CASE("the single-order and book interfaces do not mix", "[m1.1][book]") {
  BrokerLedger book{BrokerLedger::Book{}};
  CHECK(book.accept(order("C1", Side::Buy, 1)).error().kind == LedgerErrorKind::unsupported_order);
  CHECK(book.record_trade("E1", 1, px("1.00")).error().kind == LedgerErrorKind::unsupported_order);
  BrokerLedger legacy;
  CHECK(legacy.open(order("C1", Side::Buy, 1), "O1").error().kind == LedgerErrorKind::unsupported_order);
  CHECK(legacy.book().orders.empty());
}
