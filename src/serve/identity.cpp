#include "faulthex/serve/identity.hpp"

#include <map>

namespace faulthex::serve {
namespace {

constexpr std::string_view kTransactTime = "60";

std::map<std::string, std::string> by_path(const fixtures::OrderBody &body) {
  std::map<std::string, std::string> out;
  for (const auto &field : body.fields) {
    // A path appears once in a well-formed body. If it ever appeared twice,
    // keeping both apart (suffixing) would still compare them; overwriting
    // would lose one silently.
    auto key = field.path;
    while (out.contains(key)) {
      key += "+";
    }
    out.emplace(std::move(key), field.value);
  }
  return out;
}

} // namespace

std::string_view to_string(Correspondence correspondence) noexcept {
  switch (correspondence) {
  case Correspondence::identical:       return "identical";
  case Correspondence::same_intent:     return "same_intent";
  case Correspondence::content_differs: return "content_differs";
  case Correspondence::different_order: return "different_order";
  case Correspondence::unclassifiable:  return "unclassifiable";
  }
  return "unknown";
}

OrderComparison compare(const fixtures::OrderBody &earlier, const fixtures::OrderBody &later) {
  OrderComparison out;
  if (!earlier.captured || !later.captured) {
    out.kind = Correspondence::unclassifiable;
    return out;
  }
  if (!earlier.cl_ord_id || !later.cl_ord_id || *earlier.cl_ord_id != *later.cl_ord_id) {
    out.kind = Correspondence::different_order;
    return out;
  }
  const auto a = by_path(earlier);
  const auto b = by_path(later);
  for (const auto &[path, value] : a) {
    const auto other = b.find(path);
    if (other == b.end() || other->second != value) {
      out.differing_fields.push_back(path);
    }
  }
  for (const auto &[path, value] : b) {
    if (!a.contains(path)) {
      out.differing_fields.push_back(path);
    }
  }
  for (const auto &path : out.differing_fields) {
    out.transact_time_differs = out.transact_time_differs || path == kTransactTime;
  }
  if (out.differing_fields.empty()) {
    out.kind = Correspondence::identical;
  } else if (out.differing_fields.size() == 1 && out.transact_time_differs) {
    out.kind = Correspondence::same_intent;
  } else {
    out.kind = Correspondence::content_differs;
  }
  return out;
}

LaterDecision decide(Correspondence correspondence, bool modelled_equal) noexcept {
  const bool repeat = correspondence == Correspondence::identical
                   || correspondence == Correspondence::same_intent;
  return repeat && modelled_equal ? LaterDecision::ignore_as_repeat
                                  : LaterDecision::refuse_as_second_order;
}

} // namespace faulthex::serve
