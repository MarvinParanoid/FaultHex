// M1.2: which order a cancel or replace request is about, and whether it can
// be acted on (request_routing.hpp). One case per route, and the order in
// which the checks apply.

#include "faulthex/serve/request_routing.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

namespace {

using faulthex::fixtures::BodyField;
using faulthex::fixtures::OrderBody;
using faulthex::model::OrdType;
using faulthex::model::Price;
using faulthex::model::Side;
using faulthex::serve::EarlierRequest;
using faulthex::serve::OrderView;
using faulthex::serve::RefersTo;
using faulthex::serve::RequestFacts;
using faulthex::serve::RequestKind;
using faulthex::serve::Route;
using faulthex::serve::route;

OrderBody body_of(const std::string &cl, const std::string &qty = "100") {
  return OrderBody{.captured = true,
                   .cl_ord_id = cl,
                   .fields = {BodyField{.path = "11", .value = cl}, BodyField{.path = "38", .value = qty}}};
}

OrderView working(const std::string &cl = "A1", const std::string &order_id = "SIM-1") {
  return OrderView{.order_id = order_id,
                   .cl_ord_id = cl,
                   .earlier_cl_ord_ids = {},
                   .refused_cl_ord_ids = {},
                   .request_open = false,
                   .done = false,
                   .side = Side::Buy,
                   .symbol = "SYNX",
                   .ord_type = OrdType::Limit};
}

RequestFacts cancel(const std::string &cl, const std::string &orig) {
  return RequestFacts{.kind = RequestKind::cancel,
                      .cl_ord_id = cl,
                      .orig_cl_ord_id = orig,
                      .order_id = std::nullopt,
                      .side = "1",
                      .symbol = "SYNX",
                      .order_qty = std::nullopt,
                      .price = std::nullopt,
                      .ord_type = std::nullopt,
                      .body = body_of(cl)};
}

RequestFacts replace(const std::string &cl, const std::string &orig, std::optional<std::string> qty,
                     std::optional<std::string> px, std::string ord_type = "2") {
  auto r = cancel(cl, orig);
  r.kind = RequestKind::replace;
  r.order_qty = std::move(qty);
  r.price = std::move(px);
  r.ord_type = std::move(ord_type);
  return r;
}

} // namespace

TEST_CASE("routing: a valid cancel names the order by its current ClOrdID", "[serve][routing][m1.2]") {
  const auto r = route(cancel("B1", "A1"), {working()}, {}, {"A1"});
  CHECK(r.route == Route::valid);
  REQUIRE(r.order);
  CHECK(*r.order == 0);
  CHECK(r.refers_to == RefersTo::current);
  CHECK(r.is_new());
}

TEST_CASE("routing: a valid replace carries its new terms", "[serve][routing][m1.2][f-m32]") {
  const auto r = route(replace("B1", "A1", "80", "101.0000"), {working()}, {}, {"A1"});
  CHECK(r.route == Route::valid);
  REQUIRE(r.qty);
  CHECK(*r.qty == 80);
  REQUIRE(r.price);
  CHECK(r.price->to_string() == "101.00");
  // Zeros beyond the point are the same quantity.
  CHECK(route(replace("B2", "A1", "80.00", "101"), {working()}, {}, {"A1"}).route == Route::valid);
}

TEST_CASE("routing: without both identifiers a request cannot be answered", "[serve][routing][m1.2]") {
  auto no_cl = cancel("B1", "A1");
  no_cl.cl_ord_id.reset();
  CHECK(route(no_cl, {working()}, {}, {"A1"}).route == Route::unanswerable);
  auto empty_orig = cancel("B1", "");
  CHECK(route(empty_orig, {working()}, {}, {"A1"}).route == Route::unanswerable);
  CHECK_FALSE(route(empty_orig, {working()}, {}, {"A1"}).is_new());
}

TEST_CASE("routing: a repeat is a delivery, a reuse is a duplicate ClOrdID", "[serve][routing][m1.2][f-m50]") {
  const std::vector<EarlierRequest> earlier{EarlierRequest{.cl_ord_id = "B1", .body = body_of("B1")}};
  // The order has the request open by now: identity is answered first.
  auto order = working();
  order.request_open = true;
  const auto repeat = route(cancel("B1", "A1"), {order}, earlier, {"A1"});
  CHECK(repeat.route == Route::duplicate_delivery);
  CHECK_FALSE(repeat.is_new());

  auto other = cancel("B1", "A1");
  other.body = body_of("B1", "90");
  const auto reuse = route(other, {order}, earlier, {"A1"});
  CHECK(reuse.route == Route::duplicate_cl_ord_id);
  CHECK(reuse.cxl_rej_reason == 6);
  CHECK(reuse.text == "duplicate_cl_ord_id");

  // The ClOrdID of an order is spent too.
  const auto order_id_reuse = route(cancel("A1", "A1"), {working()}, {}, {"A1"});
  CHECK(order_id_reuse.route == Route::duplicate_cl_ord_id);
}

TEST_CASE("routing: an OrigClOrdID that names no order is unknown_order", "[serve][routing][m1.2]") {
  const auto r = route(cancel("B1", "NOPE"), {working()}, {}, {"A1"});
  CHECK(r.route == Route::unknown_order);
  CHECK(r.cxl_rej_reason == 1);
  CHECK(r.refers_to == RefersTo::unknown);
  CHECK_FALSE(r.order);
}

