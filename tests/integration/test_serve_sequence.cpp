// P1.1.1 Stage I -- FIX session sequence correctness and a persistent
// initiator (SQ-01 to SQ-12, and the cases around them).
//
// Each serve run starts a new message store. An initiator may keep its own
// store between runs, or may log on with numbers or flags that do not agree
// with the broker's. These tests check FaultHex's own guarantees only: what
// the broker accepts, what it executes, the verdict, and what the artifacts
// say. They do not assume how any particular initiator reacts to a refusal.
//
// Two kinds of peer. The synthetic initiator is a real QuickFIX initiator
// with its own store directory; kept between runs, it is the persistent
// initiator. The raw initiator has no session layer, so it can log on with a
// MsgSeqNum or a ResetSeqNumFlag no session layer would produce.

#include "independent_client.hpp"
#include "serve_harness.hpp"
#include "synthetic_initiator.hpp"

#include "faulthex/fixtures/engine.hpp"
#include "faulthex/fixtures/run_directory.hpp"
#include "faulthex/fixtures/session_config.hpp"
#include "faulthex/serve/profile.hpp"

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace std::chrono_literals;
using namespace faulthex;
using namespace faulthex::test;
using experiment::Status;
using nlohmann::json;
using serve::Termination;

namespace {

using Clock = std::chrono::steady_clock;
using States = std::vector<std::string>;

std::string now_text() { return FIX::UtcTimeStampConvertor::convert(FIX::UtcTimeStamp::now(), 3); }

/// PossDupFlag=Y with the OrigSendingTime a resend carries.
std::vector<HeaderField> poss_dup() { return {{FIX::FIELD::PossDupFlag, "Y"}, {FIX::FIELD::OrigSendingTime, now_text()}}; }
std::vector<HeaderField> poss_resend() { return {{FIX::FIELD::PossResend, "Y"}}; }

bool contains(const std::string &text, std::string_view part) { return text.find(part) != std::string::npos; }

json summary_of(const ServeRun &run) { return read_json(run.out() / "summary.json"); }
json sequence_of(const ServeRun &run) { return summary_of(run).at("session").at("sequence"); }

States lifecycle_of(const std::filesystem::path &out) {
  States states;
  // A named document: a range-for over a member of a temporary dangles
  // before C++23's lifetime extension (P2718), which GCC 14 lacks.
  const auto summary = read_json(out / "summary.json");
  for (const auto &entry : summary.at("lifecycle")) {
    states.push_back(entry.at("state").get<std::string>());
  }
  return states;
}

bool has_event(const std::filesystem::path &out, std::string_view type) {
  const auto types = event_types(out);
  return std::ranges::find(types, std::string{type}) != types.end();
}

/// SC-4: the summary, the journal, the counters, the lifecycle, the
/// termination and the verdict agree about the run's Logon.
void check_sequence_agrees(const serve::ServeOutcome &outcome, const std::filesystem::path &out) {
  const auto summary = read_json(out / "summary.json");
  const auto &seq = summary.at("session").at("sequence");
  const auto &counters = summary.at("session").at("counters");
  CHECK(seq.at("policy") == "strict");
  CHECK(seq.at("store") == "new_per_run");
  CHECK(seq.at("initial").at("expected_incoming") == 1);
  CHECK(seq.at("initial").at("next_outgoing") == 1);
  CHECK(seq.at("initial").at("source") == "observed");
  for (const char *name : {"resend_requests_out", "resend_requests_in", "sequence_resets_out", "sequence_resets_in",
                           "gap_fills_out", "gap_fills_in"}) {
    CAPTURE(name);
    CHECK(seq.at("observed").at(name) == counters.at(name));
  }
  const auto *check = find_check(outcome, "session.sequence_policy");
  if (seq.at("decision") == "none") {
    CHECK(seq.at("logon").at("status") == "not_observed");
    CHECK(seq.at("logon").at("msg_seq_num").is_null());
    CHECK(seq.at("decision_event_id").is_null());
    CHECK(seq.at("session_accepted") == false);
    CHECK(check == nullptr);
    return;
  }
  REQUIRE(seq.at("decision_event_id").is_number());
  const auto id = seq.at("decision_event_id").get<std::uint64_t>();
  const auto events = read_events(out / "events.jsonl");
  const auto event = std::ranges::find_if(events, [&](const json &e) { return e.at("event_id") == id; });
  REQUIRE(event != events.end());
  REQUIRE(check != nullptr);
  CHECK(check->evidence == std::vector<std::uint64_t>{id});
  const bool accepted = seq.at("decision") == "accepted";
  CHECK(seq.at("session_accepted") == accepted);
  CHECK(check->satisfied == accepted);
  const auto &context = accepted ? event->at("context").at("sequence") : event->at("context");
  CHECK(event->at("type") == (accepted ? "session_established" : "logon_rejected"));
  CHECK(context.at("decision") == seq.at("decision"));
  CHECK(context.at("reason") == seq.at("reason"));
  CHECK(context.at("decided_by") == seq.at("decided_by"));
  CHECK(context.at("msg_seq_num") == seq.at("logon").at("msg_seq_num"));
  CHECK(context.at("reset_seq_num_flag") == seq.at("logon").at("reset_seq_num_flag"));
  const auto states = lifecycle_of(out);
  const bool established = std::ranges::find(states, std::string{"session_established"}) != states.end();
  CHECK(established == accepted);
  if (accepted) {
    CHECK(counters.at("logons").get<int>() >= 1);
  } else {
    CHECK(counters.at("logons") == 0);
    CHECK(counters.at("app_messages_in") == 0);
    CHECK(counters.at("resend_requests_out") == 0);
    CHECK(outcome.simulator == Status::error);
    CHECK(outcome.termination == Termination::logon_rejected);
    CHECK(summary.at("termination").at("session_ended_by") == "never_established");
    CHECK(states == States{"initializing", "listening", "waiting_logon", "done"});
    CHECK(contains(outcome.summary, "agreed with the broker's new session state"));
  }
}

/// Nothing reached the ledger.
void check_nothing_executed(const std::filesystem::path &out) {
  const auto ledger = read_json(out / "summary.json").at("broker_ledger");
  CHECK(ledger.at("order_accepted") == false);
  CHECK(ledger.at("applied_execution_count") == 0);
  CHECK(ledger.at("executed_qty") == 0);
  CHECK(read_json(out / "summary.json").at("reports").empty());
}

/// Exactly one execution, of `cl_ord_id`.
void check_one_execution(const std::filesystem::path &out, const std::string &cl_ord_id) {
  const auto ledger = read_json(out / "summary.json").at("broker_ledger");
  CHECK(ledger.at("cl_ord_id") == cl_ord_id);
  CHECK(ledger.at("applied_execution_count") == 1);
  CHECK(ledger.at("executed_qty") == 100);
  CHECK(ledger.at("order_status") == "Filled");
}

/// A Logon the broker refuses: the peer gets one Logout with the reason, and
/// nothing else -- no Logon answer, no ResendRequest -- before the broker
/// closes the connection.
void check_refused_on_the_wire(RawInitiator &raw, std::string_view reason_text) {
  raw.read_for(10s, false);
  CHECK(raw.closed());
  REQUIRE(raw.types() == std::vector<std::string>{"5"});
  const auto logout = raw.messages().front();
  CHECK(RawInitiator::field(logout, FIX::FIELD::MsgSeqNum) == "1");
  INFO(RawInitiator::field(logout, FIX::FIELD::Text));
  CHECK(contains(RawInitiator::field(logout, FIX::FIELD::Text), reason_text));
}

/// Logs on with MsgSeqNum 1 and waits for the broker's Logon.
void log_on(RawInitiator &raw, bool reset = false) {
  raw.logon(reset);
  REQUIRE(contains(raw.read_messages(1), "\x01" "35=A\x01"));
}

/// Ends the raw peer's session with a Logout and reads the broker's answer.
void log_out(RawInitiator &raw) {
  raw.logout();
  raw.read_for(10s, false);
}

} // namespace

