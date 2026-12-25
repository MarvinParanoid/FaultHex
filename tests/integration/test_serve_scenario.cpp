// The scenario profile (M1.1) end to end: a serve run on its own thread, a
// QuickFIX initiator or a raw FIX peer on loopback, and the artifacts the run
// leaves behind. Synthetic identifiers only.

#include "serve_harness.hpp"

#include <quickfix/FixFields.h>
#include <quickfix/fix44/NewOrderSingle.h>
#include <quickfix/fix44/OrderCancelRequest.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>
#include <vector>

namespace faulthex::test {
namespace {

/// The synthetic order without TimeInForce (Day by default) and with the
/// side, type, quantity and price a scenario case needs.
FIX44::NewOrderSingle scenario_order(const std::string &cl_ord_id, const std::string &side, const std::string &qty,
                                     const std::string &limit_price = {}) {
  auto order = synthetic_order(cl_ord_id, "SYNX", qty);
  order.removeField(FIX::FIELD::TimeInForce);
  order.removeField(FIX::FIELD::ExecInst);
  order.setField(FIX::FIELD::Side, side);
  if (!limit_price.empty()) {
    order.setField(FIX::FIELD::OrdType, "2");
    order.setField(FIX::FIELD::Price, limit_price);
  }
  return order;
}

std::string tag(const FIX::Message &message, int t) { return tag_text(message, t); }

std::vector<FIX::Message> reports(const SyntheticInitiator &initiator) {
  std::vector<FIX::Message> out;
  for (const auto &message : initiator.received()) {
    if (message.getHeader().getField(FIX::FIELD::MsgType) == "8") {
      out.push_back(message);
    }
  }
  return out;
}

const json &script(const json &summary, std::string_view id) {
  for (const auto &s : summary.at("scripts")) {
    if (s.at("id").get<std::string>() == id) {
      return s;
    }
  }
  FAIL("no script " << id);
  static const json none;
  return none;
}

constexpr const char *kS03 = R"({
  "schema": "faulthex.scenario/1",
  "name": "new-partial-filled",
  "orders": [
    { "id": "o1",
      "match": { "qty": "100" },
      "steps": [
        { "ack": {} },
        { "trade": { "qty": "40", "px": "100.00" }, "after_ms": 500 },
        { "trade": { "qty": "rest", "px": "101.00" }, "after_ms": 500 }
      ] }
  ],
  "end": { "after_last_step_ms": 200 }
})";

} // namespace

// F-M03: the first vertical slice. New, 40 @ 100.00, half a second, 60 @
// 101.00; AvgPx 100.600000 from the exact notional.
TEST_CASE("scenario S03: New, a partial and the rest, with AvgPx at six decimals", "[serve][scenario][m1.1]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, std::string{kS03});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(scenario_order("SYN-S03-1", "1", "100")));
  REQUIRE(initiator->wait_app(3, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  const auto ers = reports(*initiator);
  REQUIRE(ers.size() == 3);
  CHECK(tag(ers[0], 150) == "0");
  CHECK(tag(ers[0], 39) == "0");
  CHECK(tag(ers[0], 151) == "100");
  CHECK(tag(ers[0], 6) == "0.000000");

  CHECK(tag(ers[1], 150) == "F");
  CHECK(tag(ers[1], 39) == "1");
  CHECK(tag(ers[1], 32) == "40");
  CHECK(tag(ers[1], 31) == "100.00");
  CHECK(tag(ers[1], 14) == "40");
  CHECK(tag(ers[1], 151) == "60");
  CHECK(tag(ers[1], 6) == "100.000000");

  CHECK(tag(ers[2], 150) == "F");
  CHECK(tag(ers[2], 39) == "2");
  CHECK(tag(ers[2], 32) == "60");
  CHECK(tag(ers[2], 31) == "101.00");
  CHECK(tag(ers[2], 14) == "100");
  CHECK(tag(ers[2], 151) == "0");
  CHECK(tag(ers[2], 6) == "100.600000");
  for (const auto &er : ers) {
    CHECK(tag(er, 11) == "SYN-S03-1");
    CHECK(tag(er, 54) == "1");
    CHECK(tag(er, 38) == "100");
  }
  CHECK(tag(ers[1], 17) != tag(ers[2], 17));

  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.external_business == serve::ExternalBusiness::not_evaluated);
  CHECK(outcome.termination == Termination::broker_initiated_logout);

  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("profile") == "scenario");
  CHECK(summary.at("broker_scenario").at("outcome") == "completed");
  CHECK(summary.at("external_business").at("status") == "not_evaluated");
  const auto &o1 = script(summary, "o1");
  CHECK(o1.at("state") == "completed");
  REQUIRE(o1.at("steps").size() == 3);
  // after_ms counts from the previous step's completion; lateness is recorded.
  const auto &steps = o1.at("steps");
  for (std::size_t i = 1; i < steps.size(); ++i) {
    CHECK(steps[i].at("late_by_ms").get<std::int64_t>() >= 0);
    CHECK(steps[i].at("actual_ms").get<std::int64_t>() - steps[i - 1].at("actual_ms").get<std::int64_t>() >= 500);
    CHECK(steps[i].at("hand_off") == "handed_to_session");
  }

  const auto state = read_json(run.out() / "broker_state.json");
  CHECK(state.at("schema") == "faulthex.broker_state/1");
  REQUIRE(state.at("orders").size() == 1);
  const auto &order = state.at("orders")[0];
  CHECK(order.at("cum_qty") == 100);
  CHECK(order.at("leaves_qty") == 0);
  CHECK(order.at("avg_px") == "100.600000");
  CHECK(order.at("executed_notional") == 1'006'000); // hundredths
  CHECK(order.at("status") == "Filled");
  CHECK(order.at("script") == "o1");

  const auto scenario = read_json(run.out() / "scenario.json");
  CHECK(scenario.at("schema") == "faulthex.scenario/1");
  const auto manifest = read_json(run.out() / "manifest.json");
  CHECK(manifest.at("scenario_file") == "scenario-test.json");
  CHECK(manifest.at("scenario").at("sha256").get<std::string>().size() == 64);
  CHECK(manifest.at("scenario").at("sha256") == summary.at("scenario").at("sha256"));
  CHECK(read_events(run.out() / "events.jsonl").back().at("type") == "serve_complete");
}

