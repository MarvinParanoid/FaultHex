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
//   2. an earlier request again, same    duplicate_delivery (the P1.1.1 rule
//      kind, ClOrdID and content         for orders)
//   3. OrigClOrdID names no order        unknown_order (102=1, 37=NONE)
//      ... or more than one              ambiguous_order (102=1, 37=NONE)
//   4. ClOrdID already used in the run   duplicate_cl_ord_id (102=6)
//   5. the order has a request open      already_pending (102=3): FaultHex
//                                        keeps one unresolved request per order
//   6. the order is done                 too_late (102=0)
//   7. OrigClOrdID is not the current    stale_version (102=99): an earlier
//      accepted ClOrdID                  version, or a request that was refused
//   8. OrderID, Side, Symbol, OrdType    *_mismatch (102=99)
//      differ from the order
//   9. Replace terms unusable            invalid_qty / invalid_price (102=99);
//                                        missing_price (35=j, reason 5)
//  10. otherwise                         valid
//
// 3 comes before 4 because an answer that names no order carries OrderID NONE,
// and NONE goes with CxlRejReason 1 alone (FIX 4.4 Vol 4, tag 37 in 35=9).
//
// Which order an OrigClOrdID names is decided in one place, locate(). The
// request's OrderID (37) never helps to choose: it is only checked (8).
//
// Which of these FIX 4.4 requires and which are FaultHex's policy is set out
// in docs/scenarios.md ("Cancel and replace").

#include "faulthex/fixtures/order_read.hpp"
#include "faulthex/model/ledger.hpp"
#include "faulthex/model/order.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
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
  std::string open_cl_ord_id{};                ///< ClOrdID of the unresolved request, if one is open
  bool request_open{};                         ///< a request is unresolved (held, outstanding or pending)
  model::OrdStatus status{model::OrdStatus::New}; ///< in the book; a pending request does not show here
  bool done{};                                 ///< Filled, Canceled, Rejected or Expired
  model::Side side{model::Side::Buy};
  std::string symbol;
  model::OrdType ord_type{model::OrdType::Limit};
};

enum class Route : std::uint8_t {
  unanswerable,
  duplicate_delivery,
  duplicate_cl_ord_id,
  unknown_order,
  ambiguous_order,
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

/// How the request's OrigClOrdID relates to the order it names. `pending`:
/// it is the ClOrdID of the order's request still open. `ambiguous`: more than
/// one order goes by it, so it names none.
enum class RefersTo : std::uint8_t { none, current, pending, earlier, refused, unknown, ambiguous };
[[nodiscard]] std::string_view to_string(RefersTo refers_to) noexcept;

/// A request the run has already answered or taken under a ClOrdID. One that was
/// refused for reusing a ClOrdID is one too: its repeat is no new request.
struct EarlierRequest {
  RequestKind kind{RequestKind::cancel};
  std::string cl_ord_id;
  fixtures::OrderBody body;
  std::optional<std::size_t> order{};  ///< the order it was about, for a repeat of it
  RefersTo refers_to{RefersTo::none};  ///< and how it named that order
};

/// The order an OrigClOrdID names, and how; no order for unknown and ambiguous.
struct OrderReference {
  std::optional<std::size_t> order; ///< index into the views
  RefersTo refers_to{RefersTo::unknown};
};

/// Looks among all orders, whatever their sequence. First the ClOrdIDs in use,
/// an order's current one or that of its open request; then the ones an order
/// had before; then those of refused requests. The first of the three groups
/// in which any order goes by the ClOrdID decides: one order there is the
/// answer, two or more are `ambiguous`.
[[nodiscard]] OrderReference locate(std::string_view orig_cl_ord_id, const std::vector<OrderView> &orders);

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
  /// The OrigClOrdID (41) of that reject: the order's last accepted ClOrdID
  /// when it is refused because of the open request, otherwise as received.
  std::string reject_orig_cl_ord_id;
  /// The request's ClOrdID was used before in the run (with other content).
  /// Set for unknown_order and ambiguous_order too, whose answer cannot say so.
  bool cl_ord_id_used{};
  /// Whether this is a new request: not a repeat, and nameable. Only a new
  /// request about an order can decide that order's client expectation.
  [[nodiscard]] bool is_new() const noexcept {
    return route != Route::unanswerable && route != Route::duplicate_delivery;
  }
};

/// `cl_ord_id_used`: whether a message of the run, an order or a request, has
/// used the request's ClOrdID. Decides only when it repeats none of `earlier`.
[[nodiscard]] Routing route(const RequestFacts &request, const std::vector<OrderView> &orders,
                            const std::vector<EarlierRequest> &earlier, bool cl_ord_id_used);

} // namespace faulthex::serve
