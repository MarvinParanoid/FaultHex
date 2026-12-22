// M0.8 -- the experiment's judgements, exercised without an experiment.
//
// `evaluate_recovery` asserts a chain of causes: the fault took a frame, that
// connection died of it, the client came back on another one, asked for the
// gap there, was answered, and the answer reached it. Every one of those
// links can be broken on its own, and a run that breaks one still looks
// almost exactly like a healthy one -- which is why it is tested here, on
// sequences written down by hand, rather than only through a scenario that
// can produce the healthy case and nothing else.
//
// Each test below starts from a sequence taken from a real recovery run and
// changes one thing. The unchanged sequence is the positive control, and it
// is asserted in every case, so a mutation that quietly breaks the builder
// fails loudly instead of making every negative control pass for free.


#include "experiment/checks.hpp"

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

using faulthex::experiment::compare_ledgers;
using faulthex::experiment::evaluate_only_expected_disruption;
using faulthex::experiment::evaluate_recovery;
using faulthex::experiment::evaluate_transport_intact;
using faulthex::experiment::Evidence;
using faulthex::model::BrokerSnapshot;
using faulthex::model::ClientSnapshot;
using faulthex::model::OrdStatus;

namespace {

constexpr const char *kExecId = "TRADE-001";
constexpr std::uint64_t kCumQty = 40;

/// Writes the event stream a recovery run actually produces, so that a
/// negative control differs from a real run in exactly one way.
class Journal {
public:
  Evidence::Record &add(std::string type, nlohmann::json context) {
    records_.push_back(
        Evidence::Record{.id = next_++, .type = std::move(type), .context = std::move(context)});
    return records_.back();
  }

  void open(std::uint64_t connection) { add("connection_open", {{"connection", connection}}); }

  void close(std::uint64_t connection, std::string reason) {
    add("connection_close", {{"connection", connection}, {"reason", std::move(reason)}});
  }

  /// An application frame, observed and then forwarded -- the healthy pair.
  void frame(std::uint64_t connection, std::string direction, nlohmann::json frame) {
    const nlohmann::json context{
        {"connection", connection}, {"direction", direction}, {"frame", frame}};
    add("frame_observed", context);
    add("frame_forwarded", context);
  }