TEST_CASE("routing: one unresolved request per order", "[serve][routing][m1.2]") {
  auto order = working();
  order.request_open = true;
  const auto r = route(replace("C1", "A1", "80", "100"), {order}, {}, {"A1"});
  CHECK(r.route == Route::already_pending);
  CHECK(r.cxl_rej_reason == 3);
}

TEST_CASE("routing: a done order is too late", "[serve][routing][m1.2]") {
  auto order = working();
  order.done = true;
  const auto r = route(cancel("B1", "A1"), {order}, {}, {"A1"});
  CHECK(r.route == Route::too_late);
  CHECK(r.cxl_rej_reason == 0);
}

TEST_CASE("routing: an earlier or refused ClOrdID is a stale version", "[serve][routing][m1.2]") {
  auto order = working("B1");
  order.earlier_cl_ord_ids = {"A1"};
  order.refused_cl_ord_ids = {"R1"};
  const auto earlier = route(cancel("C1", "A1"), {order}, {}, {"A1"});
  CHECK(earlier.route == Route::stale_version);
  CHECK(earlier.refers_to == RefersTo::earlier);
  CHECK(earlier.cxl_rej_reason == 99);
  CHECK(earlier.text == "stale_orig_cl_ord_id");
  const auto refused = route(cancel("C2", "R1"), {order}, {}, {"A1"});
  CHECK(refused.route == Route::stale_version);
  CHECK(refused.refers_to == RefersTo::refused);
}

TEST_CASE("routing: the request must describe the order it names", "[serve][routing][m1.2]") {
  auto wrong_id = cancel("B1", "A1");
  wrong_id.order_id = "SIM-9";
  CHECK(route(wrong_id, {working()}, {}, {"A1"}).route == Route::order_id_mismatch);
  auto right_id = cancel("B1", "A1");
  right_id.order_id = "SIM-1";
  CHECK(route(right_id, {working()}, {}, {"A1"}).route == Route::valid);
  auto sell = cancel("B1", "A1");
  sell.side = "2";
  CHECK(route(sell, {working()}, {}, {"A1"}).route == Route::side_mismatch);
  auto symbol = cancel("B1", "A1");
  symbol.symbol = "OTHER";
  CHECK(route(symbol, {working()}, {}, {"A1"}).route == Route::symbol_mismatch);
  CHECK(route(replace("B1", "A1", "80", std::nullopt, "1"), {working()}, {}, {"A1"}).route == Route::ord_type_change);
}

TEST_CASE("routing: unusable replace terms", "[serve][routing][m1.2]") {
  for (const char *qty : {"0", "-5", "80.5", "abc", "", "99999999999999"}) {
    INFO(qty);
    CHECK(route(replace("B1", "A1", std::string{qty}, "100"), {working()}, {}, {"A1"}).route == Route::invalid_qty);
  }
  CHECK(route(replace("B1", "A1", std::nullopt, "100"), {working()}, {}, {"A1"}).route == Route::invalid_qty);
  for (const char *px : {"0", "100.001", "abc", "-1"}) {
    INFO(px);
    const auto r = route(replace("B1", "A1", "80", std::string{px}), {working()}, {}, {"A1"});
    CHECK(r.route == Route::invalid_price);
    CHECK(r.text == "unsupported_price");
  }
  const auto missing = route(replace("B1", "A1", "80", std::nullopt), {working()}, {}, {"A1"});
  CHECK(missing.route == Route::missing_price);
  CHECK(missing.text == "missing_limit_price");
  // A market order's replace needs no price.
  auto market = working();
  market.ord_type = OrdType::Market;
  CHECK(route(replace("B1", "A1", "80", std::nullopt, "1"), {market}, {}, {"A1"}).route == Route::valid);
}

TEST_CASE("routing: a request about order B is about B only", "[serve][routing][m1.2][f-m51]") {
  const std::vector<OrderView> orders{working("A1", "SIM-1"), working("B1", "SIM-2")};
  const auto r = route(cancel("X1", "B1"), orders, {}, {"A1", "B1"});
  CHECK(r.route == Route::valid);
  REQUIRE(r.order);
  CHECK(*r.order == 1);
  // Identical orders are told apart by ClOrdID alone.
  auto a_open = orders;
  a_open[0].request_open = true;
  CHECK(route(cancel("X2", "B1"), a_open, {}, {"A1", "B1"}).route == Route::valid);
  CHECK(route(cancel("X3", "A1"), a_open, {}, {"A1", "B1"}).route == Route::already_pending);
}

TEST_CASE("routing: the checks apply in order", "[serve][routing][m1.2]") {
  // Done and pending: pending is reported (it is checked first).
  auto order = working();
  order.done = true;
  order.request_open = true;
  CHECK(route(cancel("B1", "A1"), {order}, {}, {"A1"}).route == Route::already_pending);
  // A done order with a stale reference: too late first.
  auto done = working("B1");
  done.done = true;
  done.earlier_cl_ord_ids = {"A1"};
  CHECK(route(cancel("C1", "A1"), {done}, {}, {"A1"}).route == Route::too_late);
  // Stale before mismatch.
  auto stale = working("B1");
  stale.earlier_cl_ord_ids = {"A1"};
  auto wrong = cancel("C1", "A1");
  wrong.side = "2";
  CHECK(route(wrong, {stale}, {}, {"A1"}).route == Route::stale_version);
}
