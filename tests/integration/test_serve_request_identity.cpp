// Which order a cancel or replace request is about, end to end: a request that
// names another request still open, one whose ClOrdID was refused before, one
// whose OrigClOrdID two orders have used. Each test checks the answer on the
// wire, the broker's book and the artifacts. What is expected is worked out
// from the scenario and FIX 4.4, never read back from the broker. Synthetic
// identifiers only.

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
#include <vector>

namespace faulthex::test {
namespace {

FIX44::NewOrderSingle new_order(const std::string &cl, const std::string &qty = "100") {
  auto order = synthetic_order(cl, "SYNX", qty);
  order.removeField(FIX::FIELD::TimeInForce);
  order.removeField(FIX::FIELD::ExecInst);
  order.setField(FIX::FIELD::Side, "1");
  order.setField(FIX::FIELD::OrdType, "2");
  order.setField(FIX::FIELD::Price, "100.00");
  return order;
}

template <typename Request>
Request request_of(const std::string &cl, const std::string &orig, const std::string &qty) {
  Request m;
  m.setField(FIX::FIELD::OrigClOrdID, orig);
  m.setField(FIX::FIELD::ClOrdID, cl);
  m.setField(FIX::FIELD::Symbol, "SYNX");
  m.setField(FIX::FIELD::Side, "1");
  m.setField(FIX::FIELD::TransactTime, FIX::UtcTimeStampConvertor::convert(FIX::UtcTimeStamp::now(), 3));
  m.setField(FIX::FIELD::OrderQty, qty);
  return m;
}

/// `cl` cancels the order known as `orig`.
FIX44::OrderCancelRequest cancel(const std::string &cl, const std::string &orig, const std::string &qty = "100") {
  return request_of<FIX44::OrderCancelRequest>(cl, orig, qty);
}

/// `cl` replaces the order known as `orig`, at a new limit.
FIX44::OrderCancelReplaceRequest replace(const std::string &cl, const std::string &orig, const std::string &px,
                                         const std::string &qty = "100") {
  auto m = request_of<FIX44::OrderCancelReplaceRequest>(cl, orig, qty);
  m.setField(FIX::FIELD::OrdType, "2");
  m.setField(FIX::FIELD::Price, px);
  m.setField(FIX::FIELD::HandlInst, "1");
  return m;
}

std::string type_of(const FIX::Message &m) { return m.getHeader().getField(FIX::FIELD::MsgType); }

/// What the client received, one line a message:
///   "8 <ExecType>/<OrdStatus> <ClOrdID> <OrigClOrdID> <OrderQty>@<Price> cum <CumQty>"
///   "9 r<CxlRejReason>/<OrdStatus> <ClOrdID> <OrigClOrdID> to <CxlRejResponseTo> <Text>"
std::vector<std::string> lines(const SyntheticInitiator &initiator) {
  std::vector<std::string> out;
  for (const auto &m : initiator.received()) {
    const auto t = type_of(m);
    if (t == "8") {
      out.push_back(std::format("8 {}/{} {} {} {}@{} cum {}", tag_text(m, 150), tag_text(m, 39), tag_text(m, 11),
                                m.isSetField(41) ? tag_text(m, 41) : "-", tag_text(m, 38), tag_text(m, 44),
                                tag_text(m, 14)));
    } else if (t == "9") {
      out.push_back(std::format("9 r{}/{} {} {} to {} {}", tag_text(m, 102), tag_text(m, 39), tag_text(m, 11),
                                tag_text(m, 41), tag_text(m, 434), tag_text(m, 58)));
    } else {
      out.push_back(t);
    }
  }
  return out;
}

/// Waits for the OrderCancelReject of request `cl`, whatever else arrives.
bool wait_reject(SyntheticInitiator &initiator, const std::string &cl) {
  for (std::size_t seen = 1; initiator.wait_app(seen, kTimeout); ++seen) {
    const auto m = initiator.received().at(seen - 1);
    if (type_of(m) == "9" && tag_text(m, 11) == cl) {
      return true;
    }
  }
  return false;
}

/// The first message of `type` about `cl`; the test ends if there is none.
FIX::Message message(const SyntheticInitiator &initiator, const std::string &type, const std::string &cl) {
  for (const auto &m : initiator.received()) {
    if (type_of(m) == type && tag_text(m, 11) == cl) {
      return m;
    }
  }
  FAIL("no message " << type << " about " << cl);
  return {};
}

std::string order_id_of(const SyntheticInitiator &initiator, const std::string &cl) {
  return tag_text(message(initiator, "8", cl), 37);
}

std::string scenario_of(const std::vector<std::string> &orders, bool await_logout = false) {
  std::string text;
  for (const auto &o : orders) {
    text += (text.empty() ? "" : ", ") + o;
  }
  return std::format(R"({{ "schema": "faulthex.scenario/1", "name": "request-identity", "orders": [ {} ],
    "end": {{ "after_last_step_ms": 200{} }} }})",
                     text, await_logout ? R"(, "logout": "await_initiator")" : "");
}

std::string order_plan(std::string_view id, std::string_view steps, std::string_view qty = "100") {
  return std::format(R"({{ "id": "{}", "match": {{ "qty": "{}" }}, "steps": [ {} ] }})", id, qty, steps);
}

/// A request stays open for 4 s in these tests ("after_ms": 4000): the client
/// sends what the test is about in this time, right after a report it waited
/// for. Long enough for a stalled CI runner; every such test waits it out.
constexpr std::string_view kReplaceStaysOpen = R"({ "ack": {} },
  { "expect": { "request": "replace", "within_ms": 6000 } },
  { "pending_replace": {} },
  { "accept_replace": {}, "after_ms": 4000 },
  { "trade": { "qty": "rest", "px": "limit" } })";

json request_named(const json &summary, const std::string &cl, std::size_t nth = 0) {
  for (const auto &r : summary.at("requests").at("listed")) {
    if (r.at("cl_ord_id") == cl && nth-- == 0) {
      return r;
    }
  }
  FAIL("summary.json lists no such request " << cl);
  return summary;
}

json book_order(const json &state, const std::string &script) {
  for (const auto &o : state.at("orders")) {
    if (o.at("script") == script) {
      return o;
    }
  }
  FAIL("broker_state.json has no order of script " << script);
  return state;
}

std::string joined(const json &strings) {
  std::string out;
  for (const auto &s : strings) {
    out += s.get<std::string>() + "\n";
  }
  return out;
}

bool contains(const std::string &text, std::string_view part) { return text.find(part) != std::string::npos; }

