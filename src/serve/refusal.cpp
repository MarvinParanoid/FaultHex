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
  fixtures::OrderRefusal answer;
  answer.text = violation.code;
  if (cl_ord_id && !cl_ord_id->empty() && symbol && !symbol->empty() && side && fix44_side(*side)) {
    answer.form = fixtures::OrderRefusal::Form::execution_report;
    answer.exec_id = exec_id;
    answer.cl_ord_id = *cl_ord_id;
    answer.symbol = *symbol;
    answer.side = *side;
    answer.ord_rej_reason = ord_rej_reason(violation.code);
    return answer;
  }
  answer.form = fixtures::OrderRefusal::Form::business_reject;
  answer.ref_seq_num = seq_num;
  answer.business_reject_reason = violation.code == "missing_required_field" ? 5 : 0;
  return answer;
}

} // namespace faulthex::serve
