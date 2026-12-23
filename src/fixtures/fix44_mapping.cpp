#include "fix44_mapping.hpp"

#include <quickfix/FixFields.h>
#include <quickfix/FixValues.h>

#include <format>
#include <optional>

namespace faulthex::fixtures {
namespace {

std::unexpected<std::string> bad(std::string detail) { return std::unexpected(std::move(detail)); }

/// Reads a tag as text, or says which tag was missing. QuickFIX would throw
/// FieldNotFound; a named error is easier to act on in a test report.
std::expected<std::string, std::string> text(const FIX::FieldMap &fields, int tag) {
  if (!fields.isSetField(tag)) {
    return bad(std::format("tag {} is absent", tag));
  }
  return fields.getField(tag);
}

std::expected<char, std::string> character(const FIX::FieldMap &fields, int tag) {
  const auto value = text(fields, tag);
  if (!value) {
    return std::unexpected(value.error());
  }
  if (value->size() != 1) {
    return bad(std::format("tag {} expected one character, got '{}'", tag, *value));
  }
  return value->front();
}

std::expected<model::Quantity, std::string> quantity(const FIX::FieldMap &fields, int tag) {
  const auto value = text(fields, tag);
  if (!value) {
    return std::unexpected(value.error());
  }
  const auto parsed = parse_quantity(*value);
  if (!parsed) {
    return bad(std::format("tag {}: {}", tag, parsed.error()));
  }
  return *parsed;
}

std::expected<model::Price, std::string> price(const FIX::FieldMap &fields, int tag) {
  const auto value = text(fields, tag);
  if (!value) {
    return std::unexpected(value.error());
  }
  const auto parsed = model::Price::parse(*value);
  if (!parsed) {
    return bad(std::format("tag {}: {}", tag, parsed.error()));
  }
  return *parsed;
}

} // namespace

std::expected<model::Quantity, std::string> parse_quantity(std::string_view value) {
  // FIX QTY is a decimal, and QuickFIX will happily carry "40.000000". The
  // fixture deals in whole shares, so a fractional part other than zero is
  // refused rather than truncated into a different trade.
  std::string_view digits = value;
  if (const auto dot = value.find('.'); dot != std::string_view::npos) {
    digits = value.substr(0, dot);
    const std::string_view fraction = value.substr(dot + 1);
    if (fraction.find_first_not_of('0') != std::string_view::npos) {
      return bad(std::format("quantity '{}' is not a whole number", value));
    }
  }
  if (digits.empty() || digits.size() > 18) {
    return bad(std::format("quantity '{}' has {} integral digits", value, digits.size()));
  }
  model::Quantity result = 0;
  for (const char c : digits) {
    if (c < '0' || c > '9') {
      return bad(std::format("quantity '{}' contains '{}'", value, c));
    }
    result = result * 10 + (c - '0');
  }
  return result;
}

FIX44::NewOrderSingle to_fix(const model::NewOrder &order) {
  FIX44::NewOrderSingle message(
      FIX::ClOrdID(order.cl_ord_id),
      FIX::Side(FIX::Side_BUY),
      FIX::TransactTime(FIX::UtcTimeStamp::now()),
      FIX::OrdType(order.ord_type == model::OrdType::Market ? FIX::OrdType_MARKET
                                                            : FIX::OrdType_LIMIT));
  message.set(FIX::HandlInst(FIX::HandlInst_AUTOMATED_EXECUTION_NO_INTERVENTION));
  message.set(FIX::Symbol(order.symbol));
  message.setField(FIX::FIELD::OrderQty, std::to_string(order.order_qty));
  // Absent means absent: a market order goes out with no tag 44 at all,
  // never with 44=0.
  if (order.price) {
    message.setField(FIX::FIELD::Price, order.price->to_string());
  }
  if (order.time_in_force) {
    message.setField(FIX::FIELD::TimeInForce, *order.time_in_force);
  }
  if (order.exec_inst) {
    message.setField(FIX::FIELD::ExecInst, *order.exec_inst);
  }
  return message;
}

std::expected<model::NewOrder, std::string> from_fix_order(const FIX::Message &message) {
  model::NewOrder order;
  const auto cl_ord_id = text(message, FIX::FIELD::ClOrdID);
  if (!cl_ord_id) {
    return std::unexpected(cl_ord_id.error());
  }
  order.cl_ord_id = *cl_ord_id;

  const auto symbol = text(message, FIX::FIELD::Symbol);
  if (!symbol) {
    return std::unexpected(symbol.error());
  }
  order.symbol = *symbol;

  const auto side = character(message, FIX::FIELD::Side);
  if (!side) {
    return std::unexpected(side.error());
  }
  if (*side != FIX::Side_BUY) {
    return bad(std::format("Side '{}' is not modelled by this fixture", *side));
  }
  order.side = model::Side::Buy;

  const auto ord_type = character(message, FIX::FIELD::OrdType);
  if (!ord_type) {
    return std::unexpected(ord_type.error());
  }
  switch (*ord_type) {
  case FIX::OrdType_MARKET: order.ord_type = model::OrdType::Market; break;
  case FIX::OrdType_LIMIT:  order.ord_type = model::OrdType::Limit; break;
  default:
    return bad(std::format("OrdType '{}' is not modelled by this fixture", *ord_type));
  }

  const auto qty = quantity(message, FIX::FIELD::OrderQty);
  if (!qty) {
    return std::unexpected(qty.error());
  }
  order.order_qty = *qty;

  // Price is read when present and left absent when not. Whether a limit
  // order without one is acceptable is the broker's policy to decide, with
  // the order in hand -- not a parse failure that loses the order.
  if (message.isSetField(FIX::FIELD::Price)) {
    const auto limit = price(message, FIX::FIELD::Price);
    if (!limit) {
      return std::unexpected(limit.error());
    }
    order.price = *limit;
  }
  if (message.isSetField(FIX::FIELD::TimeInForce)) {
    order.time_in_force = message.getField(FIX::FIELD::TimeInForce);
  }
  if (message.isSetField(FIX::FIELD::ExecInst)) {
    order.exec_inst = message.getField(FIX::FIELD::ExecInst);
  }
  return order;
}

namespace {

struct WireStatus {
  char exec_type;
  char ord_status;
};

/// The one table both directions are checked against. Explicit on purpose:
/// a default branch here is how a closing fill once went out as 39=0.
std::optional<WireStatus> wire_status(model::ExecType type, model::OrdStatus status) noexcept {
  switch (type) {
  case model::ExecType::New:
    if (status == model::OrdStatus::New) {
      return WireStatus{FIX::ExecType_NEW, FIX::OrdStatus_NEW};
    }
    return std::nullopt;
  case model::ExecType::Trade:
    switch (status) {
    case model::OrdStatus::PartiallyFilled:
      return WireStatus{FIX::ExecType_TRADE, FIX::OrdStatus_PARTIALLY_FILLED};
    case model::OrdStatus::Filled:
      return WireStatus{FIX::ExecType_TRADE, FIX::OrdStatus_FILLED};
    case model::OrdStatus::PendingNew:
    case model::OrdStatus::New:
      return std::nullopt;
    }
    return std::nullopt;
  }
  return std::nullopt;
}

} // namespace

std::expected<FIX44::ExecutionReport, std::string> to_fix(const model::ExecutionReport &report) {
  const auto status = wire_status(report.exec_type, report.ord_status);
  if (!status) {
    return bad(std::format(
        "ExecType {} with OrdStatus {} has no FIX 4.4 mapping", model::to_string(report.exec_type),
        model::to_string(report.ord_status)));
  }
  const char exec_type = status->exec_type;
  const char ord_status = status->ord_status;

  FIX44::ExecutionReport message(
      FIX::OrderID(report.order_id),
      FIX::ExecID(report.exec_id),
      FIX::ExecType(exec_type),
      FIX::OrdStatus(ord_status),
      FIX::Side(FIX::Side_BUY),
      FIX::LeavesQty(0),
      FIX::CumQty(0),
      FIX::AvgPx(0));
  // Re-set the three numeric fields as text, overwriting the doubles the
  // generated constructor requires.
  message.setField(FIX::FIELD::LeavesQty, std::to_string(report.leaves_qty));
  message.setField(FIX::FIELD::CumQty, std::to_string(report.cum_qty));
  message.setField(FIX::FIELD::AvgPx, report.avg_px.to_string());

  message.set(FIX::ClOrdID(report.cl_ord_id));
  message.set(FIX::Symbol(report.symbol));
  message.setField(FIX::FIELD::OrderQty, std::to_string(report.order_qty));
  message.set(FIX::TransactTime(FIX::UtcTimeStamp::now()));
  if (report.last_qty) {
    message.setField(FIX::FIELD::LastQty, std::to_string(*report.last_qty));
  }
  if (report.last_px) {
    message.setField(FIX::FIELD::LastPx, report.last_px->to_string());
  }
  return message;
}

std::expected<model::ExecutionReport, std::string> from_fix_report(const FIX::Message &message) {
  model::ExecutionReport report;

  for (const auto &[tag, target] : {
           std::pair<int, std::string *>{FIX::FIELD::OrderID, &report.order_id},
           std::pair<int, std::string *>{FIX::FIELD::ClOrdID, &report.cl_ord_id},
           std::pair<int, std::string *>{FIX::FIELD::ExecID, &report.exec_id},
           std::pair<int, std::string *>{FIX::FIELD::Symbol, &report.symbol},
       }) {
    const auto value = text(message, tag);
    if (!value) {
      return std::unexpected(value.error());
    }
    *target = *value;
  }

  const auto exec_type = character(message, FIX::FIELD::ExecType);
  if (!exec_type) {
    return std::unexpected(exec_type.error());
  }
  switch (*exec_type) {
  case FIX::ExecType_NEW:   report.exec_type = model::ExecType::New; break;
  case FIX::ExecType_TRADE: report.exec_type = model::ExecType::Trade; break;
  default:
    return bad(std::format("ExecType '{}' is not modelled by this fixture", *exec_type));
  }

  const auto ord_status = character(message, FIX::FIELD::OrdStatus);
  if (!ord_status) {
    return std::unexpected(ord_status.error());
  }
  switch (*ord_status) {
  case FIX::OrdStatus_NEW:              report.ord_status = model::OrdStatus::New; break;
  case FIX::OrdStatus_PARTIALLY_FILLED: report.ord_status = model::OrdStatus::PartiallyFilled; break;
  case FIX::OrdStatus_FILLED:           report.ord_status = model::OrdStatus::Filled; break;
  default:
    return bad(std::format("OrdStatus '{}' is not modelled by this fixture", *ord_status));
  }

  if (const auto expected = wire_status(report.exec_type, report.ord_status);
      !expected || expected->exec_type != *exec_type || expected->ord_status != *ord_status) {
    return bad(std::format(
        "ExecType '{}' with OrdStatus '{}' is not a combination this fixture models", *exec_type,
        *ord_status));
  }

  const auto side = character(message, FIX::FIELD::Side);
  if (!side) {
    return std::unexpected(side.error());
  }
  if (*side != FIX::Side_BUY) {
    return bad(std::format("Side '{}' is not modelled by this fixture", *side));
  }
  report.side = model::Side::Buy;

  for (const auto &[tag, target] : {
           std::pair<int, model::Quantity *>{FIX::FIELD::OrderQty, &report.order_qty},
           std::pair<int, model::Quantity *>{FIX::FIELD::CumQty, &report.cum_qty},
           std::pair<int, model::Quantity *>{FIX::FIELD::LeavesQty, &report.leaves_qty},
       }) {
    const auto value = quantity(message, tag);
    if (!value) {
      return std::unexpected(value.error());
    }
    *target = *value;
  }

  // The status and the quantities must tell the same story. Filled means
  // nothing is left; PartiallyFilled means something is.
  if (report.ord_status == model::OrdStatus::Filled && report.leaves_qty != 0) {
    return bad(std::format("OrdStatus Filled with LeavesQty {}", report.leaves_qty));
  }
  if (report.ord_status == model::OrdStatus::PartiallyFilled && report.leaves_qty == 0) {
    return bad("OrdStatus PartiallyFilled with LeavesQty 0");
  }

  const auto avg_px = price(message, FIX::FIELD::AvgPx);
  if (!avg_px) {
    return std::unexpected(avg_px.error());
  }
  report.avg_px = *avg_px;

  if (message.isSetField(FIX::FIELD::LastQty)) {
    const auto value = quantity(message, FIX::FIELD::LastQty);
    if (!value) {
      return std::unexpected(value.error());
    }
    report.last_qty = *value;
  }
  if (message.isSetField(FIX::FIELD::LastPx)) {
    const auto value = price(message, FIX::FIELD::LastPx);
    if (!value) {
      return std::unexpected(value.error());
    }
    report.last_px = *value;
  }

  // PossDupFlag lives in the header, not the body.
  if (message.getHeader().isSetField(FIX::FIELD::PossDupFlag)) {
    report.poss_dup = message.getHeader().getField(FIX::FIELD::PossDupFlag) == "Y";
  }
  return report;
}

} // namespace faulthex::fixtures
