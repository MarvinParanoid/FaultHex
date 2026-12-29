// M1.3: Application Replay end to end. A serve run with a scenario whose
// repeat_report steps send an earlier report again; a QuickFIX initiator on
// loopback receives it. Each test compares the frames the initiator actually
// received, field by field, against an explicit list of what a repeat may
// change -- MsgSeqNum(34), SendingTime(52), BodyLength(9), CheckSum(10) and,
// only when asked, PossResend(97) -- and then reads the run's artifacts.
// Synthetic identifiers only; every session is on 127.0.0.1.

#include "json_text.hpp"
#include "serve_harness.hpp"

#include <quickfix/FixFields.h>
#include <quickfix/fix44/BusinessMessageReject.h>
#include <quickfix/fix44/NewOrderSingle.h>
#include <quickfix/fix44/OrderCancelReplaceRequest.h>
#include <quickfix/fix44/OrderCancelRequest.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace faulthex::test {
namespace {

using namespace std::chrono_literals;
using experiment::Status;

constexpr std::string_view kLimit100 = R"({ "side": "buy", "ord_type": "limit", "qty": "100", "limit_px": "100.00" })";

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

FIX44::NewOrderSingle market_order(const std::string &cl, const std::string &qty, const std::string &side = "1") {
  auto order = synthetic_order(cl, "SYNX", qty);
  order.removeField(FIX::FIELD::TimeInForce);
  order.removeField(FIX::FIELD::ExecInst);
  order.setField(FIX::FIELD::Side, side);
  return order;
}

FIX44::OrderCancelRequest cancel_of(const std::string &orig, const std::string &cl) {
  FIX44::OrderCancelRequest m;
  m.setField(FIX::FIELD::OrigClOrdID, orig);
  m.setField(FIX::FIELD::ClOrdID, cl);
  m.setField(FIX::FIELD::Symbol, "SYNX");
  m.setField(FIX::FIELD::Side, "1");
  m.setField(FIX::FIELD::TransactTime, FIX::UtcTimeStampConvertor::convert(FIX::UtcTimeStamp::now(), 3));
  m.setField(FIX::FIELD::OrderQty, "100");
  return m;
}

FIX44::OrderCancelReplaceRequest replace_of(const std::string &orig, const std::string &cl, const std::string &qty,
                                            const std::string &px) {
  FIX44::OrderCancelReplaceRequest m;
  m.setField(FIX::FIELD::OrigClOrdID, orig);
  m.setField(FIX::FIELD::ClOrdID, cl);
  m.setField(FIX::FIELD::Symbol, "SYNX");
  m.setField(FIX::FIELD::Side, "1");
  m.setField(FIX::FIELD::TransactTime, FIX::UtcTimeStampConvertor::convert(FIX::UtcTimeStamp::now(), 3));
  m.setField(FIX::FIELD::OrderQty, qty);
  m.setField(FIX::FIELD::OrdType, "2");
  m.setField(FIX::FIELD::Price, px);
  m.setField(FIX::FIELD::HandlInst, "1");
  return m;
}

FIX44::BusinessMessageReject bmr_of(const std::string &ref_seq, const std::string &ref_type) {
  FIX44::BusinessMessageReject m(FIX::RefMsgType(ref_type), FIX::BusinessRejectReason(0));
  m.setField(FIX::FIELD::RefSeqNum, ref_seq);
  m.setField(FIX::FIELD::Text, "SYN-PRIVATE-58");
  return m;
}

std::string tag(const FIX::Message &m, int t) { return tag_text(m, t); }
std::string type_of(const FIX::Message &m) { return m.getHeader().getField(FIX::FIELD::MsgType); }
std::uint64_t seq_of(const FIX::Message &m) { return std::stoull(m.getHeader().getField(FIX::FIELD::MsgSeqNum)); }

std::vector<FIX::Message> answers(const SyntheticInitiator &initiator) {
  std::vector<FIX::Message> out;
  for (const auto &m : initiator.received()) {
    const auto t = type_of(m);
    if (t == "8" || t == "9") {
      out.push_back(m);
    }
  }
  return out;
}

/// "8:0/0", "8:F/1", "9:r2/0": the shape of the conversation, for one CHECK.
std::string shape(const std::vector<FIX::Message> &ms) {
  std::string out;
  for (const auto &m : ms) {
    if (!out.empty()) {
      out += " ";
    }
    out += type_of(m) == "8" ? std::format("8:{}/{}", tag(m, 150), tag(m, 39))
                             : std::format("9:r{}/{}", tag(m, 102), tag(m, 39));
  }
  return out;
}

using Fields = std::vector<std::pair<std::string, std::string>>;

void collect_fields(const FIX::FieldMap &map, const std::string &prefix, Fields &out) {
  for (auto f = map.begin(); f != map.end(); ++f) {
    out.emplace_back(prefix + std::to_string(f->getTag()), f->getString());
  }
  for (auto g = map.g_begin(); g != map.g_end(); ++g) {
    std::size_t k = 0;
    for (const FIX::FieldMap *entry : g->second) {
      collect_fields(*entry, std::format("{}{}[{}].", prefix, g->first, k++), out);
    }
  }
}

/// What differs between a received report and its received repeat beyond
/// what a repeat may change; empty when nothing does. The allowed list is
/// explicit: 9, 34, 52 always; 97 only with poss_resend, and then as Y.
std::string frame_difference(const FIX::Message &source, const FIX::Message &repeat, bool poss_resend) {
  Fields a;
  Fields b;
  collect_fields(source, "", a);
  collect_fields(repeat, "", b);
  if (a != b) {
    for (std::size_t k = 0; k < std::min(a.size(), b.size()); ++k) {
      if (a[k] != b[k]) {
        return std::format("body field {} / {} differs", a[k].first, b[k].first);
      }
    }
    return std::format("body has {} fields, the repeat {}", a.size(), b.size());
  }
  const std::set<int> may_change{FIX::FIELD::BodyLength, FIX::FIELD::MsgSeqNum, FIX::FIELD::SendingTime};
  Fields ha;
  Fields hb;
  collect_fields(source.getHeader(), "", ha);
  collect_fields(repeat.getHeader(), "", hb);
  std::map<std::string, std::string> left(ha.begin(), ha.end());
  std::map<std::string, std::string> right(hb.begin(), hb.end());
  const auto p97 = std::to_string(FIX::FIELD::PossResend);
  if (poss_resend) {
    if (!right.contains(p97) || right.at(p97) != "Y") {
      return "PossResend(97)=Y is missing";
    }
    right.erase(p97);
  }
  for (const auto &[t, v] : right) {
    if (!left.contains(t)) {
      return std::format("header field {} is new", t);
    }
    if (!may_change.contains(std::stoi(t)) && left.at(t) != v) {
      return std::format("header field {} differs", t);
    }
  }
  for (const auto &[t, v] : left) {
    if (!right.contains(t)) {
      return std::format("header field {} is gone", t);
    }
  }
  if (repeat.getHeader().isSetField(FIX::FIELD::PossDupFlag) || repeat.getHeader().isSetField(FIX::FIELD::OrigSendingTime)) {
    return "PossDupFlag(43) or OrigSendingTime(122) is set";
  }
  if (seq_of(repeat) <= seq_of(source)) {
    return "the repeat's MsgSeqNum is not after the source's";
  }
  return {};
}

std::string scenario_one(std::string_view steps, std::string_view match = kLimit100, int after_last_ms = 200) {
  return std::format(R"({{ "schema": "faulthex.scenario/1", "name": "m13-test",
    "orders": [ {{ "id": "o1", "match": {}, "steps": [ {} ] }} ],
    "end": {{ "after_last_step_ms": {} }} }})",
                     match, steps, after_last_ms);
}

