// P1.1 -- the new-then-fill profile: which orders it takes, and what the
// shared BrokerLedger does with them once it has.

#include "faulthex/serve/profile.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <optional>
#include <string>

using namespace faulthex::model;
using namespace faulthex::serve;

namespace {

Profile profile() {
  return Profile{
      .name = std::string{kNewThenFill},
      .accept = AcceptRules{.sides = {Side::Buy},
                            .ord_types = {OrdType::Market, OrdType::Limit},
                            .max_qty = 1000},
      .fill_price = Price::from_scaled(10'000),
  };
}

NewOrder market(Quantity qty = 100) {
  return NewOrder{.cl_ord_id = "SYN-ORD-0001",
                  .symbol = "SYNX",
                  .side = Side::Buy,
                  .order_qty = qty,
                  .price = std::nullopt,
                  .ord_type = OrdType::Market,
                  .time_in_force = "4",
                  .exec_inst = "G"};
}

NewOrder limit(std::int64_t scaled) {
  auto order = market();
  order.ord_type = OrdType::Limit;
  order.price = Price::from_scaled(scaled);
  order.time_in_force = std::nullopt;
  order.exec_inst = std::nullopt;
  return order;
}

std::string code_of(const NewOrder &order, const Profile &p = profile()) {
  const auto violation = check(p, order);
  return violation ? violation->code : std::string{"accepted"};
}

} // namespace

TEST_CASE("the profile accepts the orders it is meant to", "[serve][profile][p1.1]") {
  CHECK(code_of(market()) == "accepted");
  CHECK(code_of(market(1)) == "accepted");
  CHECK(code_of(market(1000)) == "accepted"); // exactly max_qty
  CHECK(code_of(limit(10'001)) == "accepted"); // the fill improves on the limit
  CHECK(code_of(limit(10'000)) == "accepted"); // the fill is exactly the limit
  auto priced_market = market();
  priced_market.price = Price::from_scaled(1);
  CHECK(code_of(priced_market) == "accepted"); // recorded, not used

  for (const char *tif : {"0", "1", "3", "4"}) {
    auto order = market();
    order.time_in_force = tif;
    CHECK(code_of(order) == "accepted");
  }
  auto no_tif = market();
  no_tif.time_in_force.reset();
  no_tif.exec_inst.reset();
  CHECK(code_of(no_tif) == "accepted");
}

TEST_CASE("the profile refuses, with a reason, what it does not take",
          "[serve][profile][p1.1]") {
  auto empty_id = market();
  empty_id.cl_ord_id.clear();
  CHECK(code_of(empty_id) == "empty_cl_ord_id");

  auto empty_symbol = market();
  empty_symbol.symbol.clear();
  CHECK(code_of(empty_symbol) == "empty_symbol");

  CHECK(code_of(market(0)) == "quantity_not_positive");
  CHECK(code_of(market(-5)) == "quantity_not_positive"); // only reachable from the model
  CHECK(code_of(market(1001)) == "quantity_above_max");

  CHECK(code_of(limit(9'999)) == "limit_not_marketable");
  auto no_price = limit(10'000);
  no_price.price.reset();
  CHECK(code_of(no_price) == "missing_limit_price");

  for (const char *tif : {"2", "5", "6", "7", "X"}) {
    auto order = market();
    order.time_in_force = tif;
    CAPTURE(tif);
    CHECK(code_of(order) == "unsupported_time_in_force");
  }

  auto limit_only = profile();
  limit_only.accept.ord_types = {OrdType::Limit};
  CHECK(code_of(market(), limit_only) == "unsupported_ord_type");
  auto market_only = profile();
  market_only.accept.ord_types = {OrdType::Market};
  CHECK(code_of(limit(10'000), market_only) == "unsupported_ord_type");

  auto no_sides = profile();
  no_sides.accept.sides.clear();
  CHECK(code_of(market(), no_sides) == "unsupported_side");
}

TEST_CASE("absent and zero are different prices", "[serve][profile][p1.1]") {
  // A limit of 0.00 is a price, and one the fill does not satisfy; no price
  // at all is a different refusal.
  CHECK(code_of(limit(0)) == "limit_not_marketable");
  auto absent = limit(0);
  absent.price.reset();
  CHECK(code_of(absent) == "missing_limit_price");
}

TEST_CASE("the shared broker ledger takes the profile's orders and fills them",
          "[serve][profile][p1.1]") {
  const auto p = profile();
  BrokerLedger ledger{OrderIdentity{.order_id = "SIM-ORD-1", .ack_exec_id = "SIM-EXEC-1"},
                      admission(p)};
  const auto order = market();

  const auto ack = ledger.accept(order);
  REQUIRE(ack.has_value());
  CHECK(ack->order_id == "SIM-ORD-1");
  CHECK(ack->exec_id == "SIM-EXEC-1");
  CHECK(ack->cl_ord_id == "SYN-ORD-0001");
  CHECK(ack->symbol == "SYNX");
  CHECK(ack->order_qty == 100);
  CHECK(ack->cum_qty == 0);
  CHECK(ack->leaves_qty == 100);
  CHECK(ack->avg_px.to_string() == "0.00");
  CHECK(ack->ord_status == OrdStatus::New);

  const auto fill = planned_fill(p, order);
  CHECK(fill.qty == 100);
  CHECK(fill.price == p.fill_price);
  const auto trade = ledger.record_trade("SIM-EXEC-2", fill.qty, fill.price);
  REQUIRE(trade.has_value());
  CHECK(trade->order_id == ack->order_id);
  CHECK(trade->exec_id != ack->exec_id);
  CHECK(trade->ord_status == OrdStatus::Filled);
  CHECK(trade->last_qty == 100);
  CHECK(trade->last_px->to_string() == "100.00");
  CHECK(trade->cum_qty == 100);
  CHECK(trade->leaves_qty == 0);
  CHECK(trade->avg_px.to_string() == "100.00");

  // One order per run, and one execution: the ledger refuses both a second
  // order and a second fill, whatever the profile would have said.
  auto second = market();
  second.cl_ord_id = "SYN-ORD-0002";
  CHECK(ledger.accept(second).error().kind == LedgerErrorKind::duplicate_order);
  CHECK(ledger.record_trade("SIM-EXEC-3", 1, fill.price).error().kind
        == LedgerErrorKind::order_closed);
}

TEST_CASE("an order the profile refuses leaves the ledger untouched", "[serve][profile][p1.1]") {
  BrokerLedger ledger{OrderIdentity{.order_id = "SIM-ORD-1", .ack_exec_id = "SIM-EXEC-1"},
                      admission(profile())};
  const auto before = ledger.snapshot();
  const auto refused = ledger.accept(limit(9'999));
  REQUIRE_FALSE(refused.has_value());
  CHECK(refused.error().kind == LedgerErrorKind::unsupported_order);
  CHECK(refused.error().detail.starts_with("limit_not_marketable"));
  CHECK(ledger.snapshot() == before);
  // And a compatible order is still accepted afterwards: the refusal spent
  // nothing.
  CHECK(ledger.accept(market()).has_value());
}

TEST_CASE("the ledger's own floor holds whatever the admission rule says",
          "[serve][profile][p1.1]") {
  BrokerLedger permissive{OrderIdentity{.order_id = "O", .ack_exec_id = "A"},
                          [](const NewOrder &) -> std::expected<void, LedgerError> { return {}; }};
  CHECK(permissive.accept(market(0)).error().kind == LedgerErrorKind::quantity_out_of_bounds);
  auto empty = market();
  empty.symbol.clear();
  CHECK(permissive.accept(empty).error().kind == LedgerErrorKind::unsupported_order);
  CHECK_FALSE(permissive.snapshot().order_accepted);

  BrokerLedger no_rule{OrderIdentity{.order_id = "O", .ack_exec_id = "A"}, nullptr};
  CHECK(no_rule.accept(market()).error().kind == LedgerErrorKind::unsupported_order);
}

TEST_CASE("a repeated delivery is not a second order", "[serve][profile][p1.1]") {
  const auto accepted = market();
  CHECK(classify_later(accepted, accepted) == LaterOrder::repeated_delivery);

  auto other_id = accepted;
  other_id.cl_ord_id = "SYN-ORD-0002";
  CHECK(classify_later(accepted, other_id) == LaterOrder::second_order);

  // The same ClOrdID saying something different is not a repeat either.
  auto changed = accepted;
  changed.order_qty = 50;
  CHECK(classify_later(accepted, changed) == LaterOrder::second_order);
}
