#pragma once

// The experiment's judgements, as functions of their inputs and nothing else.
//
// Each returns what it found rather than a formatted check, so that the same
// judgement can be exercised against a written-down sequence of events or a
// pair of made-up snapshots -- no sockets, no engines, no scenario. The
// runner turns these into checklist entries and owns their ids; it does not
// own the reasoning.

#include "evidence.hpp"

#include "faulthex/model/ledger.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace faulthex::experiment {

/// One judgement: whether it held, what was seen, and which events say so.
struct Finding {
  bool held{};
  std::string observed;
  std::vector<std::uint64_t> evidence;
};

// ---------------------------------------------------------------------------
// What the two ledgers say about each other
// ---------------------------------------------------------------------------

/// Six separate statements, deliberately not one.
///
/// Comparing quantities alone leaves every divergence that keeps the numbers
/// intact invisible: a client that rolled its status back, that lost the
/// broker's order id, that applied an execution the broker never recorded, or
/// that counted one execution twice under a single identity. Each of these is
/// a position the two sides derived separately, so none of them is the same
/// question asked twice.
///
/// What is deliberately absent is `executed + leaves == original` on either
/// side. Both ledgers compute `leaves` by subtracting, so the equation is
/// arithmetic rather than evidence, and a check that cannot fail is a check
/// that teaches a reader to skim. It is pinned where it means something --
/// as a property of the ledger types, in the unit tests.
struct LedgerAgreement {
  Finding quantities;
  Finding order_identity;
  Finding order_status;
  Finding execution_ids;
  /// The counterparty's claimed running total against the client's own sum.
  /// The only check in this set whose two sides come from different places:
  /// one is CumQty off the wire, the other is LastQty accumulated locally.
  Finding client_claim;
  /// One applied execution per execution identity. The injected defect in
  /// the buggy client is exactly this equality failing.
  Finding client_accounting;
};

[[nodiscard]] LedgerAgreement compare_ledgers(
    const model::BrokerSnapshot &broker, const model::ClientSnapshot &client);

/// Every frame the relay decoded was written downstream, on a connection that
/// stayed up. For the scenarios that expect nothing to go wrong.
[[nodiscard]] Finding evaluate_transport_intact(const std::vector<Evidence::Record> &records);

} // namespace faulthex::experiment
