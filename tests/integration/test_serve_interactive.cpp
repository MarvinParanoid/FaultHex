// M1.2: the interactive order lifecycle end to end. A serve run with a
// scenario on its own thread, a QuickFIX initiator on loopback that plays the
// client's part (cancel, replace, repeat, disconnect), and the artifacts the
// run leaves. Every number a test checks is worked out in the test from the
// scenario, not read back from the broker. Synthetic identifiers only.

#include "json_text.hpp"
#include "serve_harness.hpp"

#include <quickfix/FixFields.h>
#include <quickfix/fix44/NewOrderSingle.h>
#include <quickfix/fix44/OrderCancelReplaceRequest.h>
#include <quickfix/fix44/OrderCancelRequest.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <fstream>
#include <string>
#include <vector>

namespace faulthex::test {
namespace {

using namespace std::chrono_literals;

FIX44::NewOrderSingle limit_order(const std::string &cl, const std::string &qty, const std::string &px,
                                  const std::string &side = "1") {
  auto order = synthetic_order(cl, "SYNX", qty);
  order.removeField(FIX::FIELD::TimeInForce);
  order.removeField(FIX::FIELD::ExecInst);
  order.setField(FIX::FIELD::Side, side);
  order.setField(FIX::FIELD::OrdType, "2");
  order.setField(FIX::FIELD::Price, px);
  return order;
}

FIX44::NewOrderSingle market_order(const std::string &cl, const std::string &qty) {
  auto order = synthetic_order(cl, "SYNX", qty);
  order.removeField(FIX::FIELD::TimeInForce);
  order.removeField(FIX::FIELD::ExecInst);
  return order;
}

FIX44::OrderCancelRequest cancel_of(const std::string &orig, const std::string &cl, const std::string &qty = "100",
                                    const std::string &side = "1") {
  FIX44::OrderCancelRequest m;
  m.setField(FIX::FIELD::OrigClOrdID, orig);
  m.setField(FIX::FIELD::ClOrdID, cl);
  m.setField(FIX::FIELD::Symbol, "SYNX");
  m.setField(FIX::FIELD::Side, side);
  m.setField(FIX::FIELD::TransactTime, FIX::UtcTimeStampConvertor::convert(FIX::UtcTimeStamp::now(), 3));
  m.setField(FIX::FIELD::OrderQty, qty);
  return m;
}

FIX44::OrderCancelReplaceRequest replace_of(const std::string &orig, const std::string &cl, const std::string &qty,
                                            const std::string &px, const std::string &side = "1") {
  FIX44::OrderCancelReplaceRequest m;
  m.setField(FIX::FIELD::OrigClOrdID, orig);
  m.setField(FIX::FIELD::ClOrdID, cl);
  m.setField(FIX::FIELD::Symbol, "SYNX");
  m.setField(FIX::FIELD::Side, side);
  m.setField(FIX::FIELD::TransactTime, FIX::UtcTimeStampConvertor::convert(FIX::UtcTimeStamp::now(), 3));
  m.setField(FIX::FIELD::OrderQty, qty);
  m.setField(FIX::FIELD::OrdType, px.empty() ? "1" : "2");
  if (!px.empty()) {
    m.setField(FIX::FIELD::Price, px);
  }
  m.setField(FIX::FIELD::HandlInst, "1");
  return m;
}

std::string tag(const FIX::Message &m, int t) { return tag_text(m, t); }
std::string type_of(const FIX::Message &m) { return m.getHeader().getField(FIX::FIELD::MsgType); }

/// Application messages the initiator received, in order: 8 and 9.
std::vector<FIX::Message> answers(const SyntheticInitiator &initiator) {
  std::vector<FIX::Message> out;
  for (const auto &m : initiator.received()) {
    const auto t = type_of(m);
    if (t == "8" || t == "9" || t == "j") {
      out.push_back(m);
    }
  }
  return out;
}

/// The initiator keeps only application messages, and receives no other
/// kind than 8, 9 and j here. (wait()'s predicate runs under the
/// initiator's lock, so it cannot call answers().)
bool wait_answers(SyntheticInitiator &initiator, std::size_t n) { return initiator.wait_app(n, kTimeout); }

/// "8:0/0", "8:F/1", "9:r3" -- the shape of the conversation, for one CHECK.
std::string shape(const std::vector<FIX::Message> &ms) {
  std::string out;
  for (const auto &m : ms) {
    if (!out.empty()) {
      out += " ";
    }
    const auto t = type_of(m);
    if (t == "8") {
      out += std::format("8:{}/{}", tag(m, 150), tag(m, 39));
    } else if (t == "9") {
      out += std::format("9:r{}/{}", tag(m, 102), tag(m, 39));
    } else {
      out += "j";
    }
  }
  return out;
}

const json &expectation(const json &summary, std::size_t i = 0) {
  const auto &listed = summary.at("client_expectations").at("listed");
  REQUIRE(listed.size() > i);
  return listed.at(i);
}

/// `End::await_initiator`: after the observation window the broker waits for
/// the client's Logout instead of logging out itself. A test that sends a
/// request after every script has settled needs it: with the broker's Logout,
/// a request that reaches the broker after the window is not answered (F-M56),
/// so the test would race the window.
enum class End { broker, await_initiator };

std::string scenario_one(std::string_view steps, std::string_view match = R"({ "qty": "100" })",
                         int after_last_ms = 200, End end = End::broker) {
  return std::format(R"({{ "schema": "faulthex.scenario/1", "name": "m12-test",
    "orders": [ {{ "id": "o1", "match": {}, "steps": [ {} ] }} ],
    "end": {{ "after_last_step_ms": {}{} }} }})",
                     match, steps, after_last_ms,
                     end == End::await_initiator ? R"(, "logout": "await_initiator")" : "");
}

/// What a test needs to tell apart why an expected answer did not come
/// (F-M56): the answers the initiator holds, its session state, and -- after
/// the run is finished -- the verdict, the termination and the run's own
/// timeline of requests, rejects, the end window and the Logout. Synthetic
/// identifiers only; no Text(58) is printed.
std::string explain_missing_answer(ServeRun &run, SyntheticInitiator &initiator, std::size_t expected) {
  std::string out = std::format("expected {} answers; ", expected);
  const auto held = answers(initiator);
  out += std::format("initiator holds {}: '{}'; logouts seen {}\n", held.size(), shape(held), initiator.logouts());
  const auto &outcome = run.finish();
  out += std::format("run status {}\n", experiment::to_string(outcome.status));
  try {
    const auto summary = read_json(run.out() / "summary.json");
    out += std::format("termination {}\n", summary.at("termination").dump());
    for (const auto &r : summary.at("requests").at("listed")) {
      out += std::format("request {} at {} ms: route {}, decision {}\n", r.at("msg_type").dump(),
                         r.at("received_ms").dump(), r.at("route").dump(), r.at("decision").dump());
    }
  } catch (const std::exception &e) {
    out += std::format("summary.json unreadable: {}\n", e.what());
  }
  std::ifstream events(run.out() / "events.jsonl");
  for (std::string line; std::getline(events, line);) {
    const auto e = json::parse(line, nullptr, false);
    if (e.is_discarded()) {
      continue;
    }
    const auto type = e.value("type", std::string{});
    static constexpr std::string_view kept[] = {
        "report_sent", "expectation_activated", "request_received", "request_held", "cancel_reject_sent",
        "expectation_met", "expectation_failed", "scenario_settled", "observation_window_elapsed",
        "broker_logout_requested", "session_message", "session_closed"};
    if (std::ranges::find(kept, type) != std::end(kept)) {
      out += std::format("  {:>6} ms {}\n", e.value("elapsed_ms", -1), type);
    }
  }
  return out;
}

/// wait_answers() for a step whose answer the test cannot do without: on a
/// timeout the reason goes with the failed REQUIRE.
#define REQUIRE_ANSWERS(run, initiator, n)                                                                   \
  do {                                                                                                       \
    const bool got_answers_ = wait_answers(*(initiator), (n));                                               \
    if (!got_answers_) {                                                                                     \
      UNSCOPED_INFO(explain_missing_answer((run), *(initiator), (n)));                                       \
    }                                                                                                        \
    REQUIRE(got_answers_);                                                                                   \
  } while (false)

} // namespace

