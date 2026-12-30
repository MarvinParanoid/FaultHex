#include "faulthex/serve/request_routing.hpp"

#include "faulthex/serve/identity.hpp"
#include "faulthex/serve/scenario.hpp"

#include <algorithm>

namespace faulthex::serve {
namespace {

bool contains(const std::vector<std::string> &list, std::string_view value) {
  return std::ranges::find(list, value) != list.end();
}

/// A whole FIX quantity: digits, optionally followed by a point and zeros
/// ("80", "80.00"). Nothing if it is not one, is zero, or exceeds 10^12.
std::optional<model::Quantity> whole_quantity(std::string_view text) {
  std::string_view digits = text;
  if (const auto dot = text.find('.'); dot != std::string_view::npos) {
    digits = text.substr(0, dot);
    const auto fraction = text.substr(dot + 1);
    if (fraction.empty() || fraction.find_first_not_of('0') != std::string_view::npos) {
      return std::nullopt;
    }
  }
  if (digits.empty() || digits.size() > 13 || digits.find_first_not_of("0123456789") != std::string_view::npos) {
    return std::nullopt;
  }
  model::Quantity q = 0;
  for (const char c : digits) {
    q = q * 10 + (c - '0'); // at most 13 digits: no overflow
  }
  if (q <= 0 || q > kMaxScenarioQty) {
    return std::nullopt;
  }
  return q;
}

Routing refuse(Routing r, Route route, int reason, std::string text) {
  r.route = route;
  r.cxl_rej_reason = reason;
  r.text = std::move(text);
  return r;
}

} // namespace

std::string_view to_string(Route route) noexcept {
  switch (route) {
  case Route::unanswerable:        return "unanswerable";
  case Route::duplicate_delivery:  return "duplicate_delivery";
  case Route::duplicate_cl_ord_id: return "duplicate_cl_ord_id";
  case Route::unknown_order:       return "unknown_order";
  case Route::ambiguous_order:     return "ambiguous_order";
  case Route::already_pending:     return "already_pending";
  case Route::too_late:            return "too_late";
  case Route::stale_version:       return "stale_version";
  case Route::order_id_mismatch:   return "order_id_mismatch";
  case Route::side_mismatch:       return "side_mismatch";
  case Route::symbol_mismatch:     return "symbol_mismatch";
  case Route::ord_type_change:     return "ord_type_change";
  case Route::invalid_qty:         return "invalid_qty";
  case Route::invalid_price:       return "invalid_price";
  case Route::missing_price:       return "missing_price";
  case Route::valid:               return "valid";
  }
  return "unknown";
}

std::string_view to_string(RefersTo refers_to) noexcept {
  switch (refers_to) {
  case RefersTo::none:      return "none";
  case RefersTo::current:   return "current";
  case RefersTo::pending:   return "pending";
  case RefersTo::earlier:   return "earlier";
  case RefersTo::refused:   return "refused";
  case RefersTo::unknown:   return "unknown";
  case RefersTo::ambiguous: return "ambiguous";
  }
  return "unknown";
}

OrderReference locate(std::string_view orig_cl_ord_id, const std::vector<OrderView> &orders) {
  if (orig_cl_ord_id.empty()) {
    return OrderReference{}; // an order without a book entry has empty ClOrdIDs
  }
  const auto in_use = [&](const OrderView &o) {
    return o.cl_ord_id == orig_cl_ord_id ? RefersTo::current
           : o.open_cl_ord_id == orig_cl_ord_id ? RefersTo::pending
                                                : RefersTo::none;
  };
  const auto before = [&](const OrderView &o) {
    return contains(o.earlier_cl_ord_ids, orig_cl_ord_id) ? RefersTo::earlier : RefersTo::none;
  };
  const auto refused = [&](const OrderView &o) {
    return contains(o.refused_cl_ord_ids, orig_cl_ord_id) ? RefersTo::refused : RefersTo::none;
  };
  const auto among = [&](const auto &relation) {
    OrderReference found;
    for (std::size_t i = 0; i < orders.size(); ++i) {
      const auto how = relation(orders[i]);
      if (how == RefersTo::none) {
        continue;
      }
      if (found.order) {
        return OrderReference{.order = std::nullopt, .refers_to = RefersTo::ambiguous};
      }
      found = OrderReference{.order = i, .refers_to = how};
    }
    return found;
  };
  auto found = among(in_use);
  if (found.refers_to == RefersTo::unknown) {
    found = among(before);
  }
  if (found.refers_to == RefersTo::unknown) {
    found = among(refused);
  }
  return found;
}

Routing route(const RequestFacts &request, const std::vector<OrderView> &orders,
              const std::vector<EarlierRequest> &earlier, const std::set<std::string> &order_cl_ord_ids) {
  Routing r;
  // 1. Without both identifiers no OrderCancelReject can say which request
  //    it answers. The FIX engine normally refuses such a message first.
  if (!request.cl_ord_id || request.cl_ord_id->empty() || !request.orig_cl_ord_id
      || request.orig_cl_ord_id->empty()) {
    r.route = Route::unanswerable;
    return r;
  }
  const auto &cl = *request.cl_ord_id;
  const auto &orig = *request.orig_cl_ord_id;

  const auto named = locate(orig, orders);
  r.order = named.order;
  r.refers_to = named.refers_to;
  r.reject_orig_cl_ord_id = orig;

  // 2. Identity before state: a request already received, again.
  bool used = order_cl_ord_ids.contains(cl);
  for (const auto &e : earlier) {
    if (e.cl_ord_id != cl) {
      continue;
    }
    const auto comparison = compare(e.body, request.body);
    if (comparison.kind == Correspondence::identical || comparison.kind == Correspondence::same_intent) {
      r.route = Route::duplicate_delivery;
      if (r.order != e.order) { // the ClOrdIDs changed hands since: a repeat stays with its original
        r.order = e.order;
        r.refers_to = e.refers_to;
      }
      return r;
    }
    used = true; // but another message under this ClOrdID may still be the one repeated
  }
  r.cl_ord_id_used = used;

  // 3. No order, or no single one, to answer about.
  if (!r.order) {
    return r.refers_to == RefersTo::ambiguous ? refuse(r, Route::ambiguous_order, 1, "ambiguous_orig_cl_ord_id")
                                              : refuse(r, Route::unknown_order, 1, "unknown_order");
  }
  const auto &o = orders[*r.order];
  // FIX 4.4 Vol 4, tag 41 in an OrderCancelReject: the last accepted ClOrdID,
  // never that of a request still open.
  if (o.request_open) {
    r.reject_orig_cl_ord_id = o.cl_ord_id;
  }
  // 4. A ClOrdID already spent in this run, for something else.
  if (used) {
    return refuse(r, Route::duplicate_cl_ord_id, 6, "duplicate_cl_ord_id");
  }
  // 5. One unresolved request per order (FaultHex policy, FIX D.2.d).
  if (o.request_open) {
    return refuse(r, Route::already_pending, 3, "request_already_pending");
  }
  // 6. Nothing left to cancel or replace.
  if (o.done) {
    return refuse(r, Route::too_late, 0, "order_already_done");
  }
  // 7. OrigClOrdID must be the last accepted ClOrdID (FIX: "the previous
  //    non rejected order").
  if (r.refers_to != RefersTo::current) {
    return refuse(r, Route::stale_version, 99, "stale_orig_cl_ord_id");
  }
  // 8. The request must describe the order it names.
  if (request.order_id && !request.order_id->empty() && *request.order_id != o.order_id) {
    return refuse(r, Route::order_id_mismatch, 99, "order_id_mismatch");
  }
  const auto side = request.side == "1" ? std::optional{model::Side::Buy}
                    : request.side == "2" ? std::optional{model::Side::Sell}
                                          : std::nullopt;
  if (side != o.side) {
    return refuse(r, Route::side_mismatch, 99, "side_mismatch");
  }
  if (request.symbol != o.symbol) {
    return refuse(r, Route::symbol_mismatch, 99, "symbol_mismatch");
  }
  if (request.kind == RequestKind::cancel) {
    r.route = Route::valid;
    return r;
  }
  // 9. Replace: OrdType kept, the new total quantity and, for a limit
  //    order, the new limit price.
  const auto ord_type = request.ord_type == "1" ? std::optional{model::OrdType::Market}
                        : request.ord_type == "2" ? std::optional{model::OrdType::Limit}
                                                  : std::nullopt;
  if (ord_type != o.ord_type) {
    return refuse(r, Route::ord_type_change, 99, "ord_type_change_not_supported");
  }
  r.qty = request.order_qty ? whole_quantity(*request.order_qty) : std::nullopt;
  if (!r.qty) {
    return refuse(r, Route::invalid_qty, 99, "invalid_order_qty");
  }
  if (o.ord_type == model::OrdType::Limit) {
    if (!request.price) {
      r.route = Route::missing_price;
      r.text = "missing_limit_price";
      return r;
    }
    const auto price = model::Price::parse_wire(*request.price);
    if (!price || price->scaled() <= 0) {
      return refuse(r, Route::invalid_price, 99, "unsupported_price");
    }
    r.price = *price;
  }
  r.route = Route::valid;
  return r;
}

} // namespace faulthex::serve
