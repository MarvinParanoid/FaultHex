#pragma once

// The two independent state models of the M0 experiment.
//
// They do not share a base class, a mutex or a field. The whole point of the
// experiment is that broker truth and client truth can disagree, so anything
// that made them agree by construction would make the oracle worthless.
//
// Three rules hold on both sides, and the checks in the experiment lean on
// all three:
//
//   * Nothing moves until a report is accepted. A report that is refused, or
//     recognised as a repeat of one already accepted, leaves the snapshot
//     exactly as it was -- the delivery counter below excepted, which is
//     about the wire and not about the position.
//   * An identity, once spent, means one thing. The broker will not issue two
//     reports under one ExecID; the client will not accept two different
//     stories under one.
//   * The position only moves forward. A report that describes an older state
//     of the order -- a late acknowledgement, above all -- does not roll it
//     back.
//
// Both ledgers model the order up to and including the execution that fills
// it. Filled is terminal: a new execution against a filled order is refused
// as order_closed, while repeats of reports already accepted are still
// recognised as repeats first -- an identity question is answered before a
// state question, so a replay of the closing fill is a duplicate, not an
// error. See deviation C26 (revised in P1.1).

#include "faulthex/model/order.hpp"

#include <cstddef>
#include <expected>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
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
  /// Exact sum of LastQty * LastPx over recorded executions; AvgPx is
  /// derived from it, never accumulated from a rounded average.
  Notional executed_cost{};

  /// Compared whole, so that "the refusal changed nothing" is one
  /// assertion rather than a list that a new field can quietly fall out of.
  friend bool operator==(const BrokerSnapshot &, const BrokerSnapshot &) = default;
};

/// One accepted set of terms of a book order (M1.2): the original order, then
/// every replace the broker accepted, in order.
struct OrderVersion {
  std::string cl_ord_id;
  Quantity order_qty{};
  std::optional<Price> price;
  /// ExecID of the Replaced report that accepted it; empty for the original.
  std::string exec_id;

  friend bool operator==(const OrderVersion &, const OrderVersion &) = default;
};

/// What a client asked of an order (M1.2).
enum class RequestKind : std::uint8_t {
  cancel,  ///< OrderCancelRequest (35=F)
  replace, ///< OrderCancelReplaceRequest (35=G)
};
[[nodiscard]] std::string_view to_string(RequestKind kind) noexcept;

/// The one request of an order the broker has taken and not yet answered
/// (M1.2). FaultHex keeps at most one per order.
struct OpenRequest {
  RequestKind kind{RequestKind::cancel};
  std::string cl_ord_id;      ///< the request's own ClOrdID
  Quantity order_qty{};       ///< replace: the new total quantity, as received
  std::optional<Price> price; ///< replace: the new limit, as received
  /// A Pending Cancel or Pending Replace report was sent: from then on the
  /// order's reports say 39=6 or 39=E until the request is answered.
  bool acknowledged{};

  friend bool operator==(const OpenRequest &, const OpenRequest &) = default;
};

/// One order of the scenario profile's book (M1.1). Owned copy.
struct BookOrder {
  std::string order_id;
  std::string cl_ord_id;
  std::string symbol;
  Side side{Side::Buy};
  OrdType ord_type{OrdType::Limit};
  std::optional<Price> price;
  Quantity order_qty{};
  Quantity cum_qty{};
  Quantity leaves_qty{};
  /// Exact sum of LastQty * LastPx; AvgPx is derived from it.
  Notional executed_cost{};
  /// 0.000000 until the first execution.
  PriceE6 avg_px6;
  OrdStatus status{OrdStatus::PendingNew};
  /// Trade reports recorded; a repeat or a refusal never moves it.
  std::size_t executions{};
  /// Every ExecID issued for this order, in issue order.
  std::vector<std::string> exec_ids;
  /// M1.2. Every accepted set of terms; `cl_ord_id`, `order_qty` and `price`
  /// above are the last one's, except that a cancel on request moves
  /// `cl_ord_id` to the request's ClOrdID without adding a version.
  std::vector<OrderVersion> versions;
  /// M1.2. The request taken and not yet answered, if any.
  std::optional<OpenRequest> request;

  friend bool operator==(const BookOrder &, const BookOrder &) = default;
};

/// Whether the order goes or went by this ClOrdID: its current one, one of an
/// accepted version, or that of its open request.
[[nodiscard]] bool goes_by(const BookOrder &order, std::string_view cl_ord_id) noexcept;