// UC01 / S19: a working order cancelled at the client's request.
TEST_CASE("interactive S19: the client cancels a working order", "[serve][interactive][m1.2]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 10000 } },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-19-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 1));
  REQUIRE(initiator->send(cancel_of("SYN-19-A", "SYN-19-B")));
  REQUIRE(wait_answers(*initiator, 2));
  const auto &outcome = run.finish();
  initiator->stop();

  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 8:4/4");
  CHECK(tag(ms[1], 11) == "SYN-19-B");
  CHECK(tag(ms[1], 41) == "SYN-19-A");
  CHECK(tag(ms[1], 14) == "0");
  CHECK(tag(ms[1], 151) == "0");
  CHECK(tag(ms[1], 37) == tag(ms[0], 37));
  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.status == Status::pass);

  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("status") == "pass");
  CHECK(summary.at("client_expectations").at("status") == "pass");
  CHECK(expectation(summary).at("result") == "met");
  CHECK(summary.at("scenario").at("outcome") == "completed");
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &order = state.at("orders").at(0);
  CHECK(order.at("status") == "Canceled");
  CHECK(order.at("cl_ord_id") == "SYN-19-B");
}

// UC02 / S20 and F-M48 (the correct side): the cancel is sent as soon as the
// partial fill arrives -- possibly before the runner has activated the
// expectation; it is held and then meets it.
TEST_CASE("interactive S20: a cancel sent on receipt of the partial fill meets the expectation",
          "[serve][interactive][m1.2][f-m48]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "after_ms": 300 },
                               { "expect": { "request": "cancel", "within_ms": 10000 } },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-20-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 2));
  REQUIRE(initiator->send(cancel_of("SYN-20-A", "SYN-20-B")));
  REQUIRE(wait_answers(*initiator, 3));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 8:F/1 8:4/4");
  CHECK(tag(ms[2], 14) == "40");
  CHECK(tag(ms[2], 151) == "0");
  CHECK(tag(ms[2], 6) == "100.000000");
  CHECK(outcome.status == Status::pass);
}

// F-M48: a cancel sent right after New, before the partial fill was handed to
// the FIX engine, must not satisfy an expectation placed after that fill.
TEST_CASE("interactive F-M48: a cancel sent before the partial fill does not meet a later expectation",
          "[serve][interactive][m1.2][f-m48]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "after_ms": 1500 },
                               { "expect": { "request": "cancel", "within_ms": 10000 } },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-48-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 1));
  REQUIRE(initiator->send(cancel_of("SYN-48-A", "SYN-48-B")));
  REQUIRE(wait_answers(*initiator, 2));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  // The early cancel is refused; the trade planned after it is not executed.
  CHECK(shape(ms) == "8:0/0 9:r2/0");
  CHECK(tag(ms[1], 58) == "scenario_request_before_expected_point");
  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.status == Status::fail);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("status") == "fail");
  CHECK(summary.at("failure").at("kind") == "client_expectation");
  CHECK(expectation(summary).at("result") == "premature");
  CHECK(summary.at("scenario").at("outcome") == "completed_with_failed_expectations");
}

// The same for Replace.
TEST_CASE("interactive F-M48: a replace sent before the partial fill does not meet a later expectation",
          "[serve][interactive][m1.2][f-m48]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "30", "px": "100.00" }, "after_ms": 1500 },
                               { "expect": { "request": "replace", "within_ms": 10000 } },
                               { "accept_replace": {} },
                               { "trade": { "qty": "rest", "px": "limit" } })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-48R-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 1));
  REQUIRE(initiator->send(replace_of("SYN-48R-A", "SYN-48R-B", "80", "100.00")));
  REQUIRE(wait_answers(*initiator, 2));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(shape(answers(*initiator)) == "8:0/0 9:r2/0");
  CHECK(outcome.status == Status::fail);
}

namespace {

/// The run's journal, in order; where an event type first appears (-1 if
/// never), and how often it appears.
std::vector<json> journal(const ServeRun &run) { return read_events(run.out() / "events.jsonl"); }

std::ptrdiff_t position_of(const std::vector<json> &events, std::string_view type) {
  const auto at = std::ranges::find_if(events, [&](const json &e) { return e.value("type", std::string{}) == type; });
  return at == events.end() ? -1 : at - events.begin();
}

std::ptrdiff_t count_of(const std::vector<json> &events, std::string_view type) {
  return std::ranges::count_if(events, [&](const json &e) { return e.value("type", std::string{}) == type; });
}

/// F-M82: the request was held at the point O3 names -- registered after the
/// report before the expect was handed to the engine, before the expect became
/// active -- and decided once, when it activated. Proven from the run's own
/// records (registration times and the journal), not from the client's clock.
void check_held_then_met(const ServeRun &run, const json &summary) {
  const auto &e = expectation(summary);
  CHECK(e.at("result") == "met");
  CHECK(e.at("held_before_activation") == true);
  const auto &requests = summary.at("requests");
  REQUIRE(requests.at("count") == 1); // one request, handled once
  const auto &r = requests.at("listed").at(0);
  CHECK(r.at("decision") == "consumed");
  CHECK(r.at("route") == "valid");
  CHECK(e.at("observed").at("received_ms") == r.at("received_ms"));
  CHECK(r.at("received_ms").get<std::int64_t>() <= e.at("activated_ms").get<std::int64_t>());
  const auto events = journal(run);
  const auto received = position_of(events, "request_received");
  const auto held = position_of(events, "request_held");
  const auto activated = position_of(events, "expectation_activated");
  const auto met = position_of(events, "expectation_met");
  CHECK(count_of(events, "request_received") == 1);
  CHECK(count_of(events, "request_held") == 1);
  CHECK(count_of(events, "cancel_reject_sent") == 0); // no premature reject
  REQUIRE(received >= 0);
  REQUIRE(activated >= 0);
  CHECK(received < held);
  CHECK(held < activated);
  CHECK(activated < met);
  CHECK(events.at(static_cast<std::size_t>(activated)).at("context").at("held_request") == true);
}

} // namespace

// F-M82 (O3, F-M48, the correct side made observable): a correct cancel sent
// as soon as the partial fill arrives, while the expect is still 2 s from
// becoming active, is held and meets it when it activates. S20 sends the same
// cancel, but its expect activates at once, so there the cancel is almost
// never early; the delay on the expect here makes "early" certain for any
// client that answers the fill within 2 s.
TEST_CASE("interactive F-M82: a cancel sent before its expect is active is held and meets it",
          "[serve][interactive][m1.2][f-m48][f-m82]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" } },
                               { "expect": { "request": "cancel", "within_ms": 10000 }, "after_ms": 2000 },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-82C-A", "100", "100.00")));
  REQUIRE_ANSWERS(run, initiator, 2);
  REQUIRE(initiator->send(cancel_of("SYN-82C-A", "SYN-82C-B")));
  REQUIRE_ANSWERS(run, initiator, 3);
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 8:F/1 8:4/4");
  CHECK(tag(ms[2], 11) == "SYN-82C-B");
  CHECK(tag(ms[2], 41) == "SYN-82C-A");
  CHECK(tag(ms[2], 37) == tag(ms[0], 37));
  CHECK(tag(ms[2], 14) == "40"); // the fill before the cancel, and nothing else
  CHECK(tag(ms[2], 151) == "0");
  CHECK(tag(ms[2], 6) == "100.000000");
  CHECK(outcome.status == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  check_held_then_met(run, summary);
  CHECK(summary.at("scenario").at("outcome") == "completed");
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &order = state.at("orders").at(0);
  CHECK(order.at("status") == "Canceled");
  CHECK(order.at("cl_ord_id") == "SYN-82C-B");
  CHECK(order.at("cum_qty") == 40);
  CHECK(order.at("trades").size() == 1);
}

