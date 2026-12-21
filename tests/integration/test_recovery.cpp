// M0.5 -- the primary experiment: a lost fill, recovered by QuickFIX's own
// resend mechanism.
//
// Nothing here manufactures a recovery. No ResendRequest is written by the
// harness, no ExecutionReport is replayed by the fixture, no sequence number
// is reset and no FileStore is reinitialised between the disconnect and the
// recovery. Everything the test does is: arm one fault, let the broker
// execute once, and then watch.
//
// The oracle is deliberately not "the two ledgers agree". Agreement is
// necessary and nowhere near sufficient: two ledgers that agree because the
// fault never fired, or because the client reached the broker without
// crossing the relay, say nothing at all. Every link in the chain is asserted
// separately, and the mutation tests in the M0.5 report show that each
// assertion is the one doing the work.

#include "experiment_harness.hpp"

#include "faulthex/chaos/one_shot_fault.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <format>
#include <memory>

using namespace faulthex::test;
using faulthex::chaos::FaultSpec;
using faulthex::chaos::OneShotFault;
using faulthex::model::ApplyOutcome;
using faulthex::model::OrdStatus;
using faulthex::model::Price;
using faulthex::wire::CloseReason;
using faulthex::wire::Direction;

namespace {

/// The one fault of the M0 experiment, as specified in section 5.3.
FaultSpec trade_spec() {
  return FaultSpec{
      .id = "drop-first-partial-fill",
      .direction = Direction::BrokerToClient,
      .msg_type = "8",
      .exec_type = "F",
      .exec_id = "TRADE-001",
      .cum_qty = 40,
      .require_not_poss_dup = true,
      .max_hits = 1,
  };
}

/// Reconnect plus gap detection plus resend. One second of reconnect interval
/// plus engine round trips; generous enough for a sanitised build, bounded so
/// a failure to recover is a timeout rather than a hang.
constexpr auto kRecoveryTimeout = 30s;

/// Drives the experiment up to the point where the fill has been suppressed,
/// so each test can assert its own part of the chain from a shared, proven
/// starting state.
struct LostFill {
  LostFill()
      : fault(std::make_unique<OneShotFault>(trade_spec())) {
    fault->arm();
    experiment = std::make_unique<Experiment>(
        "recovery", faulthex::model::ClientMode::Healthy, fault->as_predicate());

    REQUIRE(experiment->wait_logon());
    REQUIRE(experiment->client().send_order(fixture_order()).has_value());
    REQUIRE(experiment->broker().wait_order(kEventTimeout));
    REQUIRE(experiment->broker().acknowledge().has_value());
    REQUIRE(experiment->client().wait_for(
        [&] { return experiment->client().snapshot().order_status == OrdStatus::New; },
        kEventTimeout));

    // The acknowledgement crossed before the fault was given anything to
    // match. Without this the later absence of the fill could be explained by
    // a relay that never worked.
    REQUIRE(experiment->observer().count(Direction::BrokerToClient, "8") == 1);

    // The economic execution is recorded by the broker BEFORE the report
    // leaves: fill() writes to the ledger and only then sends.
    REQUIRE(experiment->broker().fill("TRADE-001", 40, Price::from_scaled(1000)).has_value());
    REQUIRE(experiment->broker().snapshot().executed_qty == 40);
    REQUIRE(experiment->broker().snapshot().applied_execution_count == 1);

    REQUIRE(experiment->observer().wait_injected(1, kEventTimeout));
  }

  [[nodiscard]] Experiment &fx() { return *experiment; }

  std::unique_ptr<OneShotFault> fault;
  std::unique_ptr<Experiment> experiment;
};

} // namespace

