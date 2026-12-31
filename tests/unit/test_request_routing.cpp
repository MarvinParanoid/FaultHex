// M1.2: which order a cancel or replace request is about, and whether it can
// be acted on (request_routing.hpp). One case per route, and the order in
// which the checks apply.

#include "faulthex/serve/request_routing.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {

using faulthex::fixtures::BodyField;
using faulthex::fixtures::OrderBody;
using faulthex::model::OrdType;
using faulthex::model::Price;
using faulthex::model::Side;
using faulthex::serve::EarlierRequest;
using faulthex::serve::locate;
using faulthex::serve::OrderView;
using faulthex::serve::RefersTo;
using faulthex::serve::RequestFacts;
using faulthex::serve::RequestKind;
using faulthex::serve::Route;
using faulthex::serve::Routing;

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

/// An order with a request open under `open`.
OrderView pending(const std::string &cl, const std::string &open, const std::string &order_id = "SIM-1") {
  auto o = working(cl, order_id);
  o.request_open = true;
  o.open_cl_ord_id = open;
  return o;
}

/// Checks that `orig` names the order `order_id` (none: no order), and how, in
/// every sequence of `orders`.
void check_named(std::vector<OrderView> orders, std::string_view orig, std::optional<std::string> order_id,
                 RefersTo refers_to) {
  INFO("OrigClOrdID " << orig);
  const auto by_id = [](const OrderView &a, const OrderView &b) { return a.order_id < b.order_id; };
  std::ranges::sort(orders, by_id);
  do {
    const auto named = locate(orig, orders);
    CHECK(named.refers_to == refers_to);
    CHECK(named.order.has_value() == order_id.has_value());
    if (named.order && order_id) {
      CHECK(orders[*named.order].order_id == *order_id);
    }
  } while (std::ranges::next_permutation(orders, by_id).found);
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

/// route(), with every ClOrdID of an order or an earlier request spent.
Routing routed(const RequestFacts &request, const std::vector<OrderView> &orders,
               const std::vector<EarlierRequest> &earlier, const std::set<std::string> &order_cl_ord_ids) {
  const auto cl = request.cl_ord_id.value_or("");
  const bool used = order_cl_ord_ids.contains(cl)
                    || std::ranges::any_of(earlier, [&](const EarlierRequest &e) { return e.cl_ord_id == cl; });
  return faulthex::serve::route(request, orders, earlier, used);
}

} // namespace

TEST_CASE("routing: a valid cancel names the order by its current ClOrdID", "[serve][routing][m1.2]") {
  const auto r = routed(cancel("B1", "A1"), {working()}, {}, {"A1"});
  CHECK(r.route == Route::valid);
  REQUIRE(r.order);
  CHECK(*r.order == 0);
  CHECK(r.refers_to == RefersTo::current);
  CHECK(r.is_new());
}

TEST_CASE("routing: a valid replace carries its new terms", "[serve][routing][m1.2][f-m32]") {
  const auto r = routed(replace("B1", "A1", "80", "101.0000"), {working()}, {}, {"A1"});
  CHECK(r.route == Route::valid);
  REQUIRE(r.qty);
  CHECK(*r.qty == 80);
  REQUIRE(r.price);
  CHECK(r.price->to_string() == "101.00");
  // Zeros beyond the point are the same quantity.
  CHECK(routed(replace("B2", "A1", "80.00", "101"), {working()}, {}, {"A1"}).route == Route::valid);
}

TEST_CASE("routing: without both identifiers a request cannot be answered", "[serve][routing][m1.2]") {
  auto no_cl = cancel("B1", "A1");
  no_cl.cl_ord_id.reset();
  CHECK(routed(no_cl, {working()}, {}, {"A1"}).route == Route::unanswerable);
  auto empty_orig = cancel("B1", "");
  CHECK(routed(empty_orig, {working()}, {}, {"A1"}).route == Route::unanswerable);
  CHECK_FALSE(routed(empty_orig, {working()}, {}, {"A1"}).is_new());
}

