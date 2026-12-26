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
      FIX::Side(order.side == model::Side::Sell ? FIX::Side_SELL : FIX::Side_BUY),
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

namespace {

using Kind = OrderReadError::Kind;

std::unexpected<OrderReadError> order_error(Kind kind, int tag, std::string value, std::string detail) {
  return std::unexpected(OrderReadError{
      .kind = kind, .tag = tag, .value = std::move(value), .detail = std::move(detail)});
}

/// The enumerated values the FIX 4.4 dictionary defines for Side (54) and
/// OrdType (40). A value from these lists is correct FIX; whether the model
/// represents it is a separate question.
constexpr std::string_view kFix44Sides = "123456789ABCDEFG";
constexpr std::string_view kFix44OrdTypes = "12346789DEGIJKLMP";

/// A FIX QTY/PRICE representation: an optional '-', digits, an optional
/// fraction. Only the shape -- not whether the model can hold the value.
bool fix_decimal(std::string_view value) {
  if (value.starts_with('-')) {
    value.remove_prefix(1);
  }
  const auto dot = value.find('.');
  const auto integral = value.substr(0, dot);
  const auto fraction = dot == std::string_view::npos ? std::string_view{} : value.substr(dot + 1);
  const auto digits = [](std::string_view part) {
    return part.find_first_not_of("0123456789") == std::string_view::npos;
  };
  return (!integral.empty() || !fraction.empty()) && digits(integral) && digits(fraction);
}

std::expected<std::string, OrderReadError> required(const FIX::FieldMap &fields, int tag,
                                                    std::string_view name) {
  if (!fields.isSetField(tag)) {
    return order_error(Kind::missing_field, tag, "", std::format("{} ({}) is absent", name, tag));
  }
  return fields.getField(tag);
}

/// One character from a FIX enumeration: malformed if it is not one
/// character of the enumeration, unsupported if it is but is not `wanted`.
std::expected<char, OrderReadError> enumerated(const FIX::FieldMap &fields, int tag,
                                               std::string_view name, std::string_view defined) {
  auto value = required(fields, tag, name);
  if (!value) {
    return std::unexpected(value.error());
  }
  if (value->size() != 1 || defined.find(value->front()) == std::string_view::npos) {
    return order_error(Kind::malformed_value, tag, *value,
                       std::format("{} ({}) '{}' is not a FIX 4.4 value", name, tag, *value));
  }
  return value->front();
}

} // namespace