#define REQUIRE_ANSWERS(initiator, n) REQUIRE((initiator)->wait_app((n), kTimeout))

std::vector<json> events_of(const ServeRun &run, std::string_view type) {
  std::vector<json> out;
  for (const auto &e : read_events(run.out() / "events.jsonl")) {
    if (text_of(e.at("type")) == type) {
      out.push_back(e);
    }
  }
  return out;
}

const json &order_of(const json &state, const std::string &script) {
  for (const auto &o : state.at("orders")) {
    if (text_of(o.at("script")) == script) {
      return o;
    }
  }
  FAIL("no order of script " << script);
  throw std::logic_error("unreachable");
}

void check_repeats_summary(const json &summary, std::size_t planned, std::size_t sent, std::size_t not_sent,
                           std::size_t unconfirmed, std::size_t not_reached) {
  REQUIRE(summary.contains("repeats"));
  const auto &r = summary.at("repeats");
  CHECK(r.at("planned").get<std::size_t>() == planned);
  CHECK(r.at("sent").get<std::size_t>() == sent);
  CHECK(r.at("not_sent").get<std::size_t>() == not_sent);
  CHECK(r.at("unconfirmed").get<std::size_t>() == unconfirmed);
  CHECK(r.at("not_reached").get<std::size_t>() == not_reached);
  CHECK(planned == sent + not_sent + unconfirmed + not_reached);
}

/// The book an identical run without its repeats would have: what INV-R1
/// compares (ids aside, which are new in every run).
json business_of(const json &order) {
  return json{{"status", order.at("status")},           {"order_qty", order.at("order_qty")},
              {"cum_qty", order.at("cum_qty")},         {"leaves_qty", order.at("leaves_qty")},
              {"avg_px", order.at("avg_px")},           {"executed_notional", order.at("executed_notional")},
              {"executions", order.at("executions")},   {"exec_ids", order.at("exec_ids").size()},
              {"trades", order.at("trades").size()},    {"reports", order.at("reports").size()},
              {"versions", order.at("versions").size()}, {"cancel_rejects", order.at("cancel_rejects").size()}};
}

} // namespace

// T01 / S32.
TEST_CASE("M1.3 T01 (S32): a repeated partial fill is the same report under a new MsgSeqNum; the book counts it once",
          "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "label": "fill1" },
                               { "repeat_report": { "step": "fill1" }, "after_ms": 200 },
                               { "trade": { "qty": "rest", "px": "100.00" }, "after_ms": 200 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-01", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 4);
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 4);
  CHECK(shape(ms) == "8:0/0 8:F/1 8:F/1 8:F/2");
  CHECK(frame_difference(ms[1], ms[2], false) == "");
  CHECK_FALSE(ms[2].getHeader().isSetField(FIX::FIELD::PossResend));
  CHECK(tag(ms[3], 14) == "100");
  INFO(outcome.summary);
  CHECK(outcome.status == Status::pass);
  const auto *repeats = find_check(outcome, "scenario.repeats_sent");
  REQUIRE(repeats != nullptr);
  CHECK(repeats->satisfied);
  CHECK(repeats->observed == "1 of 1 sent");

  const auto state = read_json(run.out() / "broker_state.json");
  const auto &order = state.at("orders").at(0);
  CHECK(text_of(order.at("status")) == "Filled");
  CHECK(order.at("cum_qty").get<std::int64_t>() == 100);
  CHECK(order.at("executions").get<std::int64_t>() == 2);
  CHECK(order.at("trades").size() == 2);
  CHECK(order.at("reports").size() == 3);
  CHECK(order.at("exec_ids").size() == 3);
  REQUIRE(order.at("repeats").size() == 1);
  const auto &r = order.at("repeats").at(0);
  CHECK(text_of(r.at("state")) == "sent");
  CHECK(r.at("step").get<std::size_t>() == 2);
  CHECK(r.at("source_step").get<std::size_t>() == 1);
  CHECK(text_of(r.at("source_label")) == "fill1");
  CHECK(text_of(r.at("msg_type")) == "8");
  CHECK(text_of(r.at("exec_id")) == tag(ms[1], 17));
  CHECK(r.at("msg_seq_num").get<std::uint64_t>() == seq_of(ms[2]));
  CHECK(r.at("source_msg_seq_num").get<std::uint64_t>() == seq_of(ms[1]));
  CHECK_FALSE(r.at("poss_resend").get<bool>());

  const auto summary = read_json(run.out() / "summary.json");
  check_repeats_summary(summary, 1, 1, 0, 0, 0);
  const auto &step = summary.at("scripts").at(0).at("steps").at(2);
  CHECK(text_of(step.at("action")) == "repeat_report");
  CHECK(text_of(step.at("state")) == "executed");
  CHECK(step.at("exec_id").is_null());
  CHECK(text_of(step.at("repeat").at("state")) == "sent");

  const auto repeated = events_of(run, "report_repeated");
  REQUIRE(repeated.size() == 1);
  const auto &ctx = repeated.front().at("context");
  CHECK(text_of(ctx.at("stages").at("business_transition")) == "none");
  CHECK(text_of(ctx.at("stages").at("report_constructed")) == "reused");
  CHECK(text_of(ctx.at("stages").at("pre_send")) == "identity_checked");
  CHECK(text_of(ctx.at("stages").at("submission")) == "handed_to_session");
  CHECK(text_of(ctx.at("stages").at("delivery")) == "not_observed");
  CHECK(text_of(ctx.at("identity").at("ledger")) == "matched");
  CHECK(ctx.at("msg_seq_num").get<std::uint64_t>() == seq_of(ms[2]));
  CHECK(repeated.front().at("event_id").get<std::uint64_t>() == r.at("event_id").get<std::uint64_t>());
  check_artifacts_agree(outcome, run.out());
}

// T02 / S32b.
TEST_CASE("M1.3 T02 (S32b): with poss_resend the repeat carries PossResend(97)=Y and nothing else changes",
          "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "label": "fill1" },
                               { "repeat_report": { "step": "fill1", "poss_resend": true }, "after_ms": 200 },
                               { "trade": { "qty": "rest", "px": "100.00" }, "after_ms": 200 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-02", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 4);
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 4);
  CHECK(shape(ms) == "8:0/0 8:F/1 8:F/1 8:F/2");
  CHECK(frame_difference(ms[1], ms[2], true) == "");
  CHECK(ms[2].getHeader().getField(FIX::FIELD::PossResend) == "Y");
  CHECK_FALSE(ms[1].getHeader().isSetField(FIX::FIELD::PossResend));
  CHECK_FALSE(ms[3].getHeader().isSetField(FIX::FIELD::PossResend));
  CHECK(outcome.status == Status::pass);
  const auto state = read_json(run.out() / "broker_state.json");
  CHECK(state.at("orders").at(0).at("repeats").at(0).at("poss_resend").get<bool>());
  CHECK(events_of(run, "report_repeated").front().at("context").at("poss_resend").get<bool>());
}

