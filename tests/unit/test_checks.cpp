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
using faulthex::experiment::evaluate_execution_delivered;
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

// ---------------------------------------------------------------------------
// M0.9 -- the replay's write can be recorded after the end of the scenario (N-1)
// ---------------------------------------------------------------------------
//
// The order a Windows recovery run produced: the client applied the replay,
// the runner marked the end of the scenario, and the relay's report that it
// had written the replay came after the mark. The replay itself was decoded
// during the scenario; only its ending was late.

namespace {

const nlohmann::json kReplay{{"connection", 2}, {"direction", "b2c"}, {"frame", report(3, true)}};

/// The healthy recovery up to the replay being decoded. Each case decides
/// what became of it.
Journal recovery_until_the_replay() {
  auto j = healthy_recovery();
  REQUIRE(j.records().back().type == "frame_forwarded");
  j.records().pop_back();
  return j;
}

faulthex::experiment::RecoveryEvidence recover(const Journal &during, const Journal &after) {
  return evaluate_recovery(during.records(), kExecId, kCumQty, after.records());
}

bool every_link_before_delivery_holds(const faulthex::experiment::RecoveryEvidence &found) {
  return found.suppressed_the_original.held && found.nothing_was_written.held
      && found.session_reconnected.held && found.resend_requested.held
      && found.native_replay_is_well_formed.held;
}

} // namespace

TEST_CASE("a replay written before the end of the scenario was delivered", "[checks][m0.9][n-1]") {
  // N1-T01
  const auto found = recover(healthy_recovery(), {});
  CHECK(every_link_before_delivery_holds(found));
  CHECK(found.replay_was_delivered.held);
}

TEST_CASE("a replay decoded during the scenario and written after it was delivered",
          "[checks][m0.9][n-1]") {
  // N1-T02
  Journal after;
  after.add("frame_forwarded", kReplay);
  const auto found = recover(recovery_until_the_replay(), after);
  CHECK(every_link_before_delivery_holds(found));
  CHECK(found.replay_was_delivered.held);
  CHECK(found.replay_was_delivered.observed
        == recover(healthy_recovery(), {}).replay_was_delivered.observed);
  // And the transport check reads the same order the same way.
  CHECK(evaluate_only_expected_disruption(recovery_until_the_replay().records(), after.records())
            .held);
}

TEST_CASE("a replay that has no single successful ending was not delivered",
          "[checks][m0.9][n-1]") {
  const auto during = recovery_until_the_replay();

  SECTION("N1-T03: no ending at all") {
    CHECK_FALSE(recover(during, {}).replay_was_delivered.held);
  }
  SECTION("N1-T04: the write failed after the end") {
    Journal after;
    after.add("frame_write_failed", kReplay);
    CHECK_FALSE(recover(during, after).replay_was_delivered.held);
  }
  SECTION("N1-T05: the frame was abandoned after the end") {
    Journal after;
    after.add("frame_abandoned", kReplay);
    CHECK_FALSE(recover(during, after).replay_was_delivered.held);
  }
  SECTION("N1-T06: the same ending twice") {
    Journal twice_after;
    twice_after.add("frame_forwarded", kReplay);
    twice_after.add("frame_forwarded", kReplay);
    CHECK_FALSE(recover(during, twice_after).replay_was_delivered.held);

    Journal once_after;
    once_after.add("frame_forwarded", kReplay);
    CHECK_FALSE(recover(healthy_recovery(), once_after).replay_was_delivered.held);

    auto twice_during = healthy_recovery();
    twice_during.add("frame_forwarded", kReplay);
    CHECK_FALSE(recover(twice_during, {}).replay_was_delivered.held);
  }
  SECTION("N1-T07 and N1-T08: two endings that disagree, in either order") {
    for (const char *other : {"frame_abandoned", "frame_write_failed"}) {
      CAPTURE(other);
      Journal written_first;
      written_first.add("frame_forwarded", kReplay);
      written_first.add(other, kReplay);
      Journal written_last;
      written_last.add(other, kReplay);
      written_last.add("frame_forwarded", kReplay);
      const auto first = recover(during, written_first).replay_was_delivered;
      const auto last = recover(during, written_last).replay_was_delivered;
      CHECK_FALSE(first.held);
      CHECK_FALSE(last.held);
      CHECK(first.observed == last.observed);
    }
  }
}

