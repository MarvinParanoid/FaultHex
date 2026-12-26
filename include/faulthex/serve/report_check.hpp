#pragma once

// The scenario broker's last look at an ExecutionReport before it is sent
// (M1.1, contract section 10). The ledger built the report; this checks it
// independently of how it was built: the fields FIX 4.4 requires for its
// ExecType are there, the quantities and the status tell one story, and the
// report has a FIX form. A report that fails is not sent, and the run ends
// as an ERROR: a broker that would put a wrong report on the wire has no
// verdict to give.

#include "faulthex/model/ledger.hpp"
#include "faulthex/model/order.hpp"

#include <string>
#include <vector>

namespace faulthex::serve {

/// Every rule the report breaks, one sentence each; empty if it may be sent.
[[nodiscard]] std::vector<std::string> pre_send_violations(const model::ExecutionReport &report);

/// The same, and the report against the business fact: the book's order as
/// it stands after the action (identities, quantities, status, AvgPx) and the
/// order as received (ClOrdID, Symbol, Side, OrderQty, and Price echoed
/// exactly when the order carried one). The book is the ledger's; this compares, it does not
/// recompute from the report.
///
/// M1.2: the terms are compared with the order's terms in force (its last
/// accepted version), not with the NewOrderSingle once a replace was
/// accepted; ClOrdID and OrigClOrdID with what the report answers: the
/// request (Pending), the order's own ClOrdID (Trade, venue cancel, expiry).
[[nodiscard]] std::vector<std::string> pre_send_violations(const model::ExecutionReport &report,
                                                           const model::BookOrder &book,
                                                           const model::NewOrder &order);

/// The rules an OrderCancelReject (35=9) must keep before it is sent (M1.2):
/// OrderID, ClOrdID and OrigClOrdID present (OrderID "NONE" only for an
/// unknown order, with OrdStatus Rejected), CxlRejResponseTo 1 or 2,
/// CxlRejReason one FaultHex uses (0, 1, 2, 3, 6, 99), a FIX OrdStatus, and a
/// non-empty broker code as Text.
struct CancelRejectFacts {
  std::string order_id;
  std::string cl_ord_id;
  std::string orig_cl_ord_id;
  char ord_status{'0'};
  char response_to{'1'};
  int reason{99};
  std::string text;
};
[[nodiscard]] std::vector<std::string> cancel_reject_violations(const CancelRejectFacts &reject);

} // namespace faulthex::serve
