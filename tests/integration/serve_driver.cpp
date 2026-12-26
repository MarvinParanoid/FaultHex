// faulthex_serve_driver -- the other end of `faulthex serve`, as a separate
// process. Test-only: never installed, never started by serve.
//
//   faulthex_serve_driver config FILE [--logout-timeout S] [--session-only HOLD]
//                                     [--profile scenario]
//       Writes a serve configuration for a free loopback port: new-then-fill,
//       session-only holding the session HOLD seconds, or the scenario
//       profile (M1.1; the scenario file is given to serve separately).
//
//   faulthex_serve_driver drive --scenario NAME --run DIR --work DIR --dictionary FILE
//       Reads the output of `faulthex serve` on stdin (a pipe). When serve
//       prints "Listening", connects a synthetic initiator, sends the
//       scenario's order, reads the two ExecutionReports with its own
//       parsing, applies them to a ClientLedger, logs out, and reads serve's
//       output to the end. Then it checks the terminal output and the run's
//       summary.json against what it saw on the wire. Exit 0 only if every
//       check held; every failed check is printed.
//       Scenarios: market, limit, second, persistent-reset (a store left at
//       MsgSeqNum 5, ResetOnLogon=Y) (PASS); refused (an order above
//       max_qty: the initiator reads the ExecutionReport Rejected itself;
//       serve's verdict is FAIL); session-only (no order: the initiator stays
//       logged on until the broker ends the session; PASS);
//       sequence-mismatch (a persistent initiator logs on with MsgSeqNum 5:
//       refused, ERROR); session-only-mismatch (the same against the
//       session-only profile); resend-first (the run's first order carries
//       PossResend=Y: not executed, not refused, ERROR);
//       scenario-partial-fill (M1.1: against the example scenario
//       new-partial-filled.json, a Market Buy 100 answered with New, 40 @
//       100.00 and 60 @ 101.00, AvgPx 100.600000; PASS);
//       scenario-client-cancel (M1.2: against the example scenario
//       partial-then-client-cancel.json, a Market Buy 100 answered with New
//       and 40 @ 100.00; on the partial fill the initiator cancels the
//       rest, and the broker answers Canceled, CumQty 40; PASS, with the
//       client expectation met).
//
// It reads stdin to the end whatever happens, so serve never writes into a
// closed pipe. The CLI's own exit code is checked by the caller.

#include "independent_client.hpp"
#include "synthetic_initiator.hpp"

#include "faulthex/fixtures/engine.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace std::chrono_literals;
using faulthex::test::IndependentClient;
using faulthex::test::SyntheticInitiator;
using faulthex::test::tag_text;
using nlohmann::json;

