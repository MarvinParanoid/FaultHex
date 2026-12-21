// M0.8 -- the experiment's judgements, exercised without an experiment.
//
// `compare_ledgers` is a function of two snapshots, so the divergences it
// has to notice can be written down directly -- including the ones no M0
// scenario can produce, which is most of them.

#include "experiment/checks.hpp"

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

using faulthex::experiment::compare_ledgers;
using faulthex::model::BrokerSnapshot;
using faulthex::model::ClientSnapshot;
using faulthex::model::OrdStatus;

namespace {

constexpr const char *kExecId = "TRADE-001";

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