// ---------------------------------------------------------------------------
// SQ-01, SQ-02, SQ-04: fresh and persistent stores
// ---------------------------------------------------------------------------

TEST_CASE("SQ-01: fresh stores on both sides establish the session and execute the order",
          "[serve][sequence][p1.1.1][sq-01]") {
  ServeRun run({});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(synthetic_order("SYN-ORD-SQ01")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::pass);
  const auto seq = sequence_of(run);
  CHECK(seq.at("decision") == "accepted");
  CHECK(seq.at("decided_by") == "sequence_policy");
  CHECK(seq.at("reason") == "matches_expected");
  CHECK(seq.at("logon").at("status") == "accepted");
  CHECK(seq.at("logon").at("msg_seq_num") == 1);
  CHECK(seq.at("logon").at("reset_seq_num_flag") == false);
  CHECK(seq.at("logon").at("source") == "observed");
  CHECK(seq.at("at_decision").at("expected_incoming") == 1);
  CHECK(seq.at("observed").at("resend_requests_out") == 0);
  CHECK(seq.at("later_logons").at("accepted") == 0);
  CHECK(summary_of(run).at("order").at("origin") == "confirmed");
  check_one_execution(run.out(), "SYN-ORD-SQ01");
  check_sequence_agrees(outcome, run.out());
  check_artifacts_agree(outcome, run.out());
}

namespace {

/// A synthetic initiator whose store outlives the serve run: the
/// persistent initiator. It completes one normal run and reports the
/// MsgSeqNum it will carry into the next.
std::uint64_t first_run_with_store(const std::filesystem::path &store, const std::filesystem::path &log) {
  ServeRun first({});
  SyntheticInitiator initiator(InitiatorOptions{
      .store = store, .log = log, .dictionary = FAULTHEX_FIX44_DICTIONARY, .port = first.port()});
  initiator.start();
  REQUIRE(initiator.wait_logon(kTimeout));
  REQUIRE(initiator.send(synthetic_order("SYN-ORD-SQ02-FIRST")));
  REQUIRE(initiator.wait_app(2, kTimeout));
  REQUIRE(initiator.logout(kTimeout));
  const auto carried = initiator.next_outgoing_seq_num();
  initiator.stop();
  const auto &outcome = first.finish();
  CHECK(outcome.simulator == Status::pass);
  REQUIRE(carried.has_value());
  return *carried;
}

} // namespace

TEST_CASE("SQ-02: a persistent initiator's second run is refused before anything is accepted",
          "[serve][sequence][p1.1.1][sq-02]") {
  fixtures::RunDirectory keep(std::filesystem::temp_directory_path(), "faulthex-sq-initiator",
                              fixtures::RunDirectory::OnDestroy::remove);
  const auto store = keep.root() / "store";
  const auto carried = first_run_with_store(store, keep.root() / "log-1");
  REQUIRE(carried > 1); // Logon, order and Logout went out of this store

  ServeRun second({});
  const auto started = Clock::now();
  SyntheticInitiator again(InitiatorOptions{
      .store = store, .log = keep.root() / "log-2", .dictionary = FAULTHEX_FIX44_DICTIONARY, .port = second.port()});
  again.start();
  const auto &outcome = second.finish();
  const auto took = Clock::now() - started;
  again.stop();

  INFO(outcome.summary);
  CHECK(took < 15s); // the refusal ends the run; it does not wait out the 20 s logon timeout
  CHECK(again.logons() == 0);
  const auto seq = sequence_of(second);
  CHECK(seq.at("decision") == "rejected");
  CHECK(seq.at("decided_by") == "sequence_policy");
  CHECK(seq.at("reason") == "msg_seq_num_mismatch");
  CHECK(seq.at("logon").at("status") == "rejected_by_policy");
  CHECK(seq.at("logon").at("msg_seq_num") == carried);
  CHECK(seq.at("logon").at("source") == "observed");
  CHECK(contains(seq.at("detail").get<std::string>(), std::format("MsgSeqNum {} does not match the expected 1", carried)));
  check_nothing_executed(second.out());
  check_sequence_agrees(outcome, second.out());
  check_artifacts_agree(outcome, second.out());
}

