#pragma once

// The experiment's judgements, as functions of their inputs and nothing else.
//
// Each returns what it found rather than a formatted check, so that the same
// judgement can be exercised against a written-down sequence of events or a
// pair of made-up snapshots -- no sockets, no engines, no scenario. The
// runner turns these into checklist entries and owns their ids; it does not
// own the reasoning.

#include "evidence.hpp"

#include "faulthex/experiment/scenario.hpp"
#include "faulthex/model/ledger.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace faulthex::experiment {

/// Missing evidence outranks a violated invariant, always.
///
/// A run that could not establish what happened has not proved a violation,
/// however suggestive its numbers are. Reporting it as FAIL would be the
/// false positive this project exists to avoid -- and the ordering has to
/// hold for every checklist, not just the ones the three M0 scenarios can
/// produce, which is why it is a function of a vector of checks and nothing
/// else.
[[nodiscard]] Status classify(const std::vector<Check> &checks) noexcept;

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

// ---------------------------------------------------------------------------
// Recovery: the chain from the suppressed original to the applied replay
// ---------------------------------------------------------------------------

/// Each link is established against the one before it, by event id.
///
/// Event ids are allocated under the journal's lock, so they order
/// observations exactly. That is weaker than ordering *events*, and the
/// difference is respected here: a link is only asserted where the network
/// already guarantees it. The client cannot ask for a gap on a connection
/// that does not exist yet; the broker cannot answer a request it has not
/// received. Those are facts about TCP and about FIX, not about scheduling,
/// and they are the only orderings this function relies on.
///
/// In particular, *which* connection carries the recovery is not assumed. A
/// QuickFIX initiator may open a connection and drop it before sending
/// anything, so coming back can take more than one attempt; the connection
/// that matters is the one the ResendRequest arrives on, and it is found
/// rather than guessed.
struct RecoveryEvidence {
  /// The frame the fault took, and the connection it took it from. Zero when
  /// no suppression was found, which is also when every link below is empty.
  std::uint64_t lost_seq{};
  std::uint64_t lost_connection{};

  Finding suppressed_the_original;
  Finding nothing_was_written;
  Finding session_reconnected;
  Finding resend_requested;
  Finding native_replay_is_well_formed;
  Finding replay_was_delivered;
};

/// `after_end` as for evaluate_only_expected_disruption below: the chain is
/// found among `records` alone, and only the replay's own ending may come from
/// after the end.
[[nodiscard]] RecoveryEvidence evaluate_recovery(
    const std::vector<Evidence::Record> &records, std::string_view exec_id,
    std::uint64_t cum_qty, const std::vector<Evidence::Record> &after_end = {});

// ---------------------------------------------------------------------------
// Delivery of one execution report
// ---------------------------------------------------------------------------

/// The ExecutionReport `exec_id` was written by the relay to the client exactly
/// once.
///
/// A report written during the scenario counts, as it always has. So does one
/// the relay decoded during the scenario and wrote after it ended: the client
/// can read the bytes and apply the report before the relay's own thread
/// records that its write completed, and the runner ends the scenario as soon
/// as the client has applied it (W01). That late write is read from
/// `after_end`, under the same rule as the transport checks: it must be the
/// one ending of a frame decoded during the scenario. A frame decoded after
/// the end, a write that failed or was abandoned, a frame with two endings and
/// an ending two frames could claim do not count.
[[nodiscard]] Finding evaluate_execution_delivered(
    const std::vector<Evidence::Record> &records, std::string_view exec_id,
    const std::vector<Evidence::Record> &after_end = {});

// ---------------------------------------------------------------------------
// Transport
// ---------------------------------------------------------------------------

/// Every frame the relay decoded was written downstream, on a connection that
/// stayed up. For the scenarios that expect nothing to go wrong.
/// `after_end` as for evaluate_only_expected_disruption below.
[[nodiscard]] Finding evaluate_transport_intact(
    const std::vector<Evidence::Record> &records,
    const std::vector<Evidence::Record> &after_end = {});

/// The recovery scenario's version: one disruption, the injected one, and
/// nothing else.
///
/// Recovery cannot use `transport_intact` -- it tears a connection down on
/// purpose -- and until now it checked no transport property at all. An extra
/// relay error, an abandoned frame or a second close for an unrelated reason
/// would have passed unmentioned, and the run would still have been read as a
/// clean recovery. The accounting identity `observed == forwarded +
/// suppressed` is the load-bearing part: it says no decoded frame went
/// missing, whatever else happened.
///
/// `after_end` are the events recorded after the scenario ended. They are read
/// for one thing only: the ending of a frame that was decoded before the end
/// and written after it. Everything else in them is the runner's teardown.
///
/// Both transport checks hold each frame decoded during the scenario to
/// exactly one ending, wherever it was recorded. A frame with none, a frame
/// with two -- alike or contradicting, in either order -- and an ending that
/// more than one decoded frame could claim all leave the check unheld: the
/// evidence no longer says what became of that frame.
[[nodiscard]] Finding evaluate_only_expected_disruption(
    const std::vector<Evidence::Record> &records,
    const std::vector<Evidence::Record> &after_end = {});

} // namespace faulthex::experiment
