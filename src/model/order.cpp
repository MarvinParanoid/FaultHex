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

std::expected<Price, std::string> Price::parse_wire(std::string_view text) {
  const auto dot = text.find('.');
  if (dot == std::string_view::npos) {
    return parse(text);
  }
  const std::string_view fraction = text.substr(dot + 1);
  if (fraction.size() <= 2) {
    return parse(text);
  }
  if (fraction.size() > kMaxWireFractionDigits) {
    return std::unexpected(std::format("price '{}': more than {} fractional digits", text, kMaxWireFractionDigits));
  }
  // Every digit beyond the second must be a zero: the value is then exactly
  // the two-decimal one, and nothing is rounded away.
  for (const char c : fraction.substr(2)) {
    if (c < '0' || c > '9') {
      return std::unexpected(std::format("price '{}': non-digit '{}'", text, c));
    }
    if (c != '0') {
      return std::unexpected(std::format("price '{}': more precision than two decimal places", text));
    }
  }
  return parse(text.substr(0, dot + 3));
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

std::optional<PriceE6> average_price_6(Notional cost, std::int64_t qty) noexcept {
  if (qty <= 0 || qty > kMaxAverageQty || cost < 0) {
    return std::nullopt;
  }
  // cost is in hundredths, the result in millionths: the factor is 10^4.
  constexpr std::int64_t factor = PriceE6::kScale / Price::kScale;
  constexpr std::int64_t max = std::numeric_limits<std::int64_t>::max();
  const Notional quotient = cost / qty;
  const Notional remainder = cost % qty;
  if (quotient > max / factor) {
    return std::nullopt;
  }
  const std::int64_t whole = quotient * factor;
  // remainder < qty <= 10^12, so remainder * 10^4 < 10^16: no overflow.
  const std::int64_t scaled = remainder * factor;
  const std::int64_t fraction = scaled / qty;
  const std::int64_t rest = scaled % qty;
  // Half-up on the exact remainder, as in average_price.
  const std::int64_t rounded = fraction + (rest != 0 && rest >= qty - rest ? 1 : 0);
  if (whole > max - rounded) {
    return std::nullopt;
  }
  return PriceE6::from_micros(whole + rounded);
}

std::string PriceE6::to_string() const {
  return std::format("{}.{:06}", micros_ / kScale, micros_ % kScale);
}

std::string Price::to_string() const {
  return std::format("{}.{:02}", scaled_ / kScale, scaled_ % kScale);
}

std::string_view to_string(Side side) noexcept {
  switch (side) {
  case Side::Buy: return "Buy";
  case Side::Sell: return "Sell";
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
  case ExecType::Rejected: return "Rejected";
  case ExecType::Canceled: return "Canceled";
  case ExecType::Expired: return "Expired";
  case ExecType::PendingCancel: return "PendingCancel";
  case ExecType::PendingReplace: return "PendingReplace";
  case ExecType::Replaced: return "Replaced";
  }
  return "unknown";
}

std::string_view to_string(OrdStatus status) noexcept {
  switch (status) {
  case OrdStatus::PendingNew:      return "PendingNew";
  case OrdStatus::New:             return "New";
  case OrdStatus::PartiallyFilled: return "PartiallyFilled";
  case OrdStatus::Filled:          return "Filled";
  case OrdStatus::Rejected:        return "Rejected";
  case OrdStatus::Canceled:        return "Canceled";
  case OrdStatus::Expired:         return "Expired";
  case OrdStatus::PendingCancel:   return "PendingCancel";
  case OrdStatus::PendingReplace:  return "PendingReplace";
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
  case LedgerErrorKind::invalid_transition:     return "invalid_transition";
  }
  return "unknown";
}

} // namespace faulthex::model
