// TimeInForce and the choice of a script. The validator applies the IOC/FOK
// rules when `match` names `tif`; for a script that does not, they are applied
// to the order that arrives (evaluate()). What is expected comes from FIX 4.4:
// the rest of an IOC order is canceled at once, a FOK order is filled whole
// or not at all, so neither waits for a request from its client.

#include "faulthex/model/order.hpp"
#include "faulthex/serve/scenario.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using faulthex::model::NewOrder;
using faulthex::model::OrdType;
using faulthex::model::Price;
using faulthex::model::Side;
using faulthex::serve::Applicability;
using faulthex::serve::evaluate;
using faulthex::serve::LoadResult;
using faulthex::serve::parse_scenario;

namespace {

using Kind = Applicability::Kind;
using Tif = std::optional<std::string>;

/// One script for orders of 100; `tif`, if given, goes into its match.
LoadResult load(std::string_view steps, std::string_view tif = {}) {
  return parse_scenario(std::format(
      R"({{"schema":"faulthex.scenario/1","name":"n","orders":[{{"id":"o1","match":{{"qty":"100"{}}},"steps":[{}]}}]}})",
      tif.empty() ? std::string{} : std::format(R"(,"tif":"{}")", tif), steps));
}

/// A Buy Limit 100 @ 10.00 with this TimeInForce (59).
NewOrder order(Tif tif) {
  return NewOrder{.cl_ord_id = "L1",
                  .symbol = "SYNX",
                  .side = Side::Buy,
                  .order_qty = 100,
                  .price = Price::parse("10.00").value(),
                  .ord_type = OrdType::Limit,
                  .time_in_force = std::move(tif),
                  .exec_inst = std::nullopt};
}

Applicability offer(std::string_view steps, const NewOrder &to) {
  const auto loaded = load(steps);
  REQUIRE(loaded.ok());
  return evaluate(loaded.scenario->orders.front(), to);
}

bool contains(std::string_view text, std::string_view part) { return text.find(part) != std::string_view::npos; }

constexpr std::string_view kIoc = "3";
constexpr std::string_view kFok = "4";

/// Scripts that wait for the client, and the step that first does.
struct Waiting {
  std::string_view name;
  std::string_view steps;
  std::size_t step;
};
constexpr std::array kWaiting{
    Waiting{"a cancel of the whole order",
            R"({"ack":{}},{"expect":{"request":"cancel","within_ms":1000}},{"accept_cancel":{}})", 1},
    Waiting{"a cancel after a partial fill",
            R"({"ack":{}},{"trade":{"qty":"40","px":"10.00"}},{"expect":{"request":"cancel","within_ms":1000}},
               {"pending_cancel":{}},{"accept_cancel":{}})",
            2},
    Waiting{"a cancel refused, then filled",
            R"({"ack":{}},{"expect":{"request":"cancel","within_ms":1000}},{"reject_cancel":{}},
               {"trade":{"qty":"rest","px":"10.00"}})",
            1},
    Waiting{"a cancel refused, then canceled by the broker",
            R"({"ack":{}},{"trade":{"qty":"40","px":"10.00"}},{"expect":{"request":"cancel","within_ms":1000}},
               {"reject_cancel":{}},{"cancel":{}})",
            2},
    Waiting{"filled while the cancel is pending",
            R"({"ack":{}},{"expect":{"request":"cancel","within_ms":1000}},{"pending_cancel":{}},
               {"trade":{"qty":"rest","px":"10.00"}},{"reject_cancel":{"reason":"too_late"}})",
            1},
    Waiting{"a replace with its terms pinned",
            R"({"ack":{}},{"expect":{"request":"replace","within_ms":1000,"qty":"100","limit_px":"11.00"}},
               {"accept_replace":{}},{"trade":{"qty":"rest","px":"10.00"}})",
            1},
    Waiting{"a replace with no term pinned",
            R"({"ack":{}},{"expect":{"request":"replace","within_ms":1000}},{"accept_replace":{}},
               {"trade":{"qty":"rest","px":"10.00"}})",
            1},
    Waiting{"a replace, then left working",
            R"({"ack":{}},{"expect":{"request":"replace","within_ms":1000}},{"accept_replace":{}},{"hold":{}})", 1},
    Waiting{"a replace refused after a partial fill",
            R"({"ack":{}},{"trade":{"qty":"40","px":"10.00"}},{"expect":{"request":"replace","within_ms":1000}},
               {"reject_replace":{}},{"trade":{"qty":"rest","px":"10.00"}})",
            2},
    Waiting{"two requests", R"({"ack":{},"label":"n"},{"repeat_report":{"step":"n"}},
               {"expect":{"request":"replace","within_ms":1000}},{"accept_replace":{}},
               {"expect":{"request":"cancel","within_ms":1000}},{"accept_cancel":{}})",
            2},
};

} // namespace

