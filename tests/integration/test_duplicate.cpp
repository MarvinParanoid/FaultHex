// M0.6 -- scenarios C and D: a business duplicate, deduplicated or not.
//
// The duplicate here is not a session retransmission. The broker sends the
// same execution a second time as a brand-new application message: new
// MsgSeqNum, no PossDupFlag, same ExecID. Nothing in the FIX session layer
// has any grounds to filter it, so it reaches the client's fromApp and the
// only thing that decides whether the execution is counted once or twice is
// the client application itself.
//
// That distinction is the whole point. If QuickFIX were quietly dropping the
// second message, scenario C would pass without the client's dedup check ever
// running, and the experiment would be measuring the engine instead of the
// application. Every test below therefore proves delivery first and the
// ledger outcome second.
//
// Scenario D is a negative control, and a negative control is only worth
// anything if it fails for the stated reason. A timeout, a disconnect, a
// framing error or a harness mistake would all produce "the ledgers
// disagree" too, so each of those is ruled out explicitly.

#include "experiment_harness.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <optional>
#include <vector>

using namespace faulthex::test;
using faulthex::model::ClientMode;
using faulthex::model::OrdStatus;
using faulthex::model::Price;
using faulthex::wire::Direction;

namespace {

/// Drives the experiment to "one execution, reported twice" and stops there,
/// so each test asserts its own part of the chain from a proven state.
///
/// No fault is armed. Nothing is suppressed, nothing disconnects: this
/// scenario is about an application-level defect on an entirely healthy
/// transport, and anything the relay did would confound it.
struct RepeatedFill {
  explicit RepeatedFill(ClientMode mode)
      : experiment(std::make_unique<Experiment>("duplicate", mode)) {
    Experiment &fx = *experiment;
    REQUIRE(fx.wait_logon());
    REQUIRE(fx.client().send_order(fixture_order()).has_value());
    REQUIRE(fx.broker().wait_order(kEventTimeout));
    REQUIRE(fx.broker().acknowledge().has_value());
    REQUIRE(fx.client().wait_for(
        [&] { return fx.client().snapshot().order_status == OrdStatus::New; }, kEventTimeout));

    // The economic execution happens once, in the broker's ledger, before any
    // report leaves.
    REQUIRE(fx.broker().fill("TRADE-001", 40, Price::from_scaled(1000)).has_value());
    REQUIRE(fx.broker().snapshot().executed_qty == 40);
    REQUIRE(fx.broker().snapshot().applied_execution_count == 1);

    // The first report has to land before the second is sent. Otherwise a
    // client that applied once could be a client that received once, and the
    // duplicate would never have been tested at all.
    REQUIRE(fx.client().wait_reports(1, kEventTimeout));

    REQUIRE(fx.broker().repeat("TRADE-001").has_value());
    // Delivery, not application: two trade reports handed to the client's
    // fromApp. What the ledger then did with them is each test's subject.
    REQUIRE(fx.client().wait_reports(2, kEventTimeout));
  }

  [[nodiscard]] Experiment &fx() { return *experiment; }

  std::unique_ptr<Experiment> experiment;
};

/// The trade reports for TRADE-001 that crossed the wire, in order.
std::vector<RelayObserver::Seen> trade_frames(RelayObserver &trace) {
  const auto reports = trace.frames(Direction::BrokerToClient, "8");
  std::vector<RelayObserver::Seen> trades;
  for (const auto &report : reports) {
    if (report.meta.exec_id == std::optional<std::string>{"TRADE-001"}) {
      trades.push_back(report);
    }
  }
  return trades;
}

/// Everything that would make a ledger disagreement mean nothing.
void require_healthy_transport(Experiment &fx) {
  auto &trace = fx.observer();
  // One connection, never torn down: no disconnect, no reconnect, no resend.
  CHECK(trace.opened() == 1);
  CHECK(trace.closed() == 0);
  CHECK(trace.injected().empty());
  CHECK(fx.proxy().counters().faults_injected == 0);
  // No frame was decoded and then dropped, and no frame failed to decode.
  CHECK(trace.errors().empty());
  CHECK(fx.broker().errors().empty());
  CHECK(fx.client().errors().empty());
  // Nothing was retransmitted by either engine: both duplicates below are
  // messages the fixture asked for.
  CHECK(fx.broker().counters().app_messages_resent == 0);
  CHECK(fx.broker().resent().empty());
}

} // namespace

TEST_CASE("the repeated report is a new message the session cannot filter",
          "[experiment][duplicate]") {
  // Shared by both scenarios, asserted once on its own: whatever the client
  // does with the duplicate, the duplicate must genuinely have been offered
  // to it.
  RepeatedFill run{ClientMode::Healthy};
  Experiment &fx = run.fx();
  auto &trace = fx.observer();

  const auto trades = trade_frames(trace);
  REQUIRE(trades.size() == 2);
  const auto &original = trades.front();
  const auto &duplicate = trades.back();
  INFO("original:  " << readable(original.bytes));
  INFO("duplicate: " << readable(duplicate.bytes));

  // Same execution identity and the same economics.
  CHECK(duplicate.meta.exec_id == original.meta.exec_id);
  CHECK(duplicate.meta.exec_type == original.meta.exec_type);
  CHECK(duplicate.meta.cum_qty == original.meta.cum_qty);

  // A new sequence number. A repeat of the original MsgSeqNum would be
  // discarded by the session layer before the application ever saw it, and
  // the test would be measuring QuickFIX rather than the client.
  CHECK(duplicate.meta.seq_num > original.meta.seq_num);

  // And no session provenance: PossDupFlag is clear on both. This is the
  // broker saying the same thing twice, not a session replaying it.
  CHECK_FALSE(original.meta.poss_dup);
  CHECK_FALSE(duplicate.meta.poss_dup);

  // Both were written downstream -- the client's socket received both.
  const auto forwarded = trace.forwarded();
  for (const auto &trade : trades) {
    CHECK(std::ranges::any_of(forwarded, [&](const auto &w) {
      return w.direction == Direction::BrokerToClient && w.seq_num == trade.meta.seq_num;
    }));
  }

  // Delivery to the application, independent of the wire: the client's engine
  // called fromApp twice for this execution.
  CHECK(fx.client().snapshot().received_trade_report_count == 2);

  // Both sends were the fixture's own. The engine added nothing.
  const auto broker = fx.broker().counters();
  CHECK(broker.app_messages_requested == 3); // ack, fill, repeat
  CHECK(broker.app_messages_out == 3);

  require_healthy_transport(fx);
}