// T03 / S33.
TEST_CASE("M1.3 T03 (S33): the Filled report repeated after the order is done", "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "rest", "px": "100.00" }, "label": "fill" },
                               { "repeat_report": { "step": "fill" }, "after_ms": 200 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-03", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 3);
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 3);
  CHECK(shape(ms) == "8:0/0 8:F/2 8:F/2");
  CHECK(frame_difference(ms[1], ms[2], false) == "");
  CHECK(outcome.status == Status::pass);
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &order = state.at("orders").at(0);
  CHECK(text_of(order.at("status")) == "Filled");
  CHECK(order.at("executions").get<std::int64_t>() == 1);
  CHECK(order.at("trades").size() == 1);
}

// T04 / S35.
TEST_CASE("M1.3 T04 (S35): the Canceled report repeated after the client's cancel was accepted",
          "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" } },
                               { "expect": { "request": "cancel", "within_ms": 5000 } },
                               { "accept_cancel": {}, "label": "canceled" },
                               { "repeat_report": { "step": "canceled" }, "after_ms": 200 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-04-A", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 2);
  REQUIRE(initiator->send(cancel_of("SYN-M13-04-A", "SYN-M13-04-B")));
  REQUIRE_ANSWERS(initiator, 4);
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 4);
  CHECK(shape(ms) == "8:0/0 8:F/1 8:4/4 8:4/4");
  CHECK(frame_difference(ms[2], ms[3], false) == "");
  CHECK(outcome.status == Status::pass);
  const auto state = read_json(run.out() / "broker_state.json");
  CHECK(text_of(state.at("orders").at(0).at("status")) == "Canceled");
}

// T05 / S36.
TEST_CASE("M1.3 T05 (S36): an OrderCancelReject repeated at once, then the order filled", "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 5000 } },
                               { "reject_cancel": {}, "label": "r1" },
                               { "repeat_report": { "step": "r1" } },
                               { "trade": { "qty": "rest", "px": "100.00" }, "after_ms": 500 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-05-A", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 1);
  REQUIRE(initiator->send(cancel_of("SYN-M13-05-A", "SYN-M13-05-B")));
  REQUIRE_ANSWERS(initiator, 4);
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 4);
  CHECK(shape(ms) == "8:0/0 9:r2/0 9:r2/0 8:F/2");
  CHECK(frame_difference(ms[1], ms[2], false) == "");
  CHECK(outcome.status == Status::pass);
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &order = state.at("orders").at(0);
  CHECK(order.at("cancel_rejects").size() == 1);
  const auto &r = order.at("repeats").at(0);
  CHECK(text_of(r.at("msg_type")) == "9");
  CHECK(r.at("exec_id").is_null());
  CHECK(text_of(events_of(run, "report_repeated").front().at("context").at("identity").at("ledger")) ==
        "not_applicable");
}

// T06 / S37.
TEST_CASE("M1.3 T06 (S37): the old OrderCancelReject repeated while a replace is pending", "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 5000 } },
                               { "reject_cancel": {}, "label": "r1" },
                               { "expect": { "request": "replace", "qty": "100", "limit_px": "101.00", "within_ms": 5000 } },
                               { "pending_replace": {} },
                               { "repeat_report": { "step": "r1" }, "after_ms": 200 },
                               { "accept_replace": {}, "after_ms": 200 },
                               { "trade": { "qty": "rest", "px": "limit" }, "after_ms": 200 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-06-X", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 1);
  REQUIRE(initiator->send(cancel_of("SYN-M13-06-X", "SYN-M13-06-Y")));
  REQUIRE_ANSWERS(initiator, 2);
  REQUIRE(initiator->send(replace_of("SYN-M13-06-X", "SYN-M13-06-W", "100", "101.00")));
  REQUIRE_ANSWERS(initiator, 6);
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 6);
  CHECK(shape(ms) == "8:0/0 9:r2/0 8:E/E 9:r2/0 8:5/0 8:F/2");
  CHECK(frame_difference(ms[1], ms[3], false) == "");
  CHECK(tag(ms[3], 11) == "SYN-M13-06-Y");
  CHECK(tag(ms[3], 41) == "SYN-M13-06-X");
  CHECK(outcome.status == Status::pass);
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &order = state.at("orders").at(0);
  CHECK(text_of(order.at("status")) == "Filled");
  CHECK(order.at("versions").size() == 2);
  CHECK(order.at("cancel_rejects").size() == 1);
  CHECK(order.at("trades").size() == 1);
}

// T07 / S37b, with the stale-41 negative.
TEST_CASE("M1.3 T07 (S37b): after the stale reject, the client's cancel must name the replace", "[serve][replay][m1.3]") {
  const auto scenario = scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 5000 } },
                               { "reject_cancel": {}, "label": "r1" },
                               { "expect": { "request": "replace", "qty": "100", "limit_px": "101.00", "within_ms": 5000 } },
                               { "pending_replace": {} },
                               { "repeat_report": { "step": "r1" }, "after_ms": 200 },
                               { "accept_replace": {}, "after_ms": 200 },
                               { "expect": { "request": "cancel", "within_ms": 5000 } },
                               { "accept_cancel": {} })");
  const auto drive = [&](const std::string &orig_of_cancel, ServeRun &run) {
    auto initiator = run.initiator();
    REQUIRE(initiator->send(limit_order("SYN-M13-07-X", "100", "100.00")));
    REQUIRE_ANSWERS(initiator, 1);
    REQUIRE(initiator->send(cancel_of("SYN-M13-07-X", "SYN-M13-07-Y")));
    REQUIRE_ANSWERS(initiator, 2);
    REQUIRE(initiator->send(replace_of("SYN-M13-07-X", "SYN-M13-07-W", "100", "101.00")));
    REQUIRE_ANSWERS(initiator, 5);
    REQUIRE(initiator->send(cancel_of(orig_of_cancel, "SYN-M13-07-V")));
    REQUIRE_ANSWERS(initiator, 6);
    const auto &outcome = run.finish();
    initiator->stop();
    return std::pair{outcome.status, answers(*initiator)};
  };
  SECTION("a client that keeps track cancels W, the order in force: PASS") {
    ServeRun run(Timeouts{}, std::nullopt, {}, {}, scenario);
    const auto [status, ms] = drive("SYN-M13-07-W", run);
    REQUIRE(ms.size() == 6);
    CHECK(shape(ms) == "8:0/0 9:r2/0 8:E/E 9:r2/0 8:5/0 8:4/4");
    CHECK(frame_difference(ms[1], ms[3], false) == "");
    CHECK(status == Status::pass);
  }
  SECTION("a client misled by the stale reject cancels X, the replaced order: FAIL, not ERROR") {
    ServeRun run(Timeouts{}, std::nullopt, {}, {}, scenario);
    const auto [status, ms] = drive("SYN-M13-07-X", run);
    REQUIRE(ms.size() == 6);
    CHECK(type_of(ms[5]) == "9");
    CHECK(status == Status::fail);
    const auto summary = read_json(run.out() / "summary.json");
    check_repeats_summary(summary, 1, 1, 0, 0, 0);
    for (const auto &c : summary.at("checks")) {
      if (text_of(c.at("id")) == "client.expectations_met") {
        CHECK_FALSE(c.at("satisfied").get<bool>());
      } else if (text_of(c.at("kind")) == "evidence") {
        CHECK(c.at("satisfied").get<bool>());
      }
    }
  }
}