namespace {

constexpr auto kWait = 30s;

struct Scenario {
  std::string name;
  std::string cl_ord_id;
  std::string symbol;
  faulthex::model::Quantity qty{};
  bool limit{};
  std::string limit_price; ///< only for limit
  std::string time_in_force;
  std::optional<std::uint64_t> start_at; ///< the store's next MsgSeqNum, as earlier runs left it
  bool reset_on_logon{};
};

std::optional<Scenario> scenario(std::string_view name) {
  if (name == "market") { // the order of P1.1 section 32
    return Scenario{"market", "SYN-ORD-0001", "SYNX", 100, false, "", "4", std::nullopt, false};
  }
  if (name == "limit") { // a marketable limit: filled at the profile's price
    return Scenario{"limit", "SYN-ORD-0002", "SYNX", 100, true, "100.50", "0", std::nullopt, false};
  }
  if (name == "second") { // other identifiers and quantity, same broker
    return Scenario{"second", "SYN-ORD-0777", "SYNQ", 250, false, "", "3", std::nullopt, false};
  }
  if (name == "persistent-reset") { // a store at MsgSeqNum 5; ResetOnLogon=Y: Logon 34=1, 141=Y
    return Scenario{"persistent-reset", "SYN-ORD-0555", "SYNX", 100, false, "", "4", 5, true};
  }
  return std::nullopt;
}

class Checks {
public:
  void expect(bool ok, std::string_view what) {
    if (!ok) {
      failures_.emplace_back(what);
    }
  }
  template <typename A, typename B>
  void equal(const A &actual, const B &expected, std::string_view what) {
    if (!(actual == expected)) {
      failures_.push_back(std::format("{}: got '{}', expected '{}'", what, actual, expected));
    }
  }
  [[nodiscard]] int report() const {
    for (const auto &f : failures_) {
      std::println("DRIVER CHECK FAILED: {}", f);
    }
    std::println("{}", failures_.empty() ? "DRIVER PASS" : "DRIVER FAIL");
    return failures_.empty() ? 0 : 1;
  }

private:
  std::vector<std::string> failures_;
};

int write_config(std::span<char *> args) {
  if (args.empty()) {
    std::println(stderr, "config: FILE required");
    return 64;
  }
  int logout_timeout = 30;
  int hold = 0;
  bool scenario_profile = false;
  for (std::size_t i = 1; i + 1 < args.size(); i += 2) {
    const std::string_view flag{args[i]};
    if (flag == "--profile" && std::string_view{args[i + 1]} == "scenario") {
      scenario_profile = true;
    } else if (flag == "--logout-timeout") {
      logout_timeout = std::stoi(args[i + 1]);
    } else if (flag == "--session-only") {
      hold = std::stoi(args[i + 1]);
    } else {
      std::println(stderr, "config: unknown option {}", flag);
      return 64;
    }
  }
  const auto port = faulthex::fixtures::reserve_ephemeral_port();
  if (!port) {
    std::println(stderr, "config: no free port: {}", port.error());
    return 2;
  }
  json document{
      {"session",
       {{"begin_string", "FIX.4.4"},
        {"sender_comp_id", faulthex::test::kSimBroker},
        {"target_comp_id", faulthex::test::kSimInitiator},
        {"listen_port", *port},
        {"allow_user_defined_fields", true},
        {"check_latency", true}}},
      {"profile",
       {{"name", "new-then-fill"},
        {"accept", {{"sides", {"buy"}}, {"ord_types", {"market", "limit"}}, {"max_qty", "1000"}}},
        {"fill_price", "100.00"}}},
      {"timeouts_seconds", {{"logon", 60}, {"order", 60}, {"logout", logout_timeout}}}};
  if (hold > 0) {
    document["profile"] = {{"name", "session-only"}, {"hold_seconds", hold}};
    document["timeouts_seconds"] = {{"logon", 60}, {"logout", logout_timeout}};
  }
  if (scenario_profile) {
    document["profile"] = {{"name", "scenario"}};
    document["timeouts_seconds"] = {{"logon", 60}, {"scenario", 60}, {"logout", logout_timeout}};
  }
  std::ofstream(std::filesystem::path{args[0]}) << document.dump(2) << '\n';
  return 0;
}

struct DriveArgs {
  std::string scenario;
  std::filesystem::path run;
  std::filesystem::path work;
  std::filesystem::path dictionary;
};

std::optional<DriveArgs> parse_drive(std::span<char *> args) {
  DriveArgs out;
  for (std::size_t i = 0; i + 1 < args.size(); i += 2) {
    const std::string_view flag{args[i]};
    const std::string value{args[i + 1]};
    if (flag == "--scenario") {
      out.scenario = value;
    } else if (flag == "--run") {
      out.run = value;
    } else if (flag == "--work") {
      out.work = value;
    } else if (flag == "--dictionary") {
      out.dictionary = value;
    } else {
      return std::nullopt;
    }
  }
  if (out.scenario.empty() || out.run.empty() || out.work.empty() || out.dictionary.empty()) {
    return std::nullopt;
  }
  return out;
}

/// The next line from serve, echoed so a failed run shows the transcript.
std::optional<std::string> next_line(std::vector<std::string> &transcript) {
  std::string line;
  if (!std::getline(std::cin, line)) {
    return std::nullopt;
  }
  if (!line.empty() && line.back() == '\r') {
    line.pop_back(); // a CRLF console
  }
  std::println("serve| {}", line);
  transcript.push_back(line);
  return line;
}

bool printed(const std::vector<std::string> &transcript, std::string_view text) {
  for (const auto &line : transcript) {
    if (line == text) {
      return true;
    }
  }
  return false;
}

/// Waits for serve's "Listening" line; the port it names.
std::optional<std::uint16_t> wait_listening(std::vector<std::string> &transcript, Checks &checks) {
  std::optional<std::uint16_t> port;
  while (const auto line = next_line(transcript)) {
    if (line->starts_with("Listening: 127.0.0.1:")) {
      port = static_cast<std::uint16_t>(std::stoi(line->substr(std::string_view{"Listening: 127.0.0.1:"}.size())));
      break;
    }
  }
  checks.expect(port.has_value(), "serve printed 'Listening: 127.0.0.1:<port>'");
  return port;
}

json read_summary(const std::filesystem::path &run, Checks &checks) {
  try {
    std::ifstream in(run / "summary.json");
    return json::parse(in);
  } catch (const std::exception &e) {
    checks.expect(false, std::format("summary.json readable: {}", e.what()));
    return nullptr;
  }
}

/// session-only: log on, say nothing, and let the broker end the session.
int drive_session_only(const DriveArgs &args) {
  Checks checks;
  std::vector<std::string> transcript;
  std::size_t app_received = 0;
  if (const auto port = wait_listening(transcript, checks)) {
    std::filesystem::create_directories(args.work);
    SyntheticInitiator initiator(faulthex::test::InitiatorOptions{
        .store = args.work / "store", .log = args.work / "log", .dictionary = args.dictionary, .port = *port});
    initiator.start();
    checks.expect(initiator.wait_logon(kWait), "the initiator logged on");
    // serve exits once the hold is over and the Logout answered.
    while (next_line(transcript)) {
    }
    app_received = initiator.received().size();
    initiator.stop();
  }
  while (next_line(transcript)) {
  }
  checks.equal(app_received, std::size_t{0}, "application messages received");
  for (const char *line : {"Mode: serve", "Profile: session-only", "Hold completed", "Termination: hold_completed",
                           "Simulator result: PASS", "External business verdict: NOT EVALUATED"}) {
    checks.expect(printed(transcript, line), std::format("printed '{}'", line));
  }
  const auto summary = read_summary(args.run, checks);
  if (summary.is_object()) {
    checks.equal(summary.at("status").get<std::string>(), std::string{"pass"}, "summary status");
    checks.equal(summary.at("profile").get<std::string>(), std::string{"session-only"}, "profile");
    checks.expect(summary.at("hold").at("completed").get<bool>(), "hold completed");
    checks.equal(summary.at("termination").at("reason").get<std::string>(), std::string{"hold_completed"},
                 "termination");
    checks.equal(summary.at("termination").at("session_ended_by").get<std::string>(),
                 std::string{"broker_logout_answered"}, "session ended by");
    checks.equal(summary.at("session").at("counters").at("app_messages_in").get<std::size_t>(), std::size_t{0},
                 "application messages in");
    checks.equal(summary.at("external_business").at("status").get<std::string>(), std::string{"not_evaluated"},
                 "external_business");
    checks.expect(summary.at("mandatory_reports").empty(), "no mandatory reports");
  }
  return checks.report();
}

/// refused: an order above max_qty; the initiator reads the reject itself.
int drive_refused(const DriveArgs &args) {
  Checks checks;
  std::vector<std::string> transcript;
  std::vector<FIX::Message> received;
  if (const auto port = wait_listening(transcript, checks)) {
    std::filesystem::create_directories(args.work);
    SyntheticInitiator initiator(faulthex::test::InitiatorOptions{
        .store = args.work / "store", .log = args.work / "log", .dictionary = args.dictionary, .port = *port});
    initiator.start();
    checks.expect(initiator.wait_logon(kWait), "the initiator logged on");
    auto order = faulthex::test::synthetic_order("SYN-ORD-0999", "SYNX", "1001");
    faulthex::test::add_parties(order);
    checks.expect(initiator.send(order), "the order was sent");
    checks.expect(initiator.wait_app(1, kWait), "an answer arrived");
    while (next_line(transcript)) { // serve logs out after the reject and exits
    }
    received = initiator.received();
    initiator.stop();
  }
  while (next_line(transcript)) {
  }
  checks.equal(received.size(), std::size_t{1}, "messages received");
  std::string wire_exec_id;
  if (received.size() == 1) {
    const auto reject = faulthex::test::read_reject(received[0]);
    checks.expect(reject.has_value(), reject ? "read as a reject" : reject.error());
    if (reject) {
      checks.equal(reject->cl_ord_id, std::string{"SYN-ORD-0999"}, "reject 11");
      checks.equal(reject->order_id, std::string{"NONE"}, "reject 37");
      checks.equal(reject->ord_rej_reason, std::int64_t{3}, "reject 103");
      checks.equal(reject->text, std::string{"quantity_above_max"}, "reject 58");
      wire_exec_id = reject->exec_id;
    }
    // M1.1 (B01): FIX 4.4 requires OrderQty on the report; 38 is echoed as
    // received. Nothing else of the order is.
    checks.equal(tag_text(received[0], 38), std::string{"1001"}, "reject 38 as received");
    for (const int tag : {1, 453}) {
      checks.equal(tag_text(received[0], tag), std::string{"<absent>"}, std::format("tag {} not echoed", tag));
    }
  }
  for (const char *line : {"Mode: serve", "Order refused: quantity_above_max (OrderQty 1001 is above max_qty 1000)",
                           "Rejection issued: ExecutionReport Rejected (OrdRejReason=3)",
                           "Termination: profile_violation", "Simulator result: FAIL",
                           "External business verdict: NOT EVALUATED"}) {
    checks.expect(printed(transcript, line), std::format("printed '{}'", line));
  }
  const auto summary = read_summary(args.run, checks);
  if (summary.is_object()) {
    checks.equal(summary.at("status").get<std::string>(), std::string{"fail"}, "summary status");
    checks.equal(summary.at("refusal").at("form").get<std::string>(), std::string{"execution_report_rejected"},
                 "refusal form");
    checks.equal(summary.at("refusal").at("exec_id").get<std::string>(), wire_exec_id, "refusal ExecID = wire");
    checks.equal(summary.at("refusal").at("hand_off").get<std::string>(), std::string{"handed_to_session"},
                 "refusal hand_off");
    checks.expect(!summary.at("broker_ledger").at("order_accepted").get<bool>(), "nothing accepted");
    checks.equal(summary.at("broker_ledger").at("applied_execution_count").get<std::size_t>(), std::size_t{0},
                 "no execution");
    checks.equal(summary.at("external_business").at("status").get<std::string>(), std::string{"not_evaluated"},
                 "external_business");
  }
  return checks.report();
}

/// sequence-mismatch: an initiator whose store carries MsgSeqNum 5 from
/// earlier runs logs on. serve refuses the Logon before answering it, and
/// ends the run as an ERROR; nothing is executed.
int drive_sequence_mismatch(const DriveArgs &args) {
  Checks checks;
  std::vector<std::string> transcript;
  std::size_t logons = 0;
  if (const auto port = wait_listening(transcript, checks)) {
    std::filesystem::create_directories(args.work);
    SyntheticInitiator initiator(faulthex::test::InitiatorOptions{
        .store = args.work / "store", .log = args.work / "log", .dictionary = args.dictionary, .port = *port});
    initiator.start(5);
    while (next_line(transcript)) { // serve refuses the Logon and exits
    }
    logons = initiator.logons();
    initiator.stop();
  }
  while (next_line(transcript)) {
  }
  checks.equal(logons, std::size_t{0}, "initiator logons");
  for (const char *line : {"Mode: serve", "Termination: logon_rejected", "Simulator result: ERROR",
                           "External business verdict: NOT EVALUATED"}) {
    checks.expect(printed(transcript, line), std::format("printed '{}'", line));
  }
  const bool reason_printed = std::ranges::any_of(transcript, [](const std::string &line) {
    return line.starts_with("Logon rejected: MsgSeqNum 5 does not match the expected 1");
  });
  checks.expect(reason_printed, "printed the refusal and its reason");
  const auto summary = read_summary(args.run, checks);
  if (summary.is_object()) {
    const auto &seq = summary.at("session").at("sequence");
    checks.equal(summary.at("status").get<std::string>(), std::string{"error"}, "summary status");
    checks.equal(summary.at("termination").at("reason").get<std::string>(), std::string{"logon_rejected"},
                 "termination");
    checks.equal(seq.at("decision").get<std::string>(), std::string{"rejected"}, "sequence decision");
    checks.equal(seq.at("reason").get<std::string>(), std::string{"msg_seq_num_mismatch"}, "sequence reason");
    checks.equal(seq.at("logon").at("msg_seq_num").get<std::uint64_t>(), std::uint64_t{5}, "observed MsgSeqNum");
    checks.equal(seq.at("observed").at("resend_requests_out").get<std::size_t>(), std::size_t{0},
                 "no ResendRequest");
    checks.equal(summary.at("session").at("counters").at("logons").get<std::size_t>(), std::size_t{0},
                 "broker logons");
    checks.expect(!summary.at("broker_ledger").at("order_accepted").get<bool>(), "nothing accepted");
    checks.equal(summary.at("external_business").at("status").get<std::string>(), std::string{"not_evaluated"},
                 "external_business");
  }
  return checks.report();
}

/// session-only-mismatch: the session-only profile, and an initiator that
/// logs on with MsgSeqNum 5. The Logon is refused; the hold never starts.
int drive_session_only_mismatch(const DriveArgs &args) {
  Checks checks;
  std::vector<std::string> transcript;
  std::size_t logons = 0;
  if (const auto port = wait_listening(transcript, checks)) {
    std::filesystem::create_directories(args.work);
    SyntheticInitiator initiator(faulthex::test::InitiatorOptions{
        .store = args.work / "store", .log = args.work / "log", .dictionary = args.dictionary, .port = *port});
    initiator.start(5);
    while (next_line(transcript)) { // serve refuses the Logon and exits
    }
    logons = initiator.logons();
    initiator.stop();
  }
  while (next_line(transcript)) {
  }
  checks.equal(logons, std::size_t{0}, "initiator logons");
  for (const char *line : {"Mode: serve", "Profile: session-only", "Termination: logon_rejected",
                           "Simulator result: ERROR", "External business verdict: NOT EVALUATED"}) {
    checks.expect(printed(transcript, line), std::format("printed '{}'", line));
  }
  checks.expect(!printed(transcript, "Hold completed"), "the hold did not complete");
  const auto summary = read_summary(args.run, checks);
  if (summary.is_object()) {
    const auto &seq = summary.at("session").at("sequence");
    checks.equal(summary.at("status").get<std::string>(), std::string{"error"}, "summary status");
    checks.equal(summary.at("termination").at("reason").get<std::string>(), std::string{"logon_rejected"},
                 "termination");
    checks.equal(seq.at("decision").get<std::string>(), std::string{"rejected"}, "sequence decision");
    checks.equal(seq.at("reason").get<std::string>(), std::string{"msg_seq_num_mismatch"}, "sequence reason");
    checks.equal(seq.at("observed").at("resend_requests_out").get<std::size_t>(), std::size_t{0},
                 "no ResendRequest");
    checks.expect(!summary.at("hold").at("completed").get<bool>(), "hold not completed");
    checks.equal(summary.at("external_business").at("status").get<std::string>(), std::string{"not_evaluated"},
                 "external_business");
  }
  return checks.report();
}

/// resend-first: the run's first order carries PossResend=Y. QuickFIX's
/// send() strips PossDupFlag but keeps PossResend, so this is the flag a
/// QuickFIX initiator can put on a fresh send. Nothing is executed or
/// refused; the broker ends the session; ERROR.
int drive_resend_first(const DriveArgs &args) {
  Checks checks;
  std::vector<std::string> transcript;
  std::vector<FIX::Message> received;
  std::size_t logouts = 0;
  if (const auto port = wait_listening(transcript, checks)) {
    std::filesystem::create_directories(args.work);
    SyntheticInitiator initiator(faulthex::test::InitiatorOptions{
        .store = args.work / "store", .log = args.work / "log", .dictionary = args.dictionary, .port = *port});
    initiator.start();
    checks.expect(initiator.wait_logon(kWait), "the initiator logged on");
    auto order = faulthex::test::synthetic_order("SYN-ORD-0888", "SYNX", "100");
    faulthex::test::add_parties(order);
    order.getHeader().setField(FIX::FIELD::PossResend, "Y");
    checks.expect(initiator.send(order), "the order was sent");
    while (next_line(transcript)) { // serve logs out and exits
    }
    received = initiator.received();
    logouts = initiator.logouts();
    initiator.stop();
  }
  while (next_line(transcript)) {
  }
  checks.equal(received.size(), std::size_t{0}, "application messages received");
  checks.expect(logouts >= 1, "the broker's Logout arrived");
  for (const char *line : {"Mode: serve", "Termination: unconfirmed_order_origin", "Simulator result: ERROR",
                           "External business verdict: NOT EVALUATED"}) {
    checks.expect(printed(transcript, line), std::format("printed '{}'", line));
  }
  const bool reason_printed = std::ranges::any_of(transcript, [](const std::string &line) {
    return line.starts_with("Order not executed: the run's first order carried PossResend=Y");
  });
  checks.expect(reason_printed, "printed why the order was not executed");
  const auto summary = read_summary(args.run, checks);
  if (summary.is_object()) {
    checks.equal(summary.at("status").get<std::string>(), std::string{"error"}, "summary status");
    checks.equal(summary.at("termination").at("reason").get<std::string>(), std::string{"unconfirmed_order_origin"},
                 "termination");
    checks.equal(summary.at("order").at("origin").get<std::string>(), std::string{"poss_resend"}, "order origin");
    checks.expect(summary.at("refusal").is_null(), "nothing refused");
    checks.expect(!summary.at("broker_ledger").at("order_accepted").get<bool>(), "nothing accepted");
    checks.equal(summary.at("broker_ledger").at("applied_execution_count").get<std::size_t>(), std::size_t{0},
                 "no execution");
    checks.equal(summary.at("session").at("sequence").at("decision").get<std::string>(), std::string{"accepted"},
                 "the Logon was accepted");
    checks.equal(summary.at("external_business").at("status").get<std::string>(), std::string{"not_evaluated"},
                 "external_business");
  }
  return checks.report();
}

/// scenario-partial-fill (M1.1): the example new-partial-filled.json. The
/// initiator reads the three reports itself and checks every quantity and
/// the six-decimal AvgPx; the broker logs out when the scenario is done.
int drive_scenario_partial_fill(const DriveArgs &args) {
  Checks checks;
  std::vector<std::string> transcript;
  std::vector<FIX::Message> received;
  if (const auto port = wait_listening(transcript, checks)) {
    std::filesystem::create_directories(args.work);
    SyntheticInitiator initiator(faulthex::test::InitiatorOptions{
        .store = args.work / "store", .log = args.work / "log", .dictionary = args.dictionary, .port = *port});
    initiator.start();
    checks.expect(initiator.wait_logon(kWait), "the initiator logged on");
    auto order = faulthex::test::synthetic_order("SYN-ORD-0301", "SYNX", "100");
    order.removeField(FIX::FIELD::TimeInForce);
    order.removeField(FIX::FIELD::ExecInst);
    checks.expect(initiator.send(order), "the order was sent");
    checks.expect(initiator.wait_app(3, kWait), "three reports arrived");
    while (next_line(transcript)) { // serve logs out when the scenario is done
    }
    received = initiator.received();
    initiator.stop();
  }
  while (next_line(transcript)) {
  }
  checks.equal(received.size(), std::size_t{3}, "reports received");
  if (received.size() == 3) {
    struct Want {
      const char *exec_type, *status, *last_qty, *last_px, *cum, *leaves, *avg;
    };
    const Want want[] = {{"0", "0", "<absent>", "<absent>", "0", "100", "0.000000"},
                         {"F", "1", "40", "100.00", "40", "60", "100.000000"},
                         {"F", "2", "60", "101.00", "100", "0", "100.600000"}};
    for (std::size_t i = 0; i < 3; ++i) {
      const auto &m = received[i];
      const auto &w = want[i];
      const auto at = [&](int tag) { return tag_text(m, tag); };
      checks.equal(at(35), std::string{"8"}, std::format("report {} 35", i));
      checks.equal(at(150), std::string{w.exec_type}, std::format("report {} 150", i));
      checks.equal(at(39), std::string{w.status}, std::format("report {} 39", i));
      checks.equal(at(32), std::string{w.last_qty}, std::format("report {} 32", i));
      checks.equal(at(31), std::string{w.last_px}, std::format("report {} 31", i));
      checks.equal(at(14), std::string{w.cum}, std::format("report {} 14", i));
      checks.equal(at(151), std::string{w.leaves}, std::format("report {} 151", i));
      checks.equal(at(6), std::string{w.avg}, std::format("report {} 6", i));
      checks.equal(at(11), std::string{"SYN-ORD-0301"}, std::format("report {} 11", i));
      checks.equal(at(38), std::string{"100"}, std::format("report {} 38", i));
    }
  }
  for (const char *line : {"Mode: serve", "Profile: scenario", "Simulator result: PASS",
                           "External business verdict: NOT EVALUATED"}) {
    checks.expect(printed(transcript, line), std::format("printed '{}'", line));
  }
  const auto summary = read_summary(args.run, checks);
  if (summary.is_object()) {
    checks.equal(summary.at("status").get<std::string>(), std::string{"pass"}, "summary status");
    checks.equal(summary.at("profile").get<std::string>(), std::string{"scenario"}, "profile");
    checks.equal(summary.at("scenario").at("outcome").get<std::string>(), std::string{"completed"},
                 "broker scenario");
    checks.equal(summary.at("external_business").at("status").get<std::string>(), std::string{"not_evaluated"},
                 "external_business");
  }
  try {
    std::ifstream in(args.run / "broker_state.json");
    const auto state = json::parse(in);
    checks.equal(state.at("orders").size(), std::size_t{1}, "broker_state orders");
    checks.equal(state.at("orders").at(0).at("avg_px").get<std::string>(), std::string{"100.600000"},
                 "broker_state avg_px");
    checks.equal(state.at("orders").at(0).at("status").get<std::string>(), std::string{"Filled"},
                 "broker_state status");
  } catch (const std::exception &e) {
    checks.expect(false, std::format("broker_state.json readable: {}", e.what()));
  }
  return checks.report();
}

/// scenario-client-cancel (M1.2): the example partial-then-client-cancel.json.
/// The initiator reacts to the partial fill with an OrderCancelRequest, as a
/// user's application would, and checks the Canceled report and the
/// expectation the run recorded.
int drive_scenario_client_cancel(const DriveArgs &args) {
  Checks checks;
  std::vector<std::string> transcript;
  std::vector<FIX::Message> received;
  if (const auto port = wait_listening(transcript, checks)) {
    std::filesystem::create_directories(args.work);
    SyntheticInitiator initiator(faulthex::test::InitiatorOptions{
        .store = args.work / "store", .log = args.work / "log", .dictionary = args.dictionary, .port = *port});
    initiator.start();
    checks.expect(initiator.wait_logon(kWait), "the initiator logged on");
    auto order = faulthex::test::synthetic_order("SYN-ORD-0401", "SYNX", "100");
    order.removeField(FIX::FIELD::TimeInForce);
    order.removeField(FIX::FIELD::ExecInst);
    checks.expect(initiator.send(order), "the order was sent");
    checks.expect(initiator.wait_app(2, kWait), "New and the partial fill arrived");
    FIX::Message cancel;
    cancel.getHeader().setField(FIX::FIELD::MsgType, "F");
    cancel.setField(FIX::FIELD::OrigClOrdID, "SYN-ORD-0401");
    cancel.setField(FIX::FIELD::ClOrdID, "SYN-ORD-0402");
    cancel.setField(FIX::FIELD::Symbol, "SYNX");
    cancel.setField(FIX::FIELD::Side, "1");
    cancel.setField(FIX::FIELD::TransactTime, FIX::UtcTimeStampConvertor::convert(FIX::UtcTimeStamp::now(), 3));
    cancel.setField(FIX::FIELD::OrderQty, "100");
    checks.expect(initiator.send(cancel), "the cancel request was sent");
    checks.expect(initiator.wait_app(3, kWait), "the Canceled report arrived");
    while (next_line(transcript)) { // serve logs out when the scenario is done
    }
    received = initiator.received();
    initiator.stop();
  }
  while (next_line(transcript)) {
  }
  checks.equal(received.size(), std::size_t{3}, "reports received");
  if (received.size() == 3) {
    const auto at = [&](std::size_t i, int tag) { return tag_text(received[i], tag); };
    checks.equal(at(1, 150), std::string{"F"}, "report 1 150");
    checks.equal(at(1, 14), std::string{"40"}, "report 1 14");
    checks.equal(at(2, 35), std::string{"8"}, "report 2 35");
    checks.equal(at(2, 150), std::string{"4"}, "report 2 150");
    checks.equal(at(2, 39), std::string{"4"}, "report 2 39");
    checks.equal(at(2, 11), std::string{"SYN-ORD-0402"}, "report 2 11");
    checks.equal(at(2, 41), std::string{"SYN-ORD-0401"}, "report 2 41");
    checks.equal(at(2, 14), std::string{"40"}, "report 2 14");
    checks.equal(at(2, 151), std::string{"0"}, "report 2 151");
    checks.equal(at(2, 32), std::string{"<absent>"}, "report 2 32");
    checks.equal(at(2, 6), std::string{"100.000000"}, "report 2 6");
  }
  for (const char *line : {"Mode: serve", "Profile: scenario", "Simulator result: PASS", "Client expectations: PASS",
                           "Result: PASS", "External business verdict: NOT EVALUATED"}) {
    checks.expect(printed(transcript, line), std::format("printed '{}'", line));
  }
  const auto summary = read_summary(args.run, checks);
  if (summary.is_object()) {
    checks.equal(summary.at("status").get<std::string>(), std::string{"pass"}, "summary status");
    checks.equal(summary.at("client_expectations").at("status").get<std::string>(), std::string{"pass"},
                 "client_expectations status");
    checks.equal(summary.at("client_expectations").at("listed").at(0).at("result").get<std::string>(),
                 std::string{"met"}, "the expectation");
    checks.equal(summary.at("scenario").at("outcome").get<std::string>(), std::string{"completed"},
                 "broker scenario");
  }
  try {
    std::ifstream in(args.run / "broker_state.json");
    const auto state = json::parse(in);
    checks.equal(state.at("orders").at(0).at("status").get<std::string>(), std::string{"Canceled"},
                 "broker_state status");
    checks.equal(state.at("orders").at(0).at("cl_ord_id").get<std::string>(), std::string{"SYN-ORD-0402"},
                 "broker_state cl_ord_id");
  } catch (const std::exception &e) {
    checks.expect(false, std::format("broker_state.json readable: {}", e.what()));
  }
  return checks.report();
}

int drive(std::span<char *> raw) {
  const auto args = parse_drive(raw);
  if (!args) {
    std::println(stderr, "drive: --scenario --run --work --dictionary required");
    return 64;
  }
  if (args->scenario == "session-only") {
    return drive_session_only(*args);
  }
  if (args->scenario == "refused") {
    return drive_refused(*args);
  }
  if (args->scenario == "sequence-mismatch") {
    return drive_sequence_mismatch(*args);
  }
  if (args->scenario == "session-only-mismatch") {
    return drive_session_only_mismatch(*args);
  }
  if (args->scenario == "resend-first") {
    return drive_resend_first(*args);
  }
  if (args->scenario == "scenario-partial-fill") {
    return drive_scenario_partial_fill(*args);
  }
  if (args->scenario == "scenario-client-cancel") {
    return drive_scenario_client_cancel(*args);
  }
  const auto s = scenario(args->scenario);
  if (!s) {
    std::println(stderr, "drive: unknown scenario '{}'", args->scenario);
    return 64;
  }
  Checks checks;
  std::vector<std::string> transcript;

  // 1. Wait until serve says it is listening.
  std::optional<std::uint16_t> port;
  while (const auto line = next_line(transcript)) {
    if (line->starts_with("Listening: 127.0.0.1:")) {
      port = static_cast<std::uint16_t>(std::stoi(line->substr(std::string_view{"Listening: 127.0.0.1:"}.size())));
      break;
    }
  }
  checks.expect(port.has_value(), "serve printed 'Listening: 127.0.0.1:<port>'");

  std::vector<FIX::Message> received;
  std::optional<faulthex::model::ClientSnapshot> client;
  if (port) {
    std::filesystem::create_directories(args->work);
    SyntheticInitiator initiator(faulthex::test::InitiatorOptions{
        .store = args->work / "store",
        .log = args->work / "log",
        .dictionary = args->dictionary,
        .port = *port,
        .reset_on_logon = s->reset_on_logon});
    initiator.start(s->start_at);
    checks.expect(initiator.wait_logon(kWait), "the initiator logged on");

    auto order = faulthex::test::synthetic_order(s->cl_ord_id, s->symbol, std::to_string(s->qty));
    order.setField(FIX::FIELD::TimeInForce, s->time_in_force);
    if (s->limit) {
      order.setField(FIX::FIELD::OrdType, "2");
      order.setField(FIX::FIELD::Price, s->limit_price);
    }
    faulthex::test::add_parties(order);
    order.setField(faulthex::test::kSyntheticUserTag, "SYN-USER-VALUE");

    faulthex::model::NewOrder sent{.cl_ord_id = s->cl_ord_id,
                                   .symbol = s->symbol,
                                   .side = faulthex::model::Side::Buy,
                                   .order_qty = s->qty};
    IndependentClient ledger(sent);

    checks.expect(initiator.send(order), "the order was sent");
    checks.expect(initiator.wait_app(2, kWait), "two ExecutionReports arrived");
    received = initiator.received();
    for (const auto &message : received) {
      const auto applied = ledger.apply(message);
      checks.expect(applied.has_value(), applied ? "applied" : applied.error());
    }
    client = ledger.snapshot();
    checks.expect(initiator.logout(kWait), "the initiator logged out");
    initiator.stop();
  }

  // 2. Read serve's output to the end: it exits after the Logout.
  while (next_line(transcript)) {
  }

  // 3. The wire, read independently.
  checks.equal(received.size(), std::size_t{2}, "ExecutionReports received");
  if (received.size() == 2) {
    const auto &ack = received[0];
    const auto &fill = received[1];
    const auto qty = std::to_string(s->qty);
    checks.equal(tag_text(ack, 150), std::string{"0"}, "New 150");
    checks.equal(tag_text(ack, 39), std::string{"0"}, "New 39");
    checks.equal(tag_text(ack, 11), s->cl_ord_id, "New 11");
    checks.equal(tag_text(ack, 55), s->symbol, "New 55");
    checks.equal(tag_text(ack, 14), std::string{"0"}, "New 14");
    checks.equal(tag_text(ack, 151), qty, "New 151");
    checks.equal(tag_text(fill, 150), std::string{"F"}, "Filled 150");
    checks.equal(tag_text(fill, 39), std::string{"2"}, "Filled 39");
    checks.equal(tag_text(fill, 11), s->cl_ord_id, "Filled 11");
    checks.equal(tag_text(fill, 32), qty, "Filled 32");
    checks.equal(tag_text(fill, 31), std::string{"100.00"}, "Filled 31");
    checks.equal(tag_text(fill, 6), std::string{"100.00"}, "Filled 6");
    checks.equal(tag_text(fill, 14), qty, "Filled 14");
    checks.equal(tag_text(fill, 151), std::string{"0"}, "Filled 151");
    checks.equal(tag_text(fill, 37), tag_text(ack, 37), "one OrderID");
    checks.expect(tag_text(fill, 17) != tag_text(ack, 17), "two different ExecIDs");
    // Nothing of the order's own attributes is echoed back.
    for (const auto &report : received) {
      for (const int tag : {1, 453, faulthex::test::kSyntheticUserTag}) {
        checks.equal(tag_text(report, tag), std::string{"<absent>"}, std::format("tag {} not echoed", tag));
      }
    }
  }

  // 4. The terminal.
  checks.expect(printed(transcript, "Mode: serve"), "printed 'Mode: serve'");
  checks.expect(printed(transcript, "Termination: initiator_logout"), "printed 'Termination: initiator_logout'");
  checks.expect(printed(transcript, "Simulator result: PASS"), "printed 'Simulator result: PASS'");
  checks.expect(printed(transcript, "External business verdict: NOT EVALUATED"),
                "printed 'External business verdict: NOT EVALUATED'");

  // 5. The artifacts, against the client's own ledger.
  json summary;
  try {
    std::ifstream in(args->run / "summary.json");
    summary = json::parse(in);
  } catch (const std::exception &e) {
    checks.expect(false, std::format("summary.json readable: {}", e.what()));
  }
  if (summary.is_object() && client && received.size() == 2) {
    const auto &broker = summary.at("broker_ledger");
    checks.equal(summary.at("status").get<std::string>(), std::string{"pass"}, "summary status");
    checks.equal(summary.at("external_business").at("status").get<std::string>(), std::string{"not_evaluated"},
                 "external_business");
    checks.equal(summary.at("termination").at("reason").get<std::string>(), std::string{"initiator_logout"},
                 "termination");
    checks.equal(broker.at("order_status").get<std::string>(), std::string{"Filled"}, "broker status");
    checks.equal(std::string{faulthex::model::to_string(client->order_status)}, std::string{"Filled"},
                 "client status");
    checks.equal(broker.at("cl_ord_id").get<std::string>(), client->cl_ord_id, "ClOrdID broker=client");
    checks.equal(broker.at("order_id").get<std::string>(), client->order_id, "OrderID broker=client");
    checks.equal(broker.at("order_id").get<std::string>(), tag_text(received[0], 37), "OrderID broker=wire");
    checks.equal(broker.at("executed_qty").get<std::int64_t>(), client->executed_qty, "executed broker=client");
    checks.equal(broker.at("leaves_qty").get<std::int64_t>(), client->leaves_qty, "leaves broker=client");
    checks.equal(broker.at("executed_cost").get<std::int64_t>(), client->executed_cost, "cost broker=client");
    checks.equal(broker.at("applied_execution_count").get<std::size_t>(), client->applied_execution_count,
                 "executions broker=client");
    checks.equal(client->executed_qty, s->qty, "client executed");
    checks.equal(client->leaves_qty, faulthex::model::Quantity{0}, "client leaves");
    checks.equal(broker.at("avg_px").get<std::string>(), std::string{"100.00"}, "broker AvgPx");
    const auto &mandatory = summary.at("mandatory_reports");
    checks.equal(mandatory.at(0).at("exec_id").get<std::string>(), tag_text(received[0], 17), "New ExecID");
    checks.equal(mandatory.at(1).at("exec_id").get<std::string>(), tag_text(received[1], 17), "Filled ExecID");
    for (const auto &report : mandatory) {
      checks.equal(report.at("hand_off").get<std::string>(), std::string{"handed_to_session"}, "hand_off");
    }
    checks.expect(!summary.contains("client_ledger"), "summary has no client ledger");
    const auto &seq = summary.at("session").at("sequence");
    checks.equal(seq.at("decision").get<std::string>(), std::string{"accepted"}, "sequence decision");
    checks.equal(seq.at("reason").get<std::string>(),
                 std::string{s->reset_on_logon ? "reset_with_seq_num_1" : "matches_expected"}, "sequence reason");
    checks.equal(seq.at("logon").at("reset_seq_num_flag").get<bool>(), s->reset_on_logon, "Logon 141");
    checks.equal(seq.at("logon").at("msg_seq_num").get<std::uint64_t>(), std::uint64_t{1}, "Logon 34");
    checks.equal(summary.at("order").at("origin").get<std::string>(), std::string{"confirmed"}, "order origin");
  }
  return checks.report();
}

} // namespace

int main(int argc, char **argv) {
  const std::span<char *> args(argv, static_cast<std::size_t>(argc));
  if (args.size() >= 2 && std::string_view{args[1]} == "config") {
    return write_config(args.subspan(2));
  }
  if (args.size() >= 2 && std::string_view{args[1]} == "drive") {
    const int rc = drive(args.subspan(2));
    std::fflush(stdout);
    return rc;
  }
  std::println(stderr, "usage: faulthex_serve_driver config FILE | drive --scenario NAME --run DIR "
                       "--work DIR --dictionary FILE");
  return 64;
}
