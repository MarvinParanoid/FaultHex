#pragma once

// The two independent state models of the M0 experiment.
//
// They do not share a base class, a mutex or a field. The whole point of the
// experiment is that broker truth and client truth can disagree, so anything
// that made them agree by construction would make the oracle worthless.

#include "faulthex/model/order.hpp"

#include <cstddef>
#include <expected>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace faulthex::model {

/// What the broker fixture believes happened. Owned copy; safe to hand across
/// threads.
struct BrokerSnapshot {
  bool order_accepted{};
  std::string cl_ord_id;
  std::string order_id;
  std::string symbol;
  Quantity original_qty{};
  Quantity executed_qty{};
  Quantity leaves_qty{};
  /// Executions actually recorded. Retransmitting a report must not move this.
  std::size_t applied_execution_count{};
  std::vector<std::string> unique_exec_ids;
  OrdStatus order_status{OrdStatus::PendingNew};
  Quantity last_reported_cum_qty{};

  /// Compared whole, so that "the refusal changed nothing" is one
  /// assertion rather than a list that a new field can quietly fall out of.
  friend bool operator==(const BrokerSnapshot &, const BrokerSnapshot &) = default;
};

/// What the client application believes happened. Same fields, separately
/// derived -- the experiment compares them rather than deriving one from the
/// other.
struct ClientSnapshot {
  bool order_sent{};
  std::string cl_ord_id;
  std::string order_id;
  std::string symbol;
  Quantity original_qty{};
  Quantity executed_qty{};
  Quantity leaves_qty{};
  /// Executions applied to the quantity. For a correct client this equals
  /// unique_exec_ids.size(); for the buggy one it deliberately does not.
  std::size_t applied_execution_count{};
  /// Trade reports delivered by the engine, duplicates included. A wire-level
  /// count, kept separate so "received twice" and "applied twice" stay
  /// distinguishable.
  std::size_t received_trade_report_count{};
  std::vector<std::string> unique_exec_ids;
  OrdStatus order_status{OrdStatus::PendingNew};
  /// The running total the counterparty claimed, never used as our own.
  Quantity last_reported_cum_qty{};

  /// Compared whole, so that "the refusal changed nothing" is one
  /// assertion rather than a list that a new field can quietly fall out of.
  friend bool operator==(const ClientSnapshot &, const ClientSnapshot &) = default;
};

/// The single synthetic order the M0 fixture is built around.
struct FixtureOrder {
  std::string cl_ord_id{"CLIENT-ORDER-001"};
  std::string order_id{"BROKER-001"};
  std::string symbol{"TEST"};
  Side side{Side::Buy};
  Quantity order_qty{100};
  Price price{Price::from_scaled(1000)}; // 10.00
};

/// Broker-side truth: the authoritative record of what was executed.
///
/// Exactly one trade is ever recorded. Producing another report for that same
/// trade -- which is what a FIX session retransmission does -- does not touch
/// this state, and that asymmetry is what the recovery experiment rests on.
class BrokerLedger {
public:
  explicit BrokerLedger(FixtureOrder fixture = {});

  BrokerLedger(const BrokerLedger &) = delete;
  BrokerLedger &operator=(const BrokerLedger &) = delete;

  /// Accepts the one order this fixture knows and returns the acknowledgement
  /// to send. Anything else is rejected explicitly rather than tolerated.
  [[nodiscard]] std::expected<ExecutionReport, LedgerError> accept(const NewOrder &order);

  /// Records one execution and returns the report for it.
  [[nodiscard]] std::expected<ExecutionReport, LedgerError>
  record_trade(std::string exec_id, Quantity last_qty, Price last_px);

  /// Hands back a report the broker has already issued, so it can be sent a
  /// second time as a fresh application message.
  ///
  /// This is a *business* duplicate, not a session retransmission: the report
  /// carries the same execution identity and no PossDupFlag, and it travels
  /// under a new MsgSeqNum. The client's FIX engine therefore has no session
  /// reason to filter it, and whether the execution is counted once or twice
  /// is decided by the application alone -- which is the only place the
  /// experiment can honestly measure it.
  ///
  /// Reissuing changes nothing here. The broker's own count of what was
  /// executed is unmoved by how many times it described it.
  [[nodiscard]] std::expected<ExecutionReport, LedgerError>
  reissue(const std::string &exec_id) const;

  [[nodiscard]] BrokerSnapshot snapshot() const;

private:
  mutable std::mutex mutex_;
  FixtureOrder fixture_;
  BrokerSnapshot state_;
  /// Every report this broker has issued, by execution identity, so a
  /// reissue repeats what was actually said rather than rebuilding it.
  std::map<std::string, ExecutionReport> issued_;
};

/// Whether the client fixture deduplicates executions.
enum class ClientMode : std::uint8_t {
  /// Applies each execution identity exactly once.
  Healthy,
  /// Deliberately omits the dedup check, and only that. It still derives
  /// quantity from LastQty rather than overwriting its total with the reported
  /// CumQty -- a client that assigned CumQty would accidentally produce the
  /// right answer and the negative control would prove nothing.
  Buggy,
};

/// What applying a report did.
enum class ApplyOutcome : std::uint8_t {
  order_acknowledged,
  trade_applied,
  duplicate_ignored, ///< a known execution identity, dropped by the dedup check
};

[[nodiscard]] std::string_view to_string(ClientMode mode) noexcept;
[[nodiscard]] std::string_view to_string(ApplyOutcome outcome) noexcept;

/// Client-side truth: what the application actually did with what it received.
///
/// Reaching this class means the FIX engine delivered a message. That is not
/// the same as the application having recorded it, which is precisely the gap
/// the experiment measures -- so the oracle reads this ledger, never the
/// engine's callbacks.
class ClientLedger {
public:
  explicit ClientLedger(ClientMode mode = ClientMode::Healthy);

  ClientLedger(const ClientLedger &) = delete;
  ClientLedger &operator=(const ClientLedger &) = delete;

  [[nodiscard]] ClientMode mode() const noexcept { return mode_; }

  /// Records that the application sent an order. Until this happens any report
  /// is for an order we never placed, which is an error, not a new order.
  void record_sent_order(const NewOrder &order);

  [[nodiscard]] std::expected<ApplyOutcome, LedgerError> apply(const ExecutionReport &report);

  [[nodiscard]] ClientSnapshot snapshot() const;

private:
  mutable std::mutex mutex_;
  ClientMode mode_;
  ClientSnapshot state_;
  /// Every execution identity seen, with the content it carried, so a second
  /// report that disagrees is an error rather than a silent skip.
  std::map<std::string, ExecutionReport> seen_;
};

} // namespace faulthex::model