TEST_CASE("SQ-04: an agreed reset with MsgSeqNum 1 is accepted", "[serve][sequence][p1.1.1][sq-04]") {
  SECTION("a raw initiator logs on with ResetSeqNumFlag=Y and MsgSeqNum 1") {
    ServeRun run({});
    RawInitiator raw(run.port());
    log_on(raw, true);
    CHECK(RawInitiator::field(raw.messages().front(), FIX::FIELD::ResetSeqNumFlag) == "Y");
    raw.send(synthetic_order("SYN-ORD-SQ04"), "D");
    REQUIRE(contains(raw.read_messages(3), "\x01" "39=2\x01"));
    log_out(raw);
    const auto &outcome = run.finish();
    INFO(outcome.summary);
    CHECK(outcome.simulator == Status::pass);
    const auto seq = sequence_of(run);
    CHECK(seq.at("reason") == "reset_with_seq_num_1");
    CHECK(seq.at("logon").at("reset_seq_num_flag") == true);
    CHECK(seq.at("logon").at("msg_seq_num") == 1);
    check_one_execution(run.out(), "SYN-ORD-SQ04");
    check_sequence_agrees(outcome, run.out());
  }
  SECTION("a persistent initiator that resets on Logon starts its second run cleanly") {
    fixtures::RunDirectory keep(std::filesystem::temp_directory_path(), "faulthex-sq-initiator",
                                fixtures::RunDirectory::OnDestroy::remove);
    const auto store = keep.root() / "store";
    REQUIRE(first_run_with_store(store, keep.root() / "log-1") > 1);
    ServeRun second({});
    SyntheticInitiator again(InitiatorOptions{.store = store,
                                              .log = keep.root() / "log-2",
                                              .dictionary = FAULTHEX_FIX44_DICTIONARY,
                                              .port = second.port(),
                                              .reset_on_logon = true});
    again.start();
    REQUIRE(again.wait_logon(kTimeout));
    REQUIRE(again.send(synthetic_order("SYN-ORD-SQ04-SECOND")));
    REQUIRE(again.wait_app(2, kTimeout));
    REQUIRE(again.logout(kTimeout));
    again.stop();
    const auto &outcome = second.finish();
    INFO(outcome.summary);
    CHECK(outcome.simulator == Status::pass);
    const auto seq = sequence_of(second);
    CHECK(seq.at("reason") == "reset_with_seq_num_1");
    CHECK(seq.at("logon").at("msg_seq_num") == 1);
    // Only this run's order: nothing of the first run's carried over.
    check_one_execution(second.out(), "SYN-ORD-SQ04-SECOND");
    check_sequence_agrees(outcome, second.out());
  }
}

// ---------------------------------------------------------------------------
// SQ-03, SQ-05: Logons that do not agree
// ---------------------------------------------------------------------------

TEST_CASE("SQ-03: a Logon above the expected MsgSeqNum, without a reset, is refused before any ResendRequest",
          "[serve][sequence][p1.1.1][sq-03]") {
  ServeRun run({});
  const auto started = Clock::now();
  RawInitiator raw(run.port(), 5);
  raw.logon();
  check_refused_on_the_wire(raw, "MsgSeqNum 5 does not match the expected 1");
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(Clock::now() - started < 15s);
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::logon_rejected);
  const auto seq = sequence_of(run);
  CHECK(seq.at("reason") == "msg_seq_num_mismatch");
  CHECK(seq.at("logon").at("msg_seq_num") == 5);
  CHECK(seq.at("logon").at("reset_seq_num_flag") == false);
  CHECK(seq.at("at_decision").at("expected_incoming") == 1);
  CHECK(seq.at("observed").at("resend_requests_out") == 0);
  CHECK(has_event(run.out(), "logon_rejected"));
  CHECK_FALSE(has_event(run.out(), "session_established"));
  CHECK_FALSE(has_event(run.out(), "logon_timeout"));
  check_nothing_executed(run.out());
  check_sequence_agrees(outcome, run.out());
  check_artifacts_agree(outcome, run.out());
}

namespace {

/// The MsgTypes in the acceptor's own message log, by sender: QuickFIX's
/// record of the wire, written by the FIX engine and not by the broker.
std::vector<std::string> logged_types(const std::filesystem::path &out, std::string_view sender) {
  std::vector<std::string> types;
  for (const auto &entry : std::filesystem::directory_iterator(out / "quickfix" / "log")) {
    const auto name = entry.path().filename().string();
    if (!name.ends_with(".messages.current.log") || name.starts_with("GLOBAL")) {
      continue;
    }
    std::ifstream in(entry.path(), std::ios::binary);
    for (std::string line; std::getline(in, line);) {
      const auto at = line.find(" : ");
      const auto message = at == std::string::npos ? line : line.substr(at + 3);
      if (RawInitiator::field(message, FIX::FIELD::SenderCompID) == sender) {
        types.push_back(RawInitiator::field(message, FIX::FIELD::MsgType));
      }
    }
  }
  return types;
}

} // namespace