TEST_CASE("TimeInForce: a script that waits for the client takes no IOC or FOK order", "[scenario][tif]") {
  for (const auto &w : kWaiting) {
    for (const auto tif : {kIoc, kFok}) {
      INFO(w.name << ", TimeInForce " << tif);
      const auto got = offer(w.steps, order(std::string{tif}));
      CHECK(got.kind == Kind::not_applicable);
      CHECK(got.code == "time_in_force_conflict");
      // Which step, which TimeInForce, what to do.
      CHECK(contains(got.detail, std::format("step {} (expect)", w.step)));
      CHECK(contains(got.detail, tif == kIoc ? "IOC" : "FOK"));
      CHECK(contains(got.detail, std::format("TimeInForce {}", tif)));
      CHECK(contains(got.detail, "Day or GTC"));
      // Side and type make no difference: a Sell Limit, a Buy Market.
      auto sell = order(std::string{tif});
      sell.side = Side::Sell;
      CHECK(offer(w.steps, sell).code == "time_in_force_conflict");
      auto market = order(std::string{tif});
      market.ord_type = OrdType::Market;
      market.price.reset();
      CHECK(offer(w.steps, market).code == "time_in_force_conflict");
    }
  }
}

TEST_CASE("TimeInForce: a script that waits for the client takes a Day or GTC order", "[scenario][tif]") {
  for (const auto &w : kWaiting) {
    for (const auto &tif : {Tif{}, Tif{"0"}, Tif{"1"}}) {
      INFO(w.name << ", TimeInForce " << tif.value_or("(absent)"));
      CHECK(offer(w.steps, order(tif)).kind == Kind::applicable);
    }
  }
}

TEST_CASE("TimeInForce: what an IOC and a FOK order can live through", "[scenario][tif]") {
  struct Case {
    std::string_view name;
    std::string_view steps;
    bool ioc;
    bool fok;
  };
  constexpr std::array cases{
      Case{"filled at once", R"({"ack":{}},{"trade":{"qty":"rest","px":"10.00"}})", true, true},
      Case{"filled at once, as a number", R"({"ack":{}},{"trade":{"qty":"100","px":"10.00"}})", true, true},
      Case{"acknowledged and filled late", R"({"ack":{},"after_ms":500},{"trade":{"qty":"rest","px":"10.00"},"after_ms":500})",
           true, true},
      Case{"nothing filled, canceled", R"({"ack":{}},{"cancel":{}})", true, true},
      Case{"nothing filled, expired", R"({"ack":{}},{"expire":{}})", true, true},
      Case{"rejected", R"({"reject":{}})", true, true},
      Case{"filled, the fill reported twice",
           R"({"ack":{}},{"trade":{"qty":"rest","px":"10.00"},"label":"f"},{"repeat_report":{"step":"f"}})", true, true},
      Case{"filled in part, the rest canceled", R"({"ack":{}},{"trade":{"qty":"40","px":"10.00"}},{"cancel":{}})", true, false},
      Case{"filled in part, the rest expired", R"({"ack":{}},{"trade":{"qty":"40","px":"10.00"}},{"expire":{}})", true, false},
      // FIX 4.4 does not forbid a FOK order filled by several trades; the
      // scenario does not model it, with `tif` in match or without.
      Case{"filled by two trades", R"({"ack":{}},{"trade":{"qty":"40","px":"10.00"}},{"trade":{"qty":"rest","px":"10.00"}})",
           true, false},
      Case{"left working", R"({"ack":{}},{"hold":{}})", false, false},
      Case{"filled in part and left working", R"({"ack":{}},{"trade":{"qty":"40","px":"10.00"}},{"hold":{}})", false, false},
  };
  for (const auto &c : cases) {
    INFO(c.name);
    const auto ioc = offer(c.steps, order(std::string{kIoc}));
    const auto fok = offer(c.steps, order(std::string{kFok}));
    CHECK((ioc.kind == Kind::applicable) == c.ioc);
    CHECK((fok.kind == Kind::applicable) == c.fok);
    for (const auto &got : {ioc, fok}) {
      if (got.kind != Kind::applicable) {
        CHECK(got.code == "time_in_force_conflict");
      }
    }
    for (const auto &tif : {Tif{}, Tif{"0"}, Tif{"1"}}) {
      CHECK(offer(c.steps, order(tif)).kind == Kind::applicable);
    }
  }
}