TEST_CASE("only an ending of the replay itself counts as its delivery", "[checks][m0.9][n-1]") {
  const auto during = recovery_until_the_replay();

  SECTION("N1-T09: the same frame written on another connection") {
    auto elsewhere = kReplay;
    elsewhere["connection"] = 3;
    Journal after;
    after.add("frame_forwarded", elsewhere);
    CHECK_FALSE(recover(during, after).replay_was_delivered.held);
  }
  SECTION("N1-T10: the same frame written in the other direction") {
    auto upstream = kReplay;
    upstream["direction"] = "c2b";
    Journal after;
    after.add("frame_forwarded", upstream);
    CHECK_FALSE(recover(during, after).replay_was_delivered.held);
  }
  SECTION("N1-T11: a replay first decoded after the end belongs to the teardown") {
    auto before_the_replay = recovery_until_the_replay();
    REQUIRE(before_the_replay.records().back().type == "frame_observed");
    before_the_replay.records().pop_back();
    Journal after;
    after.add("frame_observed", kReplay);
    after.add("frame_forwarded", kReplay);
    const auto found = recover(before_the_replay, after);
    CHECK(found.resend_requested.held);
    CHECK_FALSE(found.native_replay_is_well_formed.held);
    CHECK_FALSE(found.replay_was_delivered.held);
  }
  SECTION("N1-T12: the teardown's own frames change nothing") {
    Journal after;
    after.add("frame_forwarded", kReplay);
    for (const char *direction : {"c2b", "b2c"}) {
      const nlohmann::json logout{
          {"connection", 2}, {"direction", direction},
          {"frame", {{"msg_type", "5"}, {"seq_num", 9}, {"poss_dup", false}}}};
      after.add("frame_observed", logout);
      after.add("frame_forwarded", logout);
    }
    const auto found = recover(during, after);
    CHECK(found.replay_was_delivered.held);
    CHECK(found.replay_was_delivered.observed
          == recover(healthy_recovery(), {}).replay_was_delivered.observed);
  }
  SECTION("N1-T13: an identity two decoded frames share proves neither") {
    Journal decoded_again_after;
    decoded_again_after.add("frame_forwarded", kReplay);
    decoded_again_after.add("frame_observed", kReplay);
    decoded_again_after.add("frame_forwarded", kReplay);
    CHECK_FALSE(recover(during, decoded_again_after).replay_was_delivered.held);

    auto decoded_twice = healthy_recovery();
    decoded_twice.frame(2, "b2c", report(3, true));
    CHECK_FALSE(recover(decoded_twice, {}).replay_was_delivered.held);

    // The replay of the scenario never ended; a frame with the same identity
    // was decoded and written after the end. Its one ending says nothing
    // about the replay.
    Journal lost_then_decoded_again;
    lost_then_decoded_again.add("frame_observed", kReplay);
    lost_then_decoded_again.add("frame_forwarded", kReplay);
    CHECK_FALSE(recover(during, lost_then_decoded_again).replay_was_delivered.held);

    Journal decoded_again_without_ending;
    decoded_again_without_ending.add("frame_observed", kReplay);
    CHECK_FALSE(
        recover(healthy_recovery(), decoded_again_without_ending).replay_was_delivered.held);
  }
}

TEST_CASE("a late replay write keeps the rest of the recovery chain as it was",
          "[checks][m0.9][n-1]") {
  SECTION("N1-T14: coming back on the second attempt") {
    auto during = recovery_with_a_stillborn_attempt();
    REQUIRE(during.records().back().type == "frame_forwarded");
    const auto replay = during.records().back().context;
    during.records().pop_back();
    Journal after;
    after.add("frame_forwarded", replay);
    const auto found = evaluate_recovery(during.records(), kExecId, kCumQty, after.records());
    CHECK(every_link_before_delivery_holds(found));
    CHECK(found.replay_was_delivered.held);
  }
  SECTION("N1-T15: a missing link elsewhere is still an error") {
    using faulthex::experiment::Check;
    using faulthex::experiment::CheckKind;
    using faulthex::experiment::classify;
    using faulthex::experiment::Status;

    auto during = recovery_until_the_replay();
    during.add("frame_write_failed",
               {{"connection", 2}, {"direction", "b2c"},
                {"frame", {{"msg_type", "0"}, {"seq_num", 5}, {"poss_dup", false}}}});
    Journal after;
    after.add("frame_forwarded", kReplay);
    const auto found = recover(during, after);
    CHECK(found.replay_was_delivered.held);
    CHECK_FALSE(found.nothing_was_written.held);

    const auto as_evidence = [](const char *id, const faulthex::experiment::Finding &finding) {
      return Check{.id = id, .kind = CheckKind::evidence, .statement = id,
                   .satisfied = finding.held, .observed = finding.observed, .evidence = {}};
    };
    const std::vector<Check> checks{
        as_evidence("fault.nothing_was_written", found.nothing_was_written),
        as_evidence("recovery.replay_was_delivered", found.replay_was_delivered),
        Check{.id = "ledgers.agree", .kind = CheckKind::invariant, .statement = "",
              .satisfied = false, .observed = {}, .evidence = {}}};
    CHECK(classify(checks) == Status::error);
  }
}