  [[nodiscard]] const std::vector<Evidence::Record> &records() const { return records_; }
  [[nodiscard]] std::vector<Evidence::Record> &records() { return records_; }

private:
  std::vector<Evidence::Record> records_;
  std::uint64_t next_{1};
};

nlohmann::json report(std::uint64_t seq, bool poss_dup) {
  return {{"msg_type", "8"},
          {"exec_id", kExecId},
          {"exec_type", "F"},
          {"cum_qty", kCumQty},
          {"seq_num", seq},
          {"poss_dup", poss_dup},
          {"orig_sending_time", poss_dup ? "20261221-15:43:37.014" : ""}};
}

nlohmann::json resend_request(std::uint64_t begin, std::uint64_t end) {
  return {{"msg_type", "2"}, {"seq_num", 2}, {"poss_dup", false},
          {"begin_seq_no", begin}, {"end_seq_no", end}};
}

/// The same run, with the reconnection taking two attempts: the initiator
/// opens a connection, drops it before sending anything, and the session
/// comes up on the next one. Measured in one run out of twenty-five.
Journal recovery_with_a_stillborn_attempt() {
  Journal j;
  j.open(1);
  j.frame(1, "c2b", {{"msg_type", "A"}, {"seq_num", 1}, {"poss_dup", false}});
  j.add("frame_observed",
        {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
  j.add("fault_injected",
        {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
  j.close(1, "fault_injected");
  j.open(2);
  j.close(2, "peer_eof"); // opened and dropped, no frames between
  j.open(3);
  j.frame(3, "c2b", {{"msg_type", "A"}, {"seq_num", 3}, {"poss_dup", false}});
  j.frame(3, "c2b", resend_request(3, 0));
  j.frame(3, "b2c", report(3, true));
  return j;
}

/// The sequence a passing recovery run produces, in the order it produces it.
Journal healthy_recovery() {
  Journal j;
  j.open(1);
  j.frame(1, "c2b", {{"msg_type", "A"}, {"seq_num", 1}, {"poss_dup", false}});
  j.frame(1, "b2c", {{"msg_type", "A"}, {"seq_num", 1}, {"poss_dup", false}});
  j.frame(1, "c2b", {{"msg_type", "D"}, {"seq_num", 2}, {"poss_dup", false}});
  j.frame(1, "b2c", {{"msg_type", "8"}, {"exec_id", "ACK-001"}, {"exec_type", "0"},
                     {"seq_num", 2}, {"poss_dup", false}});
  // The fill is observed and then suppressed: no forwarded twin.
  j.add("frame_observed",
        {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
  j.add("fault_injected",
        {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
  j.close(1, "fault_injected");
  j.open(2);
  j.frame(2, "c2b", {{"msg_type", "A"}, {"seq_num", 1}, {"poss_dup", false}});
  j.frame(2, "b2c", {{"msg_type", "A"}, {"seq_num", 1}, {"poss_dup", false}});
  j.frame(2, "c2b", resend_request(3, 0));
  j.frame(2, "b2c", report(3, true));
  return j;
}

/// Ledgers that agree about everything, after one partial fill of 40 on 100.
BrokerSnapshot broker_after_fill() {
  return BrokerSnapshot{
      .order_accepted = true,
      .cl_ord_id = "CLIENT-ORDER-001",
      .order_id = "BROKER-001",
      .symbol = "TEST",
      .original_qty = 100,
      .executed_qty = 40,
      .leaves_qty = 60,
      .applied_execution_count = 1,
      .unique_exec_ids = {kExecId},
      .order_status = OrdStatus::PartiallyFilled,
      .last_reported_cum_qty = 40};
}

ClientSnapshot client_after_fill() {
  return ClientSnapshot{
      .order_sent = true,
      .cl_ord_id = "CLIENT-ORDER-001",
      .order_id = "BROKER-001",
      .symbol = "TEST",
      .original_qty = 100,
      .executed_qty = 40,
      .leaves_qty = 60,
      .applied_execution_count = 1,
      .received_trade_report_count = 1,
      .unique_exec_ids = {kExecId},
      .order_status = OrdStatus::PartiallyFilled,
      .last_reported_cum_qty = 40};
}

} // namespace

// ---------------------------------------------------------------------------
// FH-R05 -- comparing the ledgers
// ---------------------------------------------------------------------------

TEST_CASE("ledgers that agree about everything agree on every count", "[checks][fh-r05]") {
  const auto found = compare_ledgers(broker_after_fill(), client_after_fill());
  CHECK(found.quantities.held);
  CHECK(found.order_identity.held);
  CHECK(found.order_status.held);
  CHECK(found.execution_ids.held);
  CHECK(found.client_claim.held);
  CHECK(found.client_accounting.held);
}

TEST_CASE("a divergence the quantities hide is still found", "[checks][fh-r05]") {
  const auto broker = broker_after_fill();

  SECTION("the client rolled its status back") {
    auto client = client_after_fill();
    client.order_status = OrdStatus::New;
    const auto found = compare_ledgers(broker, client);
    CHECK(found.quantities.held); // the numbers are untouched, which is the point
    CHECK_FALSE(found.order_status.held);
    CHECK(found.order_identity.held);
    CHECK(found.execution_ids.held);
  }

  SECTION("the client lost the broker's order id") {
    auto client = client_after_fill();
    client.order_id.clear();
    const auto found = compare_ledgers(broker, client);
    CHECK(found.quantities.held);
    CHECK_FALSE(found.order_identity.held);
  }

  SECTION("the client applied an execution the broker never recorded") {
    auto client = client_after_fill();
    client.unique_exec_ids = {"TRADE-999"};
    const auto found = compare_ledgers(broker, client);
    CHECK(found.quantities.held);
    CHECK_FALSE(found.execution_ids.held);
    CHECK(found.client_accounting.held); // one applied, one identity: still consistent
  }

  SECTION("the client's own total disagrees with what was claimed to it") {
    auto client = client_after_fill();
    client.last_reported_cum_qty = 25;
    const auto found = compare_ledgers(broker, client);
    CHECK(found.quantities.held);
    CHECK_FALSE(found.client_claim.held);
  }

  SECTION("the client counted one execution identity twice") {
    auto client = client_after_fill();
    client.applied_execution_count = 2;
    const auto found = compare_ledgers(broker, client);
    CHECK_FALSE(found.client_accounting.held);
    CHECK(found.execution_ids.held); // the identities still match, one each side
  }

  SECTION("execution ids compare as sets, not as orderings") {
    auto broker_two = broker;
    broker_two.unique_exec_ids = {"B", "A"};
    auto client = client_after_fill();
    client.unique_exec_ids = {"A", "B"};
    client.applied_execution_count = 2;
    CHECK(compare_ledgers(broker_two, client).execution_ids.held);
  }
}

TEST_CASE("quantities that differ are still reported as quantities", "[checks][fh-r05]") {
  auto client = client_after_fill();
  client.executed_qty = 80;
  client.leaves_qty = 20;
  client.applied_execution_count = 2;
  const auto found = compare_ledgers(broker_after_fill(), client);
  CHECK_FALSE(found.quantities.held);
  CHECK_FALSE(found.client_claim.held);
  CHECK_FALSE(found.client_accounting.held);
  CHECK(found.order_identity.held);
}

// ---------------------------------------------------------------------------
// FH-R06 -- the recovery chain
// ---------------------------------------------------------------------------

TEST_CASE("a real recovery sequence satisfies every link", "[checks][fh-r06]") {
  const auto found = evaluate_recovery(healthy_recovery().records(), kExecId, kCumQty);
  CHECK(found.suppressed_the_original.held);
  CHECK(found.nothing_was_written.held);
  CHECK(found.session_reconnected.held);
  CHECK(found.resend_requested.held);
  CHECK(found.native_replay_is_well_formed.held);
  CHECK(found.replay_was_delivered.held);
  CHECK(found.lost_seq == 3);
  CHECK(found.lost_connection == 1);
}

TEST_CASE("a chain with no suppression at its root establishes nothing", "[checks][fh-r06]") {
  Journal j;
  j.open(1);
  j.close(1, "fault_injected");
  j.open(2);
  j.frame(2, "c2b", resend_request(3, 0));
  j.frame(2, "b2c", report(3, true));
  const auto found = evaluate_recovery(j.records(), kExecId, kCumQty);
  CHECK_FALSE(found.suppressed_the_original.held);
  // Not "the rest passed because there was nothing to contradict them".
  CHECK_FALSE(found.session_reconnected.held);
  CHECK_FALSE(found.resend_requested.held);
  CHECK_FALSE(found.native_replay_is_well_formed.held);
  CHECK_FALSE(found.replay_was_delivered.held);
}

TEST_CASE("the suppressed frame must not also have been written", "[checks][fh-r06]") {
  auto j = healthy_recovery();
  j.add("frame_forwarded",
        {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
  const auto found = evaluate_recovery(j.records(), kExecId, kCumQty);
  CHECK(found.suppressed_the_original.held);
  CHECK_FALSE(found.nothing_was_written.held);
}

TEST_CASE("a reconnection unrelated to the fault does not count", "[checks][fh-r06]") {
  SECTION("the connection died of something else") {
    Journal j;
    j.open(1);
    j.add("frame_observed",
          {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
    j.add("fault_injected",
          {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
    j.close(1, "io_error");
    j.open(2);
    j.frame(2, "c2b", resend_request(3, 0));
    j.frame(2, "b2c", report(3, true));
    const auto found = evaluate_recovery(j.records(), kExecId, kCumQty);
    CHECK(found.suppressed_the_original.held);
    CHECK_FALSE(found.session_reconnected.held);
    CHECK_FALSE(found.resend_requested.held);
  }

  SECTION("the connection was already down before the fault fired") {
    Journal j;
    j.open(1);
    j.close(1, "fault_injected");
    j.add("frame_observed",
          {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
    j.add("fault_injected",
          {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
    j.open(2);
    const auto found = evaluate_recovery(j.records(), kExecId, kCumQty);
    CHECK_FALSE(found.session_reconnected.held);
  }

  SECTION("nothing reopened after the close") {
    Journal j;
    j.open(2); // opened early, so an id-blind check would find two opens
    j.open(1);
    j.add("frame_observed",
          {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
    j.add("fault_injected",
          {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
    j.close(1, "fault_injected");
    const auto found = evaluate_recovery(j.records(), kExecId, kCumQty);
    CHECK_FALSE(found.session_reconnected.held);
  }
}

TEST_CASE("only a ResendRequest that could be about this gap counts", "[checks][fh-r06]") {
  SECTION("one sent before the loss, on the connection that died") {
    Journal j;
    j.open(1);
    j.frame(1, "c2b", resend_request(3, 0)); // asks for the right range, too early
    j.add("frame_observed",
          {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
    j.add("fault_injected",
          {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
    j.close(1, "fault_injected");
    j.open(2);
    j.frame(2, "b2c", report(3, true));
    const auto found = evaluate_recovery(j.records(), kExecId, kCumQty);
    CHECK(found.session_reconnected.held);
    CHECK_FALSE(found.resend_requested.held);
    CHECK_FALSE(found.native_replay_is_well_formed.held);
  }

  SECTION("a range that stops short of the gap") {
    auto j = healthy_recovery();
    for (auto &record : j.records()) {
      if (record.context.contains("frame") && record.context["frame"].value("msg_type", "") == "2") {
        record.context["frame"]["end_seq_no"] = 2;
      }
    }
    CHECK_FALSE(evaluate_recovery(j.records(), kExecId, kCumQty).resend_requested.held);
  }

  SECTION("a request carrying neither tag is not an open-ended one") {
    auto j = healthy_recovery();
    for (auto &record : j.records()) {
      if (record.context.contains("frame") && record.context["frame"].value("msg_type", "") == "2") {
        record.context["frame"].erase("begin_seq_no");
        record.context["frame"].erase("end_seq_no");
      }
    }
    CHECK_FALSE(evaluate_recovery(j.records(), kExecId, kCumQty).resend_requested.held);
  }

  SECTION("an irrelevant request before the covering one does not hide it") {
    Journal j;
    j.open(1);
    j.add("frame_observed",
          {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
    j.add("fault_injected",
          {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
    j.close(1, "fault_injected");
    j.open(2);
    j.frame(2, "c2b", resend_request(1, 1)); // covers nothing of the gap
    j.frame(2, "c2b", resend_request(3, 0)); // this one does
    j.frame(2, "b2c", report(3, true));
    const auto found = evaluate_recovery(j.records(), kExecId, kCumQty);
    CHECK(found.resend_requested.held);
    CHECK(found.native_replay_is_well_formed.held);
  }
}

TEST_CASE("the replay must be an answer to the request, not merely present",
          "[checks][fh-r06]") {
  SECTION("it arrived before the request was sent") {
    Journal j;
    j.open(1);
    j.add("frame_observed",
          {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
    j.add("fault_injected",
          {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
    j.close(1, "fault_injected");
    j.open(2);
    j.frame(2, "b2c", report(3, true));      // the answer
    j.frame(2, "c2b", resend_request(3, 0)); // and only then the question
    const auto found = evaluate_recovery(j.records(), kExecId, kCumQty);
    CHECK(found.resend_requested.held);
    CHECK_FALSE(found.native_replay_is_well_formed.held);
    CHECK_FALSE(found.replay_was_delivered.held);
  }

  SECTION("it carried no PossDupFlag, so it is a new message, not a replay") {
    auto j = healthy_recovery();
    for (auto &record : j.records()) {
      if (record.context.contains("frame") && record.context["frame"].value("seq_num", 0U) == 3U
          && record.context["connection"] == 2) {
        record.context["frame"]["poss_dup"] = false;
      }
    }
    CHECK_FALSE(evaluate_recovery(j.records(), kExecId, kCumQty).native_replay_is_well_formed.held);
  }

  SECTION("it carried no OrigSendingTime") {
    auto j = healthy_recovery();
    for (auto &record : j.records()) {
      if (record.context.contains("frame") && record.context["frame"].value("poss_dup", false)) {
        record.context["frame"]["orig_sending_time"] = "";
      }
    }
    CHECK_FALSE(evaluate_recovery(j.records(), kExecId, kCumQty).native_replay_is_well_formed.held);
  }

  SECTION("it carried a different sequence number") {
    auto j = healthy_recovery();
    for (auto &record : j.records()) {
      if (record.context.contains("frame") && record.context["frame"].value("poss_dup", false)) {
        record.context["frame"]["seq_num"] = 9;
      }
    }
    CHECK_FALSE(evaluate_recovery(j.records(), kExecId, kCumQty).native_replay_is_well_formed.held);
  }

  SECTION("it was decoded by the relay but never written to the client") {
    Journal j;
    j.open(1);
    j.add("frame_observed",
          {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
    j.add("fault_injected",
          {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
    j.close(1, "fault_injected");
    j.open(2);
    j.frame(2, "c2b", resend_request(3, 0));
    j.add("frame_observed", {{"connection", 2}, {"direction", "b2c"}, {"frame", report(3, true)}});
    const auto found = evaluate_recovery(j.records(), kExecId, kCumQty);
    CHECK(found.native_replay_is_well_formed.held);
    CHECK_FALSE(found.replay_was_delivered.held); // observed is not forwarded
  }
}

// ---------------------------------------------------------------------------
// FH-R07 -- nothing else went wrong
// ---------------------------------------------------------------------------

TEST_CASE("a recovery run with one injected fault and nothing else is clean",
          "[checks][fh-r07]") {
  CHECK(evaluate_only_expected_disruption(healthy_recovery().records()).held);
}

TEST_CASE("a disruption the experiment did not ask for is not overlooked",
          "[checks][fh-r07]") {
  SECTION("the relay reported an error") {
    auto j = healthy_recovery();
    j.add("proxy_error", {{"connection", 2}, {"detail", "something"}});
    CHECK_FALSE(evaluate_only_expected_disruption(j.records()).held);
  }

  SECTION("a frame was abandoned on teardown") {
    auto j = healthy_recovery();
    j.add("frame_abandoned",
          {{"connection", 1}, {"direction", "b2c"}, {"frame", report(4, false)}});
    CHECK_FALSE(evaluate_only_expected_disruption(j.records()).held);
  }

  SECTION("a write failed part-way") {
    auto j = healthy_recovery();
    j.add("frame_write_failed",
          {{"connection", 1}, {"direction", "b2c"}, {"frame", report(4, false)}});
    CHECK_FALSE(evaluate_only_expected_disruption(j.records()).held);
  }

  SECTION("a second connection died of something unrelated") {
    auto j = healthy_recovery();
    j.close(2, "io_error");
    CHECK_FALSE(evaluate_only_expected_disruption(j.records()).held);
  }

  SECTION("a decoded frame simply went missing") {
    auto j = healthy_recovery();
    j.add("frame_observed",
          {{"connection", 2}, {"direction", "b2c"}, {"frame", report(4, false)}});
    CHECK_FALSE(evaluate_only_expected_disruption(j.records()).held);
  }

  SECTION("a second fault fired") {
    auto j = healthy_recovery();
    j.add("frame_observed",
          {{"connection", 2}, {"direction", "b2c"}, {"frame", report(4, false)}});
    j.add("fault_injected",
          {{"connection", 2}, {"direction", "b2c"}, {"frame", report(4, false)}});
    CHECK_FALSE(evaluate_only_expected_disruption(j.records()).held);
  }
}

TEST_CASE("a frame decoded before the end of the scenario and written after it is not lost",
          "[checks][fh-r07][m0.9]") {
  // Found on Windows by repeating the real recovery run: the client applies
  // the replayed report, the runner ends the scenario, and the GapFill the
  // broker sent right after the replay is decoded by then but not yet
  // written. Cut at the end of the scenario, it looked lost: an ERROR in
  // about four runs in a hundred.
  const nlohmann::json gap_fill{{"msg_type", "4"}, {"seq_num", 4}, {"poss_dup", true}};
  const nlohmann::json in_flight{{"connection", 2}, {"direction", "b2c"}, {"frame", gap_fill}};
  auto during = healthy_recovery();
  during.add("frame_observed", in_flight);

  Journal written_after;
  written_after.add("frame_forwarded", in_flight);
  CHECK(evaluate_only_expected_disruption(during.records(), written_after.records()).held);

  SECTION("with nothing after the end, it is still unaccounted for") {
    CHECK_FALSE(evaluate_only_expected_disruption(during.records()).held);
  }
  SECTION("abandoned after the end, it is not written downstream") {
    Journal abandoned_after;
    abandoned_after.add("frame_abandoned", in_flight);
    CHECK_FALSE(evaluate_only_expected_disruption(during.records(), abandoned_after.records()).held);
  }
  SECTION("another frame's ending does not account for it") {
    Journal other_after;
    other_after.add("frame_forwarded",
                    {{"connection", 2}, {"direction", "b2c"},
                     {"frame", {{"msg_type", "0"}, {"seq_num", 5}, {"poss_dup", false}}}});
    CHECK_FALSE(evaluate_only_expected_disruption(during.records(), other_after.records()).held);
  }
  SECTION("a frame already accounted for during the scenario cannot end again after it") {
    // Until M0.9's review this second ending was skipped, and the run passed.
    // A frame has one ending; a second one, whatever it says, means the
    // relay's account of that frame cannot be trusted -- an ERROR, not a
    // detail to step over (F-1).
    Journal twice_after;
    twice_after.add("frame_forwarded", in_flight);
    twice_after.add("frame_forwarded",
                    {{"connection", 2}, {"direction", "b2c"},
                     {"frame", {{"msg_type", "A"}, {"seq_num", 1}, {"poss_dup", false}}}});
    CHECK_FALSE(
        evaluate_only_expected_disruption(during.records(), twice_after.records()).held);
  }
}

TEST_CASE("an intact transport counts a frame written after the end of the scenario",
          "[checks][m0.9]") {
  const nlohmann::json heartbeat{{"msg_type", "0"}, {"seq_num", 4}, {"poss_dup", false}};
  const nlohmann::json in_flight{{"connection", 1}, {"direction", "b2c"}, {"frame", heartbeat}};
  Journal during;
  during.open(1);
  during.frame(1, "c2b", {{"msg_type", "D"}, {"seq_num", 2}, {"poss_dup", false}});
  during.add("frame_observed", in_flight);
  CHECK_FALSE(evaluate_transport_intact(during.records()).held);

  Journal written_after;
  written_after.add("frame_forwarded", in_flight);
  CHECK(evaluate_transport_intact(during.records(), written_after.records()).held);
}

TEST_CASE("an intact transport is one with no disruption at all", "[checks][fh-r07]") {
  Journal clean;
  clean.open(1);
  clean.frame(1, "c2b", {{"msg_type", "D"}, {"seq_num", 2}, {"poss_dup", false}});
  clean.frame(1, "b2c", report(3, false));
  CHECK(evaluate_transport_intact(clean.records()).held);

  // And the recovery sequence, which has a fault and a close in it, is not.
  CHECK_FALSE(evaluate_transport_intact(healthy_recovery().records()).held);
}

// ---------------------------------------------------------------------------
// M0.8 -- what the architecture actually guarantees
// ---------------------------------------------------------------------------

TEST_CASE("coming back on the second attempt is still coming back",
          "[checks][fh-r06][fh-r07]") {
  // Found by repeating the real scenario, not by reading the code: the first
  // version of this chain took the first connection opened after the loss and
  // demanded the rest of the recovery on it. A QuickFIX initiator does not
  // promise that. A perfectly good run was reported as one that could not be
  // read -- an ERROR, so never a wrong verdict, but a wrong answer all the
  // same, in about one run in twenty-five.
  const auto found = evaluate_recovery(
      recovery_with_a_stillborn_attempt().records(), kExecId, kCumQty);
  CHECK(found.suppressed_the_original.held);
  CHECK(found.session_reconnected.held);
  CHECK(found.resend_requested.held);
  CHECK(found.native_replay_is_well_formed.held);
  CHECK(found.replay_was_delivered.held);

  // And the abandoned attempt is not a disruption the experiment failed to
  // account for: it closed cleanly and carried nothing.
  CHECK(evaluate_only_expected_disruption(
            recovery_with_a_stillborn_attempt().records()).held);
}

TEST_CASE("a clean close is tolerated; a close that failed is not",
          "[checks][fh-r07]") {
  // The negative control for the tolerance above. `peer_eof` is allowed
  // because it is what an abandoned reconnection looks like; nothing else is.
  for (const char *reason : {"io_error", "framing_error", "resource_limit",
                             "callback_error", "upstream_connect_failed", "replaced"}) {
    CAPTURE(reason);
    auto j = recovery_with_a_stillborn_attempt();
    j.close(3, reason);
    CHECK_FALSE(evaluate_only_expected_disruption(j.records()).held);
  }

  // Two faults are two faults, however cleanly everything closed.
  auto twice = recovery_with_a_stillborn_attempt();
  twice.close(3, "fault_injected");
  CHECK_FALSE(evaluate_only_expected_disruption(twice.records()).held);
}

TEST_CASE("a gap asked about on a connection that never reopened does not count",
          "[checks][fh-r06]") {
  // The tolerance above loosens *which* connection carries the recovery. It
  // does not loosen that the request must come after that connection opened,
  // nor that the replay must come after the request on the same one.
  auto j = recovery_with_a_stillborn_attempt();
  // A request on the connection the fault killed, sent after the close: the
  // relay cannot have seen it there, but a check that only looked at ranges
  // would take it.
  j.frame(1, "c2b", resend_request(3, 0));
  const auto found = evaluate_recovery(j.records(), kExecId, kCumQty);
  CHECK(found.resend_requested.held); // the real one on connection 3 still qualifies

  Journal only_the_dead_one;
  only_the_dead_one.open(1);
  only_the_dead_one.add("frame_observed",
                        {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
  only_the_dead_one.add("fault_injected",
                        {{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}});
  only_the_dead_one.close(1, "fault_injected");
  only_the_dead_one.open(2);
  only_the_dead_one.frame(1, "c2b", resend_request(3, 0));
  CHECK_FALSE(evaluate_recovery(only_the_dead_one.records(), kExecId, kCumQty)
                  .resend_requested.held);
}

// ---------------------------------------------------------------------------
// M0.9 review -- one frame, one ending (F-1), and one frame per identity (F-2)
// ---------------------------------------------------------------------------

namespace {

/// Both transport checks, fed the same frame. The baseline sequence is a
/// healthy transport with one more frame decoded at the end of the scenario;
/// the recovery sequence is the real recovery run with the GapFill that
/// followed the replay. Each case below decides what happens to that frame.
struct LastFrame {
  nlohmann::json context;
  Journal during;
};

LastFrame baseline_with_last_frame() {
  const nlohmann::json heartbeat{{"msg_type", "0"}, {"seq_num", 4}, {"poss_dup", false},
                                 {"sending_time", "20261222-10:00:00.002"}};
  LastFrame s{.context = {{"connection", 1}, {"direction", "b2c"}, {"frame", heartbeat}},
              .during = {}};
  s.during.open(1);
  s.during.frame(1, "c2b", {{"msg_type", "D"}, {"seq_num", 2}, {"poss_dup", false}});
  s.during.frame(1, "b2c", report(3, false));
  s.during.add("frame_observed", s.context);
  return s;
}

LastFrame recovery_with_last_frame() {
  const nlohmann::json gap_fill{{"msg_type", "4"}, {"seq_num", 4}, {"poss_dup", true},
                                {"sending_time", "20261222-10:00:00.001"}};
  LastFrame s{.context = {{"connection", 2}, {"direction", "b2c"}, {"frame", gap_fill}},
              .during = healthy_recovery()};
  s.during.add("frame_observed", s.context);
  return s;
}

using Evaluate = faulthex::experiment::Finding (*)(const std::vector<Evidence::Record> &,
                                                   const std::vector<Evidence::Record> &);

struct Variant {
  const char *name;
  LastFrame (*make)();
  Evaluate evaluate;
};

const Variant kVariants[] = {
    {"transport.intact", baseline_with_last_frame, evaluate_transport_intact},
    {"transport.only_expected_disruption", recovery_with_last_frame,
     evaluate_only_expected_disruption},
};

} // namespace

TEST_CASE("each frame of the scenario has exactly one ending", "[checks][m0.9][f-1]") {
  for (const auto &v : kVariants) {
    CAPTURE(v.name);
    auto s = v.make();
    const Journal nothing_after;

    // 1. Written before the end of the scenario.
    {
      auto during = s.during;
      during.add("frame_forwarded", s.context);
      CHECK(v.evaluate(during.records(), nothing_after.records()).held);
    }
    // 2. Written after the end: the late completion bc5683d accepts.
    {
      Journal after;
      after.add("frame_forwarded", s.context);
      CHECK(v.evaluate(s.during.records(), after.records()).held);
    }
    // 3. No ending anywhere: an unfinished write.
    CHECK_FALSE(v.evaluate(s.during.records(), nothing_after.records()).held);
    // 4. The same ending twice.
    {
      Journal after;
      after.add("frame_forwarded", s.context);
      after.add("frame_forwarded", s.context);
      CHECK_FALSE(v.evaluate(s.during.records(), after.records()).held);
    }
    // 5 and 6. Two endings that disagree, in either order, and the order
    // changes nothing about the judgement -- not even its wording.
    for (const char *other : {"frame_abandoned", "frame_write_failed", "fault_injected"}) {
      CAPTURE(other);
      Journal written_first;
      written_first.add("frame_forwarded", s.context);
      written_first.add(other, s.context);
      Journal written_last;
      written_last.add(other, s.context);
      written_last.add("frame_forwarded", s.context);
      const auto first = v.evaluate(s.during.records(), written_first.records());
      const auto last = v.evaluate(s.during.records(), written_last.records());
      CHECK_FALSE(first.held);
      CHECK_FALSE(last.held);
      CHECK(first.observed == last.observed);
    }
    // 7. Written before the end and again after it.
    {
      auto during = s.during;
      during.add("frame_forwarded", s.context);
      Journal after;
      after.add("frame_forwarded", s.context);
      CHECK_FALSE(v.evaluate(during.records(), after.records()).held);
    }
    // 8. Frames of the runner's own teardown, decoded and ended after the
    // end, say nothing about the scenario and change nothing.
    {
      auto during = s.during;
      during.add("frame_forwarded", s.context);
      Journal after;
      const nlohmann::json logout{
          {"connection", s.context["connection"]}, {"direction", "c2b"},
          {"frame", {{"msg_type", "5"}, {"seq_num", 9}, {"poss_dup", false}}}};
      after.add("frame_observed", logout);
      after.add("frame_forwarded", logout);
      after.add("frame_abandoned",
                {{"connection", 7}, {"direction", "b2c"},
                 {"frame", {{"msg_type", "0"}, {"seq_num", 1}, {"poss_dup", false}}}});
      const auto with_teardown = v.evaluate(during.records(), after.records());
      CHECK(with_teardown.held);
      CHECK(with_teardown.observed == v.evaluate(during.records(), nothing_after.records()).observed);
    }
  }
}

TEST_CASE("a duplicated ending cannot stand in for a lost frame during the scenario",
          "[checks][m0.9][f-1]") {
  // The counts alone balance: one frame never ended, another ended twice.
  for (const auto &v : kVariants) {
    CAPTURE(v.name);
    auto s = v.make();
    auto during = s.during;
    during.add("frame_forwarded", s.context);
    // Some earlier frame of the scenario, written a second time.
    during.add("frame_forwarded", during.records()[2].context);
    // And one more frame that never ended.
    during.add("frame_observed",
               {{"connection", s.context["connection"]}, {"direction", "c2b"},
                {"frame", {{"msg_type", "0"}, {"seq_num", 8}, {"poss_dup", false}}}});
    CHECK_FALSE(v.evaluate(during.records(), {}).held);
  }
}

TEST_CASE("an ending is only attributed to a frame whose identity is unique",
          "[checks][m0.9][f-2]") {
  for (const auto &v : kVariants) {
    CAPTURE(v.name);
    auto s = v.make();

    // The frame of the scenario is lost; a frame with the same identity is
    // decoded and written after the end. The ending belongs to the second
    // one, but nothing in it says so.
    {
      Journal after;
      after.add("frame_observed", s.context);
      after.add("frame_forwarded", s.context);
      CHECK_FALSE(v.evaluate(s.during.records(), after.records()).held);
    }
    // Two frames with one identity during the scenario: two endings cannot
    // say which frame each belongs to, so neither is taken as proof.
    {
      auto during = s.during;
      during.add("frame_observed", s.context);
      during.add("frame_forwarded", s.context);
      during.add("frame_forwarded", s.context);
      CHECK_FALSE(v.evaluate(during.records(), {}).held);
    }
  }
}