// F-M82: the same for a replace, sent as soon as New arrives.
TEST_CASE("interactive F-M82: a replace sent before its expect is active is held and meets it",
          "[serve][interactive][m1.2][f-m48][f-m82]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "replace", "qty": "100", "limit_px": "101.00", "within_ms": 10000 },
                                 "after_ms": 2000 },
                               { "accept_replace": {} },
                               { "trade": { "qty": "rest", "px": "limit" } })",
                            R"({ "ord_type": "limit", "qty": "100", "limit_px": "100.00" })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-82R-A", "100", "100.00")));
  REQUIRE_ANSWERS(run, initiator, 1);
  REQUIRE(initiator->send(replace_of("SYN-82R-A", "SYN-82R-B", "100", "101.00")));
  REQUIRE_ANSWERS(run, initiator, 3);
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 8:5/0 8:F/2");
  CHECK(tag(ms[1], 11) == "SYN-82R-B");
  CHECK(tag(ms[1], 41) == "SYN-82R-A");
  CHECK(tag(ms[1], 37) == tag(ms[0], 37));
  CHECK(tag(ms[1], 44) == "101.00");
  CHECK(tag(ms[1], 14) == "0"); // nothing executed before the replace
  CHECK(tag(ms[2], 31) == "101.00");
  CHECK(tag(ms[2], 14) == "100");
  CHECK(tag(ms[2], 6) == "101.000000");
  CHECK(outcome.status == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  check_held_then_met(run, summary);
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &order = state.at("orders").at(0);
  CHECK(order.at("status") == "Filled");
  CHECK(order.at("cl_ord_id") == "SYN-82R-B");
  CHECK(order.at("versions").size() == 2);
  CHECK(order.at("trades").size() == 1);
}

// UC03 / S21: the broker refuses the cancel; the order then fills.
TEST_CASE("interactive S21: a refused cancel leaves the order working", "[serve][interactive][m1.2]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 10000 } },
                               { "reject_cancel": {} },
                               { "trade": { "qty": "rest", "px": "limit" }, "after_ms": 100 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-21-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 1));
  REQUIRE(initiator->send(cancel_of("SYN-21-A", "SYN-21-B")));
  REQUIRE(wait_answers(*initiator, 3));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 9:r2/0 8:F/2");
  CHECK(tag(ms[1], 11) == "SYN-21-B");
  CHECK(tag(ms[1], 41) == "SYN-21-A");
  CHECK(tag(ms[1], 434) == "1");
  CHECK(tag(ms[2], 11) == "SYN-21-A"); // the refused request never became the order's ClOrdID
  CHECK(outcome.status == Status::pass);
}

// UC04 / S22: a trade while the cancel is pending carries OrdStatus 6.
TEST_CASE("interactive S22: a trade during Pending Cancel, then Canceled", "[serve][interactive][m1.2]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "after_ms": 100 },
                               { "expect": { "request": "cancel", "within_ms": 10000 } },
                               { "pending_cancel": {} },
                               { "trade": { "qty": "20", "px": "101.00" }, "after_ms": 100 },
                               { "accept_cancel": {}, "after_ms": 100 })",
                            R"({ "ord_type": "market", "qty": "100" })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(market_order("SYN-22-A", "100")));
  REQUIRE(wait_answers(*initiator, 2));
  REQUIRE(initiator->send(cancel_of("SYN-22-A", "SYN-22-B")));
  REQUIRE(wait_answers(*initiator, 5));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 8:F/1 8:6/6 8:F/6 8:4/4");
  CHECK(tag(ms[2], 11) == "SYN-22-B");
  CHECK(tag(ms[2], 41) == "SYN-22-A");
  CHECK(tag(ms[3], 11) == "SYN-22-A"); // a trade is reported under the order's current ClOrdID
  CHECK_FALSE(ms[3].isSetField(41));
  CHECK(tag(ms[3], 14) == "60");
  CHECK(tag(ms[3], 151) == "40");
  CHECK(tag(ms[4], 14) == "60");
  CHECK(tag(ms[4], 151) == "0");
  CHECK(tag(ms[4], 6) == "100.333333"); // (40*100 + 20*101) / 60
  CHECK(outcome.status == Status::pass);
}

// UC07 / S23 and UC17: replace to a new price, pinned in the expectation.
TEST_CASE("interactive S23: a replace to a new price, then filled at it", "[serve][interactive][m1.2]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "replace", "qty": "100", "limit_px": "101.00", "within_ms": 10000 } },
                               { "accept_replace": {} },
                               { "trade": { "qty": "rest", "px": "limit" }, "after_ms": 100 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-23-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 1));
  REQUIRE(initiator->send(replace_of("SYN-23-A", "SYN-23-B", "100", "101.0000"))); // F-M32: four decimals
  REQUIRE(wait_answers(*initiator, 3));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 8:5/0 8:F/2");
  CHECK(tag(ms[1], 11) == "SYN-23-B");
  CHECK(tag(ms[1], 41) == "SYN-23-A");
  CHECK(tag(ms[1], 44) == "101.00");
  CHECK(tag(ms[2], 11) == "SYN-23-B");
  CHECK(tag(ms[2], 31) == "101.00");
  CHECK(tag(ms[2], 6) == "101.000000");
  CHECK(outcome.status == Status::pass);
}

// UC17: a replace with another quantity than the one the scenario pinned.
TEST_CASE("interactive: a replace with the wrong quantity fails the expectation at once", "[serve][interactive][m1.2]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "after_ms": 100 },
                               { "expect": { "request": "replace", "qty": "150", "within_ms": 10000 } },
                               { "accept_replace": {} },
                               { "trade": { "qty": "rest", "px": "limit" } })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-QX-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 2));
  // The leaves (110) instead of the new total (150): a classic client bug.
  REQUIRE(initiator->send(replace_of("SYN-QX-A", "SYN-QX-B", "110", "100.00")));
  REQUIRE(wait_answers(*initiator, 3));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 8:F/1 9:r2/1");
  CHECK(tag(ms[2], 434) == "2");
  CHECK(tag(ms[2], 58) == "scenario_expectation_mismatch");
  CHECK(outcome.status == Status::fail);
  const auto summary = read_json(run.out() / "summary.json");
  const auto &e = expectation(summary);
  CHECK(e.at("result") == "mismatch");
  CHECK(e.at("mismatch") == json::array({"qty"}));
  CHECK(e.at("observed").at("qty") == "110");
  CHECK(e.at("expected").at("qty") == "150");
  CHECK(e.at("cum_qty") == 40);
  CHECK(e.at("leaves_qty") == 60);
}

// UC11 / S25: a trade while the replace is pending runs on the old terms.
TEST_CASE("interactive S25: a trade during Pending Replace keeps the old terms", "[serve][interactive][m1.2]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "after_ms": 100 },
                               { "expect": { "request": "replace", "qty": "150", "limit_px": "101.00", "within_ms": 10000 } },
                               { "pending_replace": {} },
                               { "trade": { "qty": "20", "px": "limit" }, "after_ms": 100 },
                               { "accept_replace": {}, "after_ms": 100 },
                               { "trade": { "qty": "rest", "px": "limit" }, "after_ms": 100 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-25-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 2));
  REQUIRE(initiator->send(replace_of("SYN-25-A", "SYN-25-B", "150", "101.00")));
  REQUIRE(wait_answers(*initiator, 6));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 8:F/1 8:E/E 8:F/E 8:5/1 8:F/2");
  // During Pending Replace: the old ClOrdID, OrderQty and limit.
  CHECK(tag(ms[3], 11) == "SYN-25-A");
  CHECK(tag(ms[3], 38) == "100");
  CHECK(tag(ms[3], 31) == "100.00");
  CHECK(tag(ms[3], 14) == "60");
  CHECK(tag(ms[3], 151) == "40");
  // Replaced: the new total, the executed quantity kept.
  CHECK(tag(ms[4], 11) == "SYN-25-B");
  CHECK(tag(ms[4], 41) == "SYN-25-A");
  CHECK(tag(ms[4], 38) == "150");
  CHECK(tag(ms[4], 14) == "60");
  CHECK(tag(ms[4], 151) == "90");
  CHECK(tag(ms[5], 31) == "101.00");
  CHECK(tag(ms[5], 14) == "150");
  CHECK(tag(ms[5], 6) == "100.600000"); // (4000 + 2000 + 9090) / 150
  CHECK(outcome.status == Status::pass);
}

