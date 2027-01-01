// IOC and FOK orders against a scenario, end to end. FIX 4.4: the rest of an
// IOC order is canceled at once, a FOK order is filled whole or not at all.
// So a script that waits for a request from the client takes neither, whether
// or not its `match` names `tif`: the next script that can gets the order, or
// it is rejected. Each test checks what the client received, which script took
// which order, the broker's book and what the run says. Synthetic identifiers
// only.

#include "serve_harness.hpp"

#include <quickfix/FixFields.h>
#include <quickfix/fix44/NewOrderSingle.h>
#include <quickfix/fix44/OrderCancelReplaceRequest.h>
#include <quickfix/fix44/OrderCancelRequest.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace faulthex::test {
namespace {

constexpr const char *kDay = "0";
constexpr const char *kGtc = "1";
constexpr const char *kIoc = "3";
constexpr const char *kFok = "4";
constexpr const char *kAbsent = "";

/// Buy 100 SYNX limit 100.00 with this TimeInForce (59); "" leaves it out.
FIX44::NewOrderSingle new_order(const std::string &cl, const std::string &tif, const std::string &qty = "100") {
  auto order = synthetic_order(cl, "SYNX", qty);
  order.removeField(FIX::FIELD::ExecInst);
  order.setField(FIX::FIELD::OrdType, "2");
  order.setField(FIX::FIELD::Price, "100.00");
  if (tif.empty()) {
    order.removeField(FIX::FIELD::TimeInForce);
  } else {
    order.setField(FIX::FIELD::TimeInForce, tif);
  }
  return order;
}

template <typename Request> Request request_of(const std::string &cl, const std::string &orig) {
  Request m;
  m.setField(FIX::FIELD::OrigClOrdID, orig);
  m.setField(FIX::FIELD::ClOrdID, cl);
  m.setField(FIX::FIELD::Symbol, "SYNX");
  m.setField(FIX::FIELD::Side, "1");
  m.setField(FIX::FIELD::TransactTime, FIX::UtcTimeStampConvertor::convert(FIX::UtcTimeStamp::now(), 3));
  m.setField(FIX::FIELD::OrderQty, "100");
  return m;
}

FIX44::OrderCancelRequest cancel(const std::string &cl, const std::string &orig) {
  return request_of<FIX44::OrderCancelRequest>(cl, orig);
}

FIX44::OrderCancelReplaceRequest replace(const std::string &cl, const std::string &orig) {
  auto m = request_of<FIX44::OrderCancelReplaceRequest>(cl, orig);
  m.setField(FIX::FIELD::OrdType, "2");
  m.setField(FIX::FIELD::Price, "101.00");
  m.setField(FIX::FIELD::HandlInst, "1");
  return m;
}

/// What the client received, one line a message:
///   "8 <ExecType>/<OrdStatus> <ClOrdID> cum <CumQty> leaves <LeavesQty>"
///   "8 8/8 <ClOrdID> r<OrdRejReason> <Text>"
///   "9 r<CxlRejReason>/<OrdStatus> <ClOrdID>"
std::vector<std::string> lines(const SyntheticInitiator &initiator) {
  std::vector<std::string> out;
  for (const auto &m : initiator.received()) {
    const auto type = m.getHeader().getField(FIX::FIELD::MsgType);
    if (type == "8" && tag_text(m, 150) == "8") {
      out.push_back(std::format("8 8/{} {} r{} {}", tag_text(m, 39), tag_text(m, 11), tag_text(m, 103), tag_text(m, 58)));
    } else if (type == "8") {
      out.push_back(std::format("8 {}/{} {} cum {} leaves {}", tag_text(m, 150), tag_text(m, 39), tag_text(m, 11),
                                tag_text(m, 14), tag_text(m, 151)));
    } else if (type == "9") {
      out.push_back(std::format("9 r{}/{} {}", tag_text(m, 102), tag_text(m, 39), tag_text(m, 11)));
    } else {
      out.push_back(type);
    }
  }
  return out;
}

using Lines = std::vector<std::string>;

/// OrderID (37) of the first report about `cl`.
std::string order_id_of(const SyntheticInitiator &initiator, const std::string &cl) {
  for (const auto &m : initiator.received()) {
    if (tag_text(m, 11) == cl) {
      return tag_text(m, 37);
    }
  }
  FAIL("no report about " << cl);
  return {};
}

struct Plan {
  std::string id;
  std::string steps;
  std::string match = R"({ "qty": "100" })";
};

/// The client ends the session, so what it does not do is its own choice.
std::string scenario_of(const std::vector<Plan> &plans, std::string_view more = "") {
  std::string orders;
  for (const auto &p : plans) {
    orders += std::format(R"({}{{ "id": "{}", "match": {}, "steps": [ {} ] }})", orders.empty() ? "" : ", ", p.id, p.match,
                          p.steps);
  }
  return std::format(R"({{ "schema": "faulthex.scenario/1", "name": "time-in-force", "orders": [ {} ]{},
    "end": {{ "after_last_step_ms": 200, "logout": "await_initiator" }} }})",
                     orders, more);
}

