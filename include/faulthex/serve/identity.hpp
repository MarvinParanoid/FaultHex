#pragma once

// Whether a later NewOrderSingle is the order already received, delivered
// again, or something else (P1.1.1 F-07, F-08, D-3).
//
// An identifier alone proves nothing: two messages with the same ClOrdID are
// the same order only if their content agrees. Content is compared on the
// whole body as received -- repeating groups and fields the model does not
// represent included -- in four degrees:
//
//   identical        every body field agrees
//   same_intent      only TransactTime (60) differs: an application-level
//                    resend may stamp it again while describing the same order
//   content_differs  some other field differs: a different order under a
//                    reused identifier
//   different_order  the identifier differs or is absent
//   unclassifiable   a body could not be read, so nothing can be said
//
// Classification and the decision taken on it are separate steps: compare()
// says what was observed, decide() says what the broker does about it. Only
// the first two degrees are a repeated delivery; insufficient information is
// never taken for a repeat.
//
// Scope: one run. Nothing is remembered from an earlier run, so nothing here
// says anything about one.

#include "faulthex/fixtures/order_read.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace faulthex::serve {

enum class Correspondence : std::uint8_t {
  identical,
  same_intent,
  content_differs,
  different_order,
  unclassifiable,
};
[[nodiscard]] std::string_view to_string(Correspondence correspondence) noexcept;

struct OrderComparison {
  Correspondence kind{Correspondence::unclassifiable};
  /// The body paths whose value differs or that only one side has. Paths
  /// only: values are never copied into the evidence.
  std::vector<std::string> differing_fields;
  bool transact_time_differs{};
};

[[nodiscard]] OrderComparison compare(const fixtures::OrderBody &earlier,
                                      const fixtures::OrderBody &later);

enum class LaterDecision : std::uint8_t {
  ignore_as_repeat,      ///< a repeated delivery: recorded, nothing else happens
  refuse_as_second_order ///< not executed, and the run is a FAIL
};

/// `modelled_equal`: whether the two orders also agree as model::NewOrder
/// (false when either could not be read as one). A repeat needs both.
[[nodiscard]] LaterDecision decide(Correspondence correspondence, bool modelled_equal) noexcept;

} // namespace faulthex::serve
