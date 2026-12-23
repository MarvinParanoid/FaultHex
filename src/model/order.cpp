#include "faulthex/model/order.hpp"

#include <charconv>
#include <cstdlib>
#include <format>
#include <limits>

namespace faulthex::model {
namespace {

/// Strict unsigned decimal parse. No sign, no padding, no leading zeros beyond
/// a bare "0" -- the same discipline the framer applies to BodyLength, for the
/// same reason: a lenient parser turns malformed input into plausible numbers.
std::expected<std::int64_t, std::string> parse_digits(std::string_view text, std::size_t max_digits) {
  if (text.empty() || text.size() > max_digits) {
    return std::unexpected(std::format("expected 1..{} digits, got {}", max_digits, text.size()));
  }
  std::int64_t value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') {
      return std::unexpected(std::format("non-digit '{}'", c));
    }
    value = value * 10 + (c - '0');
  }
  return value;
}

} // namespace

std::expected<Price, std::string> Price::parse(std::string_view text) {
  if (text.empty()) {
    return std::unexpected("empty price");
  }
  // 15 integral digits keeps the scaled value inside int64 with room to spare.
  const auto dot = text.find('.');
  if (dot == std::string_view::npos) {
    const auto whole = parse_digits(text, 15);
    if (!whole) {
      return std::unexpected(std::format("price '{}': {}", text, whole.error()));
    }
    return Price::from_scaled(*whole * kScale);
  }

  const auto whole = parse_digits(text.substr(0, dot), 15);
  if (!whole) {
    return std::unexpected(std::format("price '{}': {}", text, whole.error()));
  }
  const std::string_view fraction = text.substr(dot + 1);
  if (fraction.empty() || fraction.size() > 2) {
    return std::unexpected(
        std::format("price '{}': expected 1..2 fractional digits, got {}", text, fraction.size()));
  }
  const auto frac = parse_digits(fraction, 2);
  if (!frac) {
    return std::unexpected(std::format("price '{}': {}", text, frac.error()));
  }
  // "10.5" is 10.50, not 10.05.
  const std::int64_t scaled_fraction = fraction.size() == 1 ? *frac * 10 : *frac;
  return Price::from_scaled(*whole * kScale + scaled_fraction);
}

std::optional<Notional> notional(std::int64_t qty, Price price) noexcept {
  const std::int64_t px = price.scaled();
  if (qty < 0 || px < 0) {
    return std::nullopt;
  }
  if (qty != 0 && px > std::numeric_limits<Notional>::max() / qty) {
    return std::nullopt;
  }
  return qty * px;
}

std::optional<Price> average_price(Notional cost, std::int64_t qty) noexcept {
  if (qty <= 0 || cost < 0) {
    return std::nullopt;
  }
  const Notional quotient = cost / qty;
  const Notional remainder = cost % qty;
  // Half-up: round when the remainder is at least half the divisor. Written as
  // `remainder >= qty - remainder` so that doubling the remainder cannot
  // overflow, and the quotient cannot either: it is at most `cost`, and
  // adding one only happens when qty > 1, which leaves it below `cost`.
  const bool round_up = remainder != 0 && remainder >= qty - remainder;
  return Price::from_scaled(quotient + (round_up ? 1 : 0));
}

std::string Price::to_string() const {
  return std::format("{}.{:02}", scaled_ / kScale, scaled_ % kScale);
}

std::string_view to_string(Side side) noexcept {
  switch (side) {
  case Side::Buy: return "Buy";
  }
  return "unknown";
}

std::string_view to_string(OrdType type) noexcept {
  switch (type) {
  case OrdType::Market: return "Market";
  case OrdType::Limit:  return "Limit";
  }
  return "unknown";
}

std::string_view to_string(ExecType type) noexcept {
  switch (type) {
  case ExecType::New:   return "New";
  case ExecType::Trade: return "Trade";
  }
  return "unknown";
}

std::string_view to_string(OrdStatus status) noexcept {
  switch (status) {
  case OrdStatus::PendingNew:      return "PendingNew";
  case OrdStatus::New:             return "New";
  case OrdStatus::PartiallyFilled: return "PartiallyFilled";
  case OrdStatus::Filled:          return "Filled";
  }
  return "unknown";
}

std::string_view to_string(LedgerErrorKind kind) noexcept {
  switch (kind) {
  case LedgerErrorKind::unsupported_order:      return "unsupported_order";
  case LedgerErrorKind::duplicate_order:        return "duplicate_order";
  case LedgerErrorKind::unknown_order:          return "unknown_order";
  case LedgerErrorKind::unsupported_report:     return "unsupported_report";
  case LedgerErrorKind::order_closed:           return "order_closed";
  case LedgerErrorKind::conflicting_execution:  return "conflicting_execution";
  case LedgerErrorKind::quantity_out_of_bounds: return "quantity_out_of_bounds";
  case LedgerErrorKind::no_execution:           return "no_execution";
  }
  return "unknown";
}

} // namespace faulthex::model
