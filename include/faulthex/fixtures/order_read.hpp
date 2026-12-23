#pragma once

// Why an inbound NewOrderSingle could not become a model::NewOrder.
//
// Four different answers, kept apart because they call for different
// verdicts and different fixes on the initiator's side:
//
//   missing_field      a tag the order needs is absent
//   malformed_value    present, but not a valid representation of its FIX type
//   unsupported_value  a valid FIX value this model does not represent
//                      (Side=2 Sell, OrdType=3 Stop, a fractional OrderQty):
//                      the initiator is correct, the profile does not cover it
//   internal           the conversion itself failed; not the initiator's fault

#include <cstdint>
#include <string>
#include <string_view>

namespace faulthex::fixtures {

struct OrderReadError {
  enum class Kind : std::uint8_t { missing_field, malformed_value, unsupported_value, internal };

  Kind kind{Kind::internal};
  int tag{};          ///< the FIX tag concerned; 0 for internal
  std::string value;  ///< the value as received; empty when absent
  std::string detail; ///< one human-readable sentence

  friend bool operator==(const OrderReadError &, const OrderReadError &) = default;
};

[[nodiscard]] constexpr std::string_view to_string(OrderReadError::Kind kind) noexcept {
  switch (kind) {
  case OrderReadError::Kind::missing_field:     return "missing_field";
  case OrderReadError::Kind::malformed_value:   return "malformed_value";
  case OrderReadError::Kind::unsupported_value: return "unsupported_value";
  case OrderReadError::Kind::internal:          return "internal";
  }
  return "unknown";
}

} // namespace faulthex::fixtures
