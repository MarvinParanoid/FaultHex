// ReportFactory pre-send checks (M1.1, Stage G): every report the scenario
// broker builds is checked against FIX 4.4's rules for its ExecType, against
// the order as received and against the book, before it may be sent.

#include "faulthex/model/ledger.hpp"
#include "faulthex/serve/report_check.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

using faulthex::model::BookOrder;
using faulthex::model::BrokerLedger;
using faulthex::model::ExecutionReport;
using faulthex::model::ExecType;
using faulthex::model::NewOrder;
using faulthex::model::OrdStatus;
using faulthex::model::OrdType;
using faulthex::model::Price;
using faulthex::model::PriceE6;
using faulthex::model::Side;
using faulthex::serve::pre_send_violations;

namespace {

NewOrder limit_sell() {
  return NewOrder{.cl_ord_id = "SYN-RC-1",
                  .symbol = "SYNX",
                  .side = Side::Sell,
                  .order_qty = 100,
                  .price = Price::from_scaled(10'000),
                  .ord_type = OrdType::Limit,
                  .time_in_force = std::nullopt,
                  .exec_inst = std::nullopt};
}

BookOrder book_of(const BrokerLedger &ledger) { return ledger.book().orders.front(); }

bool mentions(const std::vector<std::string> &violations, std::string_view text) {
  return std::ranges::any_of(violations, [&](const std::string &v) { return v.find(text) != std::string::npos; });
}

} // namespace

TEST_CASE("pre-send: every report of a whole lifecycle passes, checked against the book", "[m1.1][report_check]") {
  const auto order = limit_sell();
  BrokerLedger ledger{BrokerLedger::Book{}};
  REQUIRE(ledger.open(order, "SIM-ORD-1"));
  const auto check = [&](const ExecutionReport &r) {
    const auto v = pre_send_violations(r, book_of(ledger), order);
    INFO((v.empty() ? std::string{} : v.front()));
    CHECK(v.empty());
  };
  const auto ack = ledger.acknowledge("SIM-ORD-1", "E1");
  REQUIRE(ack);
  check(*ack);
  const auto partial = ledger.execute("SIM-ORD-1", "E2", 40, Price::from_scaled(10'000));
  REQUIRE(partial);
  check(*partial);
  CHECK(partial->ord_status == OrdStatus::PartiallyFilled);
  const auto cancel = ledger.cancel("SIM-ORD-1", "E3", "venue cancel");
  REQUIRE(cancel);
  check(*cancel);
  CHECK(cancel->exec_type == ExecType::Canceled);
  CHECK(cancel->cum_qty == 40);
  CHECK(cancel->leaves_qty == 0);
  CHECK(cancel->side == Side::Sell);
  CHECK(cancel->price == order.price);
}

TEST_CASE("pre-send: a Rejected and an Expired report pass", "[m1.1][report_check]") {
  const auto order = limit_sell();
  BrokerLedger rejected{BrokerLedger::Book{}};
  REQUIRE(rejected.open(order, "SIM-ORD-1"));
  const auto reject = rejected.reject("SIM-ORD-1", "E1", 0, "scenario reject");
  REQUIRE(reject);
  CHECK(pre_send_violations(*reject, book_of(rejected), order).empty());

  BrokerLedger expired{BrokerLedger::Book{}};
  REQUIRE(expired.open(order, "SIM-ORD-2"));
  REQUIRE(expired.acknowledge("SIM-ORD-2", "E1"));
  const auto expire = expired.expire("SIM-ORD-2", "E2");
  REQUIRE(expire);
  CHECK(pre_send_violations(*expire, book_of(expired), order).empty());
}

TEST_CASE("pre-send: each broken rule is caught, one report at a time", "[m1.1][report_check]") {
  const auto order = limit_sell();
  BrokerLedger ledger{BrokerLedger::Book{}};
  REQUIRE(ledger.open(order, "SIM-ORD-1"));
  REQUIRE(ledger.acknowledge("SIM-ORD-1", "E1"));
  const auto good = ledger.execute("SIM-ORD-1", "E2", 40, Price::from_scaled(10'000));
  REQUIRE(good);
  const auto book = book_of(ledger);
  REQUIRE(pre_send_violations(*good, book, order).empty());

  struct Case {
    const char *name;
    std::function<void(ExecutionReport &)> damage;
    const char *expected;
  };
  const std::vector<Case> cases{
      {"empty OrderID", [](ExecutionReport &r) { r.order_id.clear(); }, "OrderID (37) is empty"},
      {"empty ExecID", [](ExecutionReport &r) { r.exec_id.clear(); }, "ExecID (17) is empty"},
      {"LeavesQty off by one", [](ExecutionReport &r) { r.leaves_qty += 1; }, "LeavesQty"},
      {"CumQty above OrderQty", [](ExecutionReport &r) { r.cum_qty = 101; }, "exceeds OrderQty"},
      {"no LastQty on a trade", [](ExecutionReport &r) { r.last_qty.reset(); }, "needs LastQty"},
      {"LastQty above CumQty", [](ExecutionReport &r) { r.last_qty = 41; }, "LastQty (32) exceeds CumQty"},
      {"no six-decimal AvgPx", [](ExecutionReport &r) { r.avg_px6.reset(); }, "AvgPx (6) has no"},
      {"AvgPx not the book's", [](ExecutionReport &r) { r.avg_px6 = PriceE6::from_micros(100'000'001); }, "AvgPx (6) is not the book's"},
      {"status Filled with quantity left", [](ExecutionReport &r) { r.ord_status = OrdStatus::Filled; }, "Trade report is PartiallyFilled"},
      {"OrdRejReason on a trade", [](ExecutionReport &r) { r.ord_rej_reason = 99; }, "only a Rejected report"},
      {"PossDup on a new report", [](ExecutionReport &r) { r.poss_dup = true; }, "PossDupFlag"},
      {"Side replaced by Buy", [](ExecutionReport &r) { r.side = Side::Buy; }, "Side (54)"},
      {"another ClOrdID", [](ExecutionReport &r) { r.cl_ord_id = "SYN-OTHER"; }, "ClOrdID (11) is not the order's"},
      {"another Symbol", [](ExecutionReport &r) { r.symbol = "SYNY"; }, "Symbol (55) is not the order's"},
      {"OrderQty lost", [](ExecutionReport &r) { r.order_qty = 0; }, "OrderQty (38)"},
      {"Price not echoed", [](ExecutionReport &r) { r.price.reset(); }, "Price (44)"},
      {"CumQty not the book's", [](ExecutionReport &r) { r.cum_qty = 39; r.leaves_qty = 61; }, "CumQty 39 is not the book's"},
      {"ExecID not the book's latest", [](ExecutionReport &r) { r.exec_id = "E9"; }, "ExecID (17) is not the book's latest"},
  };
  for (const auto &c : cases) {
    CAPTURE(c.name);
    auto damaged = *good;
    c.damage(damaged);
    const auto v = pre_send_violations(damaged, book, order);
    INFO((v.empty() ? std::string{"(none)"} : v.front()));
    CHECK(mentions(v, c.expected));
  }
}

TEST_CASE("pre-send: a Rejected report must have CumQty 0, AvgPx 0 and OrdRejReason", "[m1.1][report_check]") {
  const auto order = limit_sell();
  BrokerLedger ledger{BrokerLedger::Book{}};
  REQUIRE(ledger.open(order, "SIM-ORD-1"));
  const auto reject = ledger.reject("SIM-ORD-1", "E1", 0, "x");
  REQUIRE(reject);
  auto without_reason = *reject;
  without_reason.ord_rej_reason.reset();
  CHECK(mentions(pre_send_violations(without_reason), "a Rejected report is"));
  auto with_avg = *reject;
  with_avg.avg_px6 = PriceE6::from_micros(1);
  CHECK(mentions(pre_send_violations(with_avg), "a Rejected report is"));
  auto leaves = *reject;
  leaves.leaves_qty = 100;
  CHECK(mentions(pre_send_violations(leaves), "LeavesQty 100 on a closed order"));
}

// OrderID NONE and CxlRejReason 1 (unknown order) go together, always.
TEST_CASE("pre-send: an OrderCancelReject about no order gives reason 1, and no other does", "[serve][report-check]") {
  using faulthex::serve::cancel_reject_violations;
  using faulthex::serve::CancelRejectFacts;
  const auto reject = [](const char *order_id, char ord_status, int reason) {
    return CancelRejectFacts{.order_id = order_id,
                             .cl_ord_id = "K",
                             .orig_cl_ord_id = "L1",
                             .ord_status = ord_status,
                             .response_to = '1',
                             .reason = reason,
                             .text = "x"};
  };
  CHECK(cancel_reject_violations(reject("NONE", '8', 1)).empty());
  CHECK(cancel_reject_violations(reject("SIM-1", 'E', 3)).empty());
  for (const int reason : {0, 2, 3, 6, 99}) {
    INFO(reason);
    CHECK_FALSE(cancel_reject_violations(reject("NONE", '8', reason)).empty());
  }
  CHECK_FALSE(cancel_reject_violations(reject("SIM-1", '0', 1)).empty());
}