// T08 / S38.
TEST_CASE("M1.3 T08 (S38): the old OrderCancelReject repeated after the order was canceled", "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 5000 } },
                               { "reject_cancel": {}, "label": "r1" },
                               { "expect": { "request": "cancel", "within_ms": 5000 } },
                               { "accept_cancel": {} },
                               { "repeat_report": { "step": "r1" }, "after_ms": 200 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-08-X", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 1);
  REQUIRE(initiator->send(cancel_of("SYN-M13-08-X", "SYN-M13-08-Y")));
  REQUIRE_ANSWERS(initiator, 2);
  REQUIRE(initiator->send(cancel_of("SYN-M13-08-X", "SYN-M13-08-Z")));
  REQUIRE_ANSWERS(initiator, 4);
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 4);
  CHECK(shape(ms) == "8:0/0 9:r2/0 8:4/4 9:r2/0");
  CHECK(frame_difference(ms[1], ms[3], false) == "");
  CHECK(tag(ms[3], 39) == "0"); // the status it gave the first time, not Canceled
  CHECK(outcome.status == Status::pass);
  const auto state = read_json(run.out() / "broker_state.json");
  CHECK(text_of(state.at("orders").at(0).at("status")) == "Canceled");
}

// T09 / S39: the mandatory example of Stage C.
TEST_CASE("M1.3 T09 (S39): a fill of the previous order version repeated after the replace", "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "label": "fill_v1" },
                               { "expect": { "request": "replace", "qty": "100", "limit_px": "101.00", "within_ms": 5000 } },
                               { "accept_replace": {} },
                               { "repeat_report": { "step": "fill_v1" }, "after_ms": 200 },
                               { "trade": { "qty": "rest", "px": "limit" }, "after_ms": 200 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-09-A", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 2);
  REQUIRE(initiator->send(replace_of("SYN-M13-09-A", "SYN-M13-09-B", "100", "101.00")));
  REQUIRE_ANSWERS(initiator, 5);
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 5);
  CHECK(shape(ms) == "8:0/0 8:F/1 8:5/1 8:F/1 8:F/2");
  CHECK(frame_difference(ms[1], ms[3], false) == "");
  CHECK(tag(ms[3], 11) == "SYN-M13-09-A");
  CHECK(tag(ms[4], 11) == "SYN-M13-09-B");
  CHECK(tag(ms[4], 31) == "101.00");
  CHECK(tag(ms[4], 14) == "100");
  CHECK(outcome.status == Status::pass);
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &order = state.at("orders").at(0);
  CHECK(text_of(order.at("status")) == "Filled");
  CHECK(order.at("cum_qty").get<std::int64_t>() == 100);
  CHECK(text_of(order.at("avg_px")) == "100.600000");
  // Each trade names the version it executed under (I-C-B): the repeat,
  // sent after the replace, neither adds a trade nor moves the first one to B.
  const auto &trades = order.at("trades");
  REQUIRE(trades.size() == 2);
  CHECK(order.at("executions").get<std::int64_t>() == 2);
  // exec_ids lists every report's ExecID once (New, fill, Replaced, fill):
  // the repeat adds none.
  CHECK(order.at("exec_ids").size() == order.at("reports").size());
  CHECK(order.at("exec_ids").size() == 4);
  CHECK(text_of(trades.at(0).at("cl_ord_id")) == "SYN-M13-09-A");
  CHECK(text_of(trades.at(1).at("cl_ord_id")) == "SYN-M13-09-B");
  CHECK(text_of(trades.at(0).at("exec_id")) == tag(ms[1], 17));
  CHECK(text_of(trades.at(1).at("exec_id")) == tag(ms[4], 17));
  CHECK(tag(ms[3], 17) == tag(ms[1], 17));
  REQUIRE(order.at("versions").size() == 2);
  CHECK(text_of(order.at("versions").at(0).at("cl_ord_id")) == "SYN-M13-09-A");
  CHECK(text_of(order.at("versions").at(1).at("cl_ord_id")) == "SYN-M13-09-B");
  CHECK(text_of(order.at("cl_ord_id")) == "SYN-M13-09-B");
  REQUIRE(order.at("repeats").size() == 1);
  CHECK(text_of(order.at("repeats").at(0).at("state")) == "sent");
}

// T09b: whenever a fill is repeated, the trade stays with the version it
// executed under. Fills before the replace request, while it is pending and
// after it was accepted; each repeated at every later point it can be.
TEST_CASE("M1.3 T09b: repeats before, during and after a replace leave each trade with its version",
          "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "label": "before" },
                               { "repeat_report": { "step": "before" }, "after_ms": 50 },
                               { "expect": { "request": "replace", "qty": "100", "limit_px": "101.00", "within_ms": 5000 } },
                               { "pending_replace": {} },
                               { "trade": { "qty": "20", "px": "100.00" }, "label": "during" },
                               { "repeat_report": { "step": "before" }, "after_ms": 50 },
                               { "repeat_report": { "step": "during" }, "after_ms": 50 },
                               { "accept_replace": {} },
                               { "repeat_report": { "step": "before" }, "after_ms": 50 },
                               { "repeat_report": { "step": "during" }, "after_ms": 50 },
                               { "trade": { "qty": "rest", "px": "limit" }, "label": "after", "after_ms": 50 },
                               { "repeat_report": { "step": "before" }, "after_ms": 50 },
                               { "repeat_report": { "step": "after" }, "after_ms": 50 })"));
  const std::string a = "SYN-M13-09B-A", b = "SYN-M13-09B-B";
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order(a, "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 3);
  REQUIRE(initiator->send(replace_of(a, b, "100", "101.00")));
  REQUIRE_ANSWERS(initiator, 13);
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.status == Status::pass);
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 13);
  // 0 New, 1 before, 2 its repeat, 3 Pending Replace, 4 during (order still
  // Pending Replace), 5-6 repeats, 7 Replaced, 8-9 repeats, 10 after (Filled),
  // 11-12 repeats.
  CHECK(shape(ms) == "8:0/0 8:F/1 8:F/1 8:E/E 8:F/E 8:F/1 8:F/E 8:5/1 8:F/1 8:F/E 8:F/2 8:F/1 8:F/2");
  // Each repeat is its source's frame under a new header: tag 11, 17, 39 and
  // the rest as first sent, whenever it was sent.
  for (const std::size_t i : std::initializer_list<std::size_t>{2, 5, 8, 11}) {
    CHECK(frame_difference(ms[1], ms[i], false) == "");
  }
  for (const std::size_t i : std::initializer_list<std::size_t>{6, 9}) {
    CHECK(frame_difference(ms[4], ms[i], false) == "");
  }
  CHECK(frame_difference(ms[10], ms[12], false) == "");
  // The fill during Pending Replace belongs to the version then in force.
  for (const std::size_t i : std::initializer_list<std::size_t>{1, 2, 4, 5, 6, 8, 9, 11}) {
    CHECK(tag(ms[i], 11) == a);
  }
  CHECK(tag(ms[7], 11) == b);
  CHECK(tag(ms[10], 11) == b);
  CHECK(tag(ms[12], 11) == b);
  CHECK(tag(ms[4], 31) == "100.00"); // the old terms until the replace is accepted
  CHECK(tag(ms[10], 31) == "101.00"); // the new ones after
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &order = state.at("orders").at(0);
  const auto &trades = order.at("trades");
  REQUIRE(trades.size() == 3);
  CHECK(order.at("executions").get<std::int64_t>() == 3);
  const std::string versions[] = {a, a, b};
  const std::int64_t quantities[] = {40, 20, 40};
  const std::string prices[] = {"100.00", "100.00", "101.00"};
  const std::size_t sources[] = {1, 4, 10};
  std::set<std::string> exec_ids;
  for (std::size_t i = 0; i < 3; ++i) {
    CHECK(text_of(trades.at(i).at("cl_ord_id")) == versions[i]);
    CHECK(trades.at(i).at("qty").get<std::int64_t>() == quantities[i]);
    CHECK(text_of(trades.at(i).at("px")) == prices[i]);
    CHECK(text_of(trades.at(i).at("exec_id")) == tag(ms[sources[i]], 17));
    exec_ids.insert(text_of(trades.at(i).at("exec_id")));
  }
  CHECK(exec_ids.size() == 3);
  // Every report's ExecID once (New, before, Pending Replace, during,
  // Replaced, after): none of the seven repeats adds one.
  CHECK(order.at("exec_ids").size() == order.at("reports").size());
  CHECK(order.at("exec_ids").size() == 6);
  for (const auto &id : exec_ids) {
    CHECK(std::ranges::count(order.at("exec_ids"), json(id)) == 1);
  }
  const auto &repeats = order.at("repeats");
  REQUIRE(repeats.size() == 7);
  const std::string sourced[] = {"before", "before", "during", "before", "during", "before", "after"};
  const std::size_t sent_as[] = {2, 5, 6, 8, 9, 11, 12};
  for (std::size_t i = 0; i < 7; ++i) {
    CHECK(text_of(repeats.at(i).at("state")) == "sent");
    CHECK(text_of(repeats.at(i).at("source_label")) == sourced[i]);
    CHECK(repeats.at(i).at("msg_seq_num").get<std::int64_t>() == std::stoll(tag(ms[sent_as[i]], 34)));
  }
  REQUIRE(order.at("versions").size() == 2);
  CHECK(text_of(order.at("versions").at(0).at("cl_ord_id")) == a);
  CHECK(text_of(order.at("versions").at(0).at("price")) == "100.00");
  CHECK(text_of(order.at("versions").at(1).at("cl_ord_id")) == b);
  CHECK(text_of(order.at("versions").at(1).at("price")) == "101.00");
  CHECK(order.at("request").is_null()); // the replace was answered; no repeat reopened it
  CHECK(text_of(order.at("status")) == "Filled");
  CHECK(order.at("cum_qty").get<std::int64_t>() == 100);
  CHECK(order.at("leaves_qty").get<std::int64_t>() == 0);
  CHECK(text_of(order.at("avg_px")) == "100.400000"); // (40 x 100 + 20 x 100 + 40 x 101) / 100
  CHECK(text_of(order.at("cl_ord_id")) == b);
}