TEST_CASE("scenario: a Limit Sell filled at its limit, and an order no script takes is rejected",
          "[serve][scenario][m1.1]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, std::string{R"({
    "schema": "faulthex.scenario/1",
    "name": "limit-sell",
    "orders": [ { "id": "sell", "match": { "side": "sell", "ord_type": "limit" },
                  "steps": [ { "ack": {} }, { "trade": { "qty": "rest", "px": "limit" }, "after_ms": 300 } ] } ],
    "end": { "after_last_step_ms": 300 }
  })"});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(scenario_order("SYN-BUY-1", "1", "10")));  // no script takes a Buy
  REQUIRE(initiator->send(scenario_order("SYN-SELL-1", "2", "25", "99.50")));
  REQUIRE(initiator->wait_app(3, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  const auto ers = reports(*initiator);
  REQUIRE(ers.size() == 3);
  CHECK(tag(ers[0], 11) == "SYN-BUY-1");
  CHECK(tag(ers[0], 150) == "8");
  CHECK(tag(ers[0], 103) == "99");
  CHECK(tag(ers[0], 58) == "no_matching_script");
  CHECK(tag(ers[0], 38) == "10");
  CHECK(tag(ers[1], 11) == "SYN-SELL-1");
  CHECK(tag(ers[1], 54) == "2");
  CHECK(tag(ers[1], 150) == "0");
  CHECK(tag(ers[2], 150) == "F");
  CHECK(tag(ers[2], 31) == "99.50");
  CHECK(tag(ers[2], 6) == "99.500000");
  CHECK(tag(ers[2], 39) == "2");

  CHECK(outcome.simulator == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("unmatched_orders").at("count") == 1);
}

// S17 and F-M12: an unsolicited cancel of the rest after a partial; a cancel
// request for an order is answered with an OrderCancelReject.
TEST_CASE("scenario S17: venue cancel after a partial; a cancel request gets 35=9", "[serve][scenario][m1.1]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, std::string{R"({
    "schema": "faulthex.scenario/1",
    "name": "partial-then-venue-cancel",
    "orders": [ { "id": "t08u", "match": { "side": "buy", "ord_type": "limit", "qty": "100" },
                  "steps": [ { "ack": {} },
                             { "trade": { "qty": "40", "px": "10.00" }, "after_ms": 300 },
                             { "cancel": { "text": "venue cancel of remaining quantity" }, "after_ms": 600 } ] } ],
    "end": { "after_last_step_ms": 300 }
  })"});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(scenario_order("SYN-S17-1", "1", "100", "10.00")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  FIX44::OrderCancelRequest cancel;
  cancel.setField(FIX::FIELD::OrigClOrdID, "SYN-S17-1");
  cancel.setField(FIX::FIELD::ClOrdID, "SYN-S17-1-C");
  cancel.setField(FIX::FIELD::Symbol, "SYNX");
  cancel.setField(FIX::FIELD::Side, "1");
  cancel.setField(FIX::FIELD::TransactTime, FIX::UtcTimeStampConvertor::convert(FIX::UtcTimeStamp::now(), 3));
  cancel.setField(FIX::FIELD::OrderQty, "100");
  REQUIRE(initiator->send(cancel));
  REQUIRE(initiator->wait_app(4, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  const auto ers = reports(*initiator);
  REQUIRE(ers.size() == 3);
  CHECK(tag(ers[2], 150) == "4");
  CHECK(tag(ers[2], 39) == "4");
  CHECK(tag(ers[2], 14) == "40");
  CHECK(tag(ers[2], 151) == "0");
  CHECK(tag(ers[2], 6) == "10.000000");
  CHECK(tag(ers[2], 32) == "<absent>");
  CHECK(tag(ers[2], 58) == "venue cancel of remaining quantity");

  bool cancel_reject = false;
  for (const auto &message : initiator->received()) {
    if (message.getHeader().getField(FIX::FIELD::MsgType) == "9") {
      cancel_reject = true;
      CHECK(tag(message, 11) == "SYN-S17-1-C");
      CHECK(tag(message, 41) == "SYN-S17-1");
      CHECK(tag(message, 434) == "1");
    }
  }
  CHECK(cancel_reject);
  CHECK(outcome.simulator == Status::pass);
  const auto state = read_json(run.out() / "broker_state.json");
  CHECK(state.at("orders")[0].at("status") == "Canceled");
  CHECK(state.at("orders")[0].at("cum_qty") == 40);
}

TEST_CASE("scenario S05: an explicit reject is the scenario's outcome, not a FAIL", "[serve][scenario][m1.1]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, std::string{R"({
    "schema": "faulthex.scenario/1",
    "name": "explicit-reject",
    "orders": [ { "id": "o1", "steps": [ { "reject": { "reason": "broker_option", "text": "scenario reject" } } ] } ],
    "end": { "after_last_step_ms": 200 }
  })"});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(scenario_order("SYN-S05-1", "1", "100")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ers = reports(*initiator);
  REQUIRE(ers.size() == 1);
  CHECK(tag(ers[0], 150) == "8");
  CHECK(tag(ers[0], 39) == "8");
  CHECK(tag(ers[0], 103) == "0");
  CHECK(tag(ers[0], 58) == "scenario reject");
  CHECK(tag(ers[0], 14) == "0");
  CHECK(tag(ers[0], 151) == "0");
  CHECK(outcome.simulator == Status::pass);
}

// F-M15, F-M16, SR-01: an order the broker's session engine refuses (a tag
// its dictionary does not allow there) never reaches the scenario. The run
// says so, with the engine's own reason and the refused message, instead of
// letting it look like a missing order.
TEST_CASE("scenario: a Session Reject of an incoming order is reported with its reason",
          "[serve][scenario][m1.1][session_reject]") {
  ServeRun run(Timeouts{.logon = 20, .order = 20, .logout = 20, .hold = 0, .scenario = 3}, std::nullopt, {}, {},
               std::string{kS03});
  RawInitiator raw(run.port());
  raw.logon();
  (void)raw.read_messages(1);
  FIX::Message order = scenario_order("SYN-SR-1", "1", "100");
  order.setField(660, "12"); // AcctIDSource 12: outside the FIX 4.4 enumeration (373=5)
  raw.send(order, "D");
  const auto seen = raw.read_for(std::chrono::seconds(8));
  CHECK(seen.find("\x01" "35=3\x01") != std::string::npos);
  const auto &outcome = run.finish();

  CHECK(outcome.simulator != Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  const auto &rejects = summary.at("session").at("session_rejects");
  REQUIRE(rejects.at("events").size() >= 1);
  const auto &first = rejects.at("events")[0];
  CHECK(first.at("direction") == "outbound");
  CHECK(first.at("ref_msg_type") == "D");
  CHECK(first.at("ref_tag_id") == 660);
  CHECK(first.at("session_reject_reason") == 5);
  CHECK(rejects.at("outbound").get<int>() >= 1);
  CHECK(first.at("observed_as") == "handed_to_session");
  CHECK(first.dump().find("SYN-SR-1") == std::string::npos); // Text(58) and ids from the wire are never stored raw
  bool explained = false;
  for (const auto &warning : outcome.warnings) {
    explained = explained || warning.find("rejected by the session engine") != std::string::npos;
  }
  CHECK(explained);
  CHECK(script(summary, "o1").at("state") == "unbound");
}

} // namespace faulthex::test