TEST_CASE("a suppressed fill is recovered by native FIX resend", "[experiment][recovery]") {
  LostFill lost;
  Experiment &fx = lost.fx();
  auto &trace = fx.observer();

  // ---------------------------------------------------------------------
  // 1. The original report existed, and the relay suppressed it.
  // ---------------------------------------------------------------------
  const auto injected = trace.injected();
  REQUIRE(injected.size() == 1);
  const auto &original = injected.front();
  CHECK(original.direction == Direction::BrokerToClient);
  CHECK(original.meta.msg_type == "8");
  CHECK(original.meta.exec_id == "TRADE-001");
  CHECK(original.meta.exec_type == "F");
  CHECK(original.meta.cum_qty == 40);
  CHECK_FALSE(original.meta.poss_dup);
  REQUIRE(original.meta.sending_time.has_value());
  const std::uint64_t lost_seq = original.meta.seq_num;
  const std::string original_sending_time = *original.meta.sending_time;
  INFO("suppressed frame: " << readable(original.bytes));

  // Suppression, not merely a decision: the frame was never written out.
  const auto forwarded_before = trace.forwarded();
  CHECK(std::ranges::none_of(forwarded_before, [&](const auto &w) {
    return w.direction == Direction::BrokerToClient && w.seq_num == lost_seq;
  }));
  CHECK(fx.proxy().counters().faults_injected == 1);
  CHECK(lost.fault->fired());

  // The client had not applied it, and had not even been told about it.
  CHECK(fx.client().snapshot().applied_execution_count == 0);
  CHECK(fx.client().snapshot().received_trade_report_count == 0);

  // ---------------------------------------------------------------------
  // 2. A real disconnect, then a real reconnect.
  // ---------------------------------------------------------------------
  REQUIRE(trace.wait_closed(1, kEventTimeout));
  CHECK(trace.closes().front().reason == CloseReason::fault_injected);
  REQUIRE(trace.wait_connections(2, kRecoveryTimeout));
  REQUIRE(fx.client().wait_logons(2, kRecoveryTimeout));
  REQUIRE(fx.broker().wait_logons(2, kRecoveryTimeout));

  // ---------------------------------------------------------------------
  // 3. The client's engine asked for the gap. The harness never sends admin
  //    messages, so a ResendRequest on the wire came from QuickFIX.
  // ---------------------------------------------------------------------
  REQUIRE(trace.wait_for(
      [&](const auto &v) { return v.count(Direction::ClientToBroker, "2") >= 1; },
      kRecoveryTimeout));
  const auto resend_requests = trace.frames(Direction::ClientToBroker, "2");
  REQUIRE_FALSE(resend_requests.empty());
  const auto &request = resend_requests.front();
  REQUIRE(request.meta.begin_seq_no.has_value());
  INFO("ResendRequest: " << readable(request.bytes));
  // BeginSeqNo must cover the lost message. EndSeqNo of 0 is open-ended and
  // also covers it, which is why this is a range check and not equality.
  CHECK(*request.meta.begin_seq_no <= lost_seq);
  REQUIRE(request.meta.end_seq_no.has_value());
  CHECK((*request.meta.end_seq_no == 0 || *request.meta.end_seq_no >= lost_seq));

  // ---------------------------------------------------------------------
  // 4. The broker's engine replayed the stored message itself.
  // ---------------------------------------------------------------------
  REQUIRE(fx.broker().wait_resent(1, kRecoveryTimeout));
  const auto resent = fx.broker().resent();
  const auto replayed_execution = std::ranges::find_if(
      resent, [](const auto &r) { return r.exec_id == std::optional<std::string>{"TRADE-001"}; });
  REQUIRE(replayed_execution != resent.end());
  CHECK(replayed_execution->msg_type == "8");
  CHECK(replayed_execution->seq_num == lost_seq);
  CHECK(replayed_execution->orig_sending_time == original_sending_time);

  // The fixture asked for exactly two sends -- the ack and the fill. The
  // replay is the difference between what it asked for and what the engine
  // put on the wire, which is the whole claim of "native".
  const auto broker_counters = fx.broker().counters();
  CHECK(broker_counters.app_messages_requested == 2);
  CHECK(broker_counters.app_messages_out == 3);
  CHECK(broker_counters.app_messages_resent == 1);

  // ---------------------------------------------------------------------
  // 5. The replay on the wire carries what FIX requires of a retransmission.
  // ---------------------------------------------------------------------
  REQUIRE(trace.wait_for(
      [&](const auto &v) {
        return std::ranges::any_of(v.observed, [&](const auto &s) {
          return s.direction == Direction::BrokerToClient && s.meta.msg_type == "8"
              && s.meta.poss_dup && s.meta.exec_id == std::optional<std::string>{"TRADE-001"};
        });
      },
      kRecoveryTimeout));

  const auto reports = trace.frames(Direction::BrokerToClient, "8");
  const auto replay = std::ranges::find_if(reports, [&](const auto &s) {
    return s.meta.poss_dup && s.meta.exec_id == std::optional<std::string>{"TRADE-001"};
  });
  REQUIRE(replay != reports.end());
  INFO("replayed frame: " << readable(replay->bytes));

  CHECK(replay->meta.seq_num == lost_seq);          // 34, the original sequence
  CHECK(replay->meta.poss_dup);                     // 43=Y
  REQUIRE(replay->meta.orig_sending_time.has_value());
  CHECK(*replay->meta.orig_sending_time == original_sending_time); // 122 = original 52
  CHECK(replay->meta.exec_type == "F");             // business payload intact
  CHECK(replay->meta.cum_qty == 40);
  // It arrived on the second connection, not the one that was torn down.
  CHECK(replay->connection != original.connection);

  // A gap fill in place of the trade would fail the experiment. The frame
  // carrying the lost sequence is an ExecutionReport, not a SequenceReset.
  const auto gap_fills = trace.frames(Direction::BrokerToClient, "4");
  CHECK(std::ranges::none_of(gap_fills, [&](const auto &s) { return s.meta.seq_num == lost_seq; }));

  // ---------------------------------------------------------------------
  // 6. The client applied the execution exactly once.
  // ---------------------------------------------------------------------
  REQUIRE(fx.client().wait_applied(1, kRecoveryTimeout));

  const auto client = fx.client().snapshot();
  CHECK(client.executed_qty == 40);
  CHECK(client.leaves_qty == 60);
  CHECK(client.applied_execution_count == 1);
  CHECK(client.received_trade_report_count == 1);
  CHECK(client.unique_exec_ids == std::vector<std::string>{"TRADE-001"});
  CHECK(client.last_reported_cum_qty == 40);
  CHECK(client.order_status == OrdStatus::PartiallyFilled);

  // ---------------------------------------------------------------------
  // 7. Broker truth and client truth converge -- and the broker executed once.
  // ---------------------------------------------------------------------
  const auto broker = fx.broker().snapshot();
  CHECK(broker.executed_qty == client.executed_qty);
  CHECK(broker.leaves_qty == client.leaves_qty);
  CHECK(broker.applied_execution_count == 1); // the replay created no second trade
  CHECK(broker.unique_exec_ids == std::vector<std::string>{"TRADE-001"});

  // Nothing failed quietly anywhere.
  CHECK(fx.broker().errors().empty());
  CHECK(fx.client().errors().empty());
  CHECK(trace.errors().empty());
}