std::expected<model::NewOrder, OrderReadError> from_fix_order(const FIX::Message &message) {
  model::NewOrder order;
  auto cl_ord_id = required(message, FIX::FIELD::ClOrdID, "ClOrdID");
  if (!cl_ord_id) {
    return std::unexpected(cl_ord_id.error());
  }
  order.cl_ord_id = std::move(*cl_ord_id);

  auto symbol = required(message, FIX::FIELD::Symbol, "Symbol");
  if (!symbol) {
    return std::unexpected(symbol.error());
  }
  order.symbol = std::move(*symbol);

  const auto side = enumerated(message, FIX::FIELD::Side, "Side", kFix44Sides);
  if (!side) {
    return std::unexpected(side.error());
  }
  switch (*side) {
  case FIX::Side_BUY:  order.side = model::Side::Buy; break;
  case FIX::Side_SELL: order.side = model::Side::Sell; break;
  default:
    return order_error(Kind::unsupported_value, FIX::FIELD::Side, std::string(1, *side),
                       std::format("Side (54) '{}' is valid FIX but only Buy and Sell are modelled", *side));
  }

  const auto ord_type = enumerated(message, FIX::FIELD::OrdType, "OrdType", kFix44OrdTypes);
  if (!ord_type) {
    return std::unexpected(ord_type.error());
  }
  switch (*ord_type) {
  case FIX::OrdType_MARKET: order.ord_type = model::OrdType::Market; break;
  case FIX::OrdType_LIMIT:  order.ord_type = model::OrdType::Limit; break;
  default:
    return order_error(Kind::unsupported_value, FIX::FIELD::OrdType, std::string(1, *ord_type),
                       std::format("OrdType (40) '{}' is valid FIX but only Market and Limit are "
                                   "modelled",
                                   *ord_type));
  }

  // OrderQty: a negative or zero quantity is a correct representation of a
  // value the profile refuses, so it is read and left for the profile to
  // judge; a fractional one cannot be held in whole shares.
  const auto qty = required(message, FIX::FIELD::OrderQty, "OrderQty");
  if (!qty) {
    return std::unexpected(qty.error());
  }
  if (!fix_decimal(*qty)) {
    return order_error(Kind::malformed_value, FIX::FIELD::OrderQty, *qty,
                       std::format("OrderQty (38) '{}' is not a FIX quantity", *qty));
  }
  const bool negative = qty->starts_with('-');
  const auto magnitude = parse_quantity(std::string_view{*qty}.substr(negative ? 1 : 0));
  if (!magnitude) {
    return order_error(Kind::unsupported_value, FIX::FIELD::OrderQty, *qty,
                       std::format("OrderQty (38) '{}': {}", *qty, magnitude.error()));
  }
  order.order_qty = negative ? -*magnitude : *magnitude;

  // Price is read when present and left absent when not. Whether a limit
  // order without one is acceptable is the broker's policy to decide, with
  // the order in hand -- not a parse failure that loses the order.
  if (message.isSetField(FIX::FIELD::Price)) {
    const auto text_price = message.getField(FIX::FIELD::Price);
    // F-M32: trailing zeros beyond two decimals are the same price.
    const auto limit = model::Price::parse_wire(text_price);
    if (!limit) {
      return order_error(fix_decimal(text_price) ? Kind::unsupported_value : Kind::malformed_value,
                         FIX::FIELD::Price, text_price,
                         std::format("Price (44) '{}': {}", text_price, limit.error()));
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
    case model::OrdStatus::Rejected:
    case model::OrdStatus::Canceled:
    case model::OrdStatus::Expired:
    case model::OrdStatus::PendingCancel:
    case model::OrdStatus::PendingReplace:
      return std::nullopt;
    }
    return std::nullopt;
  case model::ExecType::Rejected:
    if (status == model::OrdStatus::Rejected) {
      return WireStatus{FIX::ExecType_REJECTED, FIX::OrdStatus_REJECTED};
    }
    return std::nullopt;
  case model::ExecType::Canceled:
    if (status == model::OrdStatus::Canceled) {
      return WireStatus{FIX::ExecType_CANCELED, FIX::OrdStatus_CANCELED};
    }
    return std::nullopt;
  case model::ExecType::Expired:
    if (status == model::OrdStatus::Expired) {
      return WireStatus{FIX::ExecType_EXPIRED, FIX::OrdStatus_EXPIRED};
    }
    return std::nullopt;
  case model::ExecType::PendingCancel:
  case model::ExecType::PendingReplace:
  case model::ExecType::Replaced:
    // Sent by the scenario broker only (outbound_status); a client of this
    // fixture models none of them, so it reads none of them.
    return std::nullopt;
  }
  return std::nullopt;
}

