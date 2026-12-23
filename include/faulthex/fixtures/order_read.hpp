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
#include <optional>
#include <string_view>
#include <vector>

namespace faulthex::fixtures {

struct OrderReadError {
  enum class Kind : std::uint8_t { missing_field, malformed_value, unsupported_value, internal };

  Kind kind{Kind::internal};
  int tag{};          ///< the FIX tag concerned; 0 for internal
  std::string value;  ///< the value as received; empty when absent
  std::string detail; ///< one human-readable sentence

  friend bool operator==(const OrderReadError &, const OrderReadError &) = default;
};

/// One field of a message body as received: where it sits ("38", or
/// "453[0].448" inside the first entry of a repeating group) and its text.
struct BodyField {
  std::string path;
  std::string value;

  friend bool operator==(const BodyField &, const BodyField &) = default;
};

/// Every field of an inbound order's body, groups included, in the order the
/// engine holds them. Kept in memory for comparing two deliveries; the values
/// are never written to an artifact (F-10), only the paths.
struct OrderBody {
  bool captured{};                     ///< false: the body could not be read
  std::optional<std::string> cl_ord_id; ///< tag 11 as received, if present
  std::vector<BodyField> fields;

  friend bool operator==(const OrderBody &, const OrderBody &) = default;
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