// T09c: a refused replace leaves the version in force; a repeat of a fill
// sent before and after the refusal keeps that version, and so do later fills.
TEST_CASE("M1.3 T09c: a refused replace and repeats keep the order and its trades on one version",
          "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "label": "fill1" },
                               { "expect": { "request": "replace", "qty": "100", "limit_px": "101.00", "within_ms": 5000 } },
                               { "reject_replace": {} },
                               { "repeat_report": { "step": "fill1" }, "after_ms": 100 },
                               { "trade": { "qty": "rest", "px": "limit" }, "after_ms": 100 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-09C-A", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 2);
  REQUIRE(initiator->send(replace_of("SYN-M13-09C-A", "SYN-M13-09C-B", "100", "101.00")));
  REQUIRE_ANSWERS(initiator, 5);
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.status == Status::pass);
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 5);
  CHECK(shape(ms) == "8:0/0 8:F/1 9:r2/1 8:F/1 8:F/2");
  CHECK(tag(ms[2], 434) == "2");
  CHECK(frame_difference(ms[1], ms[3], false) == "");
  CHECK(tag(ms[3], 11) == "SYN-M13-09C-A");
  CHECK(tag(ms[4], 11) == "SYN-M13-09C-A");
  CHECK(tag(ms[4], 31) == "100.00"); // the refused terms never applied
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &order = state.at("orders").at(0);
  REQUIRE(order.at("versions").size() == 1);
  CHECK(text_of(order.at("versions").at(0).at("cl_ord_id")) == "SYN-M13-09C-A");
  CHECK(text_of(order.at("cl_ord_id")) == "SYN-M13-09C-A");
  CHECK(order.at("cancel_rejects").size() == 1);
  CHECK(order.at("request").is_null());
  const auto &trades = order.at("trades");
  REQUIRE(trades.size() == 2);
  CHECK(order.at("executions").get<std::int64_t>() == 2);
  for (const auto &t : trades) {
    CHECK(text_of(t.at("cl_ord_id")) == "SYN-M13-09C-A");
  }
  CHECK(text_of(order.at("avg_px")) == "100.000000");
  CHECK(order.at("cum_qty").get<std::int64_t>() == 100);
}

// T10 / S41.
TEST_CASE("M1.3 T10 (S41): of two orders only one's fill is repeated", "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, R"({ "schema": "faulthex.scenario/1", "name": "m13-t10",
    "orders": [
      { "id": "buy", "match": { "side": "buy", "qty": "100" }, "steps": [
        { "ack": {} },
        { "trade": { "qty": "60", "px": "100.00" }, "label": "b1", "after_ms": 200 },
        { "repeat_report": { "step": "b1" }, "after_ms": 200 },
        { "trade": { "qty": "rest", "px": "100.00" }, "after_ms": 200 } ] },
      { "id": "sell", "match": { "side": "sell", "qty": "50" }, "steps": [
        { "ack": {} },
        { "trade": { "qty": "rest", "px": "100.10" }, "after_ms": 400 } ] } ],
    "end": { "after_last_step_ms": 200 } })");
  auto initiator = run.initiator();
  REQUIRE(initiator->send(market_order("SYN-M13-10-B", "100", "1")));
  REQUIRE(initiator->send(market_order("SYN-M13-10-S", "50", "2")));
  REQUIRE_ANSWERS(initiator, 6);
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 6);
  std::vector<FIX::Message> buy;
  std::vector<FIX::Message> sell;
  for (const auto &m : ms) {
    (tag(m, 11) == "SYN-M13-10-B" ? buy : sell).push_back(m);
  }
  REQUIRE(buy.size() == 4);
  REQUIRE(sell.size() == 2);
  CHECK(shape(buy) == "8:0/0 8:F/1 8:F/1 8:F/2");
  CHECK(frame_difference(buy[1], buy[2], false) == "");
  CHECK(shape(sell) == "8:0/0 8:F/2");
  CHECK(tag(sell[0], 17) != tag(sell[1], 17));
  CHECK(outcome.status == Status::pass);
  const auto state = read_json(run.out() / "broker_state.json");
  CHECK(order_of(state, "buy").at("repeats").size() == 1);
  CHECK(order_of(state, "sell").at("repeats").empty());
  CHECK(order_of(state, "sell").at("executions").get<std::int64_t>() == 1);
}

// T11: TransactTime(60) is the first one, even a second and more later.
TEST_CASE("M1.3 T11: a repeat keeps the source's TransactTime(60); its SendingTime(52) is new", "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "label": "fill1" },
                               { "repeat_report": { "step": "fill1" }, "after_ms": 1500 },
                               { "trade": { "qty": "rest", "px": "100.00" }, "after_ms": 200 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-11", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 4);
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 4);
  REQUIRE(ms[1].isSetField(FIX::FIELD::TransactTime));
  CHECK(tag(ms[2], 60) == tag(ms[1], 60));
  CHECK(ms[2].getHeader().getField(FIX::FIELD::SendingTime) != ms[1].getHeader().getField(FIX::FIELD::SendingTime));
  // A report built anew would carry a later 60: the next trade's shows it.
  CHECK(tag(ms[3], 60) != tag(ms[1], 60));
  CHECK(frame_difference(ms[1], ms[2], false) == "");
  CHECK(outcome.status == Status::pass);
}

