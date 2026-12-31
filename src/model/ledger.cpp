#include "faulthex/model/ledger.hpp"

#include <algorithm>
#include <format>
#include <limits>
#include <string>
#include <utility>

namespace faulthex::model {
namespace {

std::unexpected<LedgerError> fail(LedgerErrorKind kind, std::string detail) {
  return std::unexpected(LedgerError{.kind = kind, .detail = std::move(detail)});
}

/// Addition that refuses to wrap. Quantities come off the wire, and an
/// overflowed total would be a plausible-looking number with no basis.
std::expected<Quantity, LedgerError> checked_add(Quantity a, Quantity b) {
  constexpr Quantity max = std::numeric_limits<Quantity>::max();
  constexpr Quantity min = std::numeric_limits<Quantity>::min();
  if ((b > 0 && a > max - b) || (b < 0 && a < min - b)) {
    return fail(LedgerErrorKind::quantity_out_of_bounds, std::format("{} + {} overflows", a, b));
  }
  return a + b;
}

/// The running cost plus LastQty * LastPx, refusing any step that does not
/// fit. Kept exact: the average is derived from this total, never the total
/// from an average.
std::expected<Notional, LedgerError> add_cost(Notional cost, Quantity qty, Price px) {
  const auto step = notional(qty, px);
  if (!step) {
    return fail(LedgerErrorKind::quantity_out_of_bounds,
                std::format("{} @ {} does not fit the cost range", qty, px.to_string()));
  }
  const auto total = checked_add(cost, *step);
  if (!total) {
    return fail(LedgerErrorKind::quantity_out_of_bounds,
                std::format("cost {} + {} overflows", cost, *step));
  }
  return *total;
}

/// Two reports describe the same execution only if every business field
/// agrees. Session-level differences -- PossDupFlag above all -- are expected
/// on a retransmission and are excluded deliberately: a replayed report must
/// compare equal to the original it replays, or recovery would look like a
/// conflict.
bool same_execution(const ExecutionReport &a, const ExecutionReport &b) noexcept {
  return a.order_id == b.order_id && a.cl_ord_id == b.cl_ord_id && a.exec_id == b.exec_id
      && a.exec_type == b.exec_type && a.ord_status == b.ord_status && a.order_qty == b.order_qty
      && a.last_qty == b.last_qty && a.last_px == b.last_px && a.cum_qty == b.cum_qty
      && a.leaves_qty == b.leaves_qty && a.avg_px == b.avg_px && a.symbol == b.symbol
      && a.side == b.side && a.avg_px6 == b.avg_px6 && a.price == b.price
      && a.ord_rej_reason == b.ord_rej_reason && a.text == b.text;
}

} // namespace

std::string_view to_string(RequestKind kind) noexcept {
  return kind == RequestKind::cancel ? "cancel" : "replace";
}

bool goes_by(const BookOrder &order, std::string_view cl_ord_id) noexcept {
  return order.cl_ord_id == cl_ord_id || (order.request && order.request->cl_ord_id == cl_ord_id)
         || std::ranges::any_of(order.versions, [&](const OrderVersion &v) { return v.cl_ord_id == cl_ord_id; });
}

OrdStatus wire_status(const BookOrder &order) noexcept {
  if (order.request && order.request->acknowledged) {
    return order.request->kind == RequestKind::cancel ? OrdStatus::PendingCancel : OrdStatus::PendingReplace;
  }
  return order.status;
}

std::string_view to_string(ClientMode mode) noexcept {
  switch (mode) {
  case ClientMode::Healthy: return "healthy";
  case ClientMode::Buggy:   return "buggy";
  }
  return "unknown";
}

std::string_view to_string(ApplyOutcome outcome) noexcept {
  switch (outcome) {
  case ApplyOutcome::order_acknowledged: return "order_acknowledged";
  case ApplyOutcome::trade_applied:      return "trade_applied";
  case ApplyOutcome::duplicate_ignored:  return "duplicate_ignored";
  }
  return "unknown";
}

// ---------------------------------------------------------------------------
// BrokerLedger
// ---------------------------------------------------------------------------

namespace {

std::string describe(const NewOrder &order) {
  return std::format(
      "{} {} {} {} qty {} @ {}", order.cl_ord_id, order.symbol, to_string(order.side),
      to_string(order.ord_type), order.order_qty,
      order.price ? order.price->to_string() : std::string{"(no price)"});
}

/// The M0 rule: exactly the fixture order. Anything else is refused loudly
/// rather than half-handled, so a test that drifts off the fixture fails
/// instead of quietly measuring something else.
OrderAdmission fixture_admission(const FixtureOrder &fixture) {
  NewOrder expected{
      .cl_ord_id = fixture.cl_ord_id,
      .symbol = fixture.symbol,
      .side = fixture.side,
      .order_qty = fixture.order_qty,
      .price = fixture.price,
      .ord_type = OrdType::Limit,
      .time_in_force = std::nullopt,
      .exec_inst = std::nullopt,
  };
  return [expected = std::move(expected)](const NewOrder &order)
             -> std::expected<void, LedgerError> {
    if (order.cl_ord_id != expected.cl_ord_id || order.symbol != expected.symbol
        || order.side != expected.side || order.order_qty != expected.order_qty
        || order.price != expected.price || order.ord_type != expected.ord_type) {
      return fail(LedgerErrorKind::unsupported_order,
                  std::format("expected {}, got {}", describe(expected), describe(order)));
    }
    return {};
  };
}

} // namespace

BrokerLedger::BrokerLedger(FixtureOrder fixture)
    : BrokerLedger(OrderIdentity{.order_id = fixture.order_id, .ack_exec_id = "ACK-001"},
                   fixture_admission(fixture)) {}

BrokerLedger::BrokerLedger(OrderIdentity identity, OrderAdmission admission)
    : identity_(std::move(identity)),
      admission_(std::move(admission)) {}

BrokerLedger::BrokerLedger(Book) : book_mode_(true) {}

std::expected<ExecutionReport, LedgerError> BrokerLedger::accept(const NewOrder &order) {
  const std::lock_guard lock(mutex_);
  if (book_mode_) {
    return fail(LedgerErrorKind::unsupported_order, "a book ledger opens orders with open()");
  }
  if (state_.order_accepted) {
    return fail(
        LedgerErrorKind::duplicate_order,
        std::format("already holding {}", state_.cl_ord_id));
  }
  // Admission first, then the ledger's own floor, which no admission rule
  // can lower: an order it could not account for is refused whoever let it
  // through.
  if (!admission_) {
    return fail(LedgerErrorKind::unsupported_order, "no admission rule");
  }
  if (auto admitted = admission_(order); !admitted) {
    return std::unexpected(std::move(admitted.error()));
  }
  if (order.cl_ord_id.empty() || order.symbol.empty()) {
    return fail(LedgerErrorKind::unsupported_order, "ClOrdID and Symbol must not be empty");
  }
  if (order.order_qty <= 0) {
    return fail(LedgerErrorKind::quantity_out_of_bounds,
                std::format("order quantity {} is not positive", order.order_qty));
  }

  const ExecutionReport acknowledgement{
      .order_id = identity_.order_id,
      .cl_ord_id = order.cl_ord_id,
      .exec_id = identity_.ack_exec_id,
      .exec_type = ExecType::New,
      .ord_status = OrdStatus::New,
      .order_qty = order.order_qty,
      .last_qty = std::nullopt,
      .last_px = std::nullopt,
      .cum_qty = 0,
      .leaves_qty = order.order_qty,
      .avg_px = Price{},
      .symbol = order.symbol,
      .side = order.side,
      .poss_dup = false,
      .avg_px6 = std::nullopt,
      .price = std::nullopt,
      .ord_rej_reason = std::nullopt,
      .text = {},
  };
  // `issued_` is the register of execution identities this broker has spent,
  // and it is the only one: the report goes on the books before the books
  // move, so a refused identity leaves no state behind it.
  if (!issued_.emplace(acknowledgement.exec_id, acknowledgement).second) {
    return fail(
        LedgerErrorKind::conflicting_execution,
        std::format("{} has already been issued", acknowledgement.exec_id));
  }

  order_ = order;
  state_.order_accepted = true;
  state_.cl_ord_id = order.cl_ord_id;
  state_.order_id = identity_.order_id;
  state_.symbol = order.symbol;
  state_.original_qty = order.order_qty;
  state_.executed_qty = 0;
  state_.leaves_qty = order.order_qty;
  state_.order_status = OrdStatus::New;
  state_.last_reported_cum_qty = 0;
  return acknowledgement;
}

std::expected<ExecutionReport, LedgerError>
BrokerLedger::record_trade(std::string exec_id, Quantity last_qty, Price last_px) {
  const std::lock_guard lock(mutex_);
  if (book_mode_) {
    return fail(LedgerErrorKind::unsupported_order, "a book ledger executes with execute()");
  }
  if (!state_.order_accepted) {
    return fail(LedgerErrorKind::unknown_order, "no order has been accepted");
  }
  if (last_qty <= 0) {
    return fail(
        LedgerErrorKind::quantity_out_of_bounds, std::format("last_qty {} is not positive", last_qty));
  }
  // Against `issued_`, not against the trade list. An ExecID identifies a
  // report, and the acknowledgement is a report: checking only the executions
  // let `ACK-001` be spent twice, leaving `reissue` to hand back the
  // acknowledgement for an execution that the snapshot said had happened.
  if (issued_.contains(exec_id)) {
    return fail(LedgerErrorKind::conflicting_execution, std::format("{} already issued", exec_id));
  }
  // After the identity check, so that the identity rule reads the same on a
  // closed order as on an open one. Filled is terminal: there is nothing left
  // to execute, and corrections are not modelled.
  if (state_.order_status == OrdStatus::Filled) {
    return fail(
        LedgerErrorKind::order_closed,
        std::format("{} is filled; execution {} has nothing to execute", state_.order_id, exec_id));
  }

  const auto executed = checked_add(state_.executed_qty, last_qty);
  if (!executed) {
    return std::unexpected(executed.error());
  }
  if (*executed > state_.original_qty) {
    return fail(
        LedgerErrorKind::quantity_out_of_bounds,
        std::format("executing {} would exceed the ordered {}", *executed, state_.original_qty));
  }
  const auto cost = add_cost(state_.executed_cost, last_qty, last_px);
  if (!cost) {
    return std::unexpected(cost.error());
  }
  const auto avg_px = average_price(*cost, *executed);
  if (!avg_px) {
    return fail(LedgerErrorKind::quantity_out_of_bounds,
                std::format("no average price for {} over {}", *cost, *executed));
  }

  const Quantity leaves = state_.original_qty - *executed;
  const OrdStatus status = leaves == 0 ? OrdStatus::Filled : OrdStatus::PartiallyFilled;
  const ExecutionReport trade{
      .order_id = state_.order_id,
      .cl_ord_id = state_.cl_ord_id,
      .exec_id = exec_id,
      .exec_type = ExecType::Trade,
      .ord_status = status,
      .order_qty = state_.original_qty,
      .last_qty = last_qty,
      .last_px = last_px,
      .cum_qty = *executed,
      .leaves_qty = leaves,
      .avg_px = *avg_px,
      .symbol = state_.symbol,
      .side = order_.side,
      .poss_dup = false,
      .avg_px6 = std::nullopt,
      .price = std::nullopt,
      .ord_rej_reason = std::nullopt,
      .text = {},
  };

  // Spending the identity is the commit point. It cannot fail here -- the
  // identity was checked under this same lock a few lines up -- but the
  // result is read rather than discarded, so that a later edit which moves
  // the check cannot silently leave two different reports under one ExecID.
  if (!issued_.emplace(exec_id, trade).second) {
    return fail(LedgerErrorKind::conflicting_execution, std::format("{} already issued", exec_id));
  }

  state_.executed_qty = *executed;
  state_.leaves_qty = leaves;
  state_.applied_execution_count += 1;
  state_.unique_exec_ids.push_back(std::move(exec_id));
  state_.order_status = status;
  state_.last_reported_cum_qty = *executed;
  state_.executed_cost = *cost;
  return trade;
}

std::expected<ExecutionReport, LedgerError>
BrokerLedger::reissue(const std::string &exec_id) const {
  const std::lock_guard lock(mutex_);
  const auto known = issued_.find(exec_id);
  if (known == issued_.end()) {
    return fail(
        LedgerErrorKind::no_execution,
        std::format("{} was never issued, so there is nothing to repeat", exec_id));
  }
  // Byte for byte what was sent the first time. Rebuilding it from current
  // state could quietly produce a different message and turn a duplicate-
  // detection test into a conflict-detection test.
  return known->second;
}

BrokerSnapshot BrokerLedger::snapshot() const {
  const std::lock_guard lock(mutex_);
  return state_; // owned copy, by design
}

// ---------------------------------------------------------------------------
// BrokerLedger: the book (scenario profile, M1.1)
// ---------------------------------------------------------------------------
//
// Every action has the same shape, and the shape is the contract:
//
//   1. find the order;
//   2. identity: the ExecID must be unspent (an identity question is
//      answered before a state question, as on the single-order path);
//   3. state: the action must be allowed from the order's status;
//   4. arithmetic on a copy, every step checked;
//   5. commit: spend the identity, then replace the order's state whole.
//
// Nothing is written before step 5, so a refused action leaves the book
// exactly as it was.

namespace {

ExecutionReport report_of(const BookOrder &order, std::string exec_id, ExecType type) {
  return ExecutionReport{
      .order_id = order.order_id,
      .cl_ord_id = order.cl_ord_id,
      .exec_id = std::move(exec_id),
      .exec_type = type,
      .ord_status = wire_status(order),
      .order_qty = order.order_qty,
      .last_qty = std::nullopt,
      .last_px = std::nullopt,
      .cum_qty = order.cum_qty,
      .leaves_qty = order.leaves_qty,
      .avg_px = Price{},
      .symbol = order.symbol,
      .side = order.side,
      .poss_dup = false,
      .avg_px6 = order.avg_px6,
      .price = order.price,
      .ord_rej_reason = std::nullopt,
      .text = {},
      .orig_cl_ord_id = std::nullopt,
  };
}

std::unexpected<LedgerError> not_from(const BookOrder &order, std::string_view action) {
  if (is_terminal(order.status)) {
    return fail(LedgerErrorKind::order_closed,
                std::format("{} is {}; nothing can {} it", order.order_id, to_string(order.status), action));
  }
  return fail(LedgerErrorKind::invalid_transition,
              std::format("{} is {}; it cannot {} from there", order.order_id, to_string(order.status), action));
}

} // namespace

std::expected<BookOrder *, LedgerError> BrokerLedger::book_order(const std::string &order_id) {
  if (!book_mode_) {
    return fail(LedgerErrorKind::unsupported_order, "not a book ledger");
  }
  const auto found = std::ranges::find_if(book_, [&](const BookOrder &o) { return o.order_id == order_id; });
  if (found == book_.end()) {
    return fail(LedgerErrorKind::unknown_order, std::format("no order {}", order_id));
  }
  return &*found;
}

std::expected<ExecutionReport, LedgerError> BrokerLedger::commit(BookOrder &order, BookOrder next,
                                                                 ExecutionReport report) {
  if (!issued_.emplace(report.exec_id, report).second) {
    return fail(LedgerErrorKind::conflicting_execution, std::format("{} already issued", report.exec_id));
  }
  next.exec_ids.push_back(report.exec_id);
  order = std::move(next);
  return report;
}

std::expected<void, LedgerError> BrokerLedger::open(const NewOrder &order, std::string order_id) {
  const std::lock_guard lock(mutex_);
  if (!book_mode_) {
    return fail(LedgerErrorKind::unsupported_order, "not a book ledger");
  }
  if (order.cl_ord_id.empty() || order.symbol.empty() || order_id.empty()) {
    return fail(LedgerErrorKind::unsupported_order, "ClOrdID, Symbol and OrderID must not be empty");
  }
  if (order.order_qty <= 0 || order.order_qty > kMaxAverageQty) {
    return fail(LedgerErrorKind::quantity_out_of_bounds,
                std::format("order quantity {} is outside 1..{}", order.order_qty, kMaxAverageQty));
  }
  for (const auto &held : book_) {
    if (goes_by(held, order.cl_ord_id)) {
      return fail(LedgerErrorKind::duplicate_order, std::format("already holding {}", order.cl_ord_id));
    }
    if (held.order_id == order_id) {
      return fail(LedgerErrorKind::duplicate_order, std::format("OrderID {} is in use", order_id));
    }
  }
  book_.push_back(BookOrder{
      .order_id = std::move(order_id),
      .cl_ord_id = order.cl_ord_id,
      .symbol = order.symbol,
      .side = order.side,
      .ord_type = order.ord_type,
      .price = order.price,
      .order_qty = order.order_qty,
      .cum_qty = 0,
      .leaves_qty = order.order_qty,
      .executed_cost = 0,
      .avg_px6 = PriceE6{},
      .status = OrdStatus::PendingNew,
      .executions = 0,
      .exec_ids = {},
      .versions = {OrderVersion{.cl_ord_id = order.cl_ord_id,
                                .order_qty = order.order_qty,
                                .price = order.price,
                                .exec_id = {}}},
      .request = std::nullopt,
  });
  return {};
}

std::expected<ExecutionReport, LedgerError> BrokerLedger::acknowledge(const std::string &order_id,
                                                                     std::string exec_id) {
  const std::lock_guard lock(mutex_);
  const auto order = book_order(order_id);
  if (!order) {
    return std::unexpected(order.error());
  }
  if (issued_.contains(exec_id)) {
    return fail(LedgerErrorKind::conflicting_execution, std::format("{} already issued", exec_id));
  }
  BookOrder &current = **order;
  if (current.status != OrdStatus::PendingNew) {
    return not_from(current, "acknowledge");
  }
  BookOrder next = current;
  next.status = OrdStatus::New;
  auto report = report_of(next, std::move(exec_id), ExecType::New);
  return commit(current, std::move(next), std::move(report));
}

std::expected<ExecutionReport, LedgerError> BrokerLedger::execute(const std::string &order_id, std::string exec_id,
                                                                 Quantity last_qty, Price last_px) {
  const std::lock_guard lock(mutex_);
  const auto order = book_order(order_id);
  if (!order) {
    return std::unexpected(order.error());
  }
  if (issued_.contains(exec_id)) {
    return fail(LedgerErrorKind::conflicting_execution, std::format("{} already issued", exec_id));
  }
  BookOrder &current = **order;
  if (current.status != OrdStatus::New && current.status != OrdStatus::PartiallyFilled) {
    return not_from(current, "execute");
  }
  if (last_qty <= 0 || last_px.scaled() <= 0) {
    return fail(LedgerErrorKind::quantity_out_of_bounds,
                std::format("{} @ {} is not a positive execution", last_qty, last_px.to_string()));
  }
  const auto executed = checked_add(current.cum_qty, last_qty);
  if (!executed) {
    return std::unexpected(executed.error());
  }
  if (*executed > current.order_qty) {
    return fail(LedgerErrorKind::quantity_out_of_bounds,
                std::format("executing {} would exceed the ordered {}", *executed, current.order_qty));
  }
  const auto cost = add_cost(current.executed_cost, last_qty, last_px);
  if (!cost) {
    return std::unexpected(cost.error());
  }
  const auto avg = average_price_6(*cost, *executed);
  if (!avg) {
    return fail(LedgerErrorKind::quantity_out_of_bounds,
                std::format("no six-decimal average price for {} over {}", *cost, *executed));
  }
  BookOrder next = current;
  next.cum_qty = *executed;
  next.leaves_qty = current.order_qty - *executed;
  next.executed_cost = *cost;
  next.avg_px6 = *avg;
  next.status = next.leaves_qty == 0 ? OrdStatus::Filled : OrdStatus::PartiallyFilled;
  next.executions += 1;
  auto report = report_of(next, std::move(exec_id), ExecType::Trade);
  report.last_qty = last_qty;
  report.last_px = last_px;
  return commit(current, std::move(next), std::move(report));
}

std::expected<ExecutionReport, LedgerError> BrokerLedger::reject(const std::string &order_id, std::string exec_id,
                                                                int ord_rej_reason, std::string text) {
  const std::lock_guard lock(mutex_);
  const auto order = book_order(order_id);
  if (!order) {
    return std::unexpected(order.error());
  }
  if (issued_.contains(exec_id)) {
    return fail(LedgerErrorKind::conflicting_execution, std::format("{} already issued", exec_id));
  }
  BookOrder &current = **order;
  if (current.status != OrdStatus::PendingNew) {
    return not_from(current, "reject");
  }
  BookOrder next = current;
  next.status = OrdStatus::Rejected;
  next.leaves_qty = 0; // nothing executed, nothing left working
  auto report = report_of(next, std::move(exec_id), ExecType::Rejected);
  report.ord_rej_reason = ord_rej_reason;
  report.text = std::move(text);
  return commit(current, std::move(next), std::move(report));
}

std::expected<ExecutionReport, LedgerError> BrokerLedger::close_open(const std::string &order_id, std::string exec_id,
                                                                    ExecType type, std::string text) {
  const std::lock_guard lock(mutex_);
  const auto order = book_order(order_id);
  if (!order) {
    return std::unexpected(order.error());
  }
  if (issued_.contains(exec_id)) {
    return fail(LedgerErrorKind::conflicting_execution, std::format("{} already issued", exec_id));
  }
  BookOrder &current = **order;
  const bool canceling = type == ExecType::Canceled;
  if (current.status != OrdStatus::New && current.status != OrdStatus::PartiallyFilled) {
    return not_from(current, canceling ? "cancel" : "expire");
  }
  if (current.request) {
    // A client's request is answered first (M1.2): a venue cancel or an
    // expiry over it would leave the request without its answer.
    return fail(LedgerErrorKind::invalid_transition,
                std::format("{} has an open {} request; it is answered before the order can be {}", current.order_id,
                            to_string(current.request->kind), canceling ? "canceled" : "expired"));
  }
  BookOrder next = current;
  next.status = canceling ? OrdStatus::Canceled : OrdStatus::Expired;
  next.leaves_qty = 0; // what was executed stays executed, at the same AvgPx
  auto report = report_of(next, std::move(exec_id), type);
  report.text = std::move(text);
  return commit(current, std::move(next), std::move(report));
}

std::expected<ExecutionReport, LedgerError> BrokerLedger::cancel(const std::string &order_id, std::string exec_id,
                                                                std::string text) {
  return close_open(order_id, std::move(exec_id), ExecType::Canceled, std::move(text));
}

std::expected<ExecutionReport, LedgerError> BrokerLedger::expire(const std::string &order_id,
                                                                std::string exec_id) {
  return close_open(order_id, std::move(exec_id), ExecType::Expired, {});
}

std::expected<void, LedgerError> BrokerLedger::open_request(const std::string &order_id, OpenRequest request) {
  const std::lock_guard lock(mutex_);
  const auto order = book_order(order_id);
  if (!order) {
    return std::unexpected(order.error());
  }
  BookOrder &current = **order;
  if (current.status != OrdStatus::New && current.status != OrdStatus::PartiallyFilled) {
    return not_from(current, std::format("take a {} request for", to_string(request.kind)));
  }
  if (current.request) {
    return fail(LedgerErrorKind::invalid_transition,
                std::format("{} already has an open {} request", current.order_id, to_string(current.request->kind)));
  }
  if (request.cl_ord_id.empty()) {
    return fail(LedgerErrorKind::unsupported_order, "a request needs its own ClOrdID");
  }
  if (std::ranges::any_of(book_, [&](const BookOrder &o) { return goes_by(o, request.cl_ord_id); })) {
    return fail(LedgerErrorKind::duplicate_order, std::format("an order already goes by {}", request.cl_ord_id));
  }
  if (request.kind == RequestKind::replace && (request.order_qty <= 0 || request.order_qty > kMaxAverageQty)) {
    return fail(LedgerErrorKind::quantity_out_of_bounds,
                std::format("replace quantity {} is outside 1..{}", request.order_qty, kMaxAverageQty));
  }
  request.acknowledged = false;
  current.request = std::move(request);
  return {};
}

std::expected<ExecutionReport, LedgerError> BrokerLedger::acknowledge_request(const std::string &order_id,
                                                                             std::string exec_id) {
  const std::lock_guard lock(mutex_);
  const auto order = book_order(order_id);
  if (!order) {
    return std::unexpected(order.error());
  }
  if (issued_.contains(exec_id)) {
    return fail(LedgerErrorKind::conflicting_execution, std::format("{} already issued", exec_id));
  }
  BookOrder &current = **order;
  if (!current.request || current.request->acknowledged) {
    return fail(LedgerErrorKind::invalid_transition,
                std::format("{} has no unacknowledged request to report as pending", current.order_id));
  }
  if (is_terminal(current.status)) {
    // A filled order's request is refused as too late, not acknowledged.
    return not_from(current, "acknowledge a request for");
  }
  BookOrder next = current;
  next.request->acknowledged = true;
  const bool cancel = next.request->kind == RequestKind::cancel;
  auto report = report_of(next, std::move(exec_id), cancel ? ExecType::PendingCancel : ExecType::PendingReplace);
  report.cl_ord_id = next.request->cl_ord_id;
  report.orig_cl_ord_id = current.cl_ord_id;
  return commit(current, std::move(next), std::move(report));
}

std::expected<ExecutionReport, LedgerError> BrokerLedger::accept_cancel(const std::string &order_id,
                                                                       std::string exec_id) {
  const std::lock_guard lock(mutex_);
  const auto order = book_order(order_id);
  if (!order) {
    return std::unexpected(order.error());
  }
  if (issued_.contains(exec_id)) {
    return fail(LedgerErrorKind::conflicting_execution, std::format("{} already issued", exec_id));
  }
  BookOrder &current = **order;
  if (!current.request || current.request->kind != RequestKind::cancel) {
    return fail(LedgerErrorKind::invalid_transition, std::format("{} has no open cancel request", current.order_id));
  }
  if (current.status != OrdStatus::New && current.status != OrdStatus::PartiallyFilled) {
    // Filled during Pending Cancel: there is nothing left to cancel; the
    // request can only be refused as too late (FIX 4.4 Vol 4, B.1.c).
    return not_from(current, "cancel");
  }
  BookOrder next = current;
  next.status = OrdStatus::Canceled;
  next.leaves_qty = 0; // what was executed stays executed, at the same AvgPx
  next.cl_ord_id = current.request->cl_ord_id;
  next.request.reset();
  auto report = report_of(next, std::move(exec_id), ExecType::Canceled);
  report.orig_cl_ord_id = current.cl_ord_id;
  return commit(current, std::move(next), std::move(report));
}

std::expected<ExecutionReport, LedgerError> BrokerLedger::accept_replace(const std::string &order_id,
                                                                        std::string exec_id) {
  const std::lock_guard lock(mutex_);
  const auto order = book_order(order_id);
  if (!order) {
    return std::unexpected(order.error());
  }
  if (issued_.contains(exec_id)) {
    return fail(LedgerErrorKind::conflicting_execution, std::format("{} already issued", exec_id));
  }
  BookOrder &current = **order;
  if (!current.request || current.request->kind != RequestKind::replace) {
    return fail(LedgerErrorKind::invalid_transition, std::format("{} has no open replace request", current.order_id));
  }
  if (current.status != OrdStatus::New && current.status != OrdStatus::PartiallyFilled) {
    return not_from(current, "replace");
  }
  const auto &request = *current.request;
  if (current.ord_type == OrdType::Limit && (!request.price || request.price->scaled() <= 0)) {
    return fail(LedgerErrorKind::invalid_transition, "a limit order is replaced only with a positive limit price");
  }
  BookOrder next = current;
  // OrderQty on a replace is the new total, executed quantity included. A
  // total below what is already executed stops the order where it is: the
  // order is then filled at CumQty (FIX 4.4 Vol 4, C.3.c).
  next.order_qty = std::max(request.order_qty, current.cum_qty);
  next.leaves_qty = next.order_qty - current.cum_qty;
  next.price = current.ord_type == OrdType::Limit ? request.price : std::nullopt;
  next.cl_ord_id = request.cl_ord_id;
  next.status = next.leaves_qty == 0  ? OrdStatus::Filled
                : current.cum_qty == 0 ? OrdStatus::New
                                       : OrdStatus::PartiallyFilled;
  next.versions.push_back(
      OrderVersion{.cl_ord_id = request.cl_ord_id, .order_qty = next.order_qty, .price = next.price, .exec_id = exec_id});
  next.request.reset();
  auto report = report_of(next, std::move(exec_id), ExecType::Replaced);
  report.orig_cl_ord_id = current.cl_ord_id;
  return commit(current, std::move(next), std::move(report));
}

std::expected<RequestRefusal, LedgerError> BrokerLedger::refuse_request(const std::string &order_id) {
  const std::lock_guard lock(mutex_);
  const auto order = book_order(order_id);
  if (!order) {
    return std::unexpected(order.error());
  }
  BookOrder &current = **order;
  if (!current.request) {
    return fail(LedgerErrorKind::invalid_transition, std::format("{} has no open request to refuse", current.order_id));
  }
  RequestRefusal refusal{.order_id = current.order_id,
                         .kind = current.request->kind,
                         .cl_ord_id = current.request->cl_ord_id,
                         .orig_cl_ord_id = current.cl_ord_id,
                         .ord_status = current.status};
  current.request.reset();
  refusal.ord_status = wire_status(current);
  return refusal;
}

BookSnapshot BrokerLedger::book() const {
  const std::lock_guard lock(mutex_);
  return BookSnapshot{.orders = book_};
}

// ---------------------------------------------------------------------------
// ClientLedger
// ---------------------------------------------------------------------------

ClientLedger::ClientLedger(ClientMode mode)
    : mode_(mode) {}

void ClientLedger::record_sent_order(const NewOrder &order) {
  const std::lock_guard lock(mutex_);
  state_.order_sent = true;
  state_.cl_ord_id = order.cl_ord_id;
  state_.symbol = order.symbol;
  state_.original_qty = order.order_qty;
  state_.leaves_qty = order.order_qty;
  state_.order_status = OrdStatus::PendingNew;
}

std::expected<ApplyOutcome, LedgerError> ClientLedger::apply(const ExecutionReport &report) {
  const std::lock_guard lock(mutex_);

  // The stages below are ordered deliberately, and the order is the contract:
  // identity, delivery, execution identity, message, arithmetic, commit.
  // Nothing in the business state moves until the last stage, so no report
  // this ledger goes on to refuse -- and no report it recognises as a repeat
  // -- can leave a trace of itself behind.

  // 1. Is this about our order at all?
  if (!state_.order_sent) {
    return fail(
        LedgerErrorKind::unknown_order,
        std::format("report {} arrived before any order was sent", report.exec_id));
  }
  if (report.cl_ord_id != state_.cl_ord_id) {
    return fail(
        LedgerErrorKind::unknown_order,
        std::format("report {} is for {}, we sent {}", report.exec_id, report.cl_ord_id,
                    state_.cl_ord_id));
  }

  // 2. Delivery. This counts what the engine handed up, not what was
  // believed: it moves before any judgement about the report, so a repeat
  // counts and so does a report refused further down. It is the one counter
  // that is about the wire rather than about the position, and the business
  // totals below never read it.
  if (report.exec_type == ExecType::Trade) {
    state_.received_trade_report_count += 1;
  }

  // 3. Execution identity. `seen_` holds the reports this ledger accepted,
  // and only those -- see the commit stage.
  const auto known = seen_.find(report.exec_id);
  if (known != seen_.end() && !same_execution(known->second, report)) {
    // Same execution identity, different business content. That is not a
    // retransmission; something on the far side disagrees with itself, and
    // skipping it as a duplicate would hide exactly that.
    return fail(
        LedgerErrorKind::conflicting_execution,
        std::format("{} was already seen with different content", report.exec_id));
  }
  const bool already_seen = known != seen_.end();

  // 4. A repeat of something already accepted. The acknowledgement is a
  // report like any other, and a late one carries the state the order was in
  // when it was first sent: applying it again would roll a partially filled
  // order back to New and reset the counterparty's claimed total to zero.
  // The injected defect is specifically about executions, so both modes
  // agree about acknowledgements.
  if (already_seen && (report.exec_type == ExecType::New || mode_ == ClientMode::Healthy)) {
    return ApplyOutcome::duplicate_ignored;
  }
  // Buggy mode falls through here, and only here: it applies a known
  // execution a second time. Everything else about it is the healthy path.

  if (report.exec_type == ExecType::New) {
    // 5a/6a. An acknowledgement moves no quantity. Its only effect is to
    // record the broker's order id, the status it claims, and the total it
    // claims -- all of which are first-hand and none of which are derived.
    seen_.emplace(report.exec_id, report);
    state_.order_id = report.order_id;
    if (state_.executed_qty == 0) {
      // An acknowledgement describes the order at the moment it was
      // accepted, so it cannot un-fill one. A first acknowledgement that
      // arrives after an execution has already been applied is new as an
      // identity and stale as a description: taking its OrdStatus New and
      // CumQty 0 would roll a partially filled order back, which is the
      // repeated-acknowledgement defect wearing a different hat. The
      // identity is still spent, and the broker's order id is still learned.
      state_.last_reported_cum_qty = report.cum_qty;
      state_.order_status = report.ord_status;
    }
    return ApplyOutcome::order_acknowledged;
  }

  // 5. The message itself.
  if (!report.last_qty) {
    return fail(
        LedgerErrorKind::unsupported_report,
        std::format("trade {} carries no LastQty", report.exec_id));
  }
  if (*report.last_qty <= 0) {
    return fail(
        LedgerErrorKind::quantity_out_of_bounds,
        std::format("trade {} LastQty {} is not positive", report.exec_id, *report.last_qty));
  }
  if (!report.last_px) {
    // An execution's price is part of what it says; without it the cost of
    // the position cannot be accumulated (FIX requires LastPx on 150=F).
    return fail(
        LedgerErrorKind::unsupported_report,
        std::format("trade {} carries no LastPx", report.exec_id));
  }

  // 5b. Filled is terminal. This sits after the identity stages on purpose:
  // a repeat of the closing fill is a duplicate and a changed story under a
  // spent ExecID is a conflict, whatever state the order is in. Only an
  // execution this ledger has never accepted is new, and a new execution
  // against a filled order has nothing left to execute.
  if (state_.order_status == OrdStatus::Filled) {
    return fail(
        LedgerErrorKind::order_closed,
        std::format("trade {} arrived for an order already filled", report.exec_id));
  }

  // 6. The arithmetic, on candidates. Nothing below is written to the
  // snapshot until every one of these has passed.
  const auto executed = checked_add(state_.executed_qty, *report.last_qty);
  if (!executed) {
    return std::unexpected(executed.error());
  }
  if (*executed > state_.original_qty) {
    // More has been executed than was ever ordered. Recording it would make
    // leaves_qty negative and the snapshot nonsense; the counterparty is
    // wrong and the client says so.
    return fail(
        LedgerErrorKind::quantity_out_of_bounds,
        std::format(
            "applying {} would take the executed total to {}, over the ordered {}",
            *report.last_qty, *executed, state_.original_qty));
  }
  const auto leaves = checked_add(state_.original_qty, -*executed);
  if (!leaves) {
    return std::unexpected(leaves.error());
  }
  const auto cost = add_cost(state_.executed_cost, *report.last_qty, *report.last_px);
  if (!cost) {
    return std::unexpected(cost.error());
  }

  // 7. Commit. The two allocating steps come first and change nothing the
  // snapshot can see if either throws: `reserve` grows capacity only, and an
  // `emplace` that throws inserts nothing. The assignments after them cannot
  // throw. So a std::bad_alloc here leaves every field of the snapshot as it
  // was -- which is a claim about this function, not a guarantee the type
  // makes about itself.
  if (!already_seen) {
    std::string accepted = report.exec_id;
    state_.unique_exec_ids.reserve(state_.unique_exec_ids.size() + 1);
    seen_.emplace(report.exec_id, report);
    state_.unique_exec_ids.push_back(std::move(accepted));
  }
  state_.order_id = report.order_id;
  // Recorded for cross-checking what the counterparty claims; never used to
  // assign our own total. It is the claim attached to the last report this
  // ledger accepted, so a refused or ignored report does not move it.
  state_.last_reported_cum_qty = report.cum_qty;
  state_.executed_qty = *executed;
  state_.leaves_qty = *leaves;
  state_.applied_execution_count += 1;
  state_.executed_cost = *cost;
  // The status is the client's own, derived from its own total exactly as
  // the total is derived from LastQty. The counterparty's OrdStatus is a
  // claim about the order, not an input to it, and is never adopted here.
  state_.order_status = *leaves == 0 ? OrdStatus::Filled : OrdStatus::PartiallyFilled;
  return ApplyOutcome::trade_applied;
}

ClientSnapshot ClientLedger::snapshot() const {
  const std::lock_guard lock(mutex_);
  return state_; // owned copy, by design
}

} // namespace faulthex::model