/// Waits for the client's cancel with 40 of 100 filled.
constexpr const char *kWaitsForCancel = R"({ "ack": {} }, { "trade": { "qty": "40", "px": "100.00" } },
  { "expect": { "request": "cancel", "within_ms": 10000 } }, { "accept_cancel": {} })";
constexpr const char *kWaitsForReplace = R"({ "ack": {} },
  { "expect": { "request": "replace", "within_ms": 10000 } }, { "accept_replace": {} },
  { "trade": { "qty": "rest", "px": "100.00" } })";
constexpr const char *kWaitsForBoth = R"({ "ack": {} },
  { "expect": { "request": "replace", "qty": "100", "within_ms": 9000 } }, { "accept_replace": {} },
  { "trade": { "qty": "40", "px": "100.00" } },
  { "expect": { "request": "cancel", "within_ms": 9000 } }, { "accept_cancel": {} })";
constexpr const char *kFills = R"({ "ack": {} }, { "trade": { "qty": "rest", "px": "100.00" } })";
constexpr const char *kFillsInPart = R"({ "ack": {} }, { "trade": { "qty": "40", "px": "100.00" } },
  { "cancel": { "text": "rest canceled" } })";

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

/// Which script took which order, "script<-ClOrdID", in the sequence of the
/// orders. Taken from the events; summary.json must name the same pairs.
Lines bindings(ServeRun &run, const json &summary) {
  Lines out;
  const auto &listed = summary.at("bindings");
  for (const auto &e : read_events(run.out() / "events.jsonl")) {
    if (e.at("type") != "order_bound") {
      continue;
    }
    const auto &c = e.at("context");
    CHECK(c.at("candidates").back().at("script") == c.at("script"));
    CHECK(c.at("candidates").back().at("result") == "applicable");
    const auto same = std::ranges::find_if(listed, [&](const json &b) {
      return b.at("script") == c.at("script") && b.at("order_id") == c.at("order_id");
    });
    REQUIRE(same != listed.end());
    out.push_back(std::format("{}<-{}", c.at("script").get<std::string>(), same->at("cl_ord_id").get<std::string>()));
  }
  CHECK(listed.size() == out.size());
  return out;
}

/// The refused order against its candidates, "script: code".
Lines refusals(const json &summary, std::size_t order = 0) {
  Lines out;
  const auto &listed = summary.at("unmatched_orders").at("listed");
  if (order >= listed.size()) {
    return out;
  }
  for (const auto &c : listed.at(order).at("candidates")) {
    out.push_back(std::format("{}: {}", c.at("script").get<std::string>(),
                              c.contains("code") ? c.at("code").get<std::string>() : c.at("result").get<std::string>()));
  }
  return out;
}

std::string joined(const std::vector<std::string> &strings) {
  std::string out;
  for (const auto &s : strings) {
    out += s + "\n";
  }
  return out;
}

bool contains(const std::string &text, std::string_view part) { return text.find(part) != std::string::npos; }

} // namespace