/// Everything a run says the broker sent in answer to a request agrees with
/// what the client received: events.jsonl, broker_state.json, summary.json.
void check_rejects_agree(ServeRun &run, const SyntheticInitiator &initiator) {
  std::vector<FIX::Message> wire;
  for (const auto &m : initiator.received()) {
    if (type_of(m) == "9") {
      wire.push_back(m);
    }
  }
  std::vector<json> sent;
  for (const auto &e : read_events(run.out() / "events.jsonl")) {
    const auto type = e.at("type").get<std::string>();
    if (type == "cancel_reject_sent" || type == "cancel_request_refused" || type == "replace_request_refused") {
      sent.push_back(e.at("context"));
    }
  }
  REQUIRE(sent.size() == wire.size());
  std::size_t about_orders = 0;
  for (std::size_t i = 0; i < wire.size(); ++i) {
    INFO("OrderCancelReject " << i);
    CHECK(sent[i].at("cl_ord_id") == tag_text(wire[i], 11));
    CHECK(sent[i].at("sent_orig_cl_ord_id") == tag_text(wire[i], 41));
    if (sent[i].contains("order_id")) { // an event of a scenario with expect
      CHECK(sent[i].at("order_id") == tag_text(wire[i], 37));
      CHECK(sent[i].at("ord_status") == tag_text(wire[i], 39));
    }
    CHECK(std::to_string(sent[i].at("cxl_rej_reason").get<int>()) == tag_text(wire[i], 102));
    about_orders += tag_text(wire[i], 37) == "NONE" ? 0U : 1U;
  }
  // The requests the broker refused at once; a reject_* step's own answer is
  // in the event and the book, not in the request it refused.
  const auto summary = read_json(run.out() / "summary.json");
  for (const auto &r : summary.at("requests").at("listed")) {
    if (r.at("answer") != "order_cancel_reject") {
      CHECK(r.at("sent_orig_cl_ord_id").is_null());
      continue;
    }
    const auto match = std::ranges::find_if(wire, [&](const FIX::Message &m) {
      return r.at("cl_ord_id") == tag_text(m, 11) && r.at("sent_orig_cl_ord_id") == tag_text(m, 41)
             && std::to_string(r.at("cxl_rej_reason").get<int>()) == tag_text(m, 102)
             && (r.at("order_id").is_null() ? std::string{"NONE"} : r.at("order_id").get<std::string>()) == tag_text(m, 37);
    });
    CHECK(match != wire.end());
  }
  std::size_t in_book = 0;
  const auto state = read_json(run.out() / "broker_state.json");
  for (const auto &o : state.at("orders")) {
    for (const auto &r : o.at("cancel_rejects")) {
      ++in_book;
      const auto match = std::ranges::find_if(wire, [&](const FIX::Message &m) {
        return r.at("cl_ord_id") == tag_text(m, 11) && r.at("sent_orig_cl_ord_id") == tag_text(m, 41)
               && o.at("order_id") == tag_text(m, 37)
               && std::to_string(r.at("cxl_rej_reason").get<int>()) == tag_text(m, 102);
      });
      CHECK(match != wire.end());
    }
  }
  CHECK(in_book == about_orders);
}

} // namespace