// T12: a BusinessMessageReject that names a repeat names that transmission.
TEST_CASE("M1.3 T12: a BusinessMessageReject of a repeat or of its source names that transmission",
          "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "label": "fill1" },
                               { "repeat_report": { "step": "fill1" }, "after_ms": 200 },
                               { "trade": { "qty": "rest", "px": "100.00" }, "after_ms": 200 })",
                            kLimit100, 1500));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-12", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 4);
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 4);
  REQUIRE(initiator->send(bmr_of(std::to_string(seq_of(ms[2])), "8")));
  REQUIRE(initiator->send(bmr_of(std::to_string(seq_of(ms[1])), "8")));
  const auto &outcome = run.finish();
  initiator->stop();
  INFO(outcome.summary);
  CHECK(outcome.status == Status::pass); // a BMR is a warning in the scenario profile
  const auto summary = read_json(run.out() / "summary.json");
  const auto state = read_json(run.out() / "broker_state.json");
  const auto repeat_event = state.at("orders").at(0).at("repeats").at(0).at("event_id").get<std::uint64_t>();
  const auto &events = summary.at("session").at("business_message_rejects").at("events");
  std::size_t seen = 0;
  for (const auto &e : events) {
    if (text_of(e.at("direction")) != "inbound") {
      continue;
    }
    ++seen;
    CHECK(text_of(e.at("reference")) == "confirmed");
    REQUIRE(e.contains("transmission"));
    const auto &t = e.at("transmission");
    CHECK(text_of(t.at("script")) == "o1");
    if (e.at("ref_seq_num").get<std::uint64_t>() == seq_of(ms[2])) {
      CHECK(text_of(t.at("kind")) == "application_replay");
      CHECK(t.at("step").get<std::size_t>() == 2);
      CHECK(t.at("event_id").get<std::uint64_t>() == repeat_event);
    } else {
      CHECK(text_of(t.at("kind")) == "original");
      CHECK(t.at("step").get<std::size_t>() == 1);
    }
    // The same ExecID either way: the transmission tells them apart.
    CHECK(text_of(e.at("referenced").at("exec_id")) == tag(ms[1], 17));
  }
  CHECK(seen == 2);
  CHECK(summary.dump().find("SYN-PRIVATE-58") == std::string::npos);
}

// T13: the session ends before the repeat is due.
TEST_CASE("M1.3 T13: a disconnect before the repeat leaves it unsent and the run ERROR", "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "label": "fill1" },
                               { "repeat_report": { "step": "fill1" }, "after_ms": 2000 },
                               { "trade": { "qty": "rest", "px": "100.00" }, "after_ms": 200 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-13", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 2);
  initiator->stop();
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.status == Status::error);
  const auto summary = read_json(run.out() / "summary.json");
  const auto &r = summary.at("repeats");
  CHECK(r.at("planned").get<std::size_t>() == 1);
  CHECK(r.at("sent").get<std::size_t>() == 0);
  CHECK(events_of(run, "report_repeated").empty());
  const auto state = read_json(run.out() / "broker_state.json");
  CHECK(state.at("orders").at(0).at("executions").get<std::int64_t>() == 1);
}

// T14: a scenario without repeats writes what it wrote before M1.3.
TEST_CASE("M1.3 T14: a scenario without repeat_report has no repeat evidence at all", "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "rest", "px": "100.00" } })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-14", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 2);
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.status == Status::pass);
  CHECK(find_check(outcome, "scenario.repeats_sent") == nullptr);
  CHECK(outcome.retained_messages == 0);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK_FALSE(summary.contains("repeats"));
  for (const auto &step : summary.at("scripts").at(0).at("steps")) {
    CHECK_FALSE(step.contains("repeat"));
  }
  const auto state = read_json(run.out() / "broker_state.json");
  CHECK_FALSE(state.at("orders").at(0).contains("repeats"));
  CHECK(events_of(run, "report_repeated").empty());
  for (const auto &e : summary.at("session").at("business_message_rejects").at("events")) {
    CHECK_FALSE(e.contains("transmission"));
  }
}

// T15.
TEST_CASE("M1.3 T15: one report repeated twice: two transmissions, each its own MsgSeqNum", "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "label": "fill1" },
                               { "repeat_report": { "step": "fill1" }, "after_ms": 100 },
                               { "repeat_report": { "step": "fill1", "poss_resend": true }, "after_ms": 100 },
                               { "trade": { "qty": "rest", "px": "100.00" }, "after_ms": 200 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-15", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 5);
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 5);
  CHECK(shape(ms) == "8:0/0 8:F/1 8:F/1 8:F/1 8:F/2");
  CHECK(frame_difference(ms[1], ms[2], false) == "");
  CHECK(frame_difference(ms[1], ms[3], true) == "");
  CHECK(seq_of(ms[2]) < seq_of(ms[3]));
  CHECK(outcome.status == Status::pass);
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &repeats = state.at("orders").at(0).at("repeats");
  REQUIRE(repeats.size() == 2);
  CHECK(repeats.at(0).at("msg_seq_num").get<std::uint64_t>() == seq_of(ms[2]));
  CHECK(repeats.at(1).at("msg_seq_num").get<std::uint64_t>() == seq_of(ms[3]));
  CHECK(repeats.at(0).at("event_id") != repeats.at(1).at("event_id"));
  CHECK(state.at("orders").at(0).at("executions").get<std::int64_t>() == 2);
  check_repeats_summary(read_json(run.out() / "summary.json"), 2, 2, 0, 0, 0);
}

// T17.
TEST_CASE("M1.3 T17: after two replaces, a fill of the first version repeated", "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "20", "px": "100.00" }, "label": "fill_a" },
                               { "expect": { "request": "replace", "qty": "100", "limit_px": "101.00", "within_ms": 5000 } },
                               { "accept_replace": {} },
                               { "expect": { "request": "replace", "qty": "100", "limit_px": "102.00", "within_ms": 5000 } },
                               { "accept_replace": {} },
                               { "repeat_report": { "step": "fill_a" }, "after_ms": 200 },
                               { "trade": { "qty": "rest", "px": "limit" }, "after_ms": 200 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-17-A", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 2);
  REQUIRE(initiator->send(replace_of("SYN-M13-17-A", "SYN-M13-17-B", "100", "101.00")));
  REQUIRE_ANSWERS(initiator, 3);
  REQUIRE(initiator->send(replace_of("SYN-M13-17-B", "SYN-M13-17-C", "100", "102.00")));
  REQUIRE_ANSWERS(initiator, 6);
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 6);
  CHECK(shape(ms) == "8:0/0 8:F/1 8:5/1 8:5/1 8:F/1 8:F/2");
  CHECK(frame_difference(ms[1], ms[4], false) == "");
  CHECK(tag(ms[4], 11) == "SYN-M13-17-A");
  CHECK(tag(ms[5], 11) == "SYN-M13-17-C");
  CHECK(outcome.status == Status::pass);
  const auto state = read_json(run.out() / "broker_state.json");
  const auto &order = state.at("orders").at(0);
  CHECK(order.at("versions").size() == 3);
  CHECK(text_of(order.at("avg_px")) == "101.600000"); // (20 x 100 + 80 x 102) / 100
}

