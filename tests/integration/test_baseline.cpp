// M0.4 -- the baseline experiment, end to end.
//
// Real QuickFIX on both ends, stock FIX 4.4 validation on, every application
// message crossing the real relay over loopback TCP. No fault is armed: this
// establishes that the healthy path works, which is what makes a later
// absence meaningful. Without this control, a recovery test that found
// nothing could not tell "the fault worked" from "nothing ever flowed".

#include "experiment_harness.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>

using namespace faulthex::test;
using faulthex::model::ApplyOutcome;
using faulthex::model::OrdStatus;
using faulthex::model::Price;

TEST_CASE("the baseline order, ack and partial fill cross the relay", "[experiment][baseline]") {
  Experiment fx{"baseline"};
  REQUIRE(fx.wait_logon());

  // --- the order ---------------------------------------------------------
  REQUIRE(fx.client().send_order(fixture_order()).has_value());
  REQUIRE(fx.broker().wait_order(kEventTimeout));

  const auto received = fx.broker().received_order();
  REQUIRE(received.has_value());
  CHECK(received->cl_ord_id == "CLIENT-ORDER-001");
  CHECK(received->symbol == "TEST");
  CHECK(received->order_qty == 100);
  // The price survived the round trip exactly. A double would not guarantee
  // this, which is why none is used.
  REQUIRE(received->price.has_value()); // a limit order: the price is present
  CHECK(received->price->to_string() == "10.00");
  CHECK(received->ord_type == faulthex::model::OrdType::Limit);

  // --- the acknowledgement ----------------------------------------------
  REQUIRE(fx.broker().acknowledge().has_value());
  REQUIRE(fx.client().wait_for(
      [&] { return fx.client().snapshot().order_status == OrdStatus::New; }, kEventTimeout));

  {
    const auto client = fx.client().snapshot();
    CHECK(client.executed_qty == 0);
    CHECK(client.leaves_qty == 100);
    CHECK(client.applied_execution_count == 0);      // an ack is not an execution
    CHECK(client.received_trade_report_count == 0);
    CHECK(fx.broker().snapshot().applied_execution_count == 0);
  }

  // --- the partial fill --------------------------------------------------
  REQUIRE(fx.broker().fill("TRADE-001", 40, Price::from_scaled(1000)).has_value());
  REQUIRE(fx.client().wait_applied(1, kEventTimeout));

  // --- both truths, derived separately -----------------------------------
  const auto broker = fx.broker().snapshot();
  CHECK(broker.executed_qty == 40);
  CHECK(broker.leaves_qty == 60);
  CHECK(broker.applied_execution_count == 1);
  CHECK(broker.unique_exec_ids == std::vector<std::string>{"TRADE-001"});

  const auto client = fx.client().snapshot();
  CHECK(client.executed_qty == 40);
  CHECK(client.leaves_qty == 60);
  CHECK(client.applied_execution_count == 1);
  CHECK(client.received_trade_report_count == 1);
  CHECK(client.unique_exec_ids == std::vector<std::string>{"TRADE-001"});
  CHECK(client.last_reported_cum_qty == 40);
  CHECK(client.order_status == OrdStatus::PartiallyFilled);
  CHECK(client.order_id == "BROKER-001");

  CHECK(fx.client().outcomes()
        == std::vector<ApplyOutcome>{ApplyOutcome::order_acknowledged, ApplyOutcome::trade_applied});

  // --- nothing went wrong quietly ---------------------------------------
  CHECK(fx.broker().errors().empty());
  CHECK(fx.client().errors().empty());
  CHECK(fx.observer().errors().empty());
}