TEST_CASE("routing: a repeat is a delivery, a reuse is a duplicate ClOrdID", "[serve][routing][m1.2][f-m50]") {
  const std::vector<EarlierRequest> earlier{EarlierRequest{.cl_ord_id = "B1", .body = body_of("B1")}};
  // The order has the request open by now: identity is answered first.
  auto order = working();
  order.request_open = true;
  const auto repeat = routed(cancel("B1", "A1"), {order}, earlier, {"A1"});
  CHECK(repeat.route == Route::duplicate_delivery);
  CHECK_FALSE(repeat.is_new());

  auto other = cancel("B1", "A1");
  other.body = body_of("B1", "90");
  const auto reuse = routed(other, {order}, earlier, {"A1"});
  CHECK(reuse.route == Route::duplicate_cl_ord_id);
  CHECK(reuse.cxl_rej_reason == 6);
  CHECK(reuse.text == "duplicate_cl_ord_id");

  // The ClOrdID of an order is spent too.
  const auto order_id_reuse = routed(cancel("A1", "A1"), {working()}, {}, {"A1"});
  CHECK(order_id_reuse.route == Route::duplicate_cl_ord_id);
}

// The same fields under the same ClOrdID, but the other kind of request: FIX
// has no such pair, so it can only be a reuse.
TEST_CASE("routing: a request of the other kind is never a repeat", "[serve][routing][fix17-06]") {
  const std::vector<EarlierRequest> earlier{
      EarlierRequest{.kind = RequestKind::replace, .cl_ord_id = "B1", .body = body_of("B1")}};
  CHECK(routed(cancel("B1", "A1"), {working()}, earlier, {"A1"}).route == Route::duplicate_cl_ord_id);
  CHECK(routed(replace("B1", "A1", "80", "100"), {working()}, earlier, {"A1"}).route == Route::duplicate_delivery);
}

TEST_CASE("routing: an OrigClOrdID that names no order is unknown_order", "[serve][routing][m1.2]") {
  const auto r = routed(cancel("B1", "NOPE"), {working()}, {}, {"A1"});
  CHECK(r.route == Route::unknown_order);
  CHECK(r.cxl_rej_reason == 1);
  CHECK(r.refers_to == RefersTo::unknown);
  CHECK_FALSE(r.order);
}

TEST_CASE("routing: one unresolved request per order", "[serve][routing][m1.2]") {
  auto order = working();
  order.request_open = true;
  const auto r = routed(replace("C1", "A1", "80", "100"), {order}, {}, {"A1"});
  CHECK(r.route == Route::already_pending);
  CHECK(r.cxl_rej_reason == 3);
}

TEST_CASE("routing: a done order is too late", "[serve][routing][m1.2]") {
  auto order = working();
  order.done = true;
  const auto r = routed(cancel("B1", "A1"), {order}, {}, {"A1"});
  CHECK(r.route == Route::too_late);
  CHECK(r.cxl_rej_reason == 0);
}

TEST_CASE("routing: an earlier or refused ClOrdID is a stale version", "[serve][routing][m1.2]") {
  auto order = working("B1");
  order.earlier_cl_ord_ids = {"A1"};
  order.refused_cl_ord_ids = {"R1"};
  const auto earlier = routed(cancel("C1", "A1"), {order}, {}, {"A1"});
  CHECK(earlier.route == Route::stale_version);
  CHECK(earlier.refers_to == RefersTo::earlier);
  CHECK(earlier.cxl_rej_reason == 99);
  CHECK(earlier.text == "stale_orig_cl_ord_id");
  const auto refused = routed(cancel("C2", "R1"), {order}, {}, {"A1"});
  CHECK(refused.route == Route::stale_version);
  CHECK(refused.refers_to == RefersTo::refused);
}

TEST_CASE("routing: the request must describe the order it names", "[serve][routing][m1.2]") {
  auto wrong_id = cancel("B1", "A1");
  wrong_id.order_id = "SIM-9";
  CHECK(routed(wrong_id, {working()}, {}, {"A1"}).route == Route::order_id_mismatch);
  auto right_id = cancel("B1", "A1");
  right_id.order_id = "SIM-1";
  CHECK(routed(right_id, {working()}, {}, {"A1"}).route == Route::valid);
  auto sell = cancel("B1", "A1");
  sell.side = "2";
  CHECK(routed(sell, {working()}, {}, {"A1"}).route == Route::side_mismatch);
  auto symbol = cancel("B1", "A1");
  symbol.symbol = "OTHER";
  CHECK(routed(symbol, {working()}, {}, {"A1"}).route == Route::symbol_mismatch);
  CHECK(routed(replace("B1", "A1", "80", std::nullopt, "1"), {working()}, {}, {"A1"}).route == Route::ord_type_change);
}