// The client does what FIX asks of it: sends the order and waits for its end.
// The order is refused, nothing of it is filled or left working, and the run
// does not blame the client for a request it had no reason to send.
TEST_CASE("TimeInForce: an IOC or FOK order is not given to a script that waits for the client", "[serve][tif]") {
  const auto tif = GENERATE(as<std::string>{}, kIoc, kFok);
  const auto steps = GENERATE(as<std::string>{}, kWaitsForCancel, kWaitsForReplace);
  INFO("TimeInForce " << tif << ", steps " << steps);
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, scenario_of({{"waits", steps}}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1", tif)));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  CHECK(lines(*initiator) == Lines{"8 8/8 L1 r99 no_matching_script"});
  CHECK(outcome.status == Status::error);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(bindings(run, summary).empty());
  CHECK(refusals(summary) == Lines{"waits: time_in_force_conflict"});
  CHECK(script(summary, "waits").at("state") == "unbound");
  CHECK(summary.at("client_expectations").at("status") == "not_evaluated");
  CHECK(summary.at("client_expectations").at("counts") == json{{"not_reached", 1}});
  CHECK(read_json(run.out() / "broker_state.json").at("orders").empty());
  // The reason on the terminal: the step, the TimeInForce, what to do.
  const auto why = joined(outcome.diagnosis);
  INFO(why);
  CHECK(contains(why, std::format("script waits: step {} (expect)", steps == kWaitsForCancel ? 2 : 1)));
  CHECK(contains(why, tif == kIoc ? "IOC order (TimeInForce 3)" : "FOK order (TimeInForce 4)"));
  CHECK(contains(why, "send a Day or GTC order"));
  CHECK_FALSE(contains(why, "OrderCancel")); // no request is said to be missing
}

// The same client, had it cancelled: the order is refused already, so the
// cancel is about an order the broker does not have.
TEST_CASE("TimeInForce: a request about the refused order changes nothing", "[serve][tif]") {
  const auto tif = GENERATE(as<std::string>{}, kIoc, kFok);
  INFO("TimeInForce " << tif);
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, scenario_of({{"waits", kWaitsForCancel}}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1", tif)));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->send(cancel("L2", "L1")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  const auto got = lines(*initiator);
  REQUIRE(got.size() == 2);
  CHECK(got[0] == "8 8/8 L1 r99 no_matching_script");
  CHECK(got[1] == "9 r1/8 L2");
  CHECK(outcome.status == Status::error);
  CHECK(read_json(run.out() / "broker_state.json").at("orders").empty());
}

// FOK on its own: of four scripts only the last fills the order whole.
TEST_CASE("TimeInForce: a FOK order goes to the script that fills it whole", "[serve][tif]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({{"waits", kWaitsForCancel}, {"in_part", kFillsInPart}, {"holds", R"({ "ack": {} }, { "hold": {} })"},
                            {"whole", kFills}}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1", kFok)));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  CHECK(lines(*initiator) == Lines{"8 0/0 L1 cum 0 leaves 100", "8 F/2 L1 cum 100 leaves 0"});
  // Three scripts got no order, so the run is no PASS; which script took the
  // order is what matters here.
  CHECK(outcome.status == Status::error);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(bindings(run, summary) == Lines{"whole<-L1"});
  CHECK(script(summary, "whole").at("state") == "completed");
  CHECK(script(summary, "whole").at("order_id") == order_id_of(*initiator, "L1"));
  for (const auto *id : {"waits", "in_part", "holds"}) {
    CHECK(script(summary, id).at("state") == "unbound");
  }
  CHECK(summary.at("unmatched_orders").at("count") == 0);
  const auto state = read_json(run.out() / "broker_state.json");
  REQUIRE(state.at("orders").size() == 1);
  const auto &order = state.at("orders").at(0);
  CHECK(order.at("script") == "whole");
  CHECK(order.at("status") == "Filled");
  CHECK(order.at("cum_qty") == 100);
  CHECK(order.at("executions") == 1);
  CHECK(order.at("time_in_force") == "fok");
}

// A FOK order that no script can fill whole is not filled at all.
TEST_CASE("TimeInForce: a FOK order is never filled in part", "[serve][tif]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, scenario_of({{"waits", kWaitsForCancel}, {"in_part", kFillsInPart}}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1", kFok)));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  CHECK(lines(*initiator) == Lines{"8 8/8 L1 r99 no_matching_script"});
  CHECK(outcome.status == Status::error);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(refusals(summary) == Lines{"waits: time_in_force_conflict", "in_part: time_in_force_conflict"});
  CHECK(read_json(run.out() / "broker_state.json").at("orders").empty());
}

