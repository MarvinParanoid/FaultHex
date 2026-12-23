#pragma once

// Translation between the domain model and stock FIX44 generated messages.
//
// Numbers cross this boundary as text, never as a double. QuickFIX models
// QTY and PRICE as DoubleField, and letting a price round-trip through a
// double is how an exact 10.00 becomes 9.9999999999999982. Quantities and
// prices are therefore set and read with the string field API, so the bytes
// on the wire are the bytes the domain decided on.
//
// Session fields -- 8, 9, 34, 49, 52, 56, 10 -- are left entirely to QuickFIX.
// Hand-setting any of them would make the experiment's sequence numbers an
// artefact of the fixture rather than of the engine under test.

#include "faulthex/fixtures/order_read.hpp"
#include "faulthex/model/order.hpp"

#include <quickfix/Message.h>
#include <quickfix/fix44/ExecutionReport.h>
#include <quickfix/fix44/NewOrderSingle.h>

#include <expected>
#include <string>

namespace faulthex::fixtures {

[[nodiscard]] std::expected<model::Quantity, std::string> parse_quantity(std::string_view text);

[[nodiscard]] FIX44::NewOrderSingle to_fix(const model::NewOrder &order);
/// Reads a NewOrderSingle. A failure says which of the four kinds it is (see
/// order_read.hpp): a correct FIX value the model does not represent is
/// unsupported_value, never malformed.
[[nodiscard]] std::expected<model::NewOrder, OrderReadError> from_fix_order(const FIX::Message &message);

/// Supported (ExecType, OrdStatus) pairs, and nothing else:
///   New   / New             -> 150=0 39=0
///   Trade / PartiallyFilled -> 150=F 39=1
///   Trade / Filled          -> 150=F 39=2
/// Any other pair -- PendingNew above all, which is local to the client -- is
/// refused rather than sent as something it is not.
[[nodiscard]] std::expected<FIX44::ExecutionReport, std::string>
to_fix(const model::ExecutionReport &report);
/// The inverse of the table above. Refuses statuses outside it, pairs that
/// contradict each other, and a supported status whose LeavesQty contradicts
/// it (Filled with leaves, PartiallyFilled without).
[[nodiscard]] std::expected<model::ExecutionReport, std::string>
from_fix_report(const FIX::Message &message);

} // namespace faulthex::fixtures