TEST_CASE("routing: unusable replace terms", "[serve][routing][m1.2]") {
  for (const char *qty : {"0", "-5", "80.5", "abc", "", "99999999999999"}) {
    INFO(qty);
    CHECK(routed(replace("B1", "A1", std::string{qty}, "100"), {working()}, {}, {"A1"}).route == Route::invalid_qty);
  }
  CHECK(routed(replace("B1", "A1", std::nullopt, "100"), {working()}, {}, {"A1"}).route == Route::invalid_qty);
  for (const char *px : {"0", "100.001", "abc", "-1"}) {
    INFO(px);
    const auto r = routed(replace("B1", "A1", "80", std::string{px}), {working()}, {}, {"A1"});
    CHECK(r.route == Route::invalid_price);
    CHECK(r.text == "unsupported_price");
  }
  const auto missing = routed(replace("B1", "A1", "80", std::nullopt), {working()}, {}, {"A1"});
  CHECK(missing.route == Route::missing_price);
  CHECK(missing.text == "missing_limit_price");
  // A market order's replace needs no price.
  auto market = working();
  market.ord_type = OrdType::Market;
  CHECK(routed(replace("B1", "A1", "80", std::nullopt, "1"), {market}, {}, {"A1"}).route == Route::valid);
}

TEST_CASE("routing: a request about order B is about B only", "[serve][routing][m1.2][f-m51]") {
  const std::vector<OrderView> orders{working("A1", "SIM-1"), working("B1", "SIM-2")};
  const auto r = routed(cancel("X1", "B1"), orders, {}, {"A1", "B1"});
  CHECK(r.route == Route::valid);
  REQUIRE(r.order);
  CHECK(*r.order == 1);
  // Identical orders are told apart by ClOrdID alone.
  auto a_open = orders;
  a_open[0].request_open = true;
  CHECK(routed(cancel("X2", "B1"), a_open, {}, {"A1", "B1"}).route == Route::valid);
  CHECK(routed(cancel("X3", "A1"), a_open, {}, {"A1", "B1"}).route == Route::already_pending);
}

TEST_CASE("routing: the checks apply in order", "[serve][routing][m1.2]") {
  // Done and pending: pending is reported (it is checked first).
  auto order = working();
  order.done = true;
  order.request_open = true;
  CHECK(routed(cancel("B1", "A1"), {order}, {}, {"A1"}).route == Route::already_pending);
  // A done order with a stale reference: too late first.
  auto done = working("B1");
  done.done = true;
  done.earlier_cl_ord_ids = {"A1"};
  CHECK(routed(cancel("C1", "A1"), {done}, {}, {"A1"}).route == Route::too_late);
  // Stale before mismatch.
  auto stale = working("B1");
  stale.earlier_cl_ord_ids = {"A1"};
  auto wrong = cancel("C1", "A1");
  wrong.side = "2";
  CHECK(routed(wrong, {stale}, {}, {"A1"}).route == Route::stale_version);
}

TEST_CASE("routing: the open request's ClOrdID names its order", "[serve][routing][s-17]") {
  const std::vector<OrderView> orders{pending("L1", "L3")};
  const auto r = routed(replace("L4", "L3", "100", "102"), orders, {}, {"L1"});
  CHECK(r.route == Route::already_pending);
  CHECK(r.refers_to == RefersTo::pending);
  REQUIRE(r.order);
  CHECK(r.cxl_rej_reason == 3);
  CHECK(r.reject_orig_cl_ord_id == "L1");
  // The same answer whichever way the order is named while the request is open.
  auto chain = orders;
  chain[0].earlier_cl_ord_ids = {"L0"};
  chain[0].refused_cl_ord_ids = {"L4"};
  for (const char *orig : {"L1", "L0", "L4"}) {
    INFO(orig);
    const auto other = routed(cancel("K", orig), chain, {}, {"L0"});
    CHECK(other.route == Route::already_pending);
    CHECK(other.reject_orig_cl_ord_id == "L1");
  }
}

