#include "faulthex/serve/refusal.hpp"

#include <algorithm>
#include <array>
#include <optional>

namespace faulthex::serve {
namespace {

/// A top-level body field as received, if present.
std::optional<std::string> top_level(const fixtures::OrderBody &body, std::string_view tag) {
  const auto found = std::ranges::find_if(body.fields, [&](const fixtures::BodyField &f) { return f.path == tag; });
  if (found == body.fields.end()) {
    return std::nullopt;
  }
  return found->value;
}

} // namespace

bool fix_qty_shaped(std::string_view value) noexcept {
  if (value.empty() || value.size() > 32) {
    return false;
  }
  if (value.front() == '-') {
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

bool fix44_side(std::string_view value) noexcept {
  if (value.size() != 1) {
    return false;
  }
  const char c = value.front();
  return (c >= '1' && c <= '9') || (c >= 'A' && c <= 'G');
}

int ord_rej_reason(std::string_view code) noexcept {
  constexpr std::array unsupported{std::string_view{"unsupported_side"}, std::string_view{"unsupported_ord_type"},
                                   std::string_view{"unsupported_time_in_force"},
                                   std::string_view{"unsupported_price"}, std::string_view{"unsupported_value"}};
  if (std::ranges::find(unsupported, code) != unsupported.end()) {
    return 11;
  }
  if (code == "quantity_above_max") {
    return 3;
  }
  if (code == "quantity_not_positive" || code == "unsupported_quantity") {
    return 13;
  }
  return 99;
}

fixtures::OrderRefusal refusal_answer(const fixtures::OrderBody &body, std::uint64_t seq_num,
                                      const ProfileViolation &violation, const std::string &exec_id) {
  const auto cl_ord_id = body.captured ? top_level(body, "11") : std::nullopt;
  const auto symbol = body.captured ? top_level(body, "55") : std::nullopt;
  const auto side = body.captured ? top_level(body, "54") : std::nullopt;
  const auto order_qty = body.captured ? top_level(body, "38") : std::nullopt;
  const auto cash_order_qty = body.captured ? top_level(body, "152") : std::nullopt;
  const bool qty_known = order_qty && fix_qty_shaped(*order_qty);
  fixtures::OrderRefusal answer;
  answer.text = violation.code;
  // An ExecutionReport Rejected must say which order it is about and repeat
  // its required fields: ClOrdID, Symbol, a Side, and OrderQty -- or nothing
  // for 38 when the order was sized by CashOrderQty (152). Without them it
  // would be an invalid report, so the answer is a BusinessMessageReject.
  if (cl_ord_id && !cl_ord_id->empty() && symbol && !symbol->empty() && side && fix44_side(*side)
      && (qty_known || cash_order_qty)) {
    answer.form = fixtures::OrderRefusal::Form::execution_report;
    answer.exec_id = exec_id;
    answer.cl_ord_id = *cl_ord_id;
    answer.symbol = *symbol;
    answer.side = *side;
    answer.order_qty = qty_known ? *order_qty : std::string{};
    answer.ord_rej_reason = ord_rej_reason(violation.code);
    return answer;
  }
  answer.form = fixtures::OrderRefusal::Form::business_reject;
  answer.ref_seq_num = seq_num;
  const bool fields_missing = violation.code == "missing_required_field" || !qty_known;
  answer.business_reject_reason = fields_missing ? 5 : 0;
  if (cl_ord_id && !cl_ord_id->empty()) {
    answer.business_reject_ref_id = *cl_ord_id;
  }
  return answer;
}

} // namespace faulthex::serve