// UC10 / S26: a refused replace; the order keeps its ClOrdID and terms.
TEST_CASE("interactive S26: a refused replace keeps the old ClOrdID and terms", "[serve][interactive][m1.2]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "after_ms": 100 },
                               { "expect": { "request": "replace", "within_ms": 10000 } },
                               { "reject_replace": {} },
                               { "trade": { "qty": "rest", "px": "limit" }, "after_ms": 100 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-26-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 2));
  REQUIRE(initiator->send(replace_of("SYN-26-A", "SYN-26-B", "150", "101.00")));
  REQUIRE(wait_answers(*initiator, 4));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 8:F/1 9:r2/1 8:F/2");
  CHECK(tag(ms[2], 434) == "2");
  CHECK(tag(ms[2], 11) == "SYN-26-B");
  CHECK(tag(ms[2], 41) == "SYN-26-A");
  CHECK(tag(ms[3], 11) == "SYN-26-A");
  CHECK(tag(ms[3], 38) == "100");
  CHECK(tag(ms[3], 31) == "100.00");
  CHECK(tag(ms[3], 6) == "100.000000");
  CHECK(outcome.status == Status::pass);
}

// UC06 / S27: the order fills while the cancel is pending; the fill carries
// OrdStatus 6, and the cancel is refused as too late with OrdStatus 2.
TEST_CASE("interactive S27: filled during Pending Cancel, the cancel refused too late",
          "[serve][interactive][m1.2]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "after_ms": 100 },
                               { "expect": { "request": "cancel", "within_ms": 10000 } },
                               { "pending_cancel": {} },
                               { "trade": { "qty": "rest", "px": "limit" }, "after_ms": 100 },
                               { "reject_cancel": { "reason": "too_late" }, "after_ms": 100 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-27-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 2));
  REQUIRE(initiator->send(cancel_of("SYN-27-A", "SYN-27-B")));
  REQUIRE(wait_answers(*initiator, 5));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 8:F/1 8:6/6 8:F/6 9:r0/2");
  CHECK(tag(ms[3], 14) == "100");
  CHECK(tag(ms[3], 151) == "0");
  CHECK(outcome.status == Status::pass);
}

// UC05 / S28, F-M50: a second cancel while one is pending is refused (102=3)
// without disturbing the first; the exact repeat of the first is ignored;
// a cancel after the order is done is too late; none consumes a step.
TEST_CASE("interactive S28: repeated and competing cancels", "[serve][interactive][m1.2][f-m50]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "after_ms": 100 },
                               { "expect": { "request": "cancel", "within_ms": 10000 } },
                               { "pending_cancel": {} },
                               { "accept_cancel": {}, "after_ms": 1500 })",
                            R"({ "qty": "100" })", 200, End::await_initiator));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-28-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 2));
  auto first = cancel_of("SYN-28-A", "SYN-28-B");
  REQUIRE(initiator->send(first));
  REQUIRE(wait_answers(*initiator, 3)); // Pending Cancel
  auto repeat = first;
  repeat.getHeader().setField(FIX::FIELD::PossResend, "Y");
  REQUIRE(initiator->send(repeat));                                  // ignored
  REQUIRE(initiator->send(cancel_of("SYN-28-A", "SYN-28-C")));       // competing: 102=3
  REQUIRE(wait_answers(*initiator, 5));
  // After Canceled: too late. The scenario has settled; the broker waits for
  // the client's Logout, so the answer does not race the window (F-M56).
  REQUIRE(initiator->send(cancel_of("SYN-28-B", "SYN-28-D")));
  REQUIRE_ANSWERS(run, initiator, 6);
  // Log out once the window is over: a hold completes only if the session is
  // still up at its end, and the initiator's Logout leaves on its own timer.
  REQUIRE(run.wait_printed("waiting for the initiator's Logout"));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 8:F/1 8:6/6 9:r3/6 8:4/4 9:r0/4");
  CHECK(tag(ms[3], 11) == "SYN-28-C");
  CHECK(tag(ms[4], 11) == "SYN-28-B"); // the first request, intact
  CHECK(tag(ms[4], 14) == "40");
  CHECK(outcome.status == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  std::size_t repeats = 0;
  for (const auto &r : summary.at("requests").at("listed")) {
    repeats += r.at("route") == "duplicate_delivery" ? 1U : 0U;
  }
  CHECK(repeats == 1);
  // F-M81: the competing cancel was handled, and refused for a stated reason.
  // The one after Canceled keeps the general line. The JSON counts both.
  CHECK(outcome.warnings
        == std::vector<std::string>{
            "1 message(s) the scenario does not handle arrived (summary.json: unexpected)",
            "1 request(s) refused because an earlier cancel or replace of the same order was still unresolved "
            "(CxlRejReason 3; summary.json: unexpected)"});
  CHECK(summary.at("warnings") == json(outcome.warnings));
  CHECK(summary.at("unexpected").at("count") == 2);
}

// F-M51 / S29: two orders alike in everything but ClOrdID, both waiting; the
// client answers them in the reverse order; trades run on both while their
// requests are pending.
TEST_CASE("interactive S29: two alike orders, requests in reverse order, trades while pending",
          "[serve][interactive][m1.2][f-m51]") {
  const std::string text = R"({ "schema": "faulthex.scenario/1", "name": "two-orders",
    "orders": [
      { "id": "a", "match": { "qty": "100" }, "steps": [
        { "ack": {} },
        { "expect": { "request": "cancel", "within_ms": 10000 } },
        { "pending_cancel": {} },
        { "trade": { "qty": "30", "px": "limit" }, "after_ms": 100 },
        { "accept_cancel": {}, "after_ms": 100 } ] },
      { "id": "b", "match": { "qty": "100" }, "steps": [
        { "ack": {} },
        { "expect": { "request": "replace", "qty": "60", "within_ms": 10000 } },
        { "pending_replace": {} },
        { "trade": { "qty": "20", "px": "limit" }, "after_ms": 100 },
        { "accept_replace": {}, "after_ms": 100 },
        { "trade": { "qty": "rest", "px": "limit" }, "after_ms": 100 } ] } ],
    "end": { "after_last_step_ms": 200 } })";
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, text);
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-29-A", "100", "100.00")));
  REQUIRE(initiator->send(limit_order("SYN-29-B", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 2));
  REQUIRE(initiator->send(replace_of("SYN-29-B", "SYN-29-B2", "60", "100.00")));
  REQUIRE(initiator->send(cancel_of("SYN-29-A", "SYN-29-A2")));
  REQUIRE(wait_answers(*initiator, 9));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.status == Status::pass);
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &orders = state.at("orders");
  REQUIRE(orders.size() == 2);
  const auto &a = orders.at(0).at("script") == "a" ? orders.at(0) : orders.at(1);
  const auto &b = orders.at(0).at("script") == "b" ? orders.at(0) : orders.at(1);
  CHECK(a.at("status") == "Canceled");
  CHECK(a.at("cum_qty") == 30);
  CHECK(a.at("cl_ord_id") == "SYN-29-A2");
  CHECK(b.at("status") == "Filled");
  CHECK(b.at("order_qty") == 60);
  CHECK(b.at("cum_qty") == 60);
  CHECK(b.at("cl_ord_id") == "SYN-29-B2");
  CHECK(b.at("versions").size() == 2);
}

// UC18 / S30: the required cancel never comes; the window was observed whole.
TEST_CASE("interactive S30: a required cancel that is not sent fails", "[serve][interactive][m1.2]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 1000 } },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-30-A", "100", "100.00")));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(shape(answers(*initiator)) == "8:0/0");
  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.status == Status::fail);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("status") == "fail");
  CHECK(summary.at("simulator").at("status") == "pass");
  CHECK(summary.at("failure").at("kind") == "client_expectation");
  CHECK(expectation(summary).at("result") == "not_received");
  CHECK(expectation(summary).at("expected").at("within_ms") == 1000);
}

// UC16: a replace where a cancel was expected fails at once.
TEST_CASE("interactive: a replace where a cancel was expected fails at once", "[serve][interactive][m1.2]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 10000 } },
                               { "accept_cancel": {} })",
                            R"({ "qty": "100" })", 200, End::await_initiator));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-MM-A", "100", "100.00")));
  REQUIRE_ANSWERS(run, initiator, 1);
  REQUIRE(initiator->send(replace_of("SYN-MM-A", "SYN-MM-B", "100", "101.00")));
  REQUIRE_ANSWERS(run, initiator, 2);
  // A correct cancel afterwards does not undo the established failure. The
  // failure settles the scenario, so the broker waits for the client's Logout
  // and the cancel is answered whenever it comes (F-M56).
  REQUIRE(initiator->send(cancel_of("SYN-MM-A", "SYN-MM-C")));
  REQUIRE_ANSWERS(run, initiator, 3);
  // Log out once the window is over: a hold completes only if the session is
  // still up at its end, and the initiator's Logout leaves on its own timer.
  REQUIRE(run.wait_printed("waiting for the initiator's Logout"));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(shape(answers(*initiator)) == "8:0/0 9:r2/0 9:r99/0");
  CHECK(outcome.status == Status::fail);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(expectation(summary).at("result") == "mismatch");
  CHECK(expectation(summary).at("observed").at("request") == "replace");
}