// T18: INV-R1. The same accepted business commands with and without repeats
// leave the same book.
TEST_CASE("M1.3 T18: repeats after the order is done leave the book as it was", "[serve][replay][m1.3]") {
  const auto run_with = [](std::string_view steps, const std::string &cl, std::size_t n) {
    ServeRun run(Timeouts{}, std::nullopt, {}, {}, scenario_one(steps));
    auto initiator = run.initiator();
    REQUIRE(initiator->send(limit_order(cl, "100", "100.00")));
    REQUIRE_ANSWERS(initiator, n);
    const auto &outcome = run.finish();
    initiator->stop();
    CHECK(outcome.status == Status::pass);
    return business_of(read_json(run.out() / "broker_state.json").at("orders").at(0));
  };
  const auto plain = run_with(R"({ "ack": {}, "label": "new" },
                                 { "trade": { "qty": "30", "px": "100.00" }, "label": "f1" },
                                 { "trade": { "qty": "rest", "px": "99.50" }, "label": "f2" })",
                              "SYN-M13-18-P", 3);
  const auto repeated = run_with(R"({ "ack": {}, "label": "new" },
                                 { "trade": { "qty": "30", "px": "100.00" }, "label": "f1" },
                                 { "trade": { "qty": "rest", "px": "99.50" }, "label": "f2" },
                                 { "repeat_report": { "step": "f1" }, "after_ms": 100 },
                                 { "repeat_report": { "step": "new" }, "after_ms": 100 },
                                 { "repeat_report": { "step": "f2" }, "after_ms": 100 })",
                                 "SYN-M13-18-R", 6);
  CHECK(plain.dump() == repeated.dump());
  CHECK(text_of(repeated.at("status")) == "Filled");
}

// T19: the comparison the tests above rely on does see a difference.
TEST_CASE("M1.3 T19: the received-frame comparison finds what a repeat must not change", "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "label": "fill1" },
                               { "repeat_report": { "step": "fill1" }, "after_ms": 100 },
                               { "trade": { "qty": "rest", "px": "100.00" }, "after_ms": 100 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-19", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 4);
  run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 4);
  CHECK(frame_difference(ms[1], ms[2], false) == "");
  CHECK(frame_difference(ms[1], ms[3], false) != "");  // another report
  CHECK(frame_difference(ms[1], ms[2], true) != "");   // 97 asked for, absent
  auto tampered = ms[2];
  tampered.getHeader().setField(FIX::FIELD::PossResend, "Y");
  CHECK(frame_difference(ms[1], tampered, false) != ""); // 97 not asked for, present
  tampered = ms[2];
  tampered.getHeader().setField(FIX::FIELD::PossDupFlag, "Y");
  CHECK(frame_difference(ms[1], tampered, false) != "");
  tampered = ms[2];
  tampered.setField(FIX::FIELD::TransactTime, "20260101-00:00:00.000");
  CHECK(frame_difference(ms[1], tampered, false) != "");
  tampered = ms[2];
  tampered.removeField(FIX::FIELD::LastPx);
  CHECK(frame_difference(ms[1], tampered, false) != "");
  tampered = ms[2];
  tampered.getHeader().setField(FIX::FIELD::MsgSeqNum, std::to_string(seq_of(ms[1])));
  CHECK(frame_difference(ms[1], tampered, false) != "");
}

// T20: a failed client expectation before the repeat keeps the verdict FAIL.
TEST_CASE("M1.3 T20: an expectation that fails before the repeat: FAIL, the repeat not reached",
          "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {}, "label": "new" },
                               { "expect": { "request": "cancel", "within_ms": 500 } },
                               { "accept_cancel": {} },
                               { "repeat_report": { "step": "new" } })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-20", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 1);
  const auto &outcome = run.finish();
  initiator->stop();
  INFO(outcome.summary);
  CHECK(outcome.status == Status::fail);
  const auto *repeats = find_check(outcome, "scenario.repeats_sent");
  REQUIRE(repeats != nullptr);
  CHECK(repeats->satisfied);
  CHECK(repeats->observed == "0 of 1 sent; the rest not reached");
  check_repeats_summary(read_json(run.out() / "summary.json"), 1, 0, 0, 0, 1);
  CHECK(answers(*initiator).size() == 1);
}

// T20b (NC-16): a repeat sent before a failed expectation; the verdict FAIL
// stands on every evidence check, the repeat's included.
TEST_CASE("M1.3 T20b: a repeat sent, then an expectation fails: FAIL with the repeat on record",
          "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {}, "label": "new" },
                               { "repeat_report": { "step": "new" }, "after_ms": 100 },
                               { "expect": { "request": "cancel", "within_ms": 500 } },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-20B", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 2);
  const auto &outcome = run.finish();
  initiator->stop();
  INFO(outcome.summary);
  CHECK(outcome.status == Status::fail);
  const auto *repeats = find_check(outcome, "scenario.repeats_sent");
  REQUIRE(repeats != nullptr);
  CHECK(repeats->satisfied);
  check_repeats_summary(read_json(run.out() / "summary.json"), 1, 1, 0, 0, 0);
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 2);
  CHECK(frame_difference(ms[0], ms[1], false) == "");
}

// T20c: the broker accounts for a repeat by itself. The client here does not
// wait for it, so a repeat the broker skipped while the session stayed up
// shows in the broker's verdict, not only on the client side (NC-16).
TEST_CASE("M1.3 T20c: a repeat the client does not wait for is accounted for by the broker",
          "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "rest", "px": "100.00" }, "label": "fill" },
                               { "repeat_report": { "step": "fill" }, "after_ms": 100 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-20C", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 2);
  const auto &outcome = run.finish();
  initiator->stop();
  INFO(outcome.summary);
  CHECK(outcome.status == Status::pass);
  const auto *repeats = find_check(outcome, "scenario.repeats_sent");
  REQUIRE(repeats != nullptr);
  CHECK(repeats->satisfied);
  check_repeats_summary(read_json(run.out() / "summary.json"), 1, 1, 0, 0, 0);
  CHECK(events_of(run, "report_repeated").size() == 1);
}

// T21: a run that ends before its repeat is not a PASS.
TEST_CASE("M1.3 T21: a repeat skipped because the run ended early: never PASS", "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, R"({ "schema": "faulthex.scenario/1", "name": "m13-t21",
    "orders": [ { "id": "o1", "match": { "qty": "100" }, "steps": [
        { "ack": {} },
        { "trade": { "qty": "40", "px": "100.00" }, "label": "fill1" },
        { "repeat_report": { "step": "fill1" }, "after_ms": 2000 },
        { "trade": { "qty": "rest", "px": "100.00" } } ] } ],
    "on_unexpected": "end_run",
    "end": { "after_last_step_ms": 200 } })");
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-21", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 2);
  REQUIRE(initiator->send(cancel_of("SYN-M13-21-NONE", "SYN-M13-21-C")));
  const auto &outcome = run.finish();
  initiator->stop();
  INFO(outcome.summary);
  CHECK(outcome.status != Status::pass);
  CHECK(outcome.status == Status::error);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("repeats").at("sent").get<std::size_t>() == 0);
  CHECK(events_of(run, "report_repeated").empty());
}