// The script passed over is left as it was: the next order that fits takes it
// and runs it to its end, next to the IOC or FOK order.
TEST_CASE("TimeInForce: the script passed over stays free for the next order", "[serve][tif]") {
  const auto [tif, second] = GENERATE(table<std::string, std::string>({{kIoc, kAbsent}, {kFok, kDay}, {kIoc, kGtc}}));
  INFO("TimeInForce " << tif << ", then '" << second << "'");
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, scenario_of({{"waits", kWaitsForCancel}, {"fills", kFills}}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1", tif)));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(new_order("M1", second)));
  REQUIRE(initiator->wait_app(4, kTimeout));
  REQUIRE(initiator->send(cancel("M2", "M1")));
  REQUIRE(initiator->wait_app(5, kTimeout));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  CHECK(lines(*initiator)
        == Lines{"8 0/0 L1 cum 0 leaves 100", "8 F/2 L1 cum 100 leaves 0", "8 0/0 M1 cum 0 leaves 100",
                 "8 F/1 M1 cum 40 leaves 60", "8 4/4 M2 cum 40 leaves 0"});
  CHECK(outcome.status == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(bindings(run, summary) == Lines{"fills<-L1", "waits<-M1"});
  CHECK(summary.at("unmatched_orders").at("count") == 0);
  const auto state = read_json(run.out() / "broker_state.json");
  REQUIRE(state.at("orders").size() == 2);
  for (const auto &o : state.at("orders")) {
    const bool first = o.at("script") == "fills";
    CHECK(o.at("order_id") == order_id_of(*initiator, first ? "L1" : "M1"));
    CHECK(o.at("status") == (first ? "Filled" : "Canceled"));
    CHECK(o.at("cum_qty") == (first ? 100 : 40));
  }
}

// Refused, the order has spent its ClOrdID and nothing else.
TEST_CASE("TimeInForce: after the refusal a Day order under a new ClOrdID takes the script", "[serve][tif]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, scenario_of({{"waits", kWaitsForCancel}}));
  auto initiator = run.initiator();
  const auto ioc = new_order("L1", kIoc);
  REQUIRE(initiator->send(ioc));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->send(new_order("L1", kDay))); // another order, the same ClOrdID
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(new_order("L2", kDay)));
  REQUIRE(initiator->wait_app(4, kTimeout));
  REQUIRE(initiator->send(cancel("L3", "L2")));
  REQUIRE(initiator->wait_app(5, kTimeout));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  CHECK(lines(*initiator)
        == Lines{"8 8/8 L1 r99 no_matching_script", "8 8/8 L1 r6 duplicate_cl_ord_id", "8 0/0 L2 cum 0 leaves 100",
                 "8 F/1 L2 cum 40 leaves 60", "8 4/4 L3 cum 40 leaves 0"});
  // The scenario was played whole, by another order; the refusal is a warning.
  CHECK(outcome.status == Status::pass);
  CHECK(contains(joined(outcome.warnings), "matched no free script"));
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(bindings(run, summary) == Lines{"waits<-L2"});
  CHECK(refusals(summary) == Lines{"waits: time_in_force_conflict"});
  CHECK(read_json(run.out() / "broker_state.json").at("orders").size() == 1);
}