// ---------------------------------------------------------------------------
// REL-B.1 W01 -- the baseline's report, written after the end of the scenario
// ---------------------------------------------------------------------------
//
// `faulthex demo baseline` ends its scenario as soon as the client has applied
// the fill. The relay records `frame_forwarded` from its own thread when the
// write completes, and the client can read the bytes and apply the report
// before that thread runs: on a busy machine the record lands after
// `scenario_complete`. Cut there, a delivered report looked missing and the
// run was an ERROR (12 of 60 runs on a loaded CPU). The sequence below is the
// one such a run wrote, up to the end of the scenario.

namespace {

const nlohmann::json kTrade{{"connection", 1}, {"direction", "b2c"}, {"frame", report(3, false)}};

/// A baseline run up to `scenario_complete`, the fill decoded and not yet
/// recorded as written.
Journal baseline_until_the_fill() {
  Journal j;
  j.open(1);
  j.frame(1, "c2b", {{"msg_type", "A"}, {"seq_num", 1}, {"poss_dup", false}});
  j.frame(1, "b2c", {{"msg_type", "A"}, {"seq_num", 1}, {"poss_dup", false}});
  j.frame(1, "c2b", {{"msg_type", "D"}, {"seq_num", 2}, {"poss_dup", false}});
  j.frame(1, "b2c", {{"msg_type", "8"}, {"exec_id", "ACK-001"}, {"exec_type", "0"},
                     {"seq_num", 2}, {"poss_dup", false}});
  j.add("frame_observed", kTrade);
  return j;
}

Journal one(const char *type, const nlohmann::json &context) {
  Journal j;
  j.add(type, context);
  return j;
}

} // namespace

TEST_CASE("W01: a report written during the scenario was delivered", "[checks][w01]") {
  // W01-T01, the order a quiet machine produces.
  auto during = baseline_until_the_fill();
  during.add("frame_forwarded", kTrade);
  const auto found = evaluate_execution_delivered(during.records(), kExecId);
  CHECK(found.held);
  CHECK(found.observed == "ExecutionReport(TRADE-001) frames forwarded b2c: 1");
  CHECK(found.evidence == std::vector<std::uint64_t>{during.records().back().id});
}

TEST_CASE("W01: a report decoded during the scenario and written after it was delivered",
          "[checks][w01]") {
  // W01-T02, the order of the runs that ended in ERROR.
  const auto during = baseline_until_the_fill();
  auto after = one("frame_forwarded", kTrade);
  after.records().back().id = 100; // recorded after scenario_complete
  const auto found = evaluate_execution_delivered(during.records(), kExecId, after.records());
  CHECK(found.held);

  // Read the way it was read before W01 -- the scenario's own records only --
  // the same run is a missing report.
  CHECK_FALSE(evaluate_execution_delivered(during.records(), kExecId).held);

  // W01-T06: the late record is cited, so the evidence still says which event
  // proves the delivery; and what is said about it reads as in a quiet run.
  CHECK(found.evidence == std::vector<std::uint64_t>{100});
  CHECK(found.observed == "ExecutionReport(TRADE-001) frames forwarded b2c: 1");

  // The transport check already read this order this way.
  CHECK(evaluate_transport_intact(during.records(), after.records()).held);
}