// The IOC/FOK rules are written twice: in the validator, for a script that
// names `tif`, and in evaluate(), for the order that reaches one that does
// not. Every script of up to five steps from the list below must get the same
// answer from both.
TEST_CASE("TimeInForce: the order is judged as the validator judges a script that names tif", "[scenario][tif]") {
  constexpr std::array<std::string_view, 13> kSteps{
      R"({"trade":{"qty":"40","px":"10.00"}})",
      R"({"trade":{"qty":"rest","px":"10.00"}})",
      R"({"cancel":{}})",
      R"({"expire":{}})",
      R"({"hold":{}})",
      R"({"expect":{"request":"cancel","within_ms":1000}})",
      R"({"expect":{"request":"replace","within_ms":1000}})",
      R"({"expect":{"request":"replace","within_ms":1000,"qty":"200","limit_px":"11.00"}})",
      R"({"accept_cancel":{}})",
      R"({"accept_replace":{}})",
      R"({"reject_cancel":{}})",
      R"({"pending_cancel":{}})",
      R"({"pending_replace":{}})",
  };
  std::size_t scripts = 0;
  std::size_t taken_by_ioc = 0;
  std::size_t taken_by_fok = 0;
  const auto compare = [&](const std::string &steps) {
    const auto plain = load(steps);
    if (!plain.ok()) {
      return;
    }
    ++scripts;
    const auto &script = plain.scenario->orders.front();
    const bool ioc = evaluate(script, order(std::string{kIoc})).kind == Kind::applicable;
    const bool fok = evaluate(script, order(std::string{kFok})).kind == Kind::applicable;
    const bool day = evaluate(script, order(std::nullopt)).kind == Kind::applicable;
    taken_by_ioc += ioc ? 1U : 0U;
    taken_by_fok += fok ? 1U : 0U;
    if (ioc != load(steps, "ioc").ok() || fok != load(steps, "fok").ok() || !day) {
      FAIL_CHECK("the validator and the order disagree: " << steps);
    }
  };
  compare(R"({"reject":{}})");
  // The steps after the ack, up to four of them, in every combination.
  std::vector<std::string> round{R"({"ack":{}})"};
  for (int length = 1; length <= 4; ++length) {
    std::vector<std::string> next;
    next.reserve(round.size() * kSteps.size());
    for (const auto &before : round) {
      for (const auto step : kSteps) {
        next.push_back(std::format("{},{}", before, step));
        compare(next.back());
      }
    }
    round = std::move(next);
  }
  for (const auto &w : kWaiting) {
    compare(std::string{w.steps});
  }
  // The comparison covered something, on both sides of the rule.
  INFO("scripts compared: " << scripts);
  CHECK(scripts > 80);
  // IOC: reject; then none, one or more trades of 40 ending with the rest, a
  // cancel or an expire: 3 of each length. FOK: reject, filled, canceled, expired.
  CHECK(taken_by_ioc == 1 + 3 * 3);
  CHECK(taken_by_fok == 4);
}

TEST_CASE("TimeInForce: what is said first when several things are wrong", "[scenario][tif]") {
  constexpr std::string_view kSteps =
      R"({"ack":{}},{"trade":{"qty":"40","px":"12.00"}},{"expect":{"request":"cancel","within_ms":1000}},{"accept_cancel":{}})";
  auto ioc = order(std::string{kIoc});
  // A field of `match` that differs.
  auto other = ioc;
  other.order_qty = 50;
  CHECK(offer(kSteps, other).kind == Kind::field_mismatch);
  // A TimeInForce the scenario does not model.
  CHECK(offer(kSteps, order("6")).code == "unsupported_time_in_force");
  // The TimeInForce before the price: the trade is above the limit of 10.00.
  CHECK(offer(kSteps, ioc).code == "time_in_force_conflict");
  CHECK(offer(kSteps, order("0")).code == "price_violates_limit");
}