// The same refused order sent again gets the same answer; the one filled and
// sent again gets none, and neither takes a script.
TEST_CASE("TimeInForce: an IOC order sent twice takes no second script", "[serve][tif]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({{"waits", kWaitsForCancel}, {"fills", kFills}, {"spare", kFills, R"({ "qty": "50" })"}}));
  auto initiator = run.initiator();
  const auto taken = new_order("L1", kIoc);
  const auto refused = new_order("L2", kIoc);
  REQUIRE(initiator->send(taken));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(taken));
  REQUIRE(initiator->send(refused));
  REQUIRE(initiator->wait_app(3, kTimeout));
  REQUIRE(initiator->send(refused));
  REQUIRE(initiator->wait_app(4, kTimeout));
  REQUIRE(initiator->logout(kTimeout));
  run.finish();
  initiator->stop();

  CHECK(lines(*initiator)
        == Lines{"8 0/0 L1 cum 0 leaves 100", "8 F/2 L1 cum 100 leaves 0", "8 8/8 L2 r99 no_matching_script",
                 "8 8/8 L2 r99 no_matching_script"});
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(bindings(run, summary) == Lines{"fills<-L1"});
  CHECK(summary.at("unmatched_orders").at("count") == 2);
  for (const std::size_t n : {0U, 1U}) {
    CHECK(refusals(summary, n) == Lines{"waits: time_in_force_conflict", "spare: field_mismatch"});
  }
  CHECK(read_json(run.out() / "broker_state.json").at("orders").size() == 1);
}