TEST_CASE("SQ-03: an incompatible Logon, seen from both ends of the wire and in every artifact (SC-3 evidence)",
          "[serve][sequence][p1.1.1][sq-03][sc-3]") {
  ServeRun run({});
  RawInitiator raw(run.port(), 7);
  raw.logon();

  // 1. The peer, independently: one Logout with the reason, then the
  //    connection closed. No Logon answer, no ResendRequest, no
  //    SequenceReset, no ExecutionReport.
  check_refused_on_the_wire(raw, "Rejected Logon Attempt: MsgSeqNum 7 does not match the expected 1");
  for (const char *type : {"A", "2", "4", "8"}) {
    CAPTURE(type);
    CHECK(std::ranges::count(raw.types(), std::string{type}) == 0);
  }
  const auto &outcome = run.finish();
  INFO(outcome.summary);

  // 2. The FIX engine's own log: the peer's Logon in, the broker's single
  //    Logout out, nothing else.
  CHECK(logged_types(run.out(), faulthex::test::kSimInitiator) == std::vector<std::string>{"A"});
  CHECK(logged_types(run.out(), faulthex::test::kSimBroker) == std::vector<std::string>{"5"});

  // 3. The decision: observed, expected, policy, outcome.
  const auto summary = summary_of(run);
  const auto &seq = summary.at("session").at("sequence");
  CHECK(seq.at("policy") == "strict");
  CHECK(seq.at("logon").at("msg_seq_num") == 7);
  CHECK(seq.at("logon").at("source") == "observed");
  CHECK(seq.at("at_decision").at("expected_incoming") == 1);
  CHECK(seq.at("at_decision").at("source") == "observed");
  CHECK(seq.at("decision") == "rejected");
  CHECK(seq.at("decided_by") == "sequence_policy");
  CHECK(seq.at("reason") == "msg_seq_num_mismatch");
  CHECK(seq.at("observed").at("resend_requests_out") == 0);
  CHECK(seq.at("observed").at("sequence_resets_out") == 0);
  CHECK(summary.at("session").at("counters").at("logouts_sent") == 1);

  // 4. The business side: the ledger is exactly as it started.
  const auto &ledger = summary.at("broker_ledger");
  CHECK(ledger.at("order_accepted") == false);
  CHECK(ledger.at("order_status") == "PendingNew");
  CHECK(ledger.at("order_id") == "");
  CHECK(ledger.at("cl_ord_id") == "");
  CHECK(ledger.at("applied_execution_count") == 0);
  CHECK(ledger.at("executed_qty") == 0);
  CHECK(ledger.at("leaves_qty") == 0);
  CHECK(ledger.at("executed_cost") == 0);
  CHECK(ledger.at("unique_exec_ids").empty());
  CHECK(summary.at("reports").empty());
  for (const auto &report : summary.at("mandatory_reports")) { // New and Filled, as for any run
    CHECK(report.at("hand_off") == "not_attempted");
  }

  // 5. The verdict, and the journal agreeing with the summary.
  CHECK(outcome.simulator == Status::error);
  CHECK(summary.at("status") == "error");
  CHECK(summary.at("external_business").at("status") == "not_evaluated");
  check_sequence_agrees(outcome, run.out());
  check_artifacts_agree(outcome, run.out());
}

TEST_CASE("SQ-03: a persistent initiator's resend of an old order never reaches the run",
          "[serve][sequence][p1.1.1][sq-03]") {
  // What a store kept from an earlier run would do if its Logon were
  // answered with a ResendRequest: replay its old order as a possible
  // duplicate. The Logon is refused first, so the replay finds no session.
  ServeRun run({});
  RawInitiator raw(run.port(), 5);
  raw.logon();
  raw.send(synthetic_order("SYN-ORD-OLD-RUN"), "D", poss_dup(), 1);
  raw.read_for(10s, false);
  CHECK(std::ranges::count(raw.types(), std::string{"8"}) == 0);
  const auto &outcome = run.finish();
  CHECK(outcome.termination == Termination::logon_rejected);
  CHECK(summary_of(run).at("session").at("counters").at("app_messages_in") == 0);
  check_nothing_executed(run.out());
  check_sequence_agrees(outcome, run.out());
}

TEST_CASE("SQ-05: ResetSeqNumFlag=Y with a MsgSeqNum other than 1 is refused", "[serve][sequence][p1.1.1][sq-05]") {
  ServeRun run({});
  RawInitiator raw(run.port(), 5);
  raw.logon(true);
  check_refused_on_the_wire(raw, "ResetSeqNumFlag=Y requires MsgSeqNum 1, received 5");
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  const auto seq = sequence_of(run);
  CHECK(seq.at("reason") == "reset_requires_seq_num_1");
  CHECK(seq.at("logon").at("reset_seq_num_flag") == true);
  CHECK(seq.at("logon").at("msg_seq_num") == 5);
  check_nothing_executed(run.out());
  check_sequence_agrees(outcome, run.out());
  check_artifacts_agree(outcome, run.out());
}

TEST_CASE("sequence: a NextExpectedMsgSeqNum the broker cannot honour is refused",
          "[serve][sequence][p1.1.1]") {
  ServeRun run({});
  RawInitiator raw(run.port());
  raw.logon(false, 5);
  check_refused_on_the_wire(raw, "NextExpectedMsgSeqNum 5 does not match the broker's next MsgSeqNum 1");
  const auto &outcome = run.finish();
  const auto seq = sequence_of(run);
  CHECK(seq.at("reason") == "next_expected_mismatch");
  CHECK(seq.at("logon").at("next_expected_msg_seq_num") == 5);
  check_sequence_agrees(outcome, run.out());
}

