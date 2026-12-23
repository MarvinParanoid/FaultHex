#include "faulthex/serve/profile.hpp"

#include <format>

namespace faulthex::serve {

bool supported_time_in_force(std::string_view value) noexcept {
  return value == "0" || value == "1" || value == "3" || value == "4";
}

std::optional<ProfileViolation> check(const Profile &profile, const model::NewOrder &order) {
  if (order.cl_ord_id.empty()) {
    return ProfileViolation{"empty_cl_ord_id", "ClOrdID (11) is empty"};
  }
  if (order.symbol.empty()) {
    return ProfileViolation{"empty_symbol", "Symbol (55) is empty"};
  }
  if (!profile.accept.sides.contains(order.side)) {
    return ProfileViolation{"unsupported_side",
                            std::format("Side {} is not accepted", model::to_string(order.side))};
  }
  if (!profile.accept.ord_types.contains(order.ord_type)) {
    return ProfileViolation{
        "unsupported_ord_type",
        std::format("OrdType {} is not accepted", model::to_string(order.ord_type))};
  }
  if (order.order_qty <= 0) {
    return ProfileViolation{"quantity_not_positive",
                            std::format("OrderQty {} is not positive", order.order_qty)};
  }
  if (order.order_qty > profile.accept.max_qty) {
    return ProfileViolation{
        "quantity_above_max",
        std::format("OrderQty {} is above max_qty {}", order.order_qty, profile.accept.max_qty)};
  }
  if (order.ord_type == model::OrdType::Limit) {
    if (!order.price) {
      return ProfileViolation{"missing_limit_price", "a limit order carries no Price (44)"};
    }
    // A buy limit is satisfied by any price at or below it.
    if (profile.fill_price.scaled() > order.price->scaled()) {
      return ProfileViolation{
          "limit_not_marketable",
          std::format("fill price {} is above the limit {}", profile.fill_price.to_string(),
                      order.price->to_string())};
    }
  }
  if (order.time_in_force && !supported_time_in_force(*order.time_in_force)) {
    return ProfileViolation{
        "unsupported_time_in_force",
        std::format("TimeInForce '{}' is not accepted", *order.time_in_force)};
  }
  return std::nullopt;
}

std::optional<ProfileViolation> check_unreadable(const fixtures::OrderReadError &error) {
  using Kind = fixtures::OrderReadError::Kind;
  switch (error.kind) {
  case Kind::unsupported_value:
    switch (error.tag) {
    case 54: return ProfileViolation{"unsupported_side", error.detail};
    case 40: return ProfileViolation{"unsupported_ord_type", error.detail};
    case 38: return ProfileViolation{"unsupported_quantity", error.detail};
    case 44: return ProfileViolation{"unsupported_price", error.detail};
    default: return ProfileViolation{"unsupported_value", error.detail};
    }
  case Kind::missing_field:   return ProfileViolation{"missing_required_field", error.detail};
  case Kind::malformed_value: return ProfileViolation{"malformed_value", error.detail};
  case Kind::internal:        return std::nullopt;
  }
  return std::nullopt;
}

model::OrderAdmission admission(const Profile &profile) {
  return [profile](const model::NewOrder &order) -> std::expected<void, model::LedgerError> {
    if (auto violation = check(profile, order)) {
      return std::unexpected(model::LedgerError{
          .kind = model::LedgerErrorKind::unsupported_order,
          .detail = std::format("{}: {}", violation->code, violation->detail)});
    }
    return {};
  };
}

PlannedFill planned_fill(const Profile &profile, const model::NewOrder &order) {
  return PlannedFill{.qty = order.order_qty, .price = profile.fill_price};
}

LaterOrder classify_later(const model::NewOrder &accepted, const model::NewOrder &later) noexcept {
  return accepted == later ? LaterOrder::repeated_delivery : LaterOrder::second_order;
}

} // namespace faulthex::serve
