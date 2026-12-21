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

#include "faulthex/model/order.hpp"

#include <quickfix/Message.h>
#include <quickfix/fix44/ExecutionReport.h>
#include <quickfix/fix44/NewOrderSingle.h>

#include <expected>
#include <string>

namespace faulthex::fixtures {

[[nodiscard]] std::expected<model::Quantity, std::string> parse_quantity(std::string_view text);

[[nodiscard]] FIX44::NewOrderSingle to_fix(const model::NewOrder &order);
[[nodiscard]] std::expected<model::NewOrder, std::string> from_fix_order(const FIX::Message &message);

[[nodiscard]] FIX44::ExecutionReport to_fix(const model::ExecutionReport &report);
[[nodiscard]] std::expected<model::ExecutionReport, std::string>
from_fix_report(const FIX::Message &message);

} // namespace faulthex::fixtures