TEST_CASE("sequence: a Logon the FIX engine refuses on its own is recorded from its Logout",
          "[serve][sequence][p1.1.1]") {
  // MsgSeqNum 0 is below the expected 1: QuickFIX logs out before the
  // broker sees the Logon. Its values are unavailable, not invented.
  ServeRun run({});
  RawInitiator raw(run.port(), 0);
  raw.logon();
  check_refused_on_the_wire(raw, "MsgSeqNum too low");
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  const auto seq = sequence_of(run);
  CHECK(seq.at("decision") == "rejected");
  CHECK(seq.at("decided_by") == "fix_engine");
  CHECK(seq.at("reason") == "rejected_by_fix_engine");
  CHECK(seq.at("logon").at("status") == "rejected_by_fix_engine");
  CHECK(seq.at("logon").at("source") == "unavailable");
  CHECK(seq.at("logon").at("msg_seq_num").is_null());
  CHECK(seq.at("logon").at("reset_seq_num_flag").is_null());
  CHECK(contains(seq.at("detail").get<std::string>(), "MsgSeqNum too low, expecting 1 but received 0"));
  check_nothing_executed(run.out());
  check_sequence_agrees(outcome, run.out());
  check_artifacts_agree(outcome, run.out());
}

TEST_CASE("sequence: a run that saw no Logon says so, and claims no decision", "[serve][sequence][p1.1.1]") {
  ServeRun run({.logon = 1});
  const auto &outcome = run.finish();
  CHECK(outcome.termination == Termination::logon_timeout);
  const auto seq = sequence_of(run);
  CHECK(seq.at("decision") == "none");
  CHECK(seq.at("reason") == "no_logon_observed");
  check_sequence_agrees(outcome, run.out());
}

// ---------------------------------------------------------------------------
// SQ-06 to SQ-10: business idempotency at the boundary of the run
// ---------------------------------------------------------------------------

namespace {

/// The run's first order carried a resend flag: nothing executed, nothing
/// refused, the broker ended the session, ERROR.
void check_unconfirmed_first_order(const ServeRun &run, const serve::ServeOutcome &outcome, RawInitiator &raw,
                                   std::string_view origin) {
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::unconfirmed_order_origin);
  CHECK(std::ranges::count(raw.types(), std::string{"8"}) == 0); // no New, no Filled, no Rejected
  const auto logouts = std::ranges::count(raw.types(), std::string{"5"});
  CHECK(logouts == 1);
  const auto summary = summary_of(run);
  CHECK(summary.at("order").at("origin") == json(origin)); // json == string_view is ambiguous on MSVC (C2666)
  CHECK(summary.at("order").at("violation").is_null());
  CHECK(summary.at("order").at("order_id").is_null());
  CHECK(summary.at("refusal").is_null());
  CHECK(summary.at("termination").at("session_ended_by") != "never_established");
  CHECK(has_event(run.out(), "order_origin_unconfirmed"));
  CHECK_FALSE(has_event(run.out(), "refusal_sent"));
  const auto *origin_check = find_check(outcome, "serve.order_origin_confirmed");
  REQUIRE(origin_check != nullptr);
  CHECK_FALSE(origin_check->satisfied);
  CHECK(origin_check->observed == origin);
  CHECK(find_check(outcome, "profile.order_compatible") == nullptr);
  CHECK(find_check(outcome, "broker.execution_consistent") == nullptr);
  CHECK(lifecycle_of(run.out()) ==
        States{"initializing", "listening", "waiting_logon", "session_established", "waiting_order", "closing", "done"});
  CHECK(contains(outcome.summary, "without PossDupFlag or PossResend"));
  check_nothing_executed(run.out());
  check_sequence_agrees(outcome, run.out());
  check_artifacts_agree(outcome, run.out());
}

/// The first order executes; then `again` arrives. Returns the raw peer's
/// view after its Logout.
void first_then_again(ServeRun &run, RawInitiator &raw, const FIX::Message &first, const FIX::Message &again,
                      const std::vector<HeaderField> &flags) {
  log_on(raw);
  raw.send(first, "D");
  REQUIRE(contains(raw.read_messages(3), "\x01" "39=2\x01"));
  raw.send(again, "D", flags);
  log_out(raw);
  (void)run;
}

} // namespace

TEST_CASE("SQ-06: a PossDupFlag order before any fresh one is never executed", "[serve][sequence][p1.1.1][sq-06]") {
  ServeRun run({});
  RawInitiator raw(run.port());
  log_on(raw);
  raw.send(synthetic_order("SYN-ORD-SQ06"), "D", poss_dup());
  raw.read_for(10s); // the broker logs out; the peer answers
  const auto &outcome = run.finish();
  check_unconfirmed_first_order(run, outcome, raw, "poss_dup");
  CHECK(contains(read_json(run.out() / "summary.json").dump(), "PossDupFlag=Y"));
}

TEST_CASE("SQ-07: a PossDupFlag repeat after the executed order leaves one execution",
          "[serve][sequence][p1.1.1][sq-07]") {
  ServeRun run({});
  RawInitiator raw(run.port());
  const auto order = synthetic_order("SYN-ORD-SQ07");
  first_then_again(run, raw, order, order, poss_dup());
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::pass);
  CHECK(std::ranges::count(raw.types(), std::string{"8"}) == 2);
  const auto later = summary_of(run).at("later_orders");
  REQUIRE(later.size() == 1);
  CHECK(later[0].at("poss_dup") == true);
  CHECK(later[0].at("classification") == "repeated_delivery");
  CHECK(later[0].at("correspondence") == "identical");
  check_one_execution(run.out(), "SYN-ORD-SQ07");
  check_sequence_agrees(outcome, run.out());
}

TEST_CASE("SQ-08: the same ClOrdID with identical content leaves one execution", "[serve][sequence][p1.1.1][sq-08]") {
  ServeRun run({});
  RawInitiator raw(run.port());
  const auto order = synthetic_order("SYN-ORD-SQ08");
  first_then_again(run, raw, order, order, {});
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::pass);
  const auto later = summary_of(run).at("later_orders");
  REQUIRE(later.size() == 1);
  CHECK(later[0].at("classification") == "repeated_delivery");
  check_one_execution(run.out(), "SYN-ORD-SQ08");
}

