// The scenario profile (M1.1) end to end: a serve run on its own thread, a
// QuickFIX initiator or a raw FIX peer on loopback, and the artifacts the run
// leaves behind. Synthetic identifiers only.

#include "serve_harness.hpp"

#include <quickfix/FixFields.h>
#include <quickfix/fix44/NewOrderSingle.h>
#include <quickfix/fix44/OrderCancelRequest.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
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
  CHECK(summary.at("scenario").at("outcome") == "completed");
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
  // F-M29: each stage of a sent report, and a submission is not a delivery.
  for (const auto &step : steps) {
    const auto &stages = step.at("stages");
    CHECK(stages.at("business_transition") == "committed");
    CHECK(stages.at("report_constructed") == true);
    CHECK(stages.at("pre_send") == "passed");
    CHECK(stages.at("submission") == "handed_to_session");
    CHECK(stages.at("delivery") == "not_observed");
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
  // SR-10: an ExecutionReport Rejected is not a Session Reject.
  const auto summary = read_json(run.out() / "summary.json");
  const auto &rejects = summary.at("session").at("session_rejects");
  CHECK(rejects.at("outbound") == 0);
  CHECK(rejects.at("inbound") == 0);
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

// F-M15/F-M16, SR-03, SR-05, SR-06, SR-08, SR-12, SR-14, SR-15, SR-16: two
// orders the session engine rejects, a Reject from the initiator with a
// private marker in Text(58), then the same order with a valid AcctIDSource.
// The rejected orders take no script, change no book and get no report; the
// valid one runs the scenario to PASS; every Reject is recorded, by
// direction, in summary.json and events.jsonl, and Text(58) in neither.
TEST_CASE("scenario: Session Rejects and then a valid order in the same run",
          "[serve][scenario][m1.1][session_reject]") {
  ServeRun run(Timeouts{.logon = 20, .order = 20, .logout = 20, .hold = 0, .scenario = 5}, std::nullopt, {}, {},
               std::string{kS03});
  RawInitiator raw(run.port());
  raw.logon();
  (void)raw.read_messages(1);
  for (const char *value : {"12", "13"}) { // outside the FIX 4.4 enumeration of AcctIDSource (660)
    FIX::Message bad = scenario_order(std::string{"SYN-SR-BAD-"} + value, "1", "100");
    bad.setField(660, value);
    raw.send(bad, "D");
  }
  (void)raw.read_messages(3); // Logon and the two Rejects
  FIX::Message reject;
  reject.setField(FIX::FIELD::RefSeqNum, "2");
  reject.setField(FIX::FIELD::SessionRejectReason, "99");
  reject.setField(FIX::FIELD::Text, "SYN-PRIVATE-MARKER-0042");
  raw.send(reject, "3");
  FIX::Message good = scenario_order("SYN-SR-GOOD", "1", "100");
  good.setField(660, "1"); // a valid AcctIDSource
  raw.send(good, "D");
  (void)raw.read_for(std::chrono::seconds(4));
  const auto &outcome = run.finish();

  // SR-06: the earlier Rejects do not degrade the valid order's scenario.
  CHECK(outcome.simulator == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("scenario").at("outcome") == "completed");
  CHECK(script(summary, "o1").at("state") == "completed");
  REQUIRE(summary.at("bindings").size() == 1);
  CHECK(summary.at("bindings")[0].at("cl_ord_id") == "SYN-SR-GOOD");

  // SR-05, SR-08: both outbound Rejects and the inbound one, by direction.
  const auto &rejects = summary.at("session").at("session_rejects");
  CHECK(rejects.at("outbound") == 2);
  CHECK(rejects.at("inbound") == 1);
  std::size_t out_660 = 0;
  std::size_t in_99 = 0;
  for (const auto &e : rejects.at("events")) {
    if (e.at("direction") == "outbound" && e.value("ref_tag_id", 0) == 660 && e.value("session_reject_reason", 0) == 5) {
      ++out_660;
    }
    if (e.at("direction") == "inbound" && e.value("session_reject_reason", 0) == 99 && e.value("ref_seq_num", 0) == 2) {
      ++in_99;
      CHECK(e.at("text_present") == true);
    }
  }
  CHECK(out_660 == 2);
  CHECK(in_99 == 1);
  // F-M43: a Session Reject is not a BusinessMessageReject, in either direction.
  const auto &bmrs = summary.at("session").at("business_message_rejects");
  CHECK(bmrs.at("inbound") == 0);
  CHECK(bmrs.at("outbound") == 0);
  CHECK(bmrs.at("events").empty());
  CHECK(std::ranges::none_of(outcome.warnings, [](const std::string &w) {
    return w.find("BusinessMessageReject") != std::string::npos;
  }));

  // SR-14: events.jsonl records the same Rejects.
  const auto events = read_events(run.out() / "events.jsonl");
  const auto journal_rejects = std::count_if(events.begin(), events.end(), [](const json &e) {
    return e.at("type") == "session_reject";
  });
  CHECK(journal_rejects == 3);

  // SR-12: Text(58) and the rejected orders' identifiers are stored nowhere.
  for (const char *file : {"summary.json", "events.jsonl", "broker_state.json"}) {
    std::ifstream in(run.out() / file);
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    CAPTURE(file);
    CHECK(text.find("SYN-PRIVATE-MARKER") == std::string::npos);
    CHECK(text.find("SYN-SR-BAD") == std::string::npos);
  }

  // SR-15: the book holds the valid order only.
  const auto state = read_json(run.out() / "broker_state.json");
  REQUIRE(state.at("orders").size() == 1);
  CHECK(state.at("orders")[0].at("cl_ord_id") == "SYN-SR-GOOD");
  CHECK(state.at("orders")[0].at("status") == "Filled");

  // SR-16: no report for a rejected order; three for the valid one.
  std::size_t good_reports = 0;
  for (const auto &message : raw.messages()) {
    if (RawInitiator::field(message, 35) == "8") {
      CHECK(RawInitiator::field(message, 11) == "SYN-SR-GOOD");
      ++good_reports;
    }
  }
  CHECK(good_reports == 3);
}

// ---------------------------------------------------------------------------
// Stage F: several orders, repeats, conflicts and orders of unconfirmed origin
// ---------------------------------------------------------------------------

namespace {

std::vector<std::string> raw_reports(const RawInitiator &raw) {
  std::vector<std::string> out;
  for (const auto &message : raw.messages()) {
    if (RawInitiator::field(message, 35) == "8") {
      out.push_back(message);
    }
  }
  return out;
}

std::size_t input_count(const json &summary, std::string_view classification) {
  const auto &counts = summary.at("client_input").at("counts");
  const std::string key{classification};
  return counts.contains(key) ? counts.at(key).get<std::size_t>() : 0U;
}

const json &state_order(const json &state, std::string_view cl_ord_id) {
  for (const auto &order : state.at("orders")) {
    if (order.at("cl_ord_id").get<std::string>() == cl_ord_id) {
      return order;
    }
  }
  FAIL("no order " << cl_ord_id << " in broker_state.json");
  static const json none;
  return none;
}

} // namespace

// F: two orders, the same quantity, different ClOrdIDs, sides and symbols,
// with timers that interleave. Each order keeps its own quantities.
TEST_CASE("scenario: two orders with interleaved timers keep independent states", "[serve][scenario][m1.1][stage_f]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, std::string{R"({
    "schema": "faulthex.scenario/1",
    "name": "two-interleaved",
    "orders": [
      { "id": "buy", "match": { "side": "buy", "symbol": "SYNX" },
        "steps": [ { "ack": {} },
                   { "trade": { "qty": "50", "px": "10.00" }, "after_ms": 1000 },
                   { "trade": { "qty": "rest", "px": "10.10" }, "after_ms": 700 } ] },
      { "id": "sell", "match": { "side": "sell", "symbol": "SYNY" },
        "steps": [ { "ack": {} }, { "trade": { "qty": "rest", "px": "20.00" }, "after_ms": 300 } ] }
    ],
    "end": { "after_last_step_ms": 200 }
  })"});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(scenario_order("SYN-F2-B", "1", "100")));
  auto sell = scenario_order("SYN-F2-S", "2", "100");
  sell.setField(FIX::FIELD::Symbol, "SYNY");
  REQUIRE(initiator->send(sell));
  REQUIRE(initiator->wait_app(5, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  const auto ers = reports(*initiator);
  REQUIRE(ers.size() == 5);
  // The sell's fill (300 ms) comes before the buy's first trade (1000 ms).
  std::vector<std::string> sequence;
  for (const auto &er : ers) {
    sequence.push_back(tag(er, 11) + "/" + tag(er, 150));
  }
  CHECK(sequence == std::vector<std::string>{"SYN-F2-B/0", "SYN-F2-S/0", "SYN-F2-S/F", "SYN-F2-B/F", "SYN-F2-B/F"});
  CHECK(tag(ers[2], 55) == "SYNY");
  CHECK(tag(ers[2], 54) == "2");
  CHECK(tag(ers[2], 14) == "100");
  CHECK(tag(ers[3], 14) == "50");
  CHECK(tag(ers[3], 151) == "50");
  CHECK(tag(ers[4], 6) == "10.050000");
  CHECK(tag(ers[0], 37) != tag(ers[1], 37));

  CHECK(outcome.simulator == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("scenario").at("outcome") == "completed");
  CHECK(summary.at("scenario").at("scripts_completed") == 2);
  REQUIRE(summary.at("bindings").size() == 2);
  CHECK(summary.at("bindings")[0].at("script") == "buy");
  CHECK(summary.at("bindings")[1].at("script") == "sell");
  CHECK(input_count(summary, "conformant") == 2);
  const auto state = read_json(run.out() / "broker_state.json");
  CHECK(state_order(state, "SYN-F2-B").at("avg_px") == "10.050000");
  CHECK(state_order(state, "SYN-F2-B").at("trades").size() == 2);
  CHECK(state_order(state, "SYN-F2-S").at("avg_px") == "20.000000");
  CHECK(state_order(state, "SYN-F2-S").at("reports").size() == 2);
}

// F-M30: two orders active at once that differ only in ClOrdID -- the same
// Symbol, Side and quantity -- with timers that overlap and finish in the
// reverse order, at different prices, and a repeat of the first in between.
// Each execution lands on its own order; the quantities, AvgPx and ExecIDs
// stay apart. The delays leave at least 300 ms between any two reports whose
// order is asserted, however late the second order arrives within that.
TEST_CASE("scenario: two identical orders under different ClOrdIDs stay isolated", "[serve][scenario][m1.1][stage_f]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, std::string{R"({
    "schema": "faulthex.scenario/1",
    "name": "concurrent-isolation",
    "orders": [
      { "id": "slow", "steps": [ { "ack": {} },
                                 { "trade": { "qty": "30", "px": "10.00" }, "after_ms": 600 },
                                 { "trade": { "qty": "rest", "px": "10.20" }, "after_ms": 1400 } ] },
      { "id": "fast", "steps": [ { "ack": {} },
                                 { "trade": { "qty": "50", "px": "11.00" }, "after_ms": 900 },
                                 { "trade": { "qty": "rest", "px": "11.50" }, "after_ms": 300 } ] }
    ],
    "end": { "after_last_step_ms": 200 }
  })"});
  auto initiator = run.initiator();
  const auto first = scenario_order("SYN-F30-A", "1", "100");
  REQUIRE(initiator->send(first));
  REQUIRE(initiator->send(scenario_order("SYN-F30-B", "1", "100")));
  REQUIRE(initiator->send(first)); // a repeat of the first, both orders active
  REQUIRE(initiator->wait_app(6, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  const auto ers = reports(*initiator);
  REQUIRE(ers.size() == 6);
  std::vector<std::string> sequence;
  for (const auto &er : ers) {
    sequence.push_back(tag(er, 11) + "/" + tag(er, 39));
  }
  // B, bound second, finishes first.
  CHECK(sequence == std::vector<std::string>{"SYN-F30-A/0", "SYN-F30-B/0", "SYN-F30-A/1", "SYN-F30-B/1", "SYN-F30-B/2",
                                             "SYN-F30-A/2"});
  std::vector<std::string> exec_ids;
  std::string order_id_a;
  std::string order_id_b;
  for (const auto &er : ers) {
    exec_ids.push_back(tag(er, 17));
    CHECK(tag(er, 55) == "SYNX");
    CHECK(tag(er, 54) == "1");
    CHECK(tag(er, 38) == "100");
    auto &order_id = tag(er, 11) == "SYN-F30-A" ? order_id_a : order_id_b;
    if (order_id.empty()) {
      order_id = tag(er, 37);
    }
    CHECK(tag(er, 37) == order_id); // every report of an order carries its own OrderID
  }
  CHECK(order_id_a != order_id_b);
  std::ranges::sort(exec_ids);
  CHECK(std::ranges::adjacent_find(exec_ids) == exec_ids.end());
  // The executions, each on its own order.
  CHECK(tag(ers[2], 32) == "30");
  CHECK(tag(ers[2], 31) == "10.00");
  CHECK(tag(ers[2], 151) == "70");
  CHECK(tag(ers[3], 32) == "50");
  CHECK(tag(ers[3], 31) == "11.00");
  CHECK(tag(ers[3], 14) == "50");
  CHECK(tag(ers[4], 6) == "11.250000");
  CHECK(tag(ers[5], 14) == "100");
  CHECK(tag(ers[5], 6) == "10.140000");

  CHECK(outcome.simulator == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  REQUIRE(summary.at("bindings").size() == 2);
  CHECK(summary.at("bindings")[0].at("script") == "slow");
  CHECK(summary.at("bindings")[0].at("cl_ord_id") == "SYN-F30-A");
  CHECK(summary.at("bindings")[1].at("script") == "fast");
  CHECK(summary.at("bindings")[1].at("cl_ord_id") == "SYN-F30-B");
  CHECK(input_count(summary, "conformant") == 3); // A, B, and the repeat of A
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &a = state_order(state, "SYN-F30-A");
  const auto &b = state_order(state, "SYN-F30-B");
  CHECK(a.at("order_id") == order_id_a);
  CHECK(b.at("order_id") == order_id_b);
  CHECK(a.at("avg_px") == "10.140000");
  CHECK(b.at("avg_px") == "11.250000");
  CHECK(a.at("executed_notional") == 101'400);
  CHECK(b.at("executed_notional") == 112'500);
  CHECK(a.at("trades").size() == 2);
  CHECK(b.at("trades").size() == 2);
}

// SC-1 before binding: the same order again is a repeated delivery and is
// ignored; a different order under that ClOrdID is refused with
// OrdRejReason 6 and does not take the free script, which the next order
// then takes.
TEST_CASE("scenario: a repeated order is ignored, a conflicting one refused without taking a script",
          "[serve][scenario][m1.1][stage_f]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, std::string{R"({
    "schema": "faulthex.scenario/1",
    "name": "repeat-and-conflict",
    "orders": [
      { "id": "first", "steps": [ { "ack": {} }, { "trade": { "qty": "rest", "px": "10.00" }, "after_ms": 300 } ] },
      { "id": "second", "steps": [ { "ack": {} }, { "trade": { "qty": "rest", "px": "11.00" }, "after_ms": 300 } ] }
    ],
    "end": { "after_last_step_ms": 200 }
  })"});
  auto initiator = run.initiator();
  const auto a = scenario_order("SYN-F3-A", "1", "100");
  REQUIRE(initiator->send(a));
  REQUIRE(initiator->send(a)); // the same order again
  auto conflicting = a;
  conflicting.setField(FIX::FIELD::OrderQty, "50");
  REQUIRE(initiator->send(conflicting));
  REQUIRE(initiator->send(scenario_order("SYN-F3-B", "1", "70")));
  REQUIRE(initiator->wait_app(5, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  const auto ers = reports(*initiator);
  REQUIRE(ers.size() == 5);
  std::size_t refused = 0;
  for (const auto &er : ers) {
    if (tag(er, 150) == "8") {
      ++refused;
      CHECK(tag(er, 11) == "SYN-F3-A");
      CHECK(tag(er, 103) == "6");
      // The reject combined with the status of the order that has the ClOrdID
      // (FIX 4.4 Vol 4, order state matrix F.1.a): its quantity, not the 50 refused.
      CHECK(tag(er, 38) == "100");
      CHECK(tag(er, 37) != "NONE");
      CHECK(tag(er, 39) != "8");
    }
  }
  CHECK(refused == 1);

  CHECK(outcome.simulator == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("scenario").at("outcome") == "completed");
  REQUIRE(summary.at("bindings").size() == 2);
  CHECK(summary.at("bindings")[1].at("script") == "second");
  CHECK(input_count(summary, "conformant") == 3);
  CHECK(input_count(summary, "fix_violation") == 1);
  const auto state = read_json(run.out() / "broker_state.json");
  CHECK(state.at("orders").size() == 2);
  CHECK(state_order(state, "SYN-F3-A").at("cum_qty") == 100);
  CHECK(state_order(state, "SYN-F3-B").at("cum_qty") == 70);
}

// SC-1, SC-2: the first order repeated after it finished is still a repeat;
// a PossDup order the run never saw is neither executed nor answered, even
// while a script is free.
TEST_CASE("scenario: a repeat after the order finished and a PossDup order take no script",
          "[serve][scenario][m1.1][stage_f]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, std::string{R"({
    "schema": "faulthex.scenario/1",
    "name": "repeat-after-finish",
    "orders": [
      { "id": "first", "steps": [ { "ack": {} }, { "trade": { "qty": "rest", "px": "10.00" }, "after_ms": 100 } ] },
      { "id": "second", "steps": [ { "ack": {} }, { "trade": { "qty": "rest", "px": "11.00" }, "after_ms": 100 } ] }
    ],
    "end": { "after_last_step_ms": 300 }
  })"});
  RawInitiator raw(run.port());
  raw.logon();
  (void)raw.read_messages(1);
  FIX::Message a = scenario_order("SYN-F4-A", "1", "100");
  raw.send(a, "D");
  (void)raw.read_messages(3); // Logon, New, Filled
  raw.send(a, "D");           // the finished order again
  FIX::Message dup = scenario_order("SYN-F4-DUP", "1", "100");
  raw.send(dup, "D",
           {{FIX::FIELD::PossDupFlag, "Y"},
            {FIX::FIELD::OrigSendingTime, FIX::UtcTimeStampConvertor::convert(FIX::UtcTimeStamp::now(), 3)}});
  FIX::Message b = scenario_order("SYN-F4-B", "1", "30");
  raw.send(b, "D");
  (void)raw.read_for(std::chrono::seconds(5));
  const auto &outcome = run.finish();

  std::vector<std::string> sequence;
  for (const auto &er : raw_reports(raw)) {
    sequence.push_back(RawInitiator::field(er, 11) + "/" + RawInitiator::field(er, 150));
  }
  CHECK(sequence == std::vector<std::string>{"SYN-F4-A/0", "SYN-F4-A/F", "SYN-F4-B/0", "SYN-F4-B/F"});
  CHECK(outcome.simulator == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("scenario").at("outcome") == "completed");
  CHECK(summary.at("unexpected").at("count") == 1);
  CHECK(input_count(summary, "unexpected_in_scenario") == 1);
  CHECK(input_count(summary, "conformant") == 3);
  CHECK(summary.at("bindings")[1].at("cl_ord_id") != summary.at("bindings")[0].at("cl_ord_id"));
}

// Orders no script takes are refused one by one and do not disturb the
// script that is waiting for its own order.
TEST_CASE("scenario: extra orders no script takes are refused, the script still runs",
          "[serve][scenario][m1.1][stage_f]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, std::string{R"({
    "schema": "faulthex.scenario/1",
    "name": "extra-orders",
    "orders": [ { "id": "o1", "match": { "qty": "100" },
                  "steps": [ { "ack": {} }, { "trade": { "qty": "rest", "px": "10.00" }, "after_ms": 300 } ] } ],
    "end": { "after_last_step_ms": 200 }
  })"});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(scenario_order("SYN-F5-X1", "1", "7")));
  REQUIRE(initiator->send(scenario_order("SYN-F5-X2", "2", "8")));
  REQUIRE(initiator->send(scenario_order("SYN-F5-1", "1", "100")));
  REQUIRE(initiator->send(scenario_order("SYN-F5-X3", "1", "100"))); // o1 is taken by now
  REQUIRE(initiator->wait_app(5, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  std::size_t refused = 0;
  for (const auto &er : reports(*initiator)) {
    if (tag(er, 150) == "8") {
      ++refused;
      CHECK(tag(er, 103) == "99");
      CHECK(tag(er, 11) != "SYN-F5-1");
    }
  }
  CHECK(refused == 3);
  CHECK(outcome.simulator == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("unmatched_orders").at("count") == 3);
  CHECK(input_count(summary, "unsupported_by_scenario") == 3);
  CHECK(summary.at("scenario").at("outcome") == "completed");
}

// A script that never gets its order: the run is not a success.
TEST_CASE("scenario: a script that never gets its order ends the run with ERROR, not completed",
          "[serve][scenario][m1.1][stage_f]") {
  ServeRun run(Timeouts{.logon = 20, .order = 20, .logout = 20, .hold = 0, .scenario = 3}, std::nullopt, {}, {},
               std::string{R"({
    "schema": "faulthex.scenario/1",
    "name": "incomplete",
    "orders": [
      { "id": "first", "steps": [ { "ack": {} }, { "trade": { "qty": "rest", "px": "10.00" }, "after_ms": 100 } ] },
      { "id": "second", "steps": [ { "ack": {} }, { "trade": { "qty": "rest", "px": "11.00" }, "after_ms": 100 } ] }
    ],
    "end": { "after_last_step_ms": 200 }
  })"});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(scenario_order("SYN-F6-1", "1", "100")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  CHECK(outcome.simulator == Status::error);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("status") == "error");
  CHECK(summary.at("scenario").at("outcome") == "not_completed");
  CHECK(summary.at("scenario").at("scripts_required") == 2);
  CHECK(summary.at("scenario").at("scripts_completed") == 1);
  CHECK(script(summary, "first").at("state") == "completed");
  CHECK(script(summary, "second").at("state") == "unbound");
  for (const auto &step : script(summary, "second").at("steps")) {
    CHECK(step.at("state") == "not_reached");
  }
  const auto *all = find_check(outcome, "scenario.all_scripts_completed");
  REQUIRE(all != nullptr);
  CHECK_FALSE(all->satisfied);
}

// unmatched_orders end_run: the run ends by policy after refusing the order.
TEST_CASE("scenario: unmatched_orders end_run ends the run by policy", "[serve][scenario][m1.1][stage_f]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, std::string{R"({
    "schema": "faulthex.scenario/1",
    "name": "unmatched-ends",
    "orders": [ { "id": "o1", "match": { "qty": "100" },
                  "steps": [ { "ack": {} }, { "trade": { "qty": "rest", "px": "10.00" }, "after_ms": 300 } ] } ],
    "unmatched_orders": "end_run",
    "end": { "after_last_step_ms": 200 }
  })"});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(scenario_order("SYN-F7-X", "1", "5")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  const auto ers = reports(*initiator);
  REQUIRE(ers.size() == 1);
  CHECK(tag(ers[0], 103) == "99");
  CHECK(outcome.termination == Termination::ended_by_policy);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("scenario").at("outcome") == "ended_by_policy");
  CHECK(summary.at("scenario").at("scripts_completed") == 0);
  CHECK(outcome.simulator != Status::pass);
}

// A hold keeps the order working until the observation window ends; an
// expire after a partial keeps CumQty and AvgPx.
TEST_CASE("scenario: hold leaves the order working, expire ends the rest", "[serve][scenario][m1.1][stage_f]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, std::string{R"({
    "schema": "faulthex.scenario/1",
    "name": "hold-and-expire",
    "orders": [
      { "id": "held", "match": { "qty": "100" }, "steps": [ { "ack": {} }, { "hold": {} } ] },
      { "id": "expired", "match": { "qty": "60" },
        "steps": [ { "ack": {} }, { "trade": { "qty": "20", "px": "5.00" }, "after_ms": 200 },
                   { "expire": {}, "after_ms": 200 } ] }
    ],
    "end": { "after_last_step_ms": 300 }
  })"});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(scenario_order("SYN-F8-H", "1", "100")));
  REQUIRE(initiator->send(scenario_order("SYN-F8-E", "2", "60")));
  REQUIRE(initiator->wait_app(4, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  const auto ers = reports(*initiator);
  REQUIRE(ers.size() == 4);
  const auto &expired = ers.back();
  CHECK(tag(expired, 11) == "SYN-F8-E");
  CHECK(tag(expired, 150) == "C");
  CHECK(tag(expired, 39) == "C");
  CHECK(tag(expired, 14) == "20");
  CHECK(tag(expired, 151) == "0");
  CHECK(tag(expired, 6) == "5.000000");
  CHECK(tag(expired, 32) == "<absent>");

  CHECK(outcome.simulator == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(script(summary, "held").at("state") == "completed");
  const auto &held_steps = script(summary, "held").at("steps");
  REQUIRE(held_steps.size() == 2);
  CHECK(held_steps[1].at("state") == "executed");
  CHECK(held_steps[1].at("hand_off").is_null());
  const auto state = read_json(run.out() / "broker_state.json");
  CHECK(state_order(state, "SYN-F8-H").at("status") == "New");
  CHECK(state_order(state, "SYN-F8-H").at("leaves_qty") == 100);
  CHECK(state_order(state, "SYN-F8-E").at("status") == "Expired");
  CHECK(state_order(state, "SYN-F8-E").at("cum_qty") == 20);
}

// F-M31: the connection drops after a partial, while the last step waits.
// Every artifact tells the same story, and the run can be followed from the
// artifacts alone: what was bound, what was executed and reported, what was
// never reached, and why the run ended.
TEST_CASE("scenario: a disconnect during a delay interrupts the script", "[serve][scenario][m1.1][stage_f]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, std::string{R"({
    "schema": "faulthex.scenario/1",
    "name": "disconnect-in-delay",
    "orders": [ { "id": "o1",
                  "steps": [ { "ack": {} }, { "trade": { "qty": "40", "px": "10.00" }, "after_ms": 100 },
                             { "trade": { "qty": "rest", "px": "10.00" }, "after_ms": 3000 } ] } ],
    "end": { "after_last_step_ms": 200 }
  })"});
  RawInitiator raw(run.port());
  raw.logon();
  (void)raw.read_messages(1);
  FIX::Message a = scenario_order("SYN-F9-1", "1", "100");
  raw.send(a, "D");
  (void)raw.read_messages(3); // Logon, New, the partial
  raw.drop();
  const auto &outcome = run.finish();

  // Verdict and termination.
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::connection_lost);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("status") == "error");
  CHECK(summary.at("termination").at("reason") == "connection_lost");
  CHECK(summary.at("termination").at("session_ended_by") == "connection_lost");
  const auto *all = find_check(outcome, "scenario.all_scripts_completed");
  REQUIRE(all != nullptr);
  CHECK_FALSE(all->satisfied);

  // Input and binding.
  CHECK(input_count(summary, "conformant") == 1);
  REQUIRE(summary.at("bindings").size() == 1);
  const auto &binding = summary.at("bindings")[0];
  CHECK(binding.at("script") == "o1");
  CHECK(binding.at("cl_ord_id") == "SYN-F9-1");

  // The scenario and its steps.
  CHECK(summary.at("scenario").at("outcome") == "not_completed");
  CHECK(summary.at("scenario").at("scripts_completed") == 0);
  const auto &o1 = script(summary, "o1");
  CHECK(o1.at("state") == "interrupted");
  CHECK(o1.at("detail").get<std::string>().find("connection_lost") != std::string::npos);
  CHECK(o1.at("bound_event_id") == binding.at("event_id"));
  const auto &steps = o1.at("steps");
  REQUIRE(steps.size() == 3);
  CHECK(steps[0].at("state") == "executed");
  CHECK(steps[1].at("state") == "executed");
  CHECK(steps[2].at("state") == "not_reached");
  CHECK_FALSE(steps[2].contains("stages"));

  // The broker's book agrees with what was reported, and no more.
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &order = state_order(state, "SYN-F9-1");
  CHECK(order.at("cum_qty") == 40);
  CHECK(order.at("leaves_qty") == 60);
  CHECK(order.at("status") == "PartiallyFilled");
  CHECK(order.at("bound_event_id") == binding.at("event_id"));
  REQUIRE(order.at("reports").size() == 2);
  REQUIRE(order.at("trades").size() == 1);
  CHECK(order.at("trades")[0].at("exec_id") == steps[1].at("exec_id"));
  CHECK(order.at("trades")[0].at("event_id") == steps[1].at("event_id"));
  for (const auto &report : order.at("reports")) {
    CHECK(report.at("hand_off") == "handed_to_session");
  }

  // The journal: each cited event exists with the type the summary implies,
  // and the session's end comes before the run's.
  const auto events = read_events(run.out() / "events.jsonl");
  const auto type_of = [&](const json &id) {
    for (const auto &event : events) {
      if (event.at("event_id") == id) {
        return event.at("type").get<std::string>();
      }
    }
    return std::string{"<missing>"};
  };
  CHECK(type_of(binding.at("event_id")) == "order_bound");
  CHECK(type_of(steps[0].at("event_id")) == "report_sent");
  CHECK(type_of(steps[1].at("event_id")) == "report_sent");
  // F-M29: the same stages in summary.json, broker_state.json and the journal.
  for (std::size_t k = 0; k < 2; ++k) {
    CHECK(order.at("reports")[k].at("stages") == steps[k].at("stages"));
    for (const auto &event : events) {
      if (event.at("event_id") == steps[k].at("event_id")) {
        CHECK(event.at("context").at("stages") == steps[k].at("stages"));
      }
    }
  }
  bool closed = false;
  for (const auto &event : events) {
    if (event.at("type") == "session_closed") {
      closed = true;
      CHECK(event.at("context").at("session_ended_by") == "connection_lost");
    }
  }
  CHECK(closed);
  CHECK(events.back().at("type") == "serve_complete");
}

// F-M29, negative outcome: the run is held right after binding, the
// connection is dropped, and the acknowledgement falls due only once the
// session is certainly over. The step reaches neither the ledger nor the
// engine, and the three artifacts say so with the same stages.
TEST_CASE("scenario: a step due after the session ended is not executed, and every artifact says so",
          "[serve][scenario][m1.1][stage_f]") {
  ServeRun run(Timeouts{}, std::nullopt, "Order bound to script 'o1'", {}, std::string{R"({
    "schema": "faulthex.scenario/1",
    "name": "step-after-session",
    "orders": [ { "id": "o1", "steps": [ { "ack": {} }, { "trade": { "qty": "rest", "px": "10.00" } } ] } ],
    "end": { "after_last_step_ms": 200 }
  })"});
  {
    RawInitiator raw(run.port());
    raw.logon();
    (void)raw.read_messages(1);
    FIX::Message a = scenario_order("SYN-F29-1", "1", "100");
    raw.send(a, "D");
    REQUIRE(run.wait_printed("Order bound to script 'o1'"));
    raw.drop();
  }
  // Barrier on the broker's answer, as in P11-B02: a stale Logon is refused
  // with a Logout only once the dropped session is over.
  bool refused_stale_logon = false;
  const auto deadline = std::chrono::steady_clock::now() + kTimeout;
  while (!refused_stale_logon && std::chrono::steady_clock::now() < deadline) {
    RawInitiator again(run.port());
    again.logon();
    refused_stale_logon = again.read_messages(1).find("\x01" "35=5\x01") != std::string::npos;
  }
  REQUIRE(refused_stale_logon);
  run.release();
  const auto &outcome = run.finish();

  CHECK(outcome.simulator == Status::error);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("scenario").at("outcome") == "not_completed");
  const auto &o1 = script(summary, "o1");
  CHECK(o1.at("state") == "interrupted");
  const auto &steps = o1.at("steps");
  REQUIRE(steps.size() == 2);
  CHECK(steps[0].at("state") == "failed");
  CHECK(steps[0].at("exec_id").is_null());
  CHECK(steps[0].at("hand_off") == "not_attempted");
  const auto &stages = steps[0].at("stages");
  CHECK(stages.at("business_transition") == "not_attempted");
  CHECK(stages.at("report_constructed") == false);
  CHECK(stages.at("pre_send").is_null());
  CHECK(stages.at("submission") == "not_attempted");
  CHECK(stages.at("delivery") == "not_observed");
  CHECK(steps[1].at("state") == "not_reached");

  bool journaled = false;
  for (const auto &event : read_events(run.out() / "events.jsonl")) {
    if (event.at("event_id") == steps[0].at("event_id")) {
      journaled = true;
      CHECK(event.at("type") == "step_not_executed");
      CHECK(event.at("context").at("stages") == stages);
    }
  }
  CHECK(journaled);
  // No report exists, so broker_state.json lists none; the order stays as
  // the ledger opened it.
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &order = state_order(state, "SYN-F29-1");
  CHECK(order.at("reports").empty());
  CHECK(order.at("cum_qty") == 0);
  CHECK(order.at("status") == "PendingNew");
}

// The initiator logs out during a hold: the hold is not observed to its end.
TEST_CASE("scenario: a Logout during a hold interrupts it", "[serve][scenario][m1.1][stage_f]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, std::string{R"({
    "schema": "faulthex.scenario/1",
    "name": "logout-in-hold",
    "orders": [ { "id": "o1", "steps": [ { "ack": {} }, { "hold": {} } ] } ],
    "end": { "after_last_step_ms": 3000 }
  })"});
  RawInitiator raw(run.port());
  raw.logon();
  (void)raw.read_messages(1);
  FIX::Message a = scenario_order("SYN-F10-1", "1", "100");
  raw.send(a, "D");
  (void)raw.read_messages(2);
  raw.logout();
  (void)raw.read_for(std::chrono::seconds(2), false);
  const auto &outcome = run.finish();

  CHECK(outcome.simulator != Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("scenario").at("outcome") == "not_completed");
  CHECK(script(summary, "o1").at("state") == "interrupted");
}


// ---------------------------------------------------------------------------
// F-M43: BusinessMessageRejects the initiator sends
// ---------------------------------------------------------------------------

namespace {

/// The report the broker sent for `cl_ord_id` with ExecType `exec_type`.
std::string raw_report(const RawInitiator &raw, std::string_view cl_ord_id, std::string_view exec_type) {
  for (const auto &message : raw_reports(raw)) {
    if (RawInitiator::field(message, 11) == cl_ord_id && RawInitiator::field(message, 150) == exec_type) {
      return message;
    }
  }
  FAIL("no report " << exec_type << " for " << cl_ord_id);
  return {};
}

/// A BusinessMessageReject as an initiator's application would send it.
/// Each reference field only when given; the Text is always there, to prove
/// it is never copied.
void send_bmr(RawInitiator &raw, std::optional<std::string> ref_seq_num, std::string ref_msg_type,
              std::optional<std::string> ref_id) {
  FIX::Message bmr;
  if (ref_seq_num) {
    bmr.setField(FIX::FIELD::RefSeqNum, *ref_seq_num);
  }
  bmr.setField(FIX::FIELD::RefMsgType, ref_msg_type);
  bmr.setField(FIX::FIELD::BusinessRejectReason, "5");
  if (ref_id) {
    bmr.setField(FIX::FIELD::BusinessRejectRefID, *ref_id);
  }
  bmr.setField(FIX::FIELD::Text, "PRIVATE-TEXT-58 Conditionally Required Field Missing");
  raw.send(bmr, "j");
}

std::string file_text(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

} // namespace

TEST_CASE("F-M43: BusinessMessageRejects from the initiator are reported; the broker's result stands",
          "[serve][scenario][m1.1][f-m43]") {
  // Two orders. The initiator refuses reports of the second one, before and
  // after the last report of the run, with references that agree, do not
  // agree, or cannot be matched.
  ServeRun run(Timeouts{.logon = 20, .order = 20, .logout = 20, .hold = 0, .scenario = 10}, std::nullopt, {}, {},
               std::string{R"({
  "schema": "faulthex.scenario/1",
  "name": "two-orders",
  "orders": [
    { "id": "o1", "match": { "qty": "100" },
      "steps": [ { "ack": {} }, { "trade": { "qty": "rest", "px": "100.00" }, "after_ms": 300 } ] },
    { "id": "o2", "match": { "qty": "50" },
      "steps": [ { "ack": {} }, { "trade": { "qty": "rest", "px": "101.00" }, "after_ms": 400 } ] }
  ],
  "end": { "after_last_step_ms": 1500 }
})"});
  RawInitiator raw(run.port());
  raw.logon();
  (void)raw.read_messages(1);
  raw.send(scenario_order("SYN-BMR-1", "1", "100"), "D");
  raw.send(scenario_order("SYN-BMR-2", "1", "50"), "D");
  (void)raw.read_messages(3); // Logon and both News
  const auto new2 = raw_report(raw, "SYN-BMR-2", "0");
  const auto new2_seq = RawInitiator::field(new2, 34);
  // Before the last report: refers to o2's New, no 379.
  send_bmr(raw, new2_seq, "8", std::nullopt);
  (void)raw.read_messages(5); // both Filled
  const auto fill1 = raw_report(raw, "SYN-BMR-1", "F");
  const auto fill2 = raw_report(raw, "SYN-BMR-2", "F");
  // After the last report, inside the end window:
  send_bmr(raw, RawInitiator::field(fill2, 34), "8", RawInitiator::field(fill2, 17)); // confirmed, 379 = ExecID
  send_bmr(raw, "999", "8", std::nullopt);                                            // nothing sent with 999
  send_bmr(raw, new2_seq, "D", std::nullopt);                                         // the MsgType differs
  send_bmr(raw, new2_seq, "8", std::string{"PRIVATE-REF-379"});                      // the 379 differs
  (void)raw.read_for(std::chrono::seconds(8)); // the broker's Logout, answered
  const auto &outcome = run.finish();
  INFO(outcome.summary);

  // The broker's result is what it was without them (owner decision F-M43).
  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.termination == Termination::broker_initiated_logout);
  CHECK(outcome.external_business == serve::ExternalBusiness::not_evaluated);
  // One warning, about the client's refusals, naming the first one's report.
  const auto warning = std::ranges::find_if(outcome.warnings, [](const std::string &w) {
    return w.find("BusinessMessageReject") != std::string::npos;
  });
  REQUIRE(warning != outcome.warnings.end());
  CHECK(std::ranges::count_if(outcome.warnings, [](const std::string &w) {
          return w.find("BusinessMessageReject") != std::string::npos;
        }) == 1);
  CHECK(warning->find("sent 5 BusinessMessageReject") != std::string::npos);
  CHECK(warning->find(std::format("ExecutionReport this broker sent with MsgSeqNum {} (ExecID {})", new2_seq,
                                  RawInitiator::field(new2, 17)))
        != std::string::npos);
  CHECK(warning->find("accepted its reports is not established") != std::string::npos);

  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("warnings") == json(outcome.warnings));
  const auto &bmr = summary.at("session").at("business_message_rejects");
  CHECK(bmr.at("inbound") == 5);
  CHECK(bmr.at("outbound") == 0); // no refusal answered with a refusal
  CHECK(bmr.at("recorded_inbound") == 5);
  CHECK(bmr.at("inbound_references").at("confirmed") == 2);
  CHECK(bmr.at("inbound_references").at("unknown") == 1);
  CHECK(bmr.at("inbound_references").at("conflicting") == 2);
  // A Session Reject is not a BusinessMessageReject, and none was exchanged.
  CHECK(summary.at("session").at("session_rejects").at("inbound") == 0);
  CHECK(summary.at("session").at("session_rejects").at("outbound") == 0);

  const auto events = read_events(run.out() / "events.jsonl");
  const auto &items = bmr.at("events");
  REQUIRE(items.size() == 5);
  for (const auto &item : items) {
    CHECK(item.at("direction") == "inbound");
    CHECK(item.at("correlation") == "ref_seq_num"); // the existing field keeps its meaning
    // Each entry is the journal event of the same name.
    REQUIRE(item.at("event_id").is_number());
    const auto event = std::ranges::find_if(events, [&](const json &e) { return e.at("event_id") == item.at("event_id"); });
    REQUIRE(event != events.end());
    CHECK(event->at("type") == "business_message_reject");
    CHECK(event->at("context").at("reference") == item.at("reference"));
  }
  const auto order2 = RawInitiator::field(new2, 37);
  CHECK(items[0].at("reference") == "confirmed");
  CHECK(items[0].at("reference_detail") == "ref_seq_num_and_ref_msg_type");
  CHECK(items[0].at("referenced").at("exec_id") == RawInitiator::field(new2, 17));
  CHECK(items[0].at("referenced").at("order_id") == order2); // o2, never o1
  CHECK(items[1].at("reference") == "confirmed");
  CHECK(items[1].at("reference_detail") == "ref_seq_num_ref_msg_type_and_business_reject_ref_id");
  CHECK(items[1].at("referenced").at("exec_id") == RawInitiator::field(fill2, 17));
  CHECK(items[1].at("referenced").at("order_id") == order2);
  CHECK(items[2].at("reference") == "unknown");
  CHECK(items[2].at("reference_detail") == "no_outbound_application_message_with_that_msg_seq_num");
  CHECK_FALSE(items[2].contains("referenced"));
  CHECK(items[3].at("reference") == "conflicting");
  CHECK(items[3].at("reference_detail") == "ref_msg_type_differs");
  CHECK_FALSE(items[3].contains("referenced"));
  CHECK(items[4].at("reference") == "conflicting");
  CHECK(items[4].at("reference_detail") == "business_reject_ref_id_differs");
  CHECK(items[4].at("business_reject_ref_id_present") == true);
  CHECK(order2 != RawInitiator::field(fill1, 37));

  // The book is untouched: two orders, filled once each.
  const auto state = read_json(run.out() / "broker_state.json");
  REQUIRE(state.at("orders").size() == 2);
  for (const auto &order : state.at("orders")) {
    CHECK(order.at("status") == "Filled");
    CHECK(order.at("leaves_qty") == 0);
    CHECK(order.at("trades").size() == 1);
  }
  CHECK(summary.at("scenario").at("scripts_completed") == 2);

  // Neither Text (58) nor BusinessRejectRefID (379) is copied anywhere.
  for (const char *name : {"summary.json", "events.jsonl", "broker_state.json"}) {
    const auto text = file_text(run.out() / name);
    CAPTURE(name);
    CHECK(text.find("PRIVATE-TEXT-58") == std::string::npos);
    CHECK(text.find("PRIVATE-REF-379") == std::string::npos);
  }
  for (const auto &w : outcome.warnings) {
    CHECK(w.find("PRIVATE") == std::string::npos);
  }
  check_artifacts_agree(outcome, run.out());
}

TEST_CASE("F-M43: a run without a BusinessMessageReject says nothing about one", "[serve][scenario][m1.1][f-m43]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, std::string{kS03});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(scenario_order("SYN-NOBMR-1", "1", "100")));
  REQUIRE(initiator->wait_app(3, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.warnings.empty());
  const auto bmr = read_json(run.out() / "summary.json").at("session").at("business_message_rejects");
  CHECK(bmr.at("inbound") == 0);
  CHECK(bmr.at("events").empty());
}

} // namespace faulthex::test