TEST_CASE("the original fill never reached the client on the first connection",
          "[experiment][recovery]") {
  // Independent of the ledger: the question here is what the relay wrote to
  // the downstream socket, not what the application later concluded.
  LostFill lost;
  Experiment &fx = lost.fx();
  auto &trace = fx.observer();

  const auto injected = trace.injected();
  REQUIRE(injected.size() == 1);
  const auto first_connection = injected.front().connection;

  REQUIRE(trace.wait_connections(2, kRecoveryTimeout));
  REQUIRE(fx.client().wait_applied(1, kRecoveryTimeout));

  // On the connection that carried the fault, no ExecutionReport for
  // TRADE-001 was ever written downstream.
  const auto forwarded = trace.forwarded();
  const auto suppressed_seq = injected.front().meta.seq_num;
  CHECK(std::ranges::none_of(forwarded, [&](const auto &w) {
    return w.connection == first_connection && w.direction == Direction::BrokerToClient
        && w.seq_num == suppressed_seq;
  }));

  // And the only delivery of that execution came later, on another
  // connection, carrying PossDupFlag.
  const auto reports = trace.frames(Direction::BrokerToClient, "8");
  const auto deliveries = std::ranges::count_if(reports, [](const auto &s) {
    return s.meta.exec_id == std::optional<std::string>{"TRADE-001"};
  });
  CHECK(deliveries == 2); // the suppressed original, then the replay
  const auto delivered = std::ranges::find_if(reports, [&](const auto &s) {
    return s.meta.exec_id == std::optional<std::string>{"TRADE-001"} && s.meta.poss_dup;
  });
  REQUIRE(delivered != reports.end());
  CHECK(delivered->connection != first_connection);
}

TEST_CASE("the fault fires once and does not re-arm across the reconnect",
          "[experiment][recovery]") {
  // If the fault re-armed, the replay would be suppressed too and the
  // experiment would never terminate. This is also what makes the recovery
  // attributable: exactly one message was lost.
  LostFill lost;
  Experiment &fx = lost.fx();

  REQUIRE(fx.observer().wait_connections(2, kRecoveryTimeout));
  REQUIRE(fx.client().wait_applied(1, kRecoveryTimeout));

  CHECK(lost.fault->hits() == 1);
  CHECK(fx.proxy().counters().faults_injected == 1);
  CHECK(fx.observer().injected().size() == 1);
  // The predicate kept being consulted on the new connection; it simply
  // stopped matching.
  CHECK(fx.observer().observed().size() > fx.observer().injected().size());
}