TEST_CASE("SQ-09: the same ClOrdID with changed content is a second order, not a second execution",
          "[serve][sequence][p1.1.1][sq-09]") {
  ServeRun run({});
  RawInitiator raw(run.port());
  const auto order = synthetic_order("SYN-ORD-SQ09");
  auto changed = order;
  changed.setField(FIX::FIELD::OrderQty, "200");
  first_then_again(run, raw, order, changed, {});
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::fail); // C1: a second order is a FAIL
  const auto *single = find_check(outcome, "profile.single_order");
  REQUIRE(single != nullptr);
  CHECK_FALSE(single->satisfied);
  const auto later = summary_of(run).at("later_orders");
  REQUIRE(later.size() == 1);
  CHECK(later[0].at("classification") == "second_order");
  CHECK(later[0].at("correspondence") == "content_differs");
  check_one_execution(run.out(), "SYN-ORD-SQ09");
}

TEST_CASE("SQ-10: a PossResend order, before and after the fresh one", "[serve][sequence][p1.1.1][sq-10]") {
  SECTION("before: never executed") {
    ServeRun run({});
    RawInitiator raw(run.port());
    log_on(raw);
    raw.send(synthetic_order("SYN-ORD-SQ10"), "D", poss_resend());
    raw.read_for(10s);
    const auto &outcome = run.finish();
    check_unconfirmed_first_order(run, outcome, raw, "poss_resend");
  }
  SECTION("after: one execution") {
    ServeRun run({});
    RawInitiator raw(run.port());
    const auto order = synthetic_order("SYN-ORD-SQ10");
    first_then_again(run, raw, order, order, poss_resend());
    const auto &outcome = run.finish();
    INFO(outcome.summary);
    CHECK(outcome.simulator == Status::pass);
    const auto later = summary_of(run).at("later_orders");
    REQUIRE(later.size() == 1);
    CHECK(later[0].at("poss_resend") == true);
    CHECK(later[0].at("classification") == "repeated_delivery");
    check_one_execution(run.out(), "SYN-ORD-SQ10");
  }
}

// ---------------------------------------------------------------------------
// SQ-11, SQ-12
// ---------------------------------------------------------------------------

TEST_CASE("SQ-11: session-only never confirms a session whose Logon does not agree",
          "[serve][sequence][p1.1.1][sq-11][g7]") {
  const auto attempt = [](bool reset) {
    ServeRun run({.hold = 2});
    RawInitiator raw(run.port(), 5);
    raw.logon(reset);
    check_refused_on_the_wire(raw, reset ? "ResetSeqNumFlag=Y requires MsgSeqNum 1" : "MsgSeqNum 5 does not match");
    const auto &outcome = run.finish();
    INFO(outcome.summary);
    CHECK(outcome.simulator == Status::error);
    CHECK(outcome.termination == Termination::logon_rejected);
    CHECK(find_check(outcome, "session.hold_completed") == nullptr);
    CHECK(summary_of(run).at("hold").at("completed") == false);
    CHECK_FALSE(has_event(run.out(), "hold_started"));
    check_sequence_agrees(outcome, run.out());
    check_artifacts_agree(outcome, run.out());
  };
  SECTION("MsgSeqNum 5 without a reset") { attempt(false); }
  SECTION("ResetSeqNumFlag=Y with MsgSeqNum 5") { attempt(true); }
  SECTION("control: MsgSeqNum 1 completes the hold") {
    ServeRun run({.hold = 2});
    RawInitiator raw(run.port());
    log_on(raw);
    raw.read_for(15s); // the hold, the broker's Logout, the answer
    const auto &outcome = run.finish();
    INFO(outcome.summary);
    CHECK(outcome.simulator == Status::pass);
    CHECK(outcome.termination == Termination::hold_completed);
    CHECK(sequence_of(run).at("decision") == "accepted");
    check_sequence_agrees(outcome, run.out());
  }
}

TEST_CASE("SQ-12: a new run after a refused one starts clean, on the same port",
          "[serve][sequence][p1.1.1][sq-12]") {
  std::uint16_t port = 0;
  {
    ServeRun refused({});
    port = refused.port();
    RawInitiator raw(port, 9);
    raw.logon();
    check_refused_on_the_wire(raw, "MsgSeqNum 9 does not match");
    const auto &outcome = refused.finish();
    CHECK(outcome.termination == Termination::logon_rejected);
  }
  ServeRun run({}, port);
  REQUIRE(run.wait_printed("Listening"));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(synthetic_order("SYN-ORD-SQ12")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::pass);
  const auto seq = sequence_of(run);
  CHECK(seq.at("decision") == "accepted");
  CHECK(seq.at("logon").at("msg_seq_num") == 1);
  CHECK(seq.at("later_logons").at("rejected") == 0);
  check_one_execution(run.out(), "SYN-ORD-SQ12");
  check_sequence_agrees(outcome, run.out());
  check_artifacts_agree(outcome, run.out());
}

// ---------------------------------------------------------------------------
// SC-2: membership of the run's session
// ---------------------------------------------------------------------------