/// The OrdStatus a report about `order` carries (M1.2): Pending Cancel or
/// Pending Replace while an acknowledged request is open -- whatever the
/// base status, even Filled (FIX 4.4 Vol 4, B.1.c) -- and the base status
/// otherwise.
[[nodiscard]] OrdStatus wire_status(const BookOrder &order) noexcept;

/// What the broker answers when it refuses a client's request: the facts an
/// OrderCancelReject (35=9) carries. No ExecID: it is not an ExecutionReport.
struct RequestRefusal {
  std::string order_id;
  RequestKind kind{RequestKind::cancel};
  std::string cl_ord_id;      ///< 11: the request's
  std::string orig_cl_ord_id; ///< 41: the order's current ClOrdID
  OrdStatus ord_status{};     ///< 39: after the request is withdrawn

  friend bool operator==(const RequestRefusal &, const RequestRefusal &) = default;
};

/// The whole book, in the order the orders were opened.
struct BookSnapshot {
  std::vector<BookOrder> orders;

  friend bool operator==(const BookSnapshot &, const BookSnapshot &) = default;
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
  /// Trade reports delivered by the engine for this order: all of them,
  /// duplicates and reports the ledger went on to refuse included. A
  /// wire-level count, moved before any judgement about the report, and kept
  /// separate so that "received twice", "applied twice" and "refused twice"
  /// stay three different things. No business total ever reads it.
  std::size_t received_trade_report_count{};
  std::vector<std::string> unique_exec_ids;
  OrdStatus order_status{OrdStatus::PendingNew};
  /// The running total the counterparty claimed, never used as our own.
  ///
  /// Specifically: the CumQty of the last report this ledger *accepted*. A
  /// refused report does not move it, a repeat does not move it, and a late
  /// acknowledgement arriving after an execution does not move it either --
  /// all three would otherwise replace a current claim with a stale or
  /// invented one, and `client.reported_cum_qty_agrees` compares this against
  /// the client's own LastQty sum.
  Quantity last_reported_cum_qty{};
  /// The client's own exact sum of LastQty * LastPx over the executions it
  /// applied, accumulated the same way as executed_qty: from the execution
  /// fields, never from the counterparty's AvgPx.
  Notional executed_cost{};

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
  Price price{Price::from_scaled(1000)}; // 10.00, a limit
};

/// What the broker calls the order it accepts, and its acknowledgement.
struct OrderIdentity {
  std::string order_id;    ///< 37 on every report about the order
  std::string ack_exec_id; ///< 17 of the acknowledgement
};

/// Decides whether an order may be accepted at all. Called under the
/// ledger's lock with the order as received, before anything moves; a
/// refusal is returned as is. This is policy -- which orders a broker is
/// willing to take -- and it is kept apart from the bookkeeping, which is
/// the same whatever the policy.
using OrderAdmission = std::function<std::expected<void, LedgerError>(const NewOrder &)>;

/// Broker-side truth: the authoritative record of what was executed.
///
/// Each execution is recorded once. Producing another report for that same
/// trade -- which is what a FIX session retransmission does -- does not touch
/// this state, and that asymmetry is what the recovery experiment rests on.
class BrokerLedger {
public:
  /// The M0 demo broker: admits exactly the fixture order and nothing else.
  explicit BrokerLedger(FixtureOrder fixture = {});
  /// A broker with its own admission rule, used by `serve`. The ledger's
  /// invariants are the same either way; only the question "may this order
  /// be accepted" differs.
  BrokerLedger(OrderIdentity identity, OrderAdmission admission);

  /// The scenario profile's broker (M1.1): any number of orders, each with
  /// its own state, Buy and Sell, and the terminal outcomes Rejected,
  /// Canceled and Expired besides Filled. Same identity register, same
  /// rules: nothing moves unless the whole action is valid, an identity is
  /// spent once, and a terminal order executes nothing more. Whether an order
  /// is wanted at all is the scenario's question, not the ledger's.
  struct Book {};
  explicit BrokerLedger(Book);

  BrokerLedger(const BrokerLedger &) = delete;
  BrokerLedger &operator=(const BrokerLedger &) = delete;

  /// Accepts an order the admission rule allows, and returns the
  /// acknowledgement to send. Anything else is rejected explicitly rather
  /// than tolerated, and so is any order after the first.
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

  // --- Book (scenario profile). On a ledger not built with Book these fail
  // as unsupported_order, and the single-order calls above fail on a book.