TEST_CASE("the experiment terminates cleanly when recovery cannot happen",
          "[experiment][recovery]") {
  // The failure path has to be bounded too. The client is stopped before it
  // can reconnect, so no recovery is possible; the run must still end, with
  // the missing evidence visible rather than a hang.
  auto fault = std::make_unique<OneShotFault>(trade_spec());
  fault->arm();
  Experiment fx{"recovery-blocked", faulthex::model::ClientMode::Healthy, fault->as_predicate()};

  REQUIRE(fx.wait_logon());
  REQUIRE(fx.client().send_order(fixture_order()).has_value());
  REQUIRE(fx.broker().wait_order(kEventTimeout));
  REQUIRE(fx.broker().acknowledge().has_value());
  REQUIRE(fx.client().wait_for(
      [&] { return fx.client().snapshot().order_status == OrdStatus::New; }, kEventTimeout));
  REQUIRE(fx.broker().fill("TRADE-001", 40, Price::from_scaled(1000)).has_value());
  REQUIRE(fx.observer().wait_injected(1, kEventTimeout));

  fx.client().stop(); // no reconnect will happen

  // A bounded wait that is expected to expire. The execution is never
  // applied, and the absence is reported as absence -- not as a pass.
  CHECK_FALSE(fx.client().wait_applied(1, 2s));
  CHECK(fx.client().snapshot().applied_execution_count == 0);
  CHECK(fx.client().snapshot().executed_qty == 0);

  // The broker's own books still say an execution happened. The two
  // disagreeing is exactly the state a lost fill leaves behind.
  CHECK(fx.broker().snapshot().executed_qty == 40);
  CHECK(fx.broker().snapshot().applied_execution_count == 1);

  // And the relay tore the pair down rather than leaving it half-open.
  REQUIRE(fx.observer().wait_closed(1, kEventTimeout));
  CHECK(fx.observer().closes().front().reason == CloseReason::fault_injected);
  CHECK(fx.proxy().running());
}


// The client engine's counters mean what the header says they mean.
//
// `app_messages_requested` is documented as what the fixture asked the engine
// to send, so the gap between it and `app_messages_out` is what the engine did
// on its own; `app_messages_resent` is documented as the outbound messages
// carrying PossDupFlag=Y, which this fixture never sets. For the client, both
// were wrong: `requested` was incremented in toApp alongside `out`, making the
// gap structurally zero, and PossDupFlag was never inspected, so `resent` was
// permanently zero. A check of the shape "the client engine did not
// retransmit" would have passed on a client that retransmitted everything.
//
// The proof is symmetric to the experiment above: suppress the client's order
// on the way to the broker, and the gap the broker finds is one the client
// has to fill from its own store.
TEST_CASE("a client-side native resend is counted as the engine's own work",
          "[experiment][recovery]") {
  FaultSpec order_spec;
  order_spec.id = "drop-first-new-order";
  order_spec.direction = Direction::ClientToBroker;
  order_spec.msg_type = "D";
  order_spec.require_not_poss_dup = true;
  order_spec.max_hits = 1;

  auto fault = std::make_unique<OneShotFault>(order_spec);
  fault->arm();
  Experiment fx{"client-resend", faulthex::model::ClientMode::Healthy, fault->as_predicate()};

  REQUIRE(fx.wait_logon());
  REQUIRE(fx.client().send_order(fixture_order()).has_value());

  // The relay swallowed the order and tore the pair down.
  REQUIRE(fx.observer().wait_injected(1, kEventTimeout));
  REQUIRE(fx.observer().injected().front().meta.msg_type == "D");
  CHECK_FALSE(fx.observer().injected().front().meta.poss_dup);

  // Exactly one order was asked for. Everything beyond that is the engine's.
  CHECK(fx.client().counters().app_messages_requested == 1);

  // The broker never saw the order, so after the reconnect it asks for the
  // gap and the client replays from its own store, with PossDupFlag set by
  // QuickFIX. The broker receiving the order is the event to wait on: it can
  // only happen by that replay, and waiting on it needs no sleep and no lock
  // the engine already holds.
  REQUIRE(fx.broker().wait_order(kRecoveryTimeout));

  const auto counters = fx.client().counters();
  INFO("requested=" << counters.app_messages_requested << " out=" << counters.app_messages_out
                    << " resent=" << counters.app_messages_resent);
  // The gap is the engine's own doing, and it is visible.
  CHECK(counters.app_messages_requested == 1);
  CHECK(counters.app_messages_out > counters.app_messages_requested);
  CHECK(counters.app_messages_resent >= 1);

  // The replay really was a retransmission on the wire, not a second order the
  // fixture sent: it carries PossDupFlag, which the fixture never sets.
  const auto replayed = fx.observer().frames(Direction::ClientToBroker, "D");
  REQUIRE(replayed.size() >= 1);
  CHECK(std::ranges::any_of(replayed, [](const auto &s) { return s.meta.poss_dup; }));

  // The broker's application saw the order once, not twice: the suppressed
  // original never reached it, and the replay did.
  CHECK(fx.broker().counters().app_messages_in == 1);
  CHECK(fx.broker().received_order().has_value());
}