TEST_CASE("every baseline message really crossed the relay", "[experiment][baseline]") {
  // The point of the topology: there is no path from client to broker that
  // avoids the proxy, so the relay's counters must account for the traffic.
  Experiment fx{"baseline-wire"};
  REQUIRE(fx.wait_logon());
  REQUIRE(fx.client().send_order(fixture_order()).has_value());
  REQUIRE(fx.broker().wait_order(kEventTimeout));
  REQUIRE(fx.broker().acknowledge().has_value());
  REQUIRE(fx.broker().fill("TRADE-001", 40, Price::from_scaled(1000)).has_value());
  REQUIRE(fx.client().wait_applied(1, kEventTimeout));

  const auto counters = fx.proxy().counters();
  // Logon in each direction, the order out, two reports back. Heartbeats may
  // add more, so these are lower bounds -- asserting an exact count would be
  // asserting the engine's admin timing, which the spec explicitly excludes.
  CHECK(counters.frames_observed >= 5);
  CHECK(counters.frames_forwarded >= 5);
  CHECK(fx.observer().observed_c2b() >= 2); // logon + order
  CHECK(fx.observer().observed_b2c() >= 3); // logon + ack + fill
  CHECK(fx.observer().forwarded_c2b() >= 2);
  CHECK(fx.observer().forwarded_b2c() >= 3);

  // No fault was armed, so nothing was suppressed and nothing was dropped.
  CHECK(counters.faults_injected == 0);
  CHECK(counters.frames_observed == counters.frames_forwarded);

  // One connection, still open: the baseline must not disconnect on its own,
  // or a later recovery test could not attribute a disconnect to the fault.
  CHECK(fx.observer().opened() == 1);
  CHECK(fx.observer().closed() == 0);
  CHECK(counters.connections_opened == 1);
}

TEST_CASE("the broker refuses an order that is not its fixture", "[experiment][baseline]") {
  // Stock dictionary validation is on and stays on. This checks the fixture's
  // own refusal, which is a business rule, not a FIX one: the message is
  // valid FIX 4.4 and is rejected for its contents.
  Experiment fx{"baseline-wrong-order"};
  REQUIRE(fx.wait_logon());

  auto wrong = fixture_order();
  wrong.order_qty = 250;
  REQUIRE(fx.client().send_order(wrong).has_value());
  REQUIRE(fx.broker().wait_order(kEventTimeout));

  const auto refused = fx.broker().acknowledge();
  REQUIRE_FALSE(refused.has_value());
  CHECK(refused.error().find("unsupported_order") != std::string::npos);

  // Refusing left no state behind, and sent nothing.
  CHECK_FALSE(fx.broker().snapshot().order_accepted);
  CHECK(fx.client().snapshot().applied_execution_count == 0);
  CHECK(fx.client().errors().empty());
}

TEST_CASE("the client and broker keep separate books", "[experiment][baseline]") {
  Experiment fx{"baseline-separate"};
  REQUIRE(fx.wait_logon());
  REQUIRE(fx.client().send_order(fixture_order()).has_value());
  REQUIRE(fx.broker().wait_order(kEventTimeout));
  REQUIRE(fx.broker().acknowledge().has_value());
  REQUIRE(fx.client().wait_for(
      [&] { return fx.client().snapshot().order_status == OrdStatus::New; }, kEventTimeout));

  // The broker records a trade but the report is only sent as part of fill();
  // between the two the books legitimately disagree, and the test asserts
  // that they can -- a harness where they could not would prove nothing.
  REQUIRE(fx.broker().fill("TRADE-001", 40, Price::from_scaled(1000)).has_value());
  CHECK(fx.broker().snapshot().executed_qty == 40);

  REQUIRE(fx.client().wait_applied(1, kEventTimeout));
  CHECK(fx.client().snapshot().executed_qty == 40);

  // A second execution on the broker is refused by the broker's own books,
  // not by anything the client said.
  const auto again = fx.broker().fill("TRADE-001", 40, Price::from_scaled(1000));
  REQUIRE_FALSE(again.has_value());
  CHECK(again.error().find("conflicting_execution") != std::string::npos);
  CHECK(fx.broker().snapshot().executed_qty == 40);
  CHECK(fx.client().snapshot().executed_qty == 40);
}