// UC12/UC13 and F-M50: after a replace, a cancel naming the replaced (old)
// ClOrdID is a stale reference and fails the expectation.
TEST_CASE("interactive: a cancel naming the replaced ClOrdID is stale", "[serve][interactive][m1.2][f-m50]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "replace", "within_ms": 5000 } },
                               { "accept_replace": {} },
                               { "expect": { "request": "cancel", "within_ms": 5000 } },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-ST-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 1));
  REQUIRE(initiator->send(replace_of("SYN-ST-A", "SYN-ST-B", "100", "101.00")));
  REQUIRE(wait_answers(*initiator, 2));
  REQUIRE(initiator->send(cancel_of("SYN-ST-A", "SYN-ST-C")));
  REQUIRE(wait_answers(*initiator, 3));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 8:5/0 9:r99/0");
  CHECK(tag(ms[2], 58) == "stale_orig_cl_ord_id");
  CHECK(tag(ms[2], 41) == "SYN-ST-A");
  CHECK(outcome.status == Status::fail);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(expectation(summary, 1).at("result") == "mismatch");
  CHECK(expectation(summary, 1).at("observed").at("refers_to") == "earlier");
}

// F-M49: the connection is lost while the expectation is open.
TEST_CASE("interactive: a disconnect during the expectation is an ERROR, not a FAIL",
          "[serve][interactive][m1.2][f-m49]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 10000 } },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-DC-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 1));
  initiator->stop(); // no Logout
  const auto &outcome = run.finish();
  CHECK(outcome.status == Status::error);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("status") == "error");
  CHECK(expectation(summary).at("result") == "not_evaluated");
  CHECK(summary.at("client_expectations").at("status") == "not_evaluated");
}

// M1.1-P integration: a stop (Ctrl+C, SIGTERM) while the expectation is
// open. With patch 0007 the broker's Logout goes out at once; the open window
// is still not evaluated, never not_received, and the artifacts are written.
TEST_CASE("interactive: a stop during the expectation is an ERROR, not a FAIL",
          "[serve][interactive][m1.2][f-m49]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 10000 } },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-SP-A", "100", "100.00")));
  REQUIRE_ANSWERS(run, initiator, 1);
  REQUIRE(run.wait_printed("expecting a cancel request")); // the window is open
  run.request_stop();
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.status == Status::error);
  CHECK(outcome.termination == Termination::interrupted);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("status") == "error");
  CHECK_FALSE(summary.contains("failure"));
  CHECK(expectation(summary).at("result") == "not_evaluated");
  CHECK(summary.at("client_expectations").at("status") == "not_evaluated");
  CHECK(std::filesystem::exists(run.out() / "broker_state.json"));
}

// F-M49: a Logout while the expectation is open.
TEST_CASE("interactive: a Logout during the expectation is an ERROR", "[serve][interactive][m1.2][f-m49]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 10000 } },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-LO-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 1));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.status == Status::error);
  CHECK(outcome.termination == Termination::initiator_logout);
}

// F-M49: a request after the deadline: the failure stands, the late request is
// answered and listed.
TEST_CASE("interactive: a cancel after the deadline does not rescue the expectation", "[serve][interactive][m1.2]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 300 } },
                               { "accept_cancel": {} })",
                            R"({ "qty": "100" })", 1500, End::await_initiator));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-LT-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 1));
  REQUIRE(run.wait_printed("expectation failed"));
  REQUIRE(initiator->send(cancel_of("SYN-LT-A", "SYN-LT-B")));
  REQUIRE_ANSWERS(run, initiator, 2);
  // Log out once the window is over: a hold completes only if the session is
  // still up at its end, and the initiator's Logout leaves on its own timer.
  REQUIRE(run.wait_printed("waiting for the initiator's Logout"));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(shape(answers(*initiator)) == "8:0/0 9:r99/0");
  CHECK(outcome.status == Status::fail);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(expectation(summary).at("result") == "not_received");
}

// M1.1 compatibility: without any expect, a cancel request is answered
// exactly as before.
TEST_CASE("interactive: without expect a cancel request is answered as in M1.1", "[serve][interactive][m1.2]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} }, { "hold": {} })", R"({ "qty": "100" })", 1000, End::await_initiator));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-NE-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 1));
  // The hold settles the scenario at once: the cancel must not race the
  // window (F-M56).
  REQUIRE(initiator->send(cancel_of("SYN-NE-A", "SYN-NE-B")));
  REQUIRE_ANSWERS(run, initiator, 2);
  // Log out once the window is over: a hold completes only if the session is
  // still up at its end, and the initiator's Logout leaves on its own timer.
  REQUIRE(run.wait_printed("waiting for the initiator's Logout"));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 9:r99/0");
  CHECK(tag(ms[1], 58) == "cancel_requests_not_supported");
  CHECK(outcome.status == Status::pass);
  CHECK(outcome.warnings
        == std::vector<std::string>{"1 message(s) the scenario does not handle arrived (summary.json: unexpected)"});
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("client_expectations").at("status") == "none");
  CHECK_FALSE(summary.contains("failure"));
}

// UC06 / S24: a replace of the quantity after a partial fill. OrderQty is
// the new total; the rest is filled at the new limit. AvgPx worked out here:
// (40 x 100.00 + 110 x 101.00) / 150 = 15110 / 150 = 100.733333 (half up).
TEST_CASE("interactive S24: a partial fill, then a replace of the total quantity", "[serve][interactive][m1.2]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" } },
                               { "expect": { "request": "replace", "qty": "150", "limit_px": "101.00", "within_ms": 10000 } },
                               { "accept_replace": {} },
                               { "trade": { "qty": "rest", "px": "limit" } })",
                            R"({ "ord_type": "limit", "qty": "100", "limit_px": "100.00" })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-24-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 2));
  REQUIRE(initiator->send(replace_of("SYN-24-A", "SYN-24-B", "150", "101.00")));
  REQUIRE(wait_answers(*initiator, 4));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 8:F/1 8:5/1 8:F/2");
  CHECK(tag(ms[2], 38) == "150");
  CHECK(tag(ms[2], 14) == "40");
  CHECK(tag(ms[2], 151) == "110");
  CHECK(tag(ms[2], 44) == "101.00");
  CHECK(tag(ms[3], 32) == "110");
  CHECK(tag(ms[3], 31) == "101.00");
  CHECK(tag(ms[3], 14) == "150");
  CHECK(tag(ms[3], 151) == "0");
  CHECK(tag(ms[3], 6) == "100.733333");
  CHECK(tag(ms[3], 11) == "SYN-24-B");
  CHECK(outcome.status == Status::pass);
}

// Category 10: a total below what is already executed stops the order where
// it is. FIX 4.4 Vol 4: the order is then filled at CumQty.
TEST_CASE("interactive: a replace below CumQty fills the order", "[serve][interactive][m1.2]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "60", "px": "100.00" } },
                               { "expect": { "request": "replace", "qty": "50", "within_ms": 10000 } },
                               { "accept_replace": {} })",
                            R"({ "ord_type": "limit", "qty": "100", "limit_px": "100.00" })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-BC-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 2));
  REQUIRE(initiator->send(replace_of("SYN-BC-A", "SYN-BC-B", "50", "100.00")));
  REQUIRE(wait_answers(*initiator, 3));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 8:F/1 8:5/2");
  CHECK(tag(ms[2], 38) == "60");
  CHECK(tag(ms[2], 14) == "60");
  CHECK(tag(ms[2], 151) == "0");
  CHECK(outcome.status == Status::pass);
}

