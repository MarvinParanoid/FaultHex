#pragma once

// Which order an OrderCancelRequest (35=F) or OrderCancelReplaceRequest
// (35=G) is about, and whether it can be acted on at all (M1.2).
//
// A pure function of the request and of what the run knows: no clock, no
// engine, no ledger. The runner asks it first, for every request, and only
// a request routed `valid` can meet a client expectation. Identity is
// answered before state, and both before the scenario: a repeat never
// consumes a step, and a request about order B never touches order A.
//
// The checks, in order; the first that applies decides:
//
//   1. no ClOrdID or OrigClOrdID         unanswerable (nothing can name it)
//   2. ClOrdID already used in the run   duplicate_delivery when it repeats an
//                                        earlier request (same content, the
//                                        P1.1.1 rule for orders), otherwise
//                                        duplicate_cl_ord_id (102=6)
//   3. OrigClOrdID names no order        unknown_order (102=1, 37=NONE)
//   4. the order has a request open      already_pending (102=3): FaultHex
//                                        keeps one unresolved request per order
//   5. the order is done                 too_late (102=0)
//   6. OrigClOrdID is not the current    stale_version (102=99): an earlier
//      accepted ClOrdID                  version, or a request that was refused
//   7. OrderID, Side, Symbol, OrdType    *_mismatch (102=99)
//      differ from the order
//   8. Replace terms unusable            invalid_qty / invalid_price (102=99);
//                                        missing_price (35=j, reason 5)
//   9. otherwise                         valid
//
// Which of these FIX 4.4 requires and which are FaultHex's policy is set out
// in docs/scenarios.md ("Cancel and replace").

#include "faulthex/fixtures/order_read.hpp"
#include "faulthex/model/ledger.hpp"
#include "faulthex/model/order.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace faulthex::serve {

using model::RequestKind;

/// A request as received: identifiers and the fields routing reads, as text.
/// In memory only; values reach the artifacts only through the allow-list.
struct RequestFacts {
  RequestKind kind{RequestKind::cancel};
  std::optional<std::string> cl_ord_id;      ///< 11
  std::optional<std::string> orig_cl_ord_id; ///< 41
  std::optional<std::string> order_id;       ///< 37
  std::optional<std::string> side;           ///< 54
  std::optional<std::string> symbol;         ///< 55
  std::optional<std::string> order_qty;      ///< 38
  std::optional<std::string> price;          ///< 44
  std::optional<std::string> ord_type;       ///< 40
  fixtures::OrderBody body;                  ///< for telling a repeat from a reuse
};

/// What routing needs to know about one order of the run.
struct OrderView {
  std::string order_id;
  std::string cl_ord_id;                       ///< the current, last accepted ClOrdID
  std::vector<std::string> earlier_cl_ord_ids; ///< ClOrdIDs this order was known by before
  std::vector<std::string> refused_cl_ord_ids; ///< ClOrdIDs of its requests that were refused
  bool request_open{};                         ///< a request is unresolved (held, outstanding or pending)
  bool done{};                                 ///< Filled, Canceled, Rejected or Expired
  model::Side side{model::Side::Buy};
  std::string symbol;
  model::OrdType ord_type{model::OrdType::Limit};
};

/// A request the run has already taken a ClOrdID from.
struct EarlierRequest {
  std::string cl_ord_id;
  fixtures::OrderBody body;
};

enum class Route : std::uint8_t {
  unanswerable,
  duplicate_delivery,
  duplicate_cl_ord_id,
  unknown_order,
  already_pending,
  too_late,
  stale_version,
  order_id_mismatch,
  side_mismatch,
  symbol_mismatch,
  ord_type_change,
  invalid_qty,
  invalid_price,
  missing_price,
  valid,
};
[[nodiscard]] std::string_view to_string(Route route) noexcept;

/// How the request's OrigClOrdID relates to the order it names.
enum class RefersTo : std::uint8_t { none, current, earlier, refused, unknown };
[[nodiscard]] std::string_view to_string(RefersTo refers_to) noexcept;

struct Routing {
  Route route{Route::unanswerable};
  /// Index into the views, when the request names a known order.
  std::optional<std::size_t> order;
  RefersTo refers_to{RefersTo::none};
  /// Replace: the new terms as received, once they could be read.
  std::optional<model::Quantity> qty;
  std::optional<model::Price> price;
  /// The OrderCancelReject the broker sends for this route: CxlRejReason
  /// (102) and the broker's stable Text (58). Not used for valid,
  /// duplicate_delivery, unanswerable and missing_price.
  int cxl_rej_reason{99};
  std::string text;
  /// Whether this is a new request: not a repeat, and nameable. Only a new
  /// request about an order can decide that order's client expectation.
  [[nodiscard]] bool is_new() const noexcept {
    return route != Route::unanswerable && route != Route::duplicate_delivery;
  }
};

/// `order_cl_ord_ids`: the ClOrdID of every NewOrderSingle the run received.
[[nodiscard]] Routing route(const RequestFacts &request, const std::vector<OrderView> &orders,
                            const std::vector<EarlierRequest> &earlier, const std::set<std::string> &order_cl_ord_ids);

} // namespace faulthex::serve