/// What the scenario broker may send (M1.2): the table above, and the
/// reports that answer a client's request. Kept apart so the demo client,
/// which reads with the table above, accepts nothing it does not model.
///
///   Pending Cancel   150=6 39=6
///   Pending Replace  150=E 39=E
///   Replaced         150=5 39=0|1|2 (the status under the new terms)
///   Trade            150=F 39=6|E while a request is pending, even when the
///                    trade fills the order (FIX 4.4 Vol 4, B.1.c)
std::optional<WireStatus> outbound_status(model::ExecType type, model::OrdStatus status) noexcept {
  if (const auto plain = wire_status(type, status)) {
    return plain;
  }
  switch (type) {
  case model::ExecType::PendingCancel:
    if (status == model::OrdStatus::PendingCancel) {
      return WireStatus{FIX::ExecType_PENDING_CANCEL, FIX::OrdStatus_PENDING_CANCEL};
    }
    return std::nullopt;
  case model::ExecType::PendingReplace:
    if (status == model::OrdStatus::PendingReplace) {
      return WireStatus{FIX::ExecType_PENDING_REPLACE, FIX::OrdStatus_PENDING_REPLACE};
    }
    return std::nullopt;
  case model::ExecType::Replaced:
    switch (status) {
    case model::OrdStatus::New:             return WireStatus{FIX::ExecType_REPLACED, FIX::OrdStatus_NEW};
    case model::OrdStatus::PartiallyFilled: return WireStatus{FIX::ExecType_REPLACED, FIX::OrdStatus_PARTIALLY_FILLED};
    case model::OrdStatus::Filled:          return WireStatus{FIX::ExecType_REPLACED, FIX::OrdStatus_FILLED};
    default:                                return std::nullopt;
    }
  case model::ExecType::Trade:
    if (status == model::OrdStatus::PendingCancel) {
      return WireStatus{FIX::ExecType_TRADE, FIX::OrdStatus_PENDING_CANCEL};
    }
    if (status == model::OrdStatus::PendingReplace) {
      return WireStatus{FIX::ExecType_TRADE, FIX::OrdStatus_PENDING_REPLACE};
    }
    return std::nullopt;
  case model::ExecType::New:
  case model::ExecType::Rejected:
  case model::ExecType::Canceled:
  case model::ExecType::Expired:
    return std::nullopt;
  }
  return std::nullopt;
}

} // namespace

std::expected<FIX44::ExecutionReport, std::string> to_fix(const model::ExecutionReport &report) {
  const auto status = outbound_status(report.exec_type, report.ord_status);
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
      FIX::Side(report.side == model::Side::Sell ? FIX::Side_SELL : FIX::Side_BUY),
      FIX::LeavesQty(0),
      FIX::CumQty(0),
      FIX::AvgPx(0));
  // Re-set the three numeric fields as text, overwriting the doubles the
  // generated constructor requires.
  message.setField(FIX::FIELD::LeavesQty, std::to_string(report.leaves_qty));
  message.setField(FIX::FIELD::CumQty, std::to_string(report.cum_qty));
  // Six decimals in the scenario profile (D-02), two everywhere else.
  message.setField(FIX::FIELD::AvgPx, report.avg_px6 ? report.avg_px6->to_string() : report.avg_px.to_string());

  message.set(FIX::ClOrdID(report.cl_ord_id));
  if (report.orig_cl_ord_id) {
    message.set(FIX::OrigClOrdID(*report.orig_cl_ord_id));
  }
  message.set(FIX::Symbol(report.symbol));
  message.setField(FIX::FIELD::OrderQty, std::to_string(report.order_qty));
  message.set(FIX::TransactTime(FIX::UtcTimeStamp::now()));
  if (report.last_qty) {
    message.setField(FIX::FIELD::LastQty, std::to_string(*report.last_qty));
  }
  if (report.last_px) {
    message.setField(FIX::FIELD::LastPx, report.last_px->to_string());
  }
  if (report.price) {
    message.setField(FIX::FIELD::Price, report.price->to_string());
  }
  if (report.ord_rej_reason) {
    message.setField(FIX::FIELD::OrdRejReason, std::to_string(*report.ord_rej_reason));
  }
  if (!report.text.empty()) {
    message.setField(FIX::FIELD::Text, report.text);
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
  switch (*side) {
  case FIX::Side_BUY:  report.side = model::Side::Buy; break;
  case FIX::Side_SELL: report.side = model::Side::Sell; break;
  default:
    return bad(std::format("Side '{}' is not modelled by this fixture", *side));
  }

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