// UC12 / S31: the ClOrdID chain A -> B -> C -> D. Each request names the
// last accepted ClOrdID.
TEST_CASE("interactive S31: two replaces, then a cancel of the latest version", "[serve][interactive][m1.2][f-m50]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "replace", "limit_px": "101.00", "within_ms": 5000 } },
                               { "accept_replace": {} },
                               { "expect": { "request": "replace", "limit_px": "102.00", "within_ms": 5000 } },
                               { "accept_replace": {} },
                               { "expect": { "request": "cancel", "within_ms": 5000 } },
                               { "accept_cancel": {} })",
                            R"({ "ord_type": "limit", "qty": "100" })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-31-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 1));
  REQUIRE(initiator->send(replace_of("SYN-31-A", "SYN-31-B", "100", "101.00")));
  REQUIRE(wait_answers(*initiator, 2));
  REQUIRE(initiator->send(replace_of("SYN-31-B", "SYN-31-C", "100", "102.00")));
  REQUIRE(wait_answers(*initiator, 3));
  REQUIRE(initiator->send(cancel_of("SYN-31-C", "SYN-31-D")));
  REQUIRE(wait_answers(*initiator, 4));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 8:5/0 8:5/0 8:4/4");
  CHECK(tag(ms[1], 11) == "SYN-31-B");
  CHECK(tag(ms[1], 41) == "SYN-31-A");
  CHECK(tag(ms[2], 11) == "SYN-31-C");
  CHECK(tag(ms[2], 41) == "SYN-31-B");
  CHECK(tag(ms[2], 44) == "102.00");
  CHECK(tag(ms[3], 11) == "SYN-31-D");
  CHECK(tag(ms[3], 41) == "SYN-31-C");
  CHECK(outcome.status == Status::pass);
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &versions = state.at("orders").at(0).at("versions");
  REQUIRE(versions.size() == 3);
  CHECK(versions.at(2).at("price") == "102.00");
}

namespace {

/// One string field of every entry, as strings: a test compares names, never
/// a json value with a string (ambiguous on MSVC).
std::vector<std::string> each(const json &entries, const char *field) {
  std::vector<std::string> out;
  for (const auto &e : entries) {
    out.push_back(e.at(field).get<std::string>());
  }
  return out;
}

using Names = std::vector<std::string>;

} // namespace

// F-I45: each trade names the version it executed under, not the order's
// latest ClOrdID: before a replace, while it is pending, after it, and after
// a second one.
TEST_CASE("interactive F-I45: a trade in the book names the version it executed under", "[serve][interactive][f-i45]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "10", "px": "100.00" } },
                               { "expect": { "request": "replace", "qty": "100", "limit_px": "101.00", "within_ms": 5000 } },
                               { "pending_replace": {} },
                               { "trade": { "qty": "20", "px": "limit" } },
                               { "accept_replace": {} },
                               { "trade": { "qty": "30", "px": "limit" } },
                               { "expect": { "request": "replace", "qty": "100", "limit_px": "102.00", "within_ms": 5000 } },
                               { "accept_replace": {} },
                               { "trade": { "qty": "rest", "px": "limit" } })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-45-A", "100", "100.00")));
  REQUIRE_ANSWERS(run, initiator, 2);
  REQUIRE(initiator->send(replace_of("SYN-45-A", "SYN-45-B", "100", "101.00")));
  REQUIRE_ANSWERS(run, initiator, 6);
  REQUIRE(initiator->send(replace_of("SYN-45-B", "SYN-45-C", "100", "102.00")));
  REQUIRE_ANSWERS(run, initiator, 8);
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.status == Status::pass);
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 8:F/1 8:E/E 8:F/E 8:5/1 8:F/1 8:5/1 8:F/2");
  const auto state = read_json(run.out() / "broker_state.json");
  CHECK(state.at("schema").get<std::string>() == "faulthex.broker_state/1");
  const auto &order = state.at("orders").at(0);
  CHECK(order.at("cl_ord_id").get<std::string>() == "SYN-45-C");
  CHECK(each(order.at("versions"), "cl_ord_id") == Names{"SYN-45-A", "SYN-45-B", "SYN-45-C"});
  CHECK(each(order.at("trades"), "cl_ord_id") == Names{"SYN-45-A", "SYN-45-A", "SYN-45-B", "SYN-45-C"});
  CHECK(each(order.at("trades"), "px") == Names{"100.00", "100.00", "101.00", "102.00"});
  // What the client was told about the same trades.
  CHECK(tag(ms[1], 11) == "SYN-45-A");
  CHECK(tag(ms[3], 11) == "SYN-45-A");
  CHECK(tag(ms[5], 11) == "SYN-45-B");
  CHECK(tag(ms[7], 11) == "SYN-45-C");
}

TEST_CASE("interactive F-I45: a refused replace and an accepted cancel name no trade", "[serve][interactive][f-i45]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "10", "px": "100.00" } },
                               { "expect": { "request": "replace", "within_ms": 5000 } },
                               { "pending_replace": {} },
                               { "trade": { "qty": "20", "px": "limit" } },
                               { "reject_replace": {} },
                               { "trade": { "qty": "30", "px": "limit" } },
                               { "expect": { "request": "cancel", "within_ms": 5000 } },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-46-A", "100", "100.00")));
  REQUIRE_ANSWERS(run, initiator, 2);
  REQUIRE(initiator->send(replace_of("SYN-46-A", "SYN-46-B", "150", "101.00")));
  REQUIRE_ANSWERS(run, initiator, 6);
  REQUIRE(initiator->send(cancel_of("SYN-46-A", "SYN-46-C")));
  REQUIRE_ANSWERS(run, initiator, 7);
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.status == Status::pass);
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &order = state.at("orders").at(0);
  CHECK(each(order.at("trades"), "cl_ord_id") == Names{"SYN-46-A", "SYN-46-A", "SYN-46-A"});
  CHECK(each(order.at("versions"), "cl_ord_id") == Names{"SYN-46-A"});
  CHECK(each(order.at("cancel_rejects"), "cl_ord_id") == Names{"SYN-46-B"});
  CHECK(order.at("cl_ord_id").get<std::string>() == "SYN-46-C"); // the cancel's own, by contract
}

// F-I51: whatever path a ClOrdID takes into the book, cutting it is recorded
// in summary.json. A reader of the book relies on that: the text of a cut
// ClOrdID can equal another one's.
TEST_CASE("interactive F-I51: every ClOrdID cut in the book is recorded as cut", "[serve][interactive][f-i51]") {
  const std::string whole(128, 'L');
  const std::string longer = whole + "1";
  const std::string slash = "SYN\\51"; // escaped once, not twice
  std::string order = "SYN-51-A";
  std::string refused = "SYN-51-R";
  std::string replace = "SYN-51-B";
  std::string cancel = "SYN-51-C";
  bool cut = true;
  SECTION("the order") { order = longer; }
  SECTION("a refused request") { refused = longer; }
  SECTION("an accepted replace") { replace = longer; }
  SECTION("an accepted cancel") { cancel = longer; }
  SECTION("none: 128 bytes and a backslash") {
    order = slash;
    replace = whole;
    cut = false;
  }
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "10", "px": "100.00" } },
                               { "expect": { "request": "replace", "within_ms": 5000 } },
                               { "reject_replace": {} },
                               { "expect": { "request": "replace", "within_ms": 5000 } },
                               { "accept_replace": {} },
                               { "trade": { "qty": "20", "px": "limit" } },
                               { "expect": { "request": "cancel", "within_ms": 5000 } },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order(order, "100", "100.00")));
  REQUIRE_ANSWERS(run, initiator, 2);
  REQUIRE(initiator->send(replace_of(order, refused, "100", "101.00")));
  REQUIRE_ANSWERS(run, initiator, 3);
  REQUIRE(initiator->send(replace_of(order, replace, "100", "102.00")));
  REQUIRE_ANSWERS(run, initiator, 5);
  REQUIRE(initiator->send(cancel_of(replace, cancel)));
  REQUIRE_ANSWERS(run, initiator, 6);
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.status == Status::pass);
  const auto truncated =
      read_json(run.out() / "summary.json").at("text_encoding").at("truncated_fields").get<Names>();
  const bool recorded = std::ranges::any_of(truncated, [](const std::string &f) { return f.ends_with("cl_ord_id"); });
  CHECK(recorded == cut);
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &booked = state.at("orders").at(0);
  // Cut or not, a trade is written exactly as the version it belongs to.
  CHECK(each(booked.at("trades"), "cl_ord_id") == each(booked.at("versions"), "cl_ord_id"));
  if (!cut) {
    CHECK(each(booked.at("trades"), "cl_ord_id") == Names{"SYN\\x5C51", whole});
  }
}

