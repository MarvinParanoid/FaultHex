#pragma once

// What the broker answers to an order its profile refuses (P1.1.1 G5,
// decision D-1 R1): a pure function of the order as received and the
// violation, so the answer is the same for the same order every time and can
// be tested without a session.
//
// The answer is an ExecutionReport Rejected whenever the order carries what
// that message needs and correlates by: a non-empty ClOrdID and Symbol, and a
// Side that is a FIX 4.4 value. Those three are taken from the body as
// received -- the raw bytes, not a model reading of them -- so the initiator
// can match the answer to its own order. Otherwise the answer is a
// BusinessMessageReject that refers to the order's MsgSeqNum.
//
// OrdRejReason (103) by violation code:
//   unsupported_side, unsupported_ord_type, unsupported_time_in_force,
//   unsupported_price, unsupported_value              11 Unsupported order characteristic
//   quantity_above_max                                 3 Order exceeds limit
//   quantity_not_positive, unsupported_quantity       13 Incorrect quantity
//   anything else                                     99 Other
// Text (58) is always the violation code: stable, and never text from the
// wire. BusinessRejectReason (380) is 5 (conditionally required field
// missing) for missing_required_field and 0 (other) otherwise.
//
// The ledger is not involved: a refused order is never accepted, so it has
// no OrderID ("NONE") and no execution.

#include "faulthex/fixtures/order_read.hpp"
#include "faulthex/fixtures/refusal.hpp"
#include "faulthex/serve/profile.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace faulthex::serve {

/// Whether `value` is a Side (54) value FIX 4.4 defines: 1-9 or A-G.
[[nodiscard]] bool fix44_side(std::string_view value) noexcept;

/// Whether a value has the shape of a FIX Qty: an optional minus sign, digits
/// and an optional fraction, at most 32 characters. Shape only.
[[nodiscard]] bool fix_qty_shaped(std::string_view value) noexcept;

/// OrdRejReason (103) for a violation code.
[[nodiscard]] int ord_rej_reason(std::string_view code) noexcept;

/// The answer to an order refused for `violation`. `body` is the order as
/// received, `seq_num` its MsgSeqNum, `exec_id` the ExecID to use if the
/// answer is an ExecutionReport.
[[nodiscard]] fixtures::OrderRefusal refusal_answer(const fixtures::OrderBody &body, std::uint64_t seq_num,
                                                    const ProfileViolation &violation,
                                                    const std::string &exec_id);

} // namespace faulthex::serve