// S-17. L3 replaces L1 and is pending; L4 replaces L3. FIX 4.4 lets a broker
// refuse it, about the order it is on: CxlRejReason 3, the order's OrderID and
// status, and OrigClOrdID = the last accepted ClOrdID (Vol 4, tag 41).
TEST_CASE("identity: a replace of a pending replace is refused about its order", "[serve][identity][s-17]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, scenario_of({order_plan("o1", kReplaceStaysOpen)}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->send(replace("L3", "L1", "101.00")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(replace("L4", "L3", "102.00")));
  REQUIRE(initiator->wait_app(5, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();

  CHECK(lines(*initiator)
        == std::vector<std::string>{"8 0/0 L1 - 100@100.00 cum 0",
                                    "8 E/E L3 L1 100@100.00 cum 0",
                                    "9 r3/E L4 L1 to 2 request_already_pending",
                                    "8 5/0 L3 L1 100@101.00 cum 0",
                                    "8 F/2 L3 - 100@101.00 cum 100"});
  CHECK(tag_text(message(*initiator, "9", "L4"), 37) == order_id_of(*initiator, "L1"));
  CHECK(outcome.status == Status::pass);

  const auto summary = read_json(run.out() / "summary.json");
  const auto l4 = request_named(summary, "L4");
  CHECK(l4.at("script") == "o1");
  CHECK(l4.at("route") == "already_pending");
  CHECK(l4.at("refers_to") == "pending");
  CHECK(l4.at("orig_cl_ord_id") == "L3"); // as received
  CHECK(l4.at("sent_orig_cl_ord_id") == "L1");
  CHECK(l4.at("decision") == "refused");
  // L3 has not been refused: nothing was sent in answer to it but reports.
  CHECK(request_named(summary, "L3").at("sent_orig_cl_ord_id").is_null());

  const auto state = read_json(run.out() / "broker_state.json");
  const auto order = book_order(state, "o1");
  CHECK(order.at("cl_ord_id") == "L3");
  CHECK(order.at("order_qty") == 100);
  CHECK(order.at("price") == "101.00");
  CHECK(order.at("cum_qty") == 100);
  REQUIRE(order.at("versions").size() == 2); // L1 and L3: L4 never became one
  REQUIRE(order.at("cancel_rejects").size() == 1);
  CHECK(order.at("cancel_rejects").at(0).at("orig_cl_ord_id") == "L3");
  CHECK(order.at("cancel_rejects").at(0).at("sent_orig_cl_ord_id") == "L1");
  check_rejects_agree(run, *initiator);
}

// S-17 as its reporter saw it: the chain goes out without waiting for answers.
// The broker has reported no Pending Replace, so the order's status is New.
TEST_CASE("identity: a chain of replaces sent at once keeps the first", "[serve][identity][s-17]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({order_plan("o1", R"({ "ack": {} },
                                                { "expect": { "request": "replace", "within_ms": 6000 } },
                                                { "accept_replace": {}, "after_ms": 4000 },
                                                { "trade": { "qty": "rest", "px": "limit" } })")}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->send(replace("L3", "L1", "101.00")));
  REQUIRE(initiator->send(replace("L4", "L3", "102.00")));
  REQUIRE(initiator->send(replace("L5", "L4", "103.00")));
  REQUIRE(initiator->wait_app(5, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(lines(*initiator)
        == std::vector<std::string>{"8 0/0 L1 - 100@100.00 cum 0",
                                    "9 r3/0 L4 L1 to 2 request_already_pending",
                                    "9 r3/0 L5 L1 to 2 request_already_pending",
                                    "8 5/0 L3 L1 100@101.00 cum 0",
                                    "8 F/2 L3 - 100@101.00 cum 100"});
  const auto order_id = order_id_of(*initiator, "L1");
  CHECK(tag_text(message(*initiator, "9", "L4"), 37) == order_id);
  CHECK(tag_text(message(*initiator, "9", "L5"), 37) == order_id);
  CHECK(outcome.status == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(request_named(summary, "L4").at("refers_to") == "pending");
  CHECK(request_named(summary, "L5").at("refers_to") == "refused");
  check_rejects_agree(run, *initiator);
}

// S-17, the request not yet taken by its expect: held is open too.
TEST_CASE("identity: a replace naming a held request is refused about its order", "[serve][identity][s-17]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({order_plan("o1", R"({ "ack": {} },
                                                { "expect": { "request": "replace", "within_ms": 6000 }, "after_ms": 4000 },
                                                { "accept_replace": {} },
                                                { "trade": { "qty": "rest", "px": "limit" } })")}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->send(replace("L3", "L1", "101.00")));
  REQUIRE(initiator->send(replace("L4", "L3", "102.00")));
  REQUIRE(initiator->wait_app(4, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(lines(*initiator)
        == std::vector<std::string>{"8 0/0 L1 - 100@100.00 cum 0",
                                    "9 r3/0 L4 L1 to 2 request_already_pending",
                                    "8 5/0 L3 L1 100@101.00 cum 0",
                                    "8 F/2 L3 - 100@101.00 cum 100"});
  CHECK(outcome.status == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(request_named(summary, "L4").at("refers_to") == "pending");
}

// S-17 for the other pairs: a cancel of a pending replace, a replace of a
// pending cancel. The open request ends as the scenario says.
TEST_CASE("identity: a cancel of a pending replace, a replace of a pending cancel", "[serve][identity][s-17]") {
  const bool replace_first = GENERATE(true, false);
  INFO("replace first: " << replace_first);
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({order_plan("o1", replace_first ? std::string{kReplaceStaysOpen}
                                                           : std::string{R"({ "ack": {} },
                                 { "expect": { "request": "cancel", "within_ms": 6000 } },
                                 { "pending_cancel": {} },
                                 { "accept_cancel": {}, "after_ms": 4000 })"})}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  if (replace_first) {
    REQUIRE(initiator->send(replace("L3", "L1", "101.00")));
    REQUIRE(initiator->wait_app(2, kTimeout));
    REQUIRE(initiator->send(cancel("L4", "L3")));
  } else {
    REQUIRE(initiator->send(cancel("L3", "L1")));
    REQUIRE(initiator->wait_app(2, kTimeout));
    REQUIRE(initiator->send(replace("L4", "L3", "101.00")));
  }
  REQUIRE(initiator->wait_app(4, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto seen = lines(*initiator);
  REQUIRE(seen.size() >= 4);
  CHECK(seen[2]
        == (replace_first ? "9 r3/E L4 L1 to 1 request_already_pending" : "9 r3/6 L4 L1 to 2 request_already_pending"));
  CHECK(seen[3] == (replace_first ? "8 5/0 L3 L1 100@101.00 cum 0" : "8 4/4 L3 L1 100@100.00 cum 0"));
  CHECK(tag_text(message(*initiator, "9", "L4"), 37) == order_id_of(*initiator, "L1"));
  CHECK(outcome.status == Status::pass);
}

// S-17 with executions on the old terms while the replace is pending: after a
// partial and after the full fill the order still has its request open.
TEST_CASE("identity: fills during a pending replace change nothing about the refusal", "[serve][identity][s-17]") {
  const bool full = GENERATE(false, true);
  INFO("full fill: " << full);
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({order_plan("o1", std::format(R"({{ "ack": {{}} }},
                                 {{ "expect": {{ "request": "replace", "within_ms": 6000 }} }},
                                 {{ "pending_replace": {{}} }},
                                 {{ "trade": {{ "qty": "{}", "px": "limit" }} }},
                                 {{ "{}": {{}}, "after_ms": 4000 }}{})",
                                                         full ? "rest" : "20", full ? "reject_replace" : "accept_replace",
                                                         full ? "" : R"(, { "hold": {} })"))}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->send(replace("L3", "L1", "101.00")));
  REQUIRE(initiator->wait_app(3, kTimeout));
  REQUIRE(initiator->send(replace("L4", "L3", "102.00")));
  REQUIRE(initiator->wait_app(5, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto seen = lines(*initiator);
  REQUIRE(seen.size() == 5);
  CHECK(seen[2] == std::format("8 F/E L1 - 100@100.00 cum {}", full ? 100 : 20));
  CHECK(seen[3] == "9 r3/E L4 L1 to 2 request_already_pending");
  CHECK(seen[4] == (full ? "9 r0/2 L3 L1 to 2 too_late" : "8 5/1 L3 L1 100@101.00 cum 20"));
  CHECK(outcome.status == Status::pass);
  const auto state = read_json(run.out() / "broker_state.json");
  CHECK(book_order(state, "o1").at("cum_qty") == (full ? 100 : 20));
  CHECK(book_order(state, "o1").at("versions").size() == (full ? 1U : 2U));
  check_rejects_agree(run, *initiator);
}

// The refusal of L4 leaves the order usable: the client's next request names
// the version in force, L3 when it was accepted and L1 when it was refused.
TEST_CASE("identity: after the refusal the next request works", "[serve][identity][s-17]") {
  const bool accepted = GENERATE(true, false);
  INFO("the first replace is accepted: " << accepted);
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({order_plan("o1", std::format(R"({{ "ack": {{}} }},
                                 {{ "expect": {{ "request": "replace", "within_ms": 6000 }} }},
                                 {{ "pending_replace": {{}} }},
                                 {{ "{}": {{}}, "after_ms": 4000 }},
                                 {{ "expect": {{ "request": "replace", "within_ms": 6000 }} }},
                                 {{ "accept_replace": {{}} }},
                                 {{ "hold": {{}} }})",
                                                         accepted ? "accept_replace" : "reject_replace"))}));
  auto initiator = run.initiator();
  const std::string current = accepted ? "L3" : "L1";
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->send(replace("L3", "L1", "101.00")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(replace("L4", "L3", "102.00")));
  REQUIRE(initiator->wait_app(4, kTimeout));
  REQUIRE(initiator->send(replace("L5", current, "103.00")));
  REQUIRE(initiator->wait_app(5, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto seen = lines(*initiator);
  REQUIRE(seen.size() == 5);
  CHECK(seen[2] == "9 r3/E L4 L1 to 2 request_already_pending");
  CHECK(seen[3] == (accepted ? "8 5/0 L3 L1 100@101.00 cum 0" : "9 r2/0 L3 L1 to 2 broker_option"));
  CHECK(seen[4] == std::format("8 5/0 L5 {} 100@103.00 cum 0", current));
  CHECK(outcome.status == Status::pass);
}

// The ClOrdID of a request refused with CxlRejReason 3 is spent. The same
// message again is a repeat: no answer, whatever the order's state by then,
// and it does not meet the next expect.
//
// The client may repeat it at once on Replaced, and the broker opens the
// window of the next expect only after that report: a step of its own. So a
// repeat can come before the window, and what the console says must not depend
// on which was first. Each side has its test, and each proves by the run's own
// record that the repeat came where the test means it to.
namespace {

struct RepeatedL4 {
  json repeat;     ///< the second L4 in summary.json
  json expect;     ///< the expect it did not meet
  std::string why; ///< the console's explanation
};

/// L4 is refused while L3 is pending and sent again after Replaced: once the
/// window of the second expect is open, or, `before_window`, at once on the
/// report, with that window opening 4 s later.
RepeatedL4 repeat_l4(bool before_window, const std::string &flag) {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({order_plan("o1", std::format(R"({{ "ack": {{}} }},
                                 {{ "expect": {{ "request": "replace", "within_ms": 6000 }} }},
                                 {{ "pending_replace": {{}} }},
                                 {{ "accept_replace": {{}}, "after_ms": 4000 }},
                                 {{ "expect": {{ "request": "replace", "within_ms": {} }}, "after_ms": {} }},
                                 {{ "accept_replace": {{}} }},
                                 {{ "hold": {{}} }})",
                                                         before_window ? 500 : 3000, before_window ? 4000 : 0))}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->send(replace("L3", "L1", "101.00")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  const auto l4 = replace("L4", "L3", "102.00");
  REQUIRE(initiator->send(l4));
  REQUIRE(initiator->wait_app(4, kTimeout));
  if (!before_window) {
    REQUIRE(run.wait_printed("expecting a replace request", 2)); // the second window is open
  }
  auto again = l4;
  if (flag == "PossResend") {
    again.getHeader().setField(FIX::FIELD::PossResend, "Y");
  }
  REQUIRE(initiator->send(again));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(lines(*initiator)
        == std::vector<std::string>{"8 0/0 L1 - 100@100.00 cum 0",
                                    "8 E/E L3 L1 100@100.00 cum 0",
                                    "9 r3/E L4 L1 to 2 request_already_pending",
                                    "8 5/0 L3 L1 100@101.00 cum 0"});
  CHECK(outcome.status == Status::fail);
  const auto summary = read_json(run.out() / "summary.json");
  RepeatedL4 out{.repeat = request_named(summary, "L4", 1),
                 .expect = summary.at("client_expectations").at("listed").at(1),
                 .why = joined(summary.at("diagnosis"))};
  CHECK(out.expect.at("result") == "not_received");
  CHECK(out.repeat.at("poss_resend") == (flag == "PossResend"));
  CHECK(out.repeat.at("route") == "duplicate_delivery");
  CHECK(out.repeat.at("answer") == "none");
  CHECK(out.repeat.at("sent_orig_cl_ord_id").is_null());
  INFO(out.why);
  CHECK(contains(out.why, "L4"));
  CHECK(contains(out.why, "repeats a request already received"));
  CHECK(contains(out.why, "no usable request about this order"));
  CHECK_FALSE(contains(out.why, "no request about this order"));
  CHECK(contains(out.why, "no new, acceptable OrderCancelReplaceRequest"));
  return out;
}

} // namespace

TEST_CASE("identity: a refused request sent again in the window is a repeat, and the console says so",
          "[serve][identity][fix-17-diag]") {
  const std::string flag = GENERATE("", "PossResend");
  INFO("sent again with: " << flag);
  const auto run = repeat_l4(false, flag);
  const auto received = run.repeat.at("received_ms").get<std::int64_t>();
  CHECK(received >= run.expect.at("activated_ms").get<std::int64_t>());
  CHECK(received <= run.expect.at("deadline_ms").get<std::int64_t>());
}

TEST_CASE("identity: a refused request sent again before the window is a repeat, and the console says so",
          "[serve][identity][fix-17-diag]") {
  const std::string flag = GENERATE("", "PossResend");
  INFO("sent again with: " << flag);
  const auto run = repeat_l4(true, flag);
  CHECK(run.repeat.at("received_ms").get<std::int64_t>() < run.expect.at("activated_ms").get<std::int64_t>());
}

// The other way to wait in vain: the second replace came while the first was
// pending, was refused and never sent again.
TEST_CASE("identity: the console names a request refused before its expect", "[serve][identity][fix-17-diag]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({order_plan("o1", R"({ "ack": {} },
                                 { "expect": { "request": "replace", "within_ms": 6000 } },
                                 { "pending_replace": {} },
                                 { "accept_replace": {}, "after_ms": 4000 },
                                 { "expect": { "request": "replace", "within_ms": 500 } },
                                 { "accept_replace": {} },
                                 { "hold": {} })")}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->send(replace("L3", "L1", "101.00")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(replace("L4", "L3", "102.00")));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.status == Status::fail);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("client_expectations").at("listed").at(1).at("result") == "not_received");
  const auto why = joined(summary.at("diagnosis"));
  INFO(why);
  CHECK(contains(why, "L4"));
  CHECK(contains(why, "request_already_pending"));
}

// C08b. The client corrects OrigClOrdID and keeps ClOrdID: a used ClOrdID with
// other content, so CxlRejReason 6, about the order. It was an internal ERROR
// without an answer, because the order could not be found.
TEST_CASE("identity: a refused ClOrdID with other content is refused as a duplicate", "[serve][identity][c08b]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, scenario_of({order_plan("o1", kReplaceStaysOpen)}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->send(replace("L3", "L1", "101.00")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(replace("L4", "L1", "102.00")));
  const auto corrected = replace("L4", "L3", "102.00");
  REQUIRE(initiator->send(corrected));
  REQUIRE(initiator->send(corrected)); // a repeat of a refused message: not answered again
  const auto &outcome = run.finish();
  initiator->stop();
  const auto seen = lines(*initiator);
  REQUIRE(seen.size() == 6);
  CHECK(seen[2] == "9 r3/E L4 L1 to 2 request_already_pending");
  CHECK(seen[3] == "9 r6/E L4 L1 to 2 duplicate_cl_ord_id");
  CHECK(seen[4] == "8 5/0 L3 L1 100@101.00 cum 0");
  CHECK(outcome.status == Status::pass);
  check_rejects_agree(run, *initiator);
}

// R4. A used ClOrdID and an OrigClOrdID that names nothing: no order can be
// named in the answer, so it is CxlRejReason 1 with OrderID NONE, the only
// pair FIX 4.4 allows. The expectation goes on waiting.
TEST_CASE("identity: a used ClOrdID about an unknown order is answered", "[serve][identity][c08b]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({order_plan("o1", R"({ "ack": {} },
                                 { "expect": { "request": "cancel", "within_ms": 6000 } },
                                 { "accept_cancel": {} })")}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->send(cancel("L1", "NOPE")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(cancel("K", "L1")));
  REQUIRE(initiator->wait_app(3, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(lines(*initiator)
        == std::vector<std::string>{"8 0/0 L1 - 100@100.00 cum 0", "9 r1/8 L1 NOPE to 1 unknown_order",
                                    "8 4/4 K L1 100@100.00 cum 0"});
  CHECK(tag_text(message(*initiator, "9", "L1"), 37) == "NONE");
  CHECK(outcome.status == Status::pass);
  check_rejects_agree(run, *initiator);
}

// C09c. The client uses L3 twice: for order B's replace, accepted, and for one
// of order A, refused as a duplicate. L3 stays the name of B alone, whichever
// order comes first in the scenario and in the session.
TEST_CASE("identity: a refused reuse never takes over another order's ClOrdID", "[serve][identity][c09c]") {
  const bool a_first_in_scenario = GENERATE(true, false);
  const bool a_first_in_session = GENERATE(true, false);
  INFO("A first in the scenario: " << a_first_in_scenario << ", in the session: " << a_first_in_session);
  const auto a = order_plan("a", R"({ "ack": {} }, { "expect": { "request": "cancel", "within_ms": 6000 } },
                                    { "accept_cancel": {} })");
  const auto b = order_plan("b", R"({ "ack": {} }, { "expect": { "request": "replace", "within_ms": 6000 } },
                                    { "accept_replace": {} },
                                    { "expect": { "request": "cancel", "within_ms": 6000 } }, { "accept_cancel": {} })",
                            "200");
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of(a_first_in_scenario ? std::vector{a, b} : std::vector{b, a}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(a_first_in_session ? new_order("A1") : new_order("B1", "200")));
  REQUIRE(initiator->send(a_first_in_session ? new_order("B1", "200") : new_order("A1")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(replace("L3", "B1", "101.00", "200")));
  REQUIRE(initiator->wait_app(3, kTimeout));
  REQUIRE(initiator->send(cancel("L3", "A1"))); // a reuse: refused, and A's expectation fails on it
  REQUIRE(initiator->wait_app(4, kTimeout));
  REQUIRE(initiator->send(cancel("K", "L3", "200"))); // cancels B
  REQUIRE(initiator->wait_app(5, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto seen = lines(*initiator);
  REQUIRE(seen.size() == 5);
  CHECK(seen[2] == "8 5/0 L3 B1 200@101.00 cum 0");
  CHECK(seen[3] == "9 r6/0 L3 A1 to 1 duplicate_cl_ord_id");
  CHECK(seen[4] == "8 4/4 K L3 200@101.00 cum 0");
  CHECK(tag_text(message(*initiator, "8", "K"), 37) == order_id_of(*initiator, "B1"));
  CHECK(outcome.status == Status::fail); // A's own expectation: the reuse was about A
  const auto state = read_json(run.out() / "broker_state.json");
  CHECK(book_order(state, "a").at("status") == "New");
  CHECK(book_order(state, "a").at("cl_ord_id") == "A1");
  CHECK(book_order(state, "b").at("status") == "Canceled");
  const auto why = joined(read_json(run.out() / "summary.json").at("diagnosis"));
  INFO(why);
  CHECK(contains(why, "L3"));
}

// FIX17-06. A new order cannot take the ClOrdID of another order's open request:
// it is refused, and a cancel naming that ClOrdID is about the one order that
// has it, whichever comes first in the scenario.
TEST_CASE("identity: a new order cannot take an open request's ClOrdID", "[serve][identity][c09c][fix17-06]") {
  const bool a_first = GENERATE(true, false);
  INFO("the order with the open request comes first: " << a_first);
  const auto a = order_plan("a", kReplaceStaysOpen);
  const auto b = order_plan("b", R"({ "ack": {} }, { "expect": { "request": "cancel", "within_ms": 6000 } },
                                    { "accept_cancel": {} })",
                            "200");
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, scenario_of(a_first ? std::vector{a, b} : std::vector{b, a}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->send(replace("L3", "L1", "101.00")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(new_order("L3", "200")));
  REQUIRE(initiator->wait_app(3, kTimeout));
  REQUIRE(initiator->send(cancel("K", "L3")));
  REQUIRE(wait_reject(*initiator, "K"));
  run.request_stop();
  CHECK(run.finish().termination == Termination::interrupted);
  initiator->stop();
  const auto seen = lines(*initiator);
  REQUIRE(seen.size() == 4);
  CHECK(seen[2] == "8 8/E L3 - 100@<absent> cum 0"); // the reject, with the status of the order that has L3
  CHECK(seen[3] == "9 r3/E K L1 to 1 request_already_pending");
  CHECK(tag_text(message(*initiator, "9", "K"), 37) == order_id_of(*initiator, "L1"));
  const auto state = read_json(run.out() / "broker_state.json");
  REQUIRE(state.at("orders").size() == 1);
  CHECK(book_order(state, "a").at("cl_ord_id") == "L1");
  check_rejects_agree(run, *initiator);
}

// A chain that was overtaken: L4 was refused while L3 was pending, and L5 still
// names it when L3 has been accepted. Refused as stale, about the order; the
// second expectation goes on waiting, as it did when L4 was unknown.
TEST_CASE("identity: a late link of a refused chain does not decide the next expect", "[serve][identity][s-17]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({order_plan("o1", R"({ "ack": {} },
                                 { "expect": { "request": "replace", "within_ms": 6000 } },
                                 { "pending_replace": {} },
                                 { "accept_replace": {}, "after_ms": 4000 },
                                 { "expect": { "request": "replace", "within_ms": 6000 } },
                                 { "accept_replace": {} },
                                 { "hold": {} })")}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->send(replace("L3", "L1", "101.00")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(replace("L4", "L3", "102.00")));
  REQUIRE(initiator->wait_app(4, kTimeout));
  REQUIRE(initiator->send(replace("L5", "L4", "103.00")));
  REQUIRE(initiator->wait_app(5, kTimeout));
  REQUIRE(initiator->send(replace("L6", "L5", "104.00"))); // the link after it
  REQUIRE(initiator->wait_app(6, kTimeout));
  REQUIRE(initiator->send(replace("L7", "L3", "105.00")));
  REQUIRE(initiator->wait_app(7, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto seen = lines(*initiator);
  REQUIRE(seen.size() == 7);
  CHECK(seen[2] == "9 r3/E L4 L1 to 2 request_already_pending");
  CHECK(seen[4] == "9 r99/0 L5 L4 to 2 stale_orig_cl_ord_id");
  CHECK(tag_text(message(*initiator, "9", "L5"), 37) == order_id_of(*initiator, "L1"));
  CHECK(seen[5] == "9 r99/0 L6 L5 to 2 stale_orig_cl_ord_id");
  CHECK(seen[6] == "8 5/0 L7 L3 100@105.00 cum 0");
  CHECK(outcome.status == Status::pass);
}

// C16. The same chain where the scenario has no expect at all: every request is
// refused, and each refusal names the order, its status and its last accepted
// ClOrdID. The refusals are in the broker's book.
TEST_CASE("identity: without expect a chain of replaces is refused about its order", "[serve][identity][c16]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({order_plan("o1", R"({ "ack": {} },
                                 { "trade": { "qty": "40", "px": "100.00" }, "after_ms": 100 },
                                 { "hold": {} })")},
                           true));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(replace("L3", "L1", "101.00")));
  REQUIRE(initiator->send(replace("L4", "L3", "102.00")));
  REQUIRE(initiator->send(cancel("K", "L4")));
  REQUIRE(initiator->send(cancel("K2", "NOPE")));
  REQUIRE(initiator->send(cancel("K2", "NOPE"))); // without expect a repeat is answered again
  REQUIRE(initiator->wait_app(7, kTimeout));
  REQUIRE(run.wait_printed("waiting for the initiator's Logout"));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(lines(*initiator)
        == std::vector<std::string>{"8 0/0 L1 - 100@100.00 cum 0",
                                    "8 F/1 L1 - 100@100.00 cum 40",
                                    "9 r99/1 L3 L1 to 2 replace_requests_not_supported",
                                    "9 r99/1 L4 L1 to 2 replace_requests_not_supported",
                                    "9 r99/1 K L1 to 1 cancel_requests_not_supported",
                                    "9 r1/8 K2 NOPE to 1 cancel_requests_not_supported",
                                    "9 r1/8 K2 NOPE to 1 cancel_requests_not_supported"});
  check_rejects_agree(run, *initiator);
  const auto order_id = order_id_of(*initiator, "L1");
  for (const char *cl : {"L3", "L4", "K"}) {
    CHECK(tag_text(message(*initiator, "9", cl), 37) == order_id);
  }
  CHECK(tag_text(message(*initiator, "9", "K2"), 37) == "NONE");
  CHECK(outcome.status == Status::pass);
  const auto state = read_json(run.out() / "broker_state.json");
  const auto rejects = book_order(state, "o1").at("cancel_rejects");
  REQUIRE(rejects.size() == 3);
  CHECK(rejects.at(1).at("cl_ord_id") == "L4");
  CHECK(rejects.at(1).at("orig_cl_ord_id") == "L3");
  CHECK(rejects.at(1).at("sent_orig_cl_ord_id") == "L1");
  CHECK(book_order(state, "o1").at("versions").size() == 1);
}

// A reused ClOrdID while a request is open is refused like any second request
// and stops nothing: L3 is answered as the scenario says, and the next expect
// gets its request. In turn: L4 used again and naming the open L3, L4 naming
// L1, and L3 itself with other content, open or still held.
TEST_CASE("identity: a reused ClOrdID does not disturb the open request", "[serve][identity][s-17][c08b]") {
  const std::string reuse = GENERATE("L4 names L3", "L4 names L1", "L3 changed", "L3 changed while held");
  INFO(reuse);
  const bool held = reuse == "L3 changed while held";
  const std::string first = held ? R"({ "expect": { "request": "replace", "within_ms": 6000 }, "after_ms": 4000 },
                                      { "pending_replace": {} }, { "accept_replace": {} })"
                                 : R"({ "expect": { "request": "replace", "within_ms": 6000 } },
                                      { "pending_replace": {} }, { "accept_replace": {}, "after_ms": 4000 })";
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({order_plan("o1", R"({ "ack": {} }, )" + first +
                                                 R"(, { "expect": { "request": "cancel", "within_ms": 6000 } },
                                                      { "accept_cancel": {} })")}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->send(replace("L3", "L1", "101.00")));
  std::string used = "L3";
  if (!held) {
    REQUIRE(initiator->wait_app(2, kTimeout));
  }
  if (reuse.starts_with("L4")) {
    used = "L4";
    REQUIRE(initiator->send(replace("L4", "L3", "102.00")));
  }
  REQUIRE(initiator->send(replace(used, reuse == "L4 names L3" ? "L3" : "L1", "103.00")));
  REQUIRE(initiator->wait_app(used == "L4" ? 5 : 4, kTimeout)); // ... Replaced
  REQUIRE(initiator->send(cancel("K", "L3")));
  REQUIRE(initiator->wait_app(used == "L4" ? 6 : 5, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  std::vector<std::string> expected{"8 0/0 L1 - 100@100.00 cum 0"};
  const std::string pending = "8 E/E L3 L1 100@100.00 cum 0";
  if (!held) {
    expected.push_back(pending);
  }
  if (used == "L4") {
    expected.emplace_back("9 r3/E L4 L1 to 2 request_already_pending");
  }
  expected.push_back(std::format("9 r6/{} {} L1 to 2 duplicate_cl_ord_id", held ? "0" : "E", used));
  if (held) {
    expected.push_back(pending);
  }
  expected.emplace_back("8 5/0 L3 L1 100@101.00 cum 0");
  expected.emplace_back("8 4/4 K L3 100@101.00 cum 0");
  CHECK(lines(*initiator) == expected);
  CHECK(outcome.status == Status::pass);
  // Not passed over in silence: the reuse is a message the scenario did not expect.
  CHECK(read_json(run.out() / "summary.json").at("unexpected").at("count") == 1);
}

// PossDupFlag=Y, which QuickFIX's own send() would strip: a raw peer. The same
// L4 again while L3 is open.
TEST_CASE("identity: a refused request with PossDupFlag is a repeat", "[serve][identity][fix-17-diag]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, scenario_of({order_plan("o1", kReplaceStaysOpen)}));
  RawInitiator raw(run.port());
  raw.logon();
  REQUIRE(raw.read_messages(1).find("\x01" "35=A\x01") != std::string::npos);
  raw.send(new_order("L1"), "D");
  (void)raw.read_messages(2);
  raw.send(replace("L3", "L1", "101.00"), "G");
  (void)raw.read_messages(3);
  const auto l4 = replace("L4", "L3", "102.00");
  const std::vector<HeaderField> dup{{FIX::FIELD::PossDupFlag, "Y"},
                                     {FIX::FIELD::OrigSendingTime,
                                      FIX::UtcTimeStampConvertor::convert(FIX::UtcTimeStamp::now(), 3)}};
  raw.send(l4, "G");
  raw.send(l4, "G", dup);
  // Logon, New, Pending Replace, the reject of L4, Replaced, the fill, the broker's Logout.
  (void)raw.read_messages(7);
  raw.logout();
  run.finish();
  std::size_t rejects = 0;
  for (const auto &m : raw.messages()) {
    rejects += RawInitiator::field(m, 35) == "9" ? 1U : 0U;
  }
  CHECK(rejects == 1);
  const auto summary = read_json(run.out() / "summary.json");
  const auto repeat = request_named(summary, "L4", 1);
  CHECK(repeat.at("poss_dup") == true);
  CHECK(repeat.at("route") == "duplicate_delivery");
  CHECK(repeat.at("answer") == "none");
  CHECK(book_order(read_json(run.out() / "broker_state.json"), "o1").at("cl_ord_id") == "L3");
}

// The broker refused L3 by the scenario's own step. A request that still names
// L3 is a stale one, not a late link of a chain: it decides the next expect.
TEST_CASE("identity: a request naming a refused replace decides the next expect", "[serve][identity][control]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({order_plan("o1", R"({ "ack": {} },
                                 { "expect": { "request": "replace", "within_ms": 6000 } },
                                 { "reject_replace": {} },
                                 { "expect": { "request": "replace", "within_ms": 6000 } },
                                 { "accept_replace": {} },
                                 { "hold": {} })")}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->send(replace("L3", "L1", "101.00")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(replace("L4", "L3", "102.00")));
  REQUIRE(initiator->wait_app(3, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(lines(*initiator)
        == std::vector<std::string>{"8 0/0 L1 - 100@100.00 cum 0", "9 r2/0 L3 L1 to 2 broker_option",
                                    "9 r99/0 L4 L3 to 2 stale_orig_cl_ord_id"});
  CHECK(outcome.status == Status::fail);
  CHECK(read_json(run.out() / "summary.json").at("client_expectations").at("listed").at(1).at("result") == "mismatch");
  check_rejects_agree(run, *initiator);
}

// X is refused for order A, then used again for order B and refused there too.
// It is the name of neither: Y(41=X) touches no order and decides nothing, and
// A's expect still gets its cancel.
TEST_CASE("identity: a ClOrdID refused for two orders names neither", "[serve][identity][c09c]") {
  const auto plan = [](std::string_view id, std::string_view qty) {
    return order_plan(id, R"({ "ack": {} }, { "expect": { "request": "replace", "within_ms": 6000 } },
                             { "reject_replace": {} },
                             { "expect": { "request": "cancel", "within_ms": 6000 } }, { "accept_cancel": {} })", qty);
  };
  const bool a_first = GENERATE(true, false);
  INFO("A first in the scenario: " << a_first);
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of(a_first ? std::vector{plan("a", "100"), plan("b", "200")}
                                   : std::vector{plan("b", "200"), plan("a", "100")}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("A1")));
  REQUIRE(initiator->send(new_order("B1", "200")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(replace("X", "A1", "101.00")));
  REQUIRE(initiator->wait_app(3, kTimeout));
  REQUIRE(initiator->send(replace("X", "B1", "101.00", "200")));
  REQUIRE(initiator->wait_app(4, kTimeout));
  auto y = cancel("Y", "X", "200");
  REQUIRE(initiator->send(y));
  REQUIRE(initiator->wait_app(5, kTimeout));
  y.getHeader().setField(FIX::FIELD::PossResend, "Y"); // the refused message again: not answered
  REQUIRE(initiator->send(y));
  REQUIRE(initiator->send(cancel("K", "A1")));
  REQUIRE(initiator->wait_app(6, kTimeout));
  run.finish();
  initiator->stop();
  const auto seen = lines(*initiator);
  REQUIRE(seen.size() == 6);
  CHECK(seen[2] == "9 r2/0 X A1 to 2 broker_option");
  CHECK(seen[3] == "9 r6/0 X B1 to 2 duplicate_cl_ord_id");
  CHECK(seen[4] == "9 r1/8 Y X to 1 ambiguous_orig_cl_ord_id");
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(request_named(summary, "Y").at("route") == "ambiguous_order");
  CHECK(request_named(summary, "Y").at("refers_to") == "ambiguous");
  CHECK(request_named(summary, "Y").at("script").is_null());
  CHECK(request_named(summary, "Y", 1).at("route") == "duplicate_delivery");
  CHECK(request_named(summary, "Y", 1).at("script").is_null()); // a repeat stays with what it repeats
  CHECK(request_named(summary, "Y", 1).at("cl_ord_id_used_by").at("event_id")
        == request_named(summary, "Y").at("event_id"));
  CHECK(request_named(summary, "Y").at("cl_ord_id_used_by").is_null());
  CHECK(seen[5] == "8 4/4 K A1 100@100.00 cum 0");
  check_rejects_agree(run, *initiator);
}

/// Waits for an ExecutionReport of this ExecType under `cl`, whatever else arrives.
bool wait_report(SyntheticInitiator &initiator, const std::string &exec_type, const std::string &cl) {
  for (std::size_t seen = 1; initiator.wait_app(seen, kTimeout); ++seen) {
    const auto m = initiator.received().at(seen - 1);
    if (type_of(m) == "8" && tag_text(m, 150) == exec_type && tag_text(m, 11) == cl) {
      return true;
    }
  }
  return false;
}

/// The one rejected order `cl`: "<39> <37> <55> <54> <38> <14>/<151> @<6> <103> <58>".
std::string refused_order(const SyntheticInitiator &initiator, const std::string &cl) {
  std::string found;
  for (const auto &m : initiator.received()) {
    if (type_of(m) == "8" && tag_text(m, 150) == "8" && tag_text(m, 11) == cl) {
      CHECK(found.empty());
      found = std::format("{} {} {} {} {} {}/{} @{} {} {}", tag_text(m, 39), tag_text(m, 37), tag_text(m, 55),
                          tag_text(m, 54), tag_text(m, 38), tag_text(m, 14), tag_text(m, 151), tag_text(m, 6),
                          tag_text(m, 103), tag_text(m, 58));
    }
  }
  return found;
}

json event_of(ServeRun &run, const std::string &type) {
  for (const auto &e : read_events(run.out() / "events.jsonl")) {
    if (e.at("type") == type) {
      return e.at("context");
    }
  }
  FAIL("events.jsonl has no " << type);
  return {};
}

constexpr std::string_view kNoOrder = "8 NONE SYNX 1 200 0/0 @0 6 duplicate_cl_ord_id";

// FIX17-06: every ClOrdID a request has used, whatever became of it. The new
// order L3 is refused; the next one, under a ClOrdID of its own, is taken and
// can be canceled, and so can the first order. The answer carries the status of
// the order that goes by L3, or none. No report of order a waits for a timer
// after the client has sent L3, but for the 4 s in which a request stays open.
TEST_CASE("identity: a new order is refused under every ClOrdID a request used", "[serve][identity][fix17-06]") {
  struct Way {
    std::string_view name;
    std::string_view steps; ///< of order a, after the ack
    std::string_view status; ///< in the refusal; empty: no order goes by L3
    bool replaced;           ///< L3 is accepted in the end
  };
  const auto way = GENERATE(
      Way{"held", R"({ "expect": { "request": "replace", "within_ms": 6000 }, "after_ms": 4000 }, { "accept_replace": {} })",
          "0", true},
      Way{"pending", R"({ "expect": { "request": "replace", "within_ms": 6000 } }, { "pending_replace": {} },
                        { "accept_replace": {}, "after_ms": 4000 })",
          "E", true},
      Way{"accepted", R"({ "expect": { "request": "replace", "within_ms": 6000 } }, { "accept_replace": {} })", "0", true},
      Way{"refused", R"({ "expect": { "request": "replace", "within_ms": 6000 } }, { "reject_replace": {} })", "", false});
  INFO("the replace L3 is " << way.name);
  constexpr std::string_view kCancel = R"({ "expect": { "request": "cancel", "within_ms": 10000 } }, { "accept_cancel": {} })";
  // The steps of order a may take 20 s in all, so the scenario may take longer.
  ServeRun run(Timeouts{.logon = 20, .order = 20, .logout = 20, .hold = 0, .scenario = 40}, std::nullopt, {}, {},
               scenario_of({order_plan("a", std::format(R"({{ "ack": {{}} }}, {}, {})", way.steps, kCancel)),
                            order_plan("b", std::format(R"({{ "ack": {{}} }}, {})", kCancel), "200")}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(wait_report(*initiator, "0", "L1"));
  REQUIRE(initiator->send(replace("L3", "L1", "101.00")));
  if (way.name == "refused") {
    REQUIRE(wait_reject(*initiator, "L3"));
  } else if (way.name != "held") {
    REQUIRE(wait_report(*initiator, way.name == "pending" ? "E" : "5", "L3"));
  }
  REQUIRE(initiator->send(new_order("L3", "200")));
  REQUIRE(wait_report(*initiator, "8", "L3"));
  REQUIRE(initiator->send(new_order("M1", "200")));
  REQUIRE(wait_report(*initiator, "0", "M1"));
  REQUIRE(initiator->send(cancel("K", "M1", "200")));
  REQUIRE(wait_report(*initiator, "4", "K"));
  if (way.replaced) {
    REQUIRE(wait_report(*initiator, "5", "L3"));
  }
  REQUIRE(initiator->send(cancel("K1", way.replaced ? "L3" : "L1")));
  const auto &outcome = run.finish();
  initiator->stop();

  const auto l1 = order_id_of(*initiator, "L1");
  CHECK(refused_order(*initiator, "L3")
        == (way.status.empty() ? std::string{kNoOrder}
                               : std::format("{} {} SYNX 1 100 0/100 @0.000000 6 duplicate_cl_ord_id", way.status, l1)));
  CHECK(tag_text(message(*initiator, "8", "K"), 150) == "4");
  CHECK(tag_text(message(*initiator, "8", "K1"), 37) == l1);
  CHECK(outcome.status == Status::pass);
  const auto state = read_json(run.out() / "broker_state.json");
  REQUIRE(state.at("orders").size() == 2);
  CHECK(book_order(state, "a").at("cl_ord_id") == "K1");
  CHECK(book_order(state, "b").at("cl_ord_id") == "K");
  // What the run says about it.
  const auto by = event_of(run, "order_conflicts_with_held_clordid").at("cl_ord_id_used_by");
  CHECK(by.at("msg_type") == "G");
  CHECK(by.at("event_id") == request_named(read_json(run.out() / "summary.json"), "L3").at("event_id"));
  const auto about = event_of(run, "order_refused").at("about_order");
  CHECK(about == (way.status.empty() ? json(nullptr) : json(l1)));
  CHECK(run.printed("ClOrdID L3 was already used by an earlier OrderCancelReplaceRequest"));
  CHECK(contains(joined(outcome.warnings), "reused a ClOrdID"));
}

// The refusal states the order that has the ClOrdID, not the one refused: here
// 40 of 100 sold are filled (FIX 4.4 Vol 4, order state matrix F.1.a).
TEST_CASE("identity: a refused reuse carries the status of the order it names", "[serve][identity][fix17-06]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({order_plan("a", R"({ "ack": {} }, { "trade": { "qty": "40", "px": "limit" } }, { "hold": {} })"),
                            order_plan("b", R"({ "ack": {} }, { "hold": {} })", "200")}));
  auto initiator = run.initiator();
  auto sell = new_order("L1");
  sell.setField(FIX::FIELD::Side, "2");
  sell.setField(FIX::FIELD::Symbol, "SYNY");
  REQUIRE(initiator->send(sell));
  REQUIRE(wait_report(*initiator, "F", "L1"));
  REQUIRE(initiator->send(new_order("L1", "200")));
  REQUIRE(wait_report(*initiator, "8", "L1"));
  auto no_qty = new_order("L1", "200"); // no ExecutionReport can answer it: refused for what it lacks
  no_qty.removeField(FIX::FIELD::OrderQty);
  REQUIRE(initiator->send(no_qty));
  REQUIRE(initiator->wait_app(4, kTimeout));
  REQUIRE(initiator->send(new_order("M1", "200")));
  CHECK(run.finish().status == Status::pass);
  initiator->stop();
  CHECK(refused_order(*initiator, "L1")
        == std::format("1 {} SYNY 2 100 40/60 @100.000000 6 duplicate_cl_ord_id", order_id_of(*initiator, "L1")));
  const auto lacking = initiator->received().at(3);
  CHECK(type_of(lacking) == "j");
  CHECK(tag_text(lacking, 58) == "missing_required_field");
  const auto state = read_json(run.out() / "broker_state.json");
  CHECK(book_order(state, "a").at("cum_qty") == 40);
  CHECK(book_order(state, "b").at("cl_ord_id") == "M1");
}

// The cases that ended the run as an ERROR of FaultHex itself, or let the
// ClOrdID through unnoticed: after an accepted cancel, after a chain, and in a
// scenario without `expect`.
TEST_CASE("identity: a request's ClOrdID stays spent after the order is done or replaced again",
          "[serve][identity][fix17-06]") {
  const auto b = order_plan("b", R"({ "ack": {} }, { "hold": {} })", "200");
  const auto try_reuse = [](SyntheticInitiator &initiator, const std::string &cl) {
    REQUIRE(initiator.send(new_order(cl, "200")));
    REQUIRE(wait_report(initiator, "8", cl));
    REQUIRE(initiator.send(new_order("M1", "200")));
  };
  SECTION("an accepted cancel") {
    ServeRun run(Timeouts{}, std::nullopt, {}, {},
                 scenario_of({order_plan("a", R"({ "ack": {} }, { "expect": { "request": "cancel", "within_ms": 6000 } },
                                                 { "accept_cancel": {} })"),
                              b}));
    auto initiator = run.initiator();
    REQUIRE(initiator->send(new_order("L1")));
    REQUIRE(wait_report(*initiator, "0", "L1"));
    REQUIRE(initiator->send(cancel("K", "L1")));
    REQUIRE(wait_report(*initiator, "4", "K"));
    try_reuse(*initiator, "K");
    CHECK(run.finish().status == Status::pass);
    initiator->stop();
    CHECK(refused_order(*initiator, "K")
          == std::format("4 {} SYNX 1 100 0/0 @0.000000 6 duplicate_cl_ord_id", order_id_of(*initiator, "L1")));
  }
  SECTION("a replace that was replaced") {
    ServeRun run(Timeouts{}, std::nullopt, {}, {},
                 scenario_of({order_plan("a", R"({ "ack": {} }, { "expect": { "request": "replace", "within_ms": 6000 } },
                                                 { "accept_replace": {} },
                                                 { "expect": { "request": "replace", "within_ms": 6000 } },
                                                 { "accept_replace": {} }, { "hold": {} })"),
                              b}));
    auto initiator = run.initiator();
    REQUIRE(initiator->send(new_order("L1")));
    REQUIRE(wait_report(*initiator, "0", "L1"));
    REQUIRE(initiator->send(replace("L3", "L1", "101.00")));
    REQUIRE(wait_report(*initiator, "5", "L3"));
    REQUIRE(initiator->send(replace("L5", "L3", "102.00")));
    REQUIRE(wait_report(*initiator, "5", "L5"));
    try_reuse(*initiator, "L3");
    CHECK(run.finish().status == Status::pass);
    initiator->stop();
    CHECK(refused_order(*initiator, "L3")
          == std::format("0 {} SYNX 1 100 0/100 @0.000000 6 duplicate_cl_ord_id", order_id_of(*initiator, "L1")));
  }
  SECTION("in a scenario without expect") {
    ServeRun run(Timeouts{}, std::nullopt, {}, {}, scenario_of({order_plan("a", R"({ "ack": {} }, { "hold": {} })"), b}));
    auto initiator = run.initiator();
    REQUIRE(initiator->send(new_order("L1")));
    REQUIRE(wait_report(*initiator, "0", "L1"));
    REQUIRE(initiator->send(cancel("K", "L1")));
    REQUIRE(wait_reject(*initiator, "K"));
    REQUIRE(initiator->send(cancel("M1", "NOPE"))); // about no order: M1 stays free
    REQUIRE(wait_reject(*initiator, "M1"));
    try_reuse(*initiator, "K");
    CHECK(run.finish().status == Status::pass);
    initiator->stop();
    CHECK(refused_order(*initiator, "K") == kNoOrder);
    CHECK(event_of(run, "order_conflicts_with_held_clordid").at("cl_ord_id_used_by").at("msg_type") == "F");
    CHECK(wait_report(*initiator, "0", "M1"));
  }
}

// An order the broker refused has spent its ClOrdID too, as it has for requests:
// the same order again gets the same refusal, another one is a reuse. A request
// that named no order has not (a client that corrects a mistyped OrigClOrdID).
TEST_CASE("identity: a refused order's ClOrdID is spent, that of a request about no order is not",
          "[serve][identity][fix17-06]") {
  const bool corrected = GENERATE(true, false);
  INFO("a correct order comes in the end: " << corrected);
  ServeRun run(Timeouts{.logon = 20, .order = 20, .logout = 20, .hold = 0, .scenario = corrected ? 60 : 12}, std::nullopt,
               {}, {},
               scenario_of({order_plan("a", R"({ "ack": {} }, { "expect": { "request": "cancel", "within_ms": 6000 } },
                                                { "accept_cancel": {} })")}));
  auto initiator = run.initiator();
  std::size_t seen = 0;
  const auto answer = [&](auto message) {
    REQUIRE(initiator->send(message));
    REQUIRE(initiator->wait_app(++seen, kTimeout));
    return initiator->received().at(seen - 1);
  };
  const auto wrong = new_order("X", "70"); // no script takes 70
  auto unread = new_order("U", "100");
  unread.setField(FIX::FIELD::OrdType, "K"); // valid FIX, not modelled: never read as an order
  CHECK(tag_text(answer(wrong), 58) == "no_matching_script");
  CHECK(tag_text(answer(wrong), 58) == "no_matching_script");
  CHECK(tag_text(answer(new_order("X")), 58) == "duplicate_cl_ord_id"); // corrected, but not renamed
  CHECK(tag_text(answer(unread), 58) == "unsupported_ord_type");
  CHECK(tag_text(answer(unread), 58) == "unsupported_ord_type");
  CHECK(tag_text(answer(new_order("U")), 58) == "duplicate_cl_ord_id");
  CHECK(tag_text(answer(cancel("N", "NOPE")), 58) == "unknown_order");
  if (corrected) {
    CHECK(tag_text(answer(new_order("N")), 150) == "0");
    CHECK(tag_text(answer(cancel("K", "N")), 150) == "4");
    CHECK(run.finish().status == Status::pass);
    initiator->stop();
    return;
  }
  // The script never gets its order: the console says what became of the corrected one, once.
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.status == Status::error);
  const auto why = joined(read_json(run.out() / "summary.json").at("diagnosis"));
  INFO(why);
  CHECK(contains(why, "2 order(s) were refused for a ClOrdID already used in the run"));
}

// PossResend changes nothing about a spent ClOrdID. An order so marked that the
// run never saw is neither taken nor answered: the order itself can still come,
// once, but no request can use its ClOrdID, and one that tried has used it up.
TEST_CASE("identity: PossResend and a new order's ClOrdID", "[serve][identity][fix17-06]") {
  const auto resend = [](FIX44::NewOrderSingle order) {
    order.getHeader().setField(FIX::FIELD::PossResend, "Y");
    return order;
  };
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({order_plan("a", R"({ "ack": {} }, { "expect": { "request": "cancel", "within_ms": 6000 } },
                                                { "reject_cancel": {} }, { "hold": {} })"),
                            order_plan("b", R"({ "ack": {} }, { "hold": {} })", "200"),
                            order_plan("c", R"({ "ack": {} }, { "hold": {} })", "200")}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(wait_report(*initiator, "0", "L1"));
  REQUIRE(initiator->send(cancel("K", "L1")));
  REQUIRE(wait_reject(*initiator, "K"));
  REQUIRE(initiator->send(resend(new_order("K", "200"))));
  REQUIRE(wait_report(*initiator, "8", "K"));

  const auto m1 = new_order("M1", "200");
  REQUIRE(initiator->send(resend(m1))); // not answered
  REQUIRE(initiator->send(m1));         // taken
  REQUIRE(initiator->send(m1));         // a repeat: script c stays free
  REQUIRE(initiator->send(resend(new_order("U", "200"))));
  REQUIRE(initiator->send(cancel("U", "L1")));
  REQUIRE(wait_reject(*initiator, "U"));
  REQUIRE(initiator->send(new_order("U", "200")));
  REQUIRE(wait_report(*initiator, "8", "U"));
  REQUIRE(initiator->send(new_order("M2", "200")));
  CHECK(run.finish().status == Status::pass);
  initiator->stop();
  CHECK(refused_order(*initiator, "K") == kNoOrder);
  CHECK(refused_order(*initiator, "U") == kNoOrder);
  CHECK(tag_text(message(*initiator, "9", "U"), 102) == "6");
  const auto state = read_json(run.out() / "broker_state.json");
  CHECK(state.at("orders").size() == 3);
  CHECK(book_order(state, "b").at("cl_ord_id") == "M1");
  CHECK(book_order(state, "c").at("cl_ord_id") == "M2");
}

// What the console says of requests that named no order: in the window, and
// sent at once on the report before it.
TEST_CASE("identity: the console counts requests that named no order", "[serve][identity][fix-17-diag]") {
  const bool before_window = GENERATE(false, true);
  INFO("before the window: " << before_window);
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_of({order_plan("o1", std::format(R"({{ "ack": {{}} }},
                                 {{ "expect": {{ "request": "cancel", "within_ms": {} }}, "after_ms": {} }},
                                 {{ "accept_cancel": {{}} }})",
                                                         before_window ? 500 : 3000, before_window ? 4000 : 0))}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  if (!before_window) {
    REQUIRE(run.wait_printed("expecting a cancel request"));
  }
  REQUIRE(initiator->send(cancel("L1", "NOPE")));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.status == Status::fail);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK((request_named(summary, "L1").at("received_ms").get<std::int64_t>()
         < summary.at("client_expectations").at("listed").at(0).at("activated_ms").get<std::int64_t>())
        == before_window);
  const auto why = joined(summary.at("diagnosis"));
  INFO(why);
  CHECK(contains(why, "1 request(s) naming no order of this run"));
  CHECK(contains(why, "1 of them with a ClOrdID already used"));
}

// Controls: what was right and stays so. An OrigClOrdID never used names no
// order; one that names the last accepted ClOrdID finds the open request.
TEST_CASE("identity: unknown and current references during a pending replace", "[serve][identity][control]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, scenario_of({order_plan("o1", kReplaceStaysOpen)}));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(new_order("L1")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  REQUIRE(initiator->send(replace("L3", "L1", "101.00")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(replace("L4", "NOPE", "102.00")));
  REQUIRE(initiator->send(replace("L5", "L1", "103.00")));
  REQUIRE(initiator->wait_app(6, kTimeout));
  const auto &outcome = run.finish();
  initiator->stop();
  const auto seen = lines(*initiator);
  REQUIRE(seen.size() == 6);
  CHECK(seen[2] == "9 r1/8 L4 NOPE to 2 unknown_order");
  CHECK(tag_text(message(*initiator, "9", "L4"), 37) == "NONE");
  CHECK(seen[3] == "9 r3/E L5 L1 to 2 request_already_pending");
  CHECK(seen[4] == "8 5/0 L3 L1 100@101.00 cum 0");
  CHECK(outcome.status == Status::pass);
}

} // namespace faulthex::test