  /// Registers a received order under `order_id`, status PendingNew, nothing
  /// reported. ClOrdID and OrderID must be new; qty in 1..10^12.
  [[nodiscard]] std::expected<void, LedgerError> open(const NewOrder &order, std::string order_id);
  /// PendingNew -> New.
  [[nodiscard]] std::expected<ExecutionReport, LedgerError> acknowledge(const std::string &order_id,
                                                                       std::string exec_id);
  /// New | PartiallyFilled -> PartiallyFilled | Filled.
  [[nodiscard]] std::expected<ExecutionReport, LedgerError> execute(const std::string &order_id, std::string exec_id,
                                                                   Quantity last_qty, Price last_px);
  /// PendingNew -> Rejected; CumQty, LeavesQty and AvgPx 0.
  [[nodiscard]] std::expected<ExecutionReport, LedgerError> reject(const std::string &order_id, std::string exec_id,
                                                                  int ord_rej_reason, std::string text);
  /// New | PartiallyFilled -> Canceled; executed quantity and AvgPx kept, LeavesQty 0.
  [[nodiscard]] std::expected<ExecutionReport, LedgerError> cancel(const std::string &order_id, std::string exec_id,
                                                                  std::string text);
  /// New | PartiallyFilled -> Expired; as cancel.
  [[nodiscard]] std::expected<ExecutionReport, LedgerError> expire(const std::string &order_id,
                                                                  std::string exec_id);
  // --- Client requests (M1.2). The order's terms change only on Replaced;
  // until then every report, trades included, carries the terms in force.

  /// Takes a request: the order must be New or PartiallyFilled with none
  /// open. Nothing is reported.
  [[nodiscard]] std::expected<void, LedgerError> open_request(const std::string &order_id, OpenRequest request);
  /// Reports the open request as pending: 150=6/39=6 or 150=E/39=E, with
  /// ClOrdID the request's and OrigClOrdID the order's.
  [[nodiscard]] std::expected<ExecutionReport, LedgerError> acknowledge_request(const std::string &order_id,
                                                                               std::string exec_id);
  /// Cancels the order as requested: Canceled, LeavesQty 0, executions kept.
  /// Needs an open cancel request and something left to cancel.
  [[nodiscard]] std::expected<ExecutionReport, LedgerError> accept_cancel(const std::string &order_id,
                                                                         std::string exec_id);
  /// Replaces the order's terms with the request's: the new OrderQty is the
  /// requested total, or CumQty if that is more (FIX 4.4 Vol 4, C.3.c);
  /// LeavesQty follows; the price is the request's. Executions and AvgPx are
  /// kept. Needs an open replace request and something left working.
  [[nodiscard]] std::expected<ExecutionReport, LedgerError> accept_replace(const std::string &order_id,
                                                                          std::string exec_id);
  /// Withdraws the open request and says what the refusal reports. The
  /// order's terms and ClOrdID are as before the request.
  [[nodiscard]] std::expected<RequestRefusal, LedgerError> refuse_request(const std::string &order_id);

  [[nodiscard]] BookSnapshot book() const;

private:
  /// Under the lock: the book order, or an error.
  std::expected<BookOrder *, LedgerError> book_order(const std::string &order_id);
  /// Under the lock: spends the identity in `report` and commits `next`.
  std::expected<ExecutionReport, LedgerError> commit(BookOrder &order, BookOrder next, ExecutionReport report);
  /// Shared by cancel and expire.
  std::expected<ExecutionReport, LedgerError> close_open(const std::string &order_id, std::string exec_id,
                                                         ExecType type, std::string text);

  bool book_mode_{};
  std::vector<BookOrder> book_;

  mutable std::mutex mutex_;
  OrderIdentity identity_;
  OrderAdmission admission_;
  BrokerSnapshot state_;
  /// The order as accepted: side and quantity on every later report come
  /// from here, never from a fixture.
  NewOrder order_;
  /// Every report this broker has issued, by execution identity, so a
  /// reissue repeats what was actually said rather than rebuilding it.
  ///
  /// It is also the register of spent identities, and the only one: both the
  /// acknowledgement and the executions live here, and an identity already in
  /// it cannot be spent again. `unique_exec_ids` in the snapshot is the trade
  /// subset of it, written in the same commit block under the same lock.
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
  /// Every execution identity this ledger *accepted*, with the content it
  /// carried, so a second report that disagrees is an error rather than a
  /// silent skip.
  ///
  /// Accepted, and not merely seen: a report that was refused never spent its
  /// identity, so a corrected report sent under the same ExecID is a first
  /// acceptance rather than a conflict. Remembering refused identities would
  /// let one malformed message permanently bar the correct execution behind
  /// it, which is a violation this harness would have manufactured itself.
  std::map<std::string, ExecutionReport> seen_;
};

} // namespace faulthex::model