TEST_CASE("sequence: an order from a later session is never the run's, however late the run looks",
          "[serve][sequence][p1.1.1][sc-2]") {
  // Held before the order wait: the run's session ends without an order, and
  // a second session (an agreed reset, accepted by the engine) sends one,
  // all before the run looks.
  ServeRun run({}, std::nullopt, "Waiting for order");
  {
    RawInitiator first(run.port());
    log_on(first);
    REQUIRE(run.wait_printed("Waiting for order"));
    log_out(first);
  }
  auto [second, answer] = answered_reconnect(run.port(), true);
  REQUIRE(contains(answer, "\x01" "35=A\x01"));
  second->send(synthetic_order("SYN-ORD-LATER-SESSION"), "D");
  confirm_logon_handled(*second); // the order was handed to the application before this answer
  run.release();
  second->read_for(5s);
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::initiator_logout);
  CHECK(std::ranges::count(second->types(), std::string{"8"}) == 0);
  const auto summary = summary_of(run);
  CHECK(summary.at("order").is_null());
  const auto outside = summary.at("orders_outside_run_session");
  REQUIRE(outside.size() == 1);
  CHECK(outside[0].at("session_ordinal") == 2);
  CHECK(outside[0].at("origin") == "outside_run_session");
  CHECK(summary.at("session").at("sequence").at("later_logons").at("accepted") == 1);
  CHECK(has_event(run.out(), "order_outside_run_session"));
  CHECK(std::ranges::any_of(outcome.warnings, [](const std::string &w) { return contains(w, "not the run's"); }));
  check_nothing_executed(run.out());
  check_sequence_agrees(outcome, run.out());
  check_artifacts_agree(outcome, run.out());
}