TEST_CASE("W01: a report that was not written is not delivered, whenever it was recorded",
          "[checks][w01]") {
  const auto during = baseline_until_the_fill();

  SECTION("W01-T03: no ending at all") {
    CHECK_FALSE(evaluate_execution_delivered(during.records(), kExecId, {}).held);
  }
  SECTION("W01-T03: never decoded, nothing written") {
    Journal quiet;
    quiet.open(1);
    CHECK_FALSE(evaluate_execution_delivered(quiet.records(), kExecId).held);
  }
  SECTION("W01-T04: the write failed after the end") {
    CHECK_FALSE(evaluate_execution_delivered(
                    during.records(), kExecId, one("frame_write_failed", kTrade).records())
                    .held);
  }
  SECTION("W01-T04: the frame was abandoned after the end") {
    CHECK_FALSE(evaluate_execution_delivered(
                    during.records(), kExecId, one("frame_abandoned", kTrade).records())
                    .held);
  }
  SECTION("W01-T07: written after the end and also failed, in either order") {
    for (const char *other : {"frame_write_failed", "frame_abandoned"}) {
      CAPTURE(other);
      Journal first;
      first.add("frame_forwarded", kTrade);
      first.add(other, kTrade);
      Journal last;
      last.add(other, kTrade);
      last.add("frame_forwarded", kTrade);
      CHECK_FALSE(evaluate_execution_delivered(during.records(), kExecId, first.records()).held);
      CHECK_FALSE(evaluate_execution_delivered(during.records(), kExecId, last.records()).held);
    }
  }
  SECTION("W01-T07: written twice after the end") {
    Journal twice;
    twice.add("frame_forwarded", kTrade);
    twice.add("frame_forwarded", kTrade);
    CHECK_FALSE(evaluate_execution_delivered(during.records(), kExecId, twice.records()).held);
  }
}

TEST_CASE("W01: only the late ending of that very frame counts", "[checks][w01]") {
  // W01-T05: what is recorded after the end is the runner's teardown, except
  // the one ending of a frame decoded before it.
  const auto during = baseline_until_the_fill();

  SECTION("a frame decoded after the end, and written") {
    Journal quiet = during;
    quiet.records().pop_back(); // the fill was never decoded during the scenario
    Journal after;
    after.add("frame_observed", kTrade);
    after.add("frame_forwarded", kTrade);
    CHECK_FALSE(evaluate_execution_delivered(quiet.records(), kExecId, after.records()).held);
  }
  SECTION("another report written after the end") {
    auto other = kTrade;
    other["frame"]["exec_id"] = "TRADE-002";
    CHECK_FALSE(evaluate_execution_delivered(
                    during.records(), kExecId, one("frame_forwarded", other).records())
                    .held);
  }
  SECTION("the same report written on another connection") {
    auto elsewhere = kTrade;
    elsewhere["connection"] = 2;
    CHECK_FALSE(evaluate_execution_delivered(
                    during.records(), kExecId, one("frame_forwarded", elsewhere).records())
                    .held);
  }
  SECTION("an ending two decoded frames could claim") {
    auto twice_decoded = during;
    twice_decoded.add("frame_observed", kTrade);
    CHECK_FALSE(evaluate_execution_delivered(
                    twice_decoded.records(), kExecId, one("frame_forwarded", kTrade).records())
                    .held);
  }
}

TEST_CASE("W01: a late write is one delivery, never a second one", "[checks][w01]") {
  // W01-T08 (I05): the baseline expects one report; two are not one.
  SECTION("two reports of the execution, one written during and one after") {
    auto during = baseline_until_the_fill();
    during.add("frame_forwarded", kTrade);
    auto second = kTrade;
    second["frame"]["seq_num"] = 4;
    during.add("frame_observed", second);
    CHECK_FALSE(evaluate_execution_delivered(
                    during.records(), kExecId, one("frame_forwarded", second).records())
                    .held);
  }
  SECTION("written during and again after: one delivery here, an ERROR from the transport") {
    auto during = baseline_until_the_fill();
    during.add("frame_forwarded", kTrade);
    const auto again = one("frame_forwarded", kTrade);
    // Counted as before W01: the write during the scenario.
    CHECK(evaluate_execution_delivered(during.records(), kExecId, again.records()).held);
    // The second ending is the transport check's to judge (F-1).
    CHECK_FALSE(evaluate_transport_intact(during.records(), again.records()).held);
  }
}