TEST_CASE("TimeInForce: with end_run such an order ends the run, and the headline says why", "[serve][tif]") {
  const auto tif = GENERATE(as<std::string>{}, kIoc, kFok);
  INFO("TimeInForce " << tif);
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({{"waits", kWaitsForCancel}}, R"(, "unmatched_orders": "end_run")"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1", tif)));
  REQUIRE(initiator->wait_app(1, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  CHECK(lines(*initiator) == Lines{"8 8/8 L1 r99 no_matching_script"});
  CHECK(outcome.termination == Termination::ended_by_policy);
  CHECK(outcome.status == Status::error);
  INFO(outcome.summary);
  CHECK(contains(outcome.summary, "step 2 (expect)"));
}

// The end of an IOC order is the broker's: with a script that fits, the client
// only listens, also when everything is late.
TEST_CASE("TimeInForce: an IOC order ends without any request from the client", "[serve][tif]") {
  const auto match = GENERATE(as<std::string>{}, R"({ "qty": "100" })", R"({ "qty": "100", "tif": "ioc" })");
  INFO("match " << match);
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({{"waits", kWaitsForCancel},
                            {"in_part", R"({ "ack": {}, "after_ms": 300 }, { "trade": { "qty": "40", "px": "100.00" }, "after_ms": 300 },
                               { "cancel": { "text": "rest canceled" }, "after_ms": 300 })",
                             match}}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1", kIoc)));
  REQUIRE(initiator->wait_app(3, kTimeout));
  REQUIRE(initiator->logout(kTimeout));
  run.finish();
  initiator->stop();

  CHECK(lines(*initiator)
        == Lines{"8 0/0 L1 cum 0 leaves 100", "8 F/1 L1 cum 40 leaves 60", "8 4/4 L1 cum 40 leaves 0"});
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(bindings(run, summary) == Lines{"in_part<-L1"});
  CHECK(read_json(run.out() / "broker_state.json").at("orders").at(0).at("time_in_force") == "ioc");
}

// Sent back to back, before any answer: each order is judged by its own
// TimeInForce, whatever the other's.
TEST_CASE("TimeInForce: orders in flight together each get the script that suits them", "[serve][tif]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({{"waits", kWaitsForCancel}, {"in_part", kFillsInPart}, {"whole", kFills}, {"also_waits", kWaitsForCancel}}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("F1", kFok)));
  REQUIRE(initiator->send(new_order("D1", kDay)));
  REQUIRE(initiator->send(new_order("I1", kIoc)));
  REQUIRE(initiator->send(new_order("G1", kGtc)));
  REQUIRE(initiator->wait_app(9, kTimeout)); // 2 for F1, 3 for I1, 2 each for D1 and G1
  REQUIRE(initiator->send(cancel("D2", "D1")));
  REQUIRE(initiator->send(cancel("G2", "G1")));
  REQUIRE(initiator->wait_app(11, kTimeout));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  CHECK(outcome.status == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(bindings(run, summary) == Lines{"whole<-F1", "waits<-D1", "in_part<-I1", "also_waits<-G1"});
  auto got = lines(*initiator);
  std::ranges::sort(got);
  Lines expected{"8 0/0 F1 cum 0 leaves 100", "8 F/2 F1 cum 100 leaves 0", "8 0/0 I1 cum 0 leaves 100",
                 "8 F/1 I1 cum 40 leaves 60", "8 4/4 I1 cum 40 leaves 0",  "8 0/0 D1 cum 0 leaves 100",
                 "8 F/1 D1 cum 40 leaves 60", "8 4/4 D2 cum 40 leaves 0",  "8 0/0 G1 cum 0 leaves 100",
                 "8 F/1 G1 cum 40 leaves 60", "8 4/4 G2 cum 40 leaves 0"};
  std::ranges::sort(expected);
  CHECK(got == expected);
}

// A documented limit: TimeInForce in a replace is not applied. The order keeps
// the one it came with, in what the broker does and in its book.
TEST_CASE("TimeInForce: a replace does not change it", "[serve][tif]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, scenario_of({{"waits", kWaitsForBoth}}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1", kDay)));
  REQUIRE(initiator->wait_app(1, kTimeout));
  auto request = replace("L2", "L1");
  request.setField(FIX::FIELD::TimeInForce, kIoc);
  REQUIRE(initiator->send(request));
  REQUIRE(initiator->wait_app(3, kTimeout));
  REQUIRE(initiator->send(cancel("L3", "L2"))); // the order still works: an IOC order would have ended by itself
  REQUIRE(initiator->wait_app(4, kTimeout));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  CHECK(lines(*initiator)
        == Lines{"8 0/0 L1 cum 0 leaves 100", "8 5/0 L2 cum 0 leaves 100", "8 F/1 L2 cum 40 leaves 60",
                 "8 4/4 L3 cum 40 leaves 0"});
  CHECK(outcome.status == Status::pass);
  CHECK(read_json(run.out() / "broker_state.json").at("orders").at(0).at("time_in_force") == "day");
}

// Nothing changes for an order that may stay working.
TEST_CASE("TimeInForce: a Day, GTC or unmarked order still takes a script that waits", "[serve][tif]") {
  const auto tif = GENERATE(as<std::string>{}, kAbsent, kDay, kGtc);
  const bool cancels = GENERATE(true, false);
  INFO("TimeInForce '" << tif << "', the client " << (cancels ? "cancels" : "replaces"));
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({{"waits", cancels ? kWaitsForCancel : kWaitsForReplace}, {"fills", kFills, R"({ "qty": "50" })"}}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1", tif)));
  REQUIRE(initiator->wait_app(cancels ? 2 : 1, kTimeout));
  REQUIRE((cancels ? initiator->send(cancel("L2", "L1")) : initiator->send(replace("L2", "L1"))));
  REQUIRE(initiator->wait_app(3, kTimeout));
  REQUIRE(initiator->send(new_order("M1", tif, "50")));
  REQUIRE(initiator->wait_app(5, kTimeout));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  auto expected = cancels ? Lines{"8 0/0 L1 cum 0 leaves 100", "8 F/1 L1 cum 40 leaves 60", "8 4/4 L2 cum 40 leaves 0"}
                          : Lines{"8 0/0 L1 cum 0 leaves 100", "8 5/0 L2 cum 0 leaves 100", "8 F/2 L2 cum 100 leaves 0"};
  expected.insert(expected.end(), {"8 0/0 M1 cum 0 leaves 50", "8 F/2 M1 cum 50 leaves 0"});
  CHECK(lines(*initiator) == expected);
  CHECK(outcome.status == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(bindings(run, summary) == Lines{"waits<-L1", "fills<-M1"});
  CHECK(summary.at("client_expectations").at("status") == "pass");
}

} // namespace faulthex::test