TEST_CASE("routing: without an open request the reject carries OrigClOrdID as received", "[serve][routing][s-17]") {
  auto order = working("L3");
  order.earlier_cl_ord_ids = {"L1"};
  order.refused_cl_ord_ids = {"L4"};
  CHECK(routed(cancel("K", "L1"), {order}, {}, {"L1"}).reject_orig_cl_ord_id == "L1");
  CHECK(routed(cancel("K", "L4"), {order}, {}, {"L1"}).reject_orig_cl_ord_id == "L4");
  CHECK(routed(cancel("K", "NOPE"), {order}, {}, {"L1"}).reject_orig_cl_ord_id == "NOPE");
}

TEST_CASE("routing: the order named does not depend on the sequence of orders", "[serve][routing][c09c]") {
  auto a = working("A", "SIM-1");
  a.earlier_cl_ord_ids = {"A0", "X2"};
  a.refused_cl_ord_ids = {"B", "P", "C0", "X1", "Y1"};
  auto b = pending("B", "P", "SIM-2");
  b.refused_cl_ord_ids = {"A", "A0", "Y1"};
  auto c = working("C", "SIM-3");
  c.earlier_cl_ord_ids = {"C0", "B", "X2"};
  c.refused_cl_ord_ids = {"P"};
  const std::vector<OrderView> orders{a, b, c};
  // In use beats earlier and refused; earlier beats refused.
  check_named(orders, "A", "SIM-1", RefersTo::current);
  check_named(orders, "B", "SIM-2", RefersTo::current);
  check_named(orders, "P", "SIM-2", RefersTo::pending);
  check_named(orders, "C", "SIM-3", RefersTo::current);
  check_named(orders, "A0", "SIM-1", RefersTo::earlier);
  check_named(orders, "C0", "SIM-3", RefersTo::earlier);
  check_named(orders, "X1", "SIM-1", RefersTo::refused);
  // Two orders with an equal claim: neither.
  check_named(orders, "X2", std::nullopt, RefersTo::ambiguous);
  check_named(orders, "Y1", std::nullopt, RefersTo::ambiguous);
  check_named(orders, "NOPE", std::nullopt, RefersTo::unknown);
  // An order not in the book yet has no ClOrdID: nothing finds it.
  check_named({a, OrderView{}}, "", std::nullopt, RefersTo::unknown);
}

TEST_CASE("routing: an OrigClOrdID in use by two orders names neither", "[serve][routing][c09c]") {
  // One order's open request and the other order's own ClOrdID.
  const std::vector<OrderView> orders{pending("L1", "L3", "SIM-1"), working("L3", "SIM-2")};
  check_named(orders, "L3", std::nullopt, RefersTo::ambiguous);
  const auto r = routed(cancel("K", "L3"), orders, {}, {"L1", "L3"});
  CHECK(r.route == Route::ambiguous_order);
  CHECK_FALSE(r.order);
  CHECK(r.cxl_rej_reason == 1);
  CHECK(r.text == "ambiguous_orig_cl_ord_id");
  CHECK(r.reject_orig_cl_ord_id == "L3");
}

TEST_CASE("routing: a used ClOrdID is refused about its order, or about none", "[serve][routing][c08b]") {
  const std::vector<EarlierRequest> earlier{EarlierRequest{.cl_ord_id = "L4", .body = body_of("L4", "90")}};
  // The order can be named: CxlRejReason 6, before its open request is looked at.
  const auto known = routed(cancel("L4", "L3"), {pending("L1", "L3")}, earlier, {"L1"});
  CHECK(known.route == Route::duplicate_cl_ord_id);
  CHECK(known.cxl_rej_reason == 6);
  CHECK(known.cl_ord_id_used);
  REQUIRE(known.order);
  CHECK(known.reject_orig_cl_ord_id == "L1");
  // No order to name: OrderID NONE goes with CxlRejReason 1 only.
  for (const char *cl : {"L4", "L1"}) {
    INFO(cl);
    const auto unknown = routed(cancel(cl, "NOPE"), {working("L1")}, earlier, {"L1"});
    CHECK(unknown.route == Route::unknown_order);
    CHECK(unknown.cxl_rej_reason == 1);
    CHECK(unknown.cl_ord_id_used);
    CHECK_FALSE(unknown.order);
  }
  CHECK_FALSE(routed(cancel("L9", "NOPE"), {working("L1")}, earlier, {"L1"}).cl_ord_id_used);
}