namespace {

/// A serve broker under the run session policy, on a probed loopback port.
struct PolicyBroker {
  PolicyBroker()
      : dir(std::filesystem::temp_directory_path(), "faulthex-sq-engine", fixtures::RunDirectory::OnDestroy::remove) {
    for (int attempt = 0; attempt < 8 && !engine; ++attempt) {
      const auto probed = fixtures::reserve_ephemeral_port();
      REQUIRE(probed.has_value());
      auto made = std::make_unique<fixtures::BrokerEngine>(
          fixtures::serve_acceptor_settings(dir.broker_store(), dir.broker_log(), FAULTHEX_FIX44_DICTIONARY,
                                            fixtures::AcceptorSession{.sender_comp_id = kSimBroker,
                                                                      .target_comp_id = kSimInitiator,
                                                                      .listen_port = *probed,
                                                                      .allow_user_defined_fields = true,
                                                                      .check_latency = true}),
          model::OrderIdentity{.order_id = "SIM-ORD-ENGINE", .ack_exec_id = "SIM-EXEC-ENGINE-1"},
          serve::admission(serve::Profile{.name = std::string{serve::kNewThenFill},
                                          .accept = serve::AcceptRules{.sides = {model::Side::Buy},
                                                                       .ord_types = {model::OrdType::Market},
                                                                       .max_qty = 1000},
                                          .fill_price = model::Price::from_scaled(10'000)}));
      made->enforce_run_session_policy();
      try {
        if (made->start() == *probed) {
          engine = std::move(made);
          port = *probed;
        }
      } catch (const std::exception &) {
        // the probed port was taken; try another
      }
    }
    REQUIRE(engine);
  }
  ~PolicyBroker() { engine->stop(); }

  fixtures::RunDirectory dir;
  std::unique_ptr<fixtures::BrokerEngine> engine;
  std::uint16_t port{};
};

} // namespace

TEST_CASE("sequence: the broker engine itself refuses to accept an order whose origin is not confirmed",
          "[serve][sequence][p1.1.1][engine]") {
  // Independent of the runner: acknowledge() is the only way into the ledger.
  PolicyBroker broker;
  auto &engine = *broker.engine;

  SECTION("PossDupFlag on the first order") {
    RawInitiator raw(broker.port);
    log_on(raw);
    raw.send(synthetic_order("SYN-ORD-ENGINE-DUP"), "D", poss_dup());
    REQUIRE(engine.wait_order(kTimeout));
    const auto acked = engine.acknowledge();
    REQUIRE_FALSE(acked.has_value());
    CHECK(contains(acked.error(), "not confirmed (poss_dup)"));
    CHECK_FALSE(engine.snapshot().order_accepted);
    CHECK(engine.counters().app_messages_requested == 0);
  }
  SECTION("PossResend on the first order") {
    RawInitiator raw(broker.port);
    log_on(raw);
    raw.send(synthetic_order("SYN-ORD-ENGINE-RESEND"), "D", poss_resend());
    REQUIRE(engine.wait_order(kTimeout));
    const auto acked = engine.acknowledge();
    REQUIRE_FALSE(acked.has_value());
    CHECK(contains(acked.error(), "not confirmed (poss_resend)"));
    CHECK_FALSE(engine.snapshot().order_accepted);
  }
  SECTION("an order from a later session") {
    {
      RawInitiator first(broker.port);
      log_on(first);
      log_out(first);
    }
    auto [second, answer] = answered_reconnect(broker.port, true);
    REQUIRE(contains(answer, "\x01" "35=A\x01"));
    second->send(synthetic_order("SYN-ORD-ENGINE-LATER"), "D");
    REQUIRE(engine.wait_order(kTimeout));
    REQUIRE(engine.inbound_orders().front().session_ordinal == 2);
    const auto acked = engine.acknowledge();
    REQUIRE_FALSE(acked.has_value());
    CHECK(contains(acked.error(), "not confirmed (outside_run_session)"));
    CHECK_FALSE(engine.snapshot().order_accepted);
  }
  SECTION("control: the first order of the first session is accepted") {
    RawInitiator raw(broker.port);
    log_on(raw);
    raw.send(synthetic_order("SYN-ORD-ENGINE-OK"), "D");
    REQUIRE(engine.wait_order(kTimeout));
    CHECK(engine.inbound_orders().front().session_ordinal == 1);
    REQUIRE(engine.acknowledge().has_value());
    CHECK(engine.snapshot().order_accepted);
  }
}

// ---------------------------------------------------------------------------
// F-M42: the scenario profile and a refused first Logon
// ---------------------------------------------------------------------------

namespace {

constexpr const char *kAckFill = R"({
  "schema": "faulthex.scenario/1",
  "name": "ack-and-fill",
  "orders": [ { "id": "o1", "match": { "qty": "100" }, "steps": [ { "ack": {} }, { "trade": { "qty": "rest", "px": "100.00" } } ] } ],
  "end": { "after_last_step_ms": 200 }
})";

/// A scenario run whose logon timeout is long against everything else, so
/// that a run ended by the refusal is told apart from one that waited it out.
constexpr Timeouts kLongLogon{.logon = 30, .order = 20, .logout = 20, .hold = 0, .scenario = 5};

} // namespace

TEST_CASE("F-M42: a scenario run ends at once when its first Logon is refused",
          "[serve][scenario][sequence][f-m42]") {
  const auto refused = [](int first_seq, std::optional<int> next_expected, std::string_view wire_text,
                          std::string_view reason, std::string_view decided_by) {
    ServeRun run(kLongLogon, std::nullopt, {}, {}, std::string{kAckFill});
    const auto started = Clock::now();
    RawInitiator raw(run.port(), first_seq);
    raw.logon(false, next_expected);
    // The protocol's Logout is still sent, with the reason, before the run stops.
    check_refused_on_the_wire(raw, wire_text);
    const auto &outcome = run.finish();
    const auto elapsed = Clock::now() - started;
    INFO(outcome.summary);
    // Ended by the refusal, not by the 30 s logon timeout. The bound is half
    // the timeout: the event is what is checked below, not the clock.
    CHECK(elapsed < 15s);
    CHECK(outcome.simulator == Status::error);
    CHECK(outcome.termination == Termination::logon_rejected);
    CHECK(has_event(run.out(), "logon_rejected"));
    CHECK_FALSE(has_event(run.out(), "logon_timeout"));
    CHECK_FALSE(has_event(run.out(), "session_established"));
    CHECK(run.printed("Logon rejected"));
    CHECK_FALSE(run.printed("No FIX session was established before the Logon timeout"));
    const auto seq = sequence_of(run);
    CHECK(seq.at("decision") == "rejected");
    CHECK(seq.at("reason") == json(reason)); // json == string_view is ambiguous on MSVC (C2666)
    CHECK(seq.at("decided_by") == json(decided_by));
    // Nothing of the scenario ran and nothing was booked.
    const auto summary = summary_of(run);
    CHECK(summary.at("scenario").at("scripts_completed") == 0);
    CHECK(summary.at("session").at("counters").at("app_messages_in") == 0);
    CHECK(read_json(run.out() / "broker_state.json").at("orders").empty());
    check_artifacts_agree(outcome, run.out());
  };
  SECTION("NextExpectedMsgSeqNum 2 on the broker's new store") {
    refused(1, 2, "NextExpectedMsgSeqNum 2 does not match the broker's next MsgSeqNum 1", "next_expected_mismatch",
            "sequence_policy");
  }
  SECTION("MsgSeqNum 5 without a reset") {
    refused(5, std::nullopt, "MsgSeqNum 5 does not match the expected 1", "msg_seq_num_mismatch", "sequence_policy");
  }
  SECTION("MsgSeqNum 0, refused by the FIX engine before the broker sees it") {
    refused(0, std::nullopt, "MsgSeqNum too low", "rejected_by_fix_engine", "fix_engine");
  }
}

TEST_CASE("F-M42: a scenario run with no Logon still waits out the logon timeout",
          "[serve][scenario][sequence][f-m42]") {
  // A connection that never logs on, and one closed before any Logon: neither
  // is a refusal.
  ServeRun run(Timeouts{.logon = 2, .order = 20, .logout = 20, .hold = 0, .scenario = 5}, std::nullopt, {}, {},
               std::string{kAckFill});
  RawInitiator silent(run.port());
  {
    RawInitiator gone(run.port());
    gone.drop();
  }
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::logon_timeout);
  CHECK(has_event(run.out(), "logon_timeout"));
  CHECK_FALSE(has_event(run.out(), "logon_rejected"));
  CHECK(run.printed("No FIX session was established before the Logon timeout"));
  CHECK_FALSE(run.printed("Logon rejected"));
  CHECK(sequence_of(run).at("decision") == "none");
  check_artifacts_agree(outcome, run.out());
}

TEST_CASE("F-M42: a scenario Logon followed at once by a disconnect is a session, not a refusal",
          "[serve][scenario][sequence][f-m42][w-2]") {
  // As the W-2 case of the legacy profiles: by the time the run looks, the
  // run's Logon was accepted and its connection dropped, and a later Logon
  // was refused. The accepted first Logon stands.
  ServeRun run(kLongLogon, std::nullopt, "Waiting for FIX Logon", {}, std::string{kAckFill});
  REQUIRE(run.wait_printed("Waiting for FIX Logon"));
  {
    RawInitiator raw(run.port());
    raw.logon();
    REQUIRE(raw.read_messages(1).find("\x01" "35=A\x01") != std::string::npos);
    raw.drop();
  }
  auto [second, answer] = answered_reconnect(run.port(), false);
  CHECK(answer.find("\x01" "35=5\x01") != std::string::npos);
  run.release();
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::connection_lost);
  CHECK(run.printed("Session established"));
  CHECK_FALSE(run.printed("Logon rejected"));
  CHECK(has_event(run.out(), "session_established"));
  CHECK_FALSE(has_event(run.out(), "logon_rejected"));
  CHECK_FALSE(has_event(run.out(), "logon_timeout"));
  const auto seq = sequence_of(run);
  CHECK(seq.at("decision") == "accepted");
  CHECK(seq.at("later_logons").at("rejected") == 1);
  check_artifacts_agree(outcome, run.out());
}