// F-M49, item 7: order A's expectation fails (a proven mismatch); then the
// connection is lost while B's window is open. The run cannot finish: the
// result is ERROR, and A's FAIL fact is kept in client_expectations.
TEST_CASE("interactive: a lost session after a proven mismatch is an ERROR that keeps the FAIL fact",
          "[serve][interactive][m1.2][f-m49]") {
  const std::string text = R"({ "schema": "faulthex.scenario/1", "name": "fail-then-error",
    "orders": [
      { "id": "a", "match": { "side": "buy", "qty": "100" }, "steps": [
        { "ack": {} },
        { "expect": { "request": "cancel", "within_ms": 10000 } },
        { "accept_cancel": {} } ] },
      { "id": "b", "match": { "side": "sell", "qty": "100" }, "steps": [
        { "ack": {} },
        { "expect": { "request": "cancel", "within_ms": 10000 } },
        { "accept_cancel": {} } ] } ],
    "end": { "after_last_step_ms": 200 } })";
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, text);
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-FE-A", "100", "100.00", "1")));
  REQUIRE(initiator->send(limit_order("SYN-FE-B", "100", "100.00", "2")));
  REQUIRE(wait_answers(*initiator, 2));
  REQUIRE(initiator->send(replace_of("SYN-FE-A", "SYN-FE-A2", "100", "101.00", "1")));
  REQUIRE(wait_answers(*initiator, 3));
  REQUIRE(run.wait_printed("client expectation failed"));
  initiator->stop(); // no Logout; B's window is still open
  const auto &outcome = run.finish();
  CHECK(outcome.status == Status::error);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("status") == "error");
  CHECK_FALSE(summary.contains("failure")); // failure is given for FAIL only
  CHECK(summary.at("client_expectations").at("status") == "fail");
  CHECK(expectation(summary, 0).at("result") == "mismatch");
  CHECK(expectation(summary, 1).at("result") == "not_evaluated");
}

// F-M49, item 5: after a replace whose quantity the expect does not pin, a
// later numeric trade no longer fits the new terms. The scenario cannot be
// executed as written: ERROR (not_applicable_after_replace), not FAIL.
TEST_CASE("interactive: a step that no longer fits after an unpinned replace is an ERROR",
          "[serve][interactive][m1.2][f-m49]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "replace", "within_ms": 10000 } },
                               { "accept_replace": {} },
                               { "trade": { "qty": "90", "px": "limit" } },
                               { "hold": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-NA-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 1));
  REQUIRE(initiator->send(replace_of("SYN-NA-A", "SYN-NA-B", "50", "100.00")));
  REQUIRE(wait_answers(*initiator, 2));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  CHECK(shape(ms) == "8:0/0 8:5/0"); // the trade of 90 is never sent
  CHECK(outcome.status == Status::error);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("client_expectations").at("status") == "pass");
  const auto detail = summary.at("scripts").at(0).at("detail").get<std::string>();
  CHECK(detail.find("not_applicable_after_replace") != std::string::npos);
}

// F-M56, F-M80: once the observation window is over and the broker is
// logging out, a request that reaches it is not answered. The window opens
// only when the last script settles, which here is just after the
// OrderCancelReject has been handed to the engine; a client that answers that
// reject at once can therefore reach the broker before the window even opens,
// and then its cancel is answered (35=9, CxlRejReason 99), as the contract
// says. The first version of this test did exactly that and failed under
// msvc-asan, where the runner is slow enough to lose the race (F-M80).
// Here the order comes from the broker itself: the client sends the cancel
// only once it holds the broker's Logout, which the broker sends from the end
// of the window. A raw peer, because it can hold back its answer to that
// Logout: the cancel goes out ahead of the answer on the same connection, so
// it reaches the engine while the session is still up -- the engine's
// counters prove it did -- and an answer to it would still be delivered.
TEST_CASE("interactive F-M56: a request after the observation window is not answered",
          "[serve][interactive][m1.2][f-m56]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 10000 } },
                               { "accept_cancel": {} })",
                            R"({ "qty": "100" })", 0));
  RawInitiator raw(run.port());
  raw.logon();
  (void)raw.read_messages(1);
  raw.send(limit_order("SYN-W0-A", "100", "100.00"), "D");
  (void)raw.read_messages(2);
  raw.send(replace_of("SYN-W0-A", "SYN-W0-B", "100", "101.00"), "G");
  (void)raw.read_messages(4); // the OrderCancelReject, then the broker's Logout
  REQUIRE(raw.types() == std::vector<std::string>{"A", "8", "9", "5"});
  CHECK(RawInitiator::field(raw.messages()[2], 102) == "2"); // the replace was the mismatch
  raw.send(cancel_of("SYN-W0-A", "SYN-W0-C"), "F");          // after the window, provably
  raw.logout();                                              // the answer, behind the cancel
  (void)raw.read_for(kTimeout, false);                       // until the broker closes
  const auto &outcome = run.finish();
  CHECK(raw.closed());
  CHECK(raw.types() == std::vector<std::string>{"A", "8", "9", "5"}); // no answer to the cancel
  CHECK(outcome.status == Status::fail);                              // the proven mismatch stands
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(expectation(summary).at("result") == "mismatch");
  CHECK(summary.at("termination").at("reason") == "broker_initiated_logout");
  const auto &counters = summary.at("session").at("counters");
  CHECK(counters.at("app_messages_in") == 3);  // the order, the replace and the late cancel
  CHECK(counters.at("app_messages_out") == 2); // New and the OrderCancelReject: nothing else
  CHECK(counters.at("session_rejects_sent") == 0);
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &order = state.at("orders").at(0);
  CHECK(order.at("status") == "New"); // neither the replace nor the late cancel touched it
  CHECK(order.at("cl_ord_id") == "SYN-W0-A");
  CHECK(order.at("cum_qty") == 0);
  CHECK(order.at("versions").size() == 1);
  CHECK(order.at("cancel_rejects").size() == 1); // only the answer to the mismatching replace
  // Whether a late cancel is recorded anywhere is not asserted: today it is
  // not (a request taken while the broker awaits its Logout answer is dropped
  // unrecorded), and that is an open question for the owner (F-M56-A), not a
  // contract.
}

// F-M56 probe, not run by default: how long after the scenario settles does
// the broker register the client's next request? The UC16 flow, with the
// broker waiting for the client's Logout so that nothing races. A margin above
// 200 ms on a platform is what made the old UC16 test lose its third answer
// there. Run it explicitly, many times: faulthex_integration_tests
// "[f-m56-probe]".
TEST_CASE("interactive F-M56 probe: the client's next request after the scenario settles",
          "[.][f-m56-probe]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 10000 } },
                               { "accept_cancel": {} })",
                            R"({ "qty": "100" })", 200, End::await_initiator));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-PR-A", "100", "100.00")));
  REQUIRE_ANSWERS(run, initiator, 1);
  REQUIRE(initiator->send(replace_of("SYN-PR-A", "SYN-PR-B", "100", "101.00")));
  REQUIRE_ANSWERS(run, initiator, 2);
  REQUIRE(initiator->send(cancel_of("SYN-PR-A", "SYN-PR-C")));
  REQUIRE_ANSWERS(run, initiator, 3);
  // Log out once the window is over: a hold completes only if the session is
  // still up at its end, and the initiator's Logout leaves on its own timer.
  REQUIRE(run.wait_printed("waiting for the initiator's Logout"));
  REQUIRE(initiator->logout(kTimeout));
  run.finish();
  initiator->stop();
  std::int64_t settled = -1;
  std::vector<std::int64_t> received;
  std::ifstream events(run.out() / "events.jsonl");
  for (std::string line; std::getline(events, line);) {
    const auto e = json::parse(line, nullptr, false);
    if (e.is_discarded()) {
      continue;
    }
    const auto type = e.value("type", std::string{});
    if (type == "scenario_settled" && settled < 0) {
      settled = e.value("elapsed_ms", std::int64_t{-1});
    } else if (type == "request_received") {
      received.push_back(e.value("elapsed_ms", std::int64_t{-1}));
    }
  }
  REQUIRE(settled >= 0);
  REQUIRE(received.size() == 2);
  const auto margin = received[1] - settled;
  WARN("F-M56 probe: the cancel was registered " << margin
                                                 << " ms after the scenario settled (the old test allowed 200 ms)");
  CHECK(margin >= 0);
}