TEST_CASE("scenario C: a healthy client counts the execution once",
          "[experiment][duplicate][healthy]") {
  RepeatedFill run{ClientMode::Healthy};
  Experiment &fx = run.fx();

  const auto client = fx.client().snapshot();
  // Received twice, applied once. Those two numbers differing is the
  // deduplication actually happening, rather than a message going missing.
  CHECK(client.received_trade_report_count == 2);
  CHECK(client.applied_execution_count == 1);
  CHECK(client.unique_exec_ids == std::vector<std::string>{"TRADE-001"});
  CHECK(client.executed_qty == 40);
  CHECK(client.leaves_qty == 60);
  CHECK(client.last_reported_cum_qty == 40);
  CHECK(client.order_status == OrdStatus::PartiallyFilled);

  // The second delivery was recognised and dropped by the application, and
  // the outcome says so by name.
  const auto outcomes = fx.client().outcomes();
  CHECK(std::ranges::count(outcomes, faulthex::model::ApplyOutcome::trade_applied) == 1);
  CHECK(std::ranges::count(outcomes, faulthex::model::ApplyOutcome::duplicate_ignored) == 1);

  // Broker truth, derived entirely separately, agrees.
  const auto broker = fx.broker().snapshot();
  CHECK(broker.executed_qty == 40);
  CHECK(broker.leaves_qty == 60);
  CHECK(broker.applied_execution_count == 1);
  CHECK(broker.executed_qty == client.executed_qty);
  CHECK(broker.leaves_qty == client.leaves_qty);

  require_healthy_transport(fx);
}

TEST_CASE("scenario D: a buggy client counts the same execution twice",
          "[experiment][duplicate][buggy]") {
  RepeatedFill run{ClientMode::Buggy};
  Experiment &fx = run.fx();

  REQUIRE(fx.client().wait_applied(2, kEventTimeout));
  const auto client = fx.client().snapshot();
  const auto broker = fx.broker().snapshot();

  // ---------------------------------------------------------------------
  // The violation itself: one execution, counted twice.
  // ---------------------------------------------------------------------
  CHECK(client.applied_execution_count == 2);
  CHECK(client.executed_qty == 80);
  CHECK(client.leaves_qty == 20);
  // Still one execution identity. The client did not invent a second
  // execution; it applied the one it had twice, which is the defect.
  CHECK(client.unique_exec_ids == std::vector<std::string>{"TRADE-001"});
  CHECK(client.received_trade_report_count == 2);
  // The counterparty's own running total never agreed with the client's.
  CHECK(client.last_reported_cum_qty == 40);
  CHECK(client.executed_qty != client.last_reported_cum_qty);

  // Broker truth is unmoved: it executed 40 once and said so twice.
  CHECK(broker.executed_qty == 40);
  CHECK(broker.leaves_qty == 60);
  CHECK(broker.applied_execution_count == 1);
  CHECK(broker.unique_exec_ids == std::vector<std::string>{"TRADE-001"});

  CHECK(broker.executed_qty != client.executed_qty);
  CHECK(broker.leaves_qty != client.leaves_qty);

  // ---------------------------------------------------------------------
  // And it failed for that reason and no other. A negative control that
  // fails because something timed out, dropped or broke proves nothing about
  // the invariant it claims to test.
  // ---------------------------------------------------------------------
  require_healthy_transport(fx);
  // Nothing was lost on the way in either direction: every frame the relay
  // decoded, it also wrote.
  CHECK(fx.observer().observed_b2c() == fx.observer().forwarded_b2c());
  CHECK(fx.observer().observed_c2b() == fx.observer().forwarded_c2b());
  // Both ends still have a live session.
  CHECK(fx.client().counters().logons == 1);
  CHECK(fx.broker().counters().logons == 1);
  CHECK(fx.client().counters().logouts == 0);
  CHECK(fx.proxy().running());

  // ---------------------------------------------------------------------
  // The difference between healthy and buggy is the dedup check and nothing
  // else: the buggy client still derives its total from LastQty rather than
  // copying the reported CumQty. A client that copied CumQty would land on 40
  // by accident and this control would prove the opposite of what it claims.
  // ---------------------------------------------------------------------
  CHECK(client.executed_qty == 2 * 40);
  const auto outcomes = fx.client().outcomes();
  CHECK(std::ranges::count(outcomes, faulthex::model::ApplyOutcome::trade_applied) == 2);
  CHECK(std::ranges::count(outcomes, faulthex::model::ApplyOutcome::duplicate_ignored) == 0);
}