// T22: a reject whose reference is not one transmission names none.
TEST_CASE("M1.3 T22: a BusinessMessageReject that names no transmission, or the wrong type, gets no transmission",
          "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "label": "fill1" },
                               { "repeat_report": { "step": "fill1" }, "after_ms": 100 },
                               { "trade": { "qty": "rest", "px": "100.00" }, "after_ms": 100 })",
                            kLimit100, 1500));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-22", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 4);
  const auto ms = answers(*initiator);
  REQUIRE(initiator->send(bmr_of("999", "8")));                          // no such message
  REQUIRE(initiator->send(bmr_of(std::to_string(seq_of(ms[2])), "9"))); // the repeat, the wrong type
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.status == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  std::size_t inbound = 0;
  for (const auto &e : summary.at("session").at("business_message_rejects").at("events")) {
    if (text_of(e.at("direction")) == "inbound") {
      ++inbound;
      CHECK(text_of(e.at("reference")) != "confirmed");
      CHECK_FALSE(e.contains("transmission"));
    }
  }
  CHECK(inbound == 2);
}

// T23.
TEST_CASE("M1.3 T23: an OrderCancelReject repeated after later requests is the first one, as sent",
          "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "expect": { "request": "cancel", "within_ms": 5000 } },
                               { "reject_cancel": {}, "label": "r1" },
                               { "expect": { "request": "cancel", "within_ms": 5000 } },
                               { "reject_cancel": {} },
                               { "expect": { "request": "replace", "qty": "100", "limit_px": "101.00", "within_ms": 5000 } },
                               { "reject_replace": {} },
                               { "repeat_report": { "step": "r1" }, "after_ms": 100 },
                               { "trade": { "qty": "rest", "px": "100.00" }, "after_ms": 100 })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-23-X", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 1);
  REQUIRE(initiator->send(cancel_of("SYN-M13-23-X", "SYN-M13-23-Y1")));
  REQUIRE_ANSWERS(initiator, 2);
  REQUIRE(initiator->send(cancel_of("SYN-M13-23-X", "SYN-M13-23-Y2")));
  REQUIRE_ANSWERS(initiator, 3);
  REQUIRE(initiator->send(replace_of("SYN-M13-23-X", "SYN-M13-23-W", "100", "101.00")));
  REQUIRE_ANSWERS(initiator, 6);
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 6);
  CHECK(shape(ms) == "8:0/0 9:r2/0 9:r2/0 9:r2/0 9:r2/0 8:F/2");
  CHECK(outcome.retained_messages == 1); // r1 only, not the two later refusals
  CHECK(frame_difference(ms[1], ms[4], false) == "");
  CHECK(frame_difference(ms[3], ms[4], false) != "");
  CHECK(tag(ms[4], 11) == "SYN-M13-23-Y1");
  CHECK(tag(ms[4], 434) == "1");
  CHECK(outcome.status == Status::pass);
  CHECK(read_json(run.out() / "broker_state.json").at("orders").at(0).at("cancel_rejects").size() == 3);
}

// Stage E / D-M13-05: a repeat between a report and the next expect does not
// move the causal boundary. The client cancels as soon as it sees the trade;
// the repeat follows; the cancel is held for the expect, not premature.
TEST_CASE("M1.3 F-M48: a cancel sent right after the trade, before its repeat, is held for the expect",
          "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "label": "fill1" },
                               { "repeat_report": { "step": "fill1" }, "after_ms": 300 },
                               { "expect": { "request": "cancel", "within_ms": 5000 } },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-48-A", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 2);
  REQUIRE(initiator->send(cancel_of("SYN-M13-48-A", "SYN-M13-48-B")));
  REQUIRE_ANSWERS(initiator, 4);
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 4);
  CHECK(shape(ms) == "8:0/0 8:F/1 8:F/1 8:4/4");
  CHECK(frame_difference(ms[1], ms[2], false) == "");
  INFO(outcome.summary);
  CHECK(outcome.status == Status::pass);
  const auto held = events_of(run, "request_held");
  REQUIRE(held.size() == 1);
  CHECK(held.at(0).at("context").at("after_step").get<std::size_t>() == 1);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(text_of(summary.at("client_expectations").at("listed").at(0).at("result")) == "met");
}

// D-M13-05: a cancel sent after the repeat, before the expect opens, is held
// against the trade's hand-off. The repeat must not become the boundary (NC-12a).
TEST_CASE("M1.3 F-M48: a cancel sent after the repeat is held against the trade, not the repeat",
          "[serve][replay][m1.3]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {},
               scenario_one(R"({ "ack": {} },
                               { "trade": { "qty": "40", "px": "100.00" }, "label": "fill1" },
                               { "repeat_report": { "step": "fill1" }, "after_ms": 100 },
                               { "expect": { "request": "cancel", "within_ms": 5000 }, "after_ms": 1500 },
                               { "accept_cancel": {} })"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(limit_order("SYN-M13-48-C", "100", "100.00")));
  REQUIRE_ANSWERS(initiator, 3);
  REQUIRE(initiator->send(cancel_of("SYN-M13-48-C", "SYN-M13-48-D")));
  REQUIRE_ANSWERS(initiator, 4);
  const auto &outcome = run.finish();
  initiator->stop();
  const auto ms = answers(*initiator);
  REQUIRE(ms.size() == 4);
  CHECK(shape(ms) == "8:0/0 8:F/1 8:F/1 8:4/4");
  INFO(outcome.summary);
  CHECK(outcome.status == Status::pass);
  const auto held = events_of(run, "request_held");
  REQUIRE(held.size() == 1);
  CHECK(held.at(0).at("context").at("after_step").get<std::size_t>() == 1);
}

// Stage E: repeats of an ExecutionReport Rejected and of an Expired.
TEST_CASE("M1.3 E: the Rejected and the Expired report repeated after the order ended", "[serve][replay][m1.3]") {
  SECTION("Rejected") {
    ServeRun run(Timeouts{}, std::nullopt, {}, {},
                 scenario_one(R"({ "reject": { "reason": "other" }, "label": "r" },
                                 { "repeat_report": { "step": "r" }, "after_ms": 100 })"));
    auto initiator = run.initiator();
    REQUIRE(initiator->send(limit_order("SYN-M13-E-R", "100", "100.00")));
    REQUIRE_ANSWERS(initiator, 2);
    const auto &outcome = run.finish();
    initiator->stop();
    const auto ms = answers(*initiator);
    REQUIRE(ms.size() == 2);
    CHECK(shape(ms) == "8:8/8 8:8/8");
    CHECK(frame_difference(ms[0], ms[1], false) == "");
    CHECK(outcome.status == Status::pass);
    CHECK(text_of(read_json(run.out() / "broker_state.json").at("orders").at(0).at("status")) == "Rejected");
  }
  SECTION("Expired") {
    ServeRun run(Timeouts{}, std::nullopt, {}, {},
                 scenario_one(R"({ "ack": {} },
                                 { "expire": {}, "label": "x" },
                                 { "repeat_report": { "step": "x" }, "after_ms": 100 })"));
    auto initiator = run.initiator();
    REQUIRE(initiator->send(limit_order("SYN-M13-E-X", "100", "100.00")));
    REQUIRE_ANSWERS(initiator, 3);
    const auto &outcome = run.finish();
    initiator->stop();
    const auto ms = answers(*initiator);
    REQUIRE(ms.size() == 3);
    CHECK(shape(ms) == "8:0/0 8:C/C 8:C/C");
    CHECK(frame_difference(ms[1], ms[2], false) == "");
    CHECK(outcome.status == Status::pass);
    CHECK(text_of(read_json(run.out() / "broker_state.json").at("orders").at(0).at("status")) == "Expired");
  }
}

} // namespace faulthex::test