// F-OSS7-106: an expect step's state in summary.json follows its
// expectation. An expect sends nothing, so it is executed when met and
// failed when it was reached and not met; never failed because no report
// was handed over. Each test reads the same run five ways: the step, the
// expectation, its event, the summary's status and the outcome (the exit
// code is the outcome's).
namespace {

/// "ack:executed expect:executed accept_cancel:executed": every step of the
/// first script, by action and state.
std::string step_states(const json &summary, std::size_t script = 0) {
  std::string out;
  for (const auto &s : summary.at("scripts").at(script).at("steps")) {
    out += std::format("{}{}:{}", out.empty() ? "" : " ", text_of(s.at("action")), text_of(s.at("state")));
  }
  return out;
}

/// The events of a type, in order.
std::vector<json> events_of(const ServeRun &run, std::string_view type) {
  std::vector<json> out;
  for (const auto &e : read_events(run.out() / "events.jsonl")) {
    if (text_of(e.at("type")) == type) {
      out.push_back(e);
    }
  }
  return out;
}

/// The expect step of a script at `index`, as summary.json lists it.
const json &step_at(const json &summary, std::size_t index, std::size_t script = 0) {
  return summary.at("scripts").at(script).at("steps").at(index);
}

} // namespace

TEST_CASE("F-OSS7-106: a met expect is an executed step", "[serve][interactive][f-oss7-106]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "after_ms": 100 },
                               { "expect": { "request": "cancel", "within_ms": 10000 } },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-106-M-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 2));
  REQUIRE(initiator->send(cancel_of("SYN-106-M-A", "SYN-106-M-B")));
  REQUIRE(wait_answers(*initiator, 3));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.status == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("status") == "pass");
  CHECK(expectation(summary).at("result") == "met");
  CHECK(step_states(summary) == "ack:executed trade:executed expect:executed accept_cancel:executed");
  // The step names the event that met its expectation.
  CHECK(events_of(run, "expectation_activated").size() == 1);
  const auto met = events_of(run, "expectation_met");
  REQUIRE(met.size() == 1);
  CHECK(step_at(summary, 2).at("event_id") == met[0].at("event_id"));
  CHECK(events_of(run, "expectation_failed").empty());
}

TEST_CASE("F-OSS7-106: a missing request fails the expect step", "[serve][interactive][f-oss7-106]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 500 } },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-106-N-A", "100", "100.00")));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.status == Status::fail);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("status") == "fail");
  CHECK(expectation(summary).at("result") == "not_received");
  CHECK(step_states(summary) == "ack:executed expect:failed accept_cancel:not_reached");
  CHECK(events_of(run, "expectation_failed").size() == 1);
  CHECK(events_of(run, "expectation_met").empty());
}

TEST_CASE("F-OSS7-106: a request that is not the one expected fails the expect step",
          "[serve][interactive][f-oss7-106]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 10000 } },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-106-X-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 1));
  REQUIRE(initiator->send(replace_of("SYN-106-X-A", "SYN-106-X-B", "100", "101.00")));
  REQUIRE(wait_answers(*initiator, 2));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.status == Status::fail);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("status") == "fail");
  CHECK(expectation(summary).at("result") == "mismatch");
  CHECK(step_states(summary) == "ack:executed expect:failed accept_cancel:not_reached");
  CHECK(events_of(run, "expectation_failed").size() == 1);
}

TEST_CASE("F-OSS7-106: a request before the report it should follow fails, and no expect is met",
          "[serve][interactive][f-oss7-106][f-m48]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "after_ms": 1500 },
                               { "expect": { "request": "cancel", "within_ms": 10000 } },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-106-P-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 1));
  REQUIRE(initiator->send(cancel_of("SYN-106-P-A", "SYN-106-P-B")));
  REQUIRE(wait_answers(*initiator, 2));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.status == Status::fail);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("status") == "fail");
  CHECK(expectation(summary).at("result") == "premature");
  const auto states = step_states(summary);
  CHECK(states.find("expect:executed") == std::string::npos);
  CHECK(states.find("accept_cancel:not_reached") != std::string::npos);
  CHECK(events_of(run, "expectation_met").empty());
}

TEST_CASE("F-OSS7-106: an expectation cut short by a disconnect fails the step; the run is an ERROR",
          "[serve][interactive][f-oss7-106][f-m49]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 10000 } },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-106-D-A", "100", "100.00")));
  REQUIRE(wait_answers(*initiator, 1));
  REQUIRE(run.wait_printed("expecting a cancel request")); // the window is open
  initiator->stop(); // no Logout
  const auto &outcome = run.finish();
  CHECK(outcome.status == Status::error);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("status") == "error");
  CHECK(expectation(summary).at("result") == "not_evaluated");
  CHECK(step_states(summary) == "ack:executed expect:failed accept_cancel:not_reached");
  CHECK(events_of(run, "expectation_not_evaluated").size() == 1);
  CHECK(events_of(run, "expectation_met").empty());
  CHECK(events_of(run, "expectation_failed").empty());
}

TEST_CASE("F-OSS7-106: of several expects in turn, each step says what became of its own",
          "[serve][interactive][f-oss7-106]") {
  SECTION("both met") {
    ServeRun run(Timeouts{}, std::nullopt, {}, {},
                 scenario_one(R"({ "ack": {} },
                                 { "expect": { "request": "replace", "qty": "100", "limit_px": "101.00", "within_ms": 5000 } },
                                 { "accept_replace": {} },
                                 { "expect": { "request": "cancel", "within_ms": 5000 } },
                                 { "accept_cancel": {} })"));
    auto initiator = run.initiator();
    REQUIRE(initiator->send(limit_order("SYN-106-S-A", "100", "100.00")));
    REQUIRE(wait_answers(*initiator, 1));
    REQUIRE(initiator->send(replace_of("SYN-106-S-A", "SYN-106-S-B", "100", "101.00")));
    REQUIRE(wait_answers(*initiator, 2));
    REQUIRE(initiator->send(cancel_of("SYN-106-S-B", "SYN-106-S-C")));
    REQUIRE(wait_answers(*initiator, 3));
    const auto &outcome = run.finish();
    initiator->stop();
    CHECK(outcome.status == Status::pass);
    const auto summary = read_json(run.out() / "summary.json");
    CHECK(summary.at("status") == "pass");
    CHECK(expectation(summary, 0).at("result") == "met");
    CHECK(expectation(summary, 1).at("result") == "met");
    CHECK(step_states(summary) ==
          "ack:executed expect:executed accept_replace:executed expect:executed accept_cancel:executed");
    CHECK(events_of(run, "expectation_met").size() == 2);
  }
  SECTION("the first met, the second missed") {
    ServeRun run(Timeouts{}, std::nullopt, {}, {},
                 scenario_one(R"({ "ack": {} },
                                 { "expect": { "request": "replace", "qty": "100", "limit_px": "101.00", "within_ms": 5000 } },
                                 { "accept_replace": {} },
                                 { "expect": { "request": "cancel", "within_ms": 500 } },
                                 { "accept_cancel": {} })"));
    auto initiator = run.initiator();
    REQUIRE(initiator->send(limit_order("SYN-106-T-A", "100", "100.00")));
    REQUIRE(wait_answers(*initiator, 1));
    REQUIRE(initiator->send(replace_of("SYN-106-T-A", "SYN-106-T-B", "100", "101.00")));
    REQUIRE(wait_answers(*initiator, 2));
    const auto &outcome = run.finish();
    initiator->stop();
    CHECK(outcome.status == Status::fail);
    const auto summary = read_json(run.out() / "summary.json");
    CHECK(summary.at("status") == "fail");
    CHECK(expectation(summary, 0).at("result") == "met");
    CHECK(expectation(summary, 1).at("result") == "not_received");
    CHECK(step_states(summary) ==
          "ack:executed expect:executed accept_replace:executed expect:failed accept_cancel:not_reached");
  }
}

} // namespace faulthex::test
