#include "faulthex/serve/report_check.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <string_view>

namespace faulthex::serve {

std::vector<std::string> pre_send_violations(const model::ExecutionReport &r) {
  using model::ExecType;
  using model::OrdStatus;
  std::vector<std::string> out;
  const auto require = [&](bool ok, std::string rule) {
    if (!ok) {
      out.push_back(std::move(rule));
    }
  };
  // Present on every ExecutionReport of the scenario profile.
  require(!r.order_id.empty(), "OrderID (37) is empty");
  require(!r.cl_ord_id.empty(), "ClOrdID (11) is empty");
  require(!r.exec_id.empty(), "ExecID (17) is empty");
  require(!r.symbol.empty(), "Symbol (55) is empty");
  require(r.order_qty > 0, std::format("OrderQty (38) {} is not positive", r.order_qty));
  require(r.cum_qty >= 0 && r.leaves_qty >= 0, "CumQty (14) and LeavesQty (151) must not be negative");
  require(r.cum_qty <= r.order_qty, std::format("CumQty {} exceeds OrderQty {}", r.cum_qty, r.order_qty));
  require(r.avg_px6.has_value(), "AvgPx (6) has no six-decimal value");
  require(!r.poss_dup, "a new report must not carry PossDupFlag");

  const bool trade = r.exec_type == ExecType::Trade;
  require(trade == r.last_qty.has_value() && trade == r.last_px.has_value(),
          trade ? "a Trade report needs LastQty (32) and LastPx (31)"
                : "only a Trade report carries LastQty (32) and LastPx (31)");
  if (trade && r.last_qty) {
    require(*r.last_qty > 0, "LastQty (32) is not positive");
    require(*r.last_qty <= r.cum_qty, "LastQty (32) exceeds CumQty (14)");
  }
  if (trade && r.last_px) {
    require(r.last_px->scaled() > 0, "LastPx (31) is not positive");
  }
  require(r.exec_type == ExecType::Rejected || !r.ord_rej_reason.has_value(),
          "only a Rejected report carries OrdRejReason (103)");

  // A pending report keeps the terms in force: OrderQty = CumQty + LeavesQty
  // holds while a request is pending, as for an open order.
  const bool pending = r.ord_status == OrdStatus::PendingCancel || r.ord_status == OrdStatus::PendingReplace;
  const bool open = r.ord_status == OrdStatus::New || r.ord_status == OrdStatus::PartiallyFilled || pending;
  if (open || r.ord_status == OrdStatus::Filled) {
    require(r.cum_qty + r.leaves_qty == r.order_qty,
            std::format("CumQty {} + LeavesQty {} is not OrderQty {}", r.cum_qty, r.leaves_qty, r.order_qty));
  } else {
    require(r.leaves_qty == 0, std::format("LeavesQty {} on a closed order", r.leaves_qty));
  }
  switch (r.exec_type) {
  case ExecType::New:
    require(r.ord_status == OrdStatus::New && r.cum_qty == 0, "a New report is OrdStatus New with CumQty 0");
    break;
  case ExecType::Trade:
    // While a request is pending the trade reports 39=6/E, whatever is left
    // (FIX 4.4 Vol 4, B.1.c and C.1.b).
    require(pending || r.ord_status == (r.leaves_qty == 0 ? OrdStatus::Filled : OrdStatus::PartiallyFilled),
            "a Trade report is PartiallyFilled with quantity left, Filled with none, or Pending while a request is");
    break;
  case ExecType::PendingCancel:
    require(r.ord_status == OrdStatus::PendingCancel, "a Pending Cancel report is OrdStatus Pending Cancel");
    break;
  case ExecType::PendingReplace:
    require(r.ord_status == OrdStatus::PendingReplace, "a Pending Replace report is OrdStatus Pending Replace");
    break;
  case ExecType::Replaced:
    require(r.ord_status == (r.leaves_qty == 0 ? OrdStatus::Filled
                             : r.cum_qty == 0  ? OrdStatus::New
                                               : OrdStatus::PartiallyFilled),
            "a Replaced report carries the status under the new terms: New, PartiallyFilled or Filled");
    break;
  case ExecType::Rejected:
    require(r.ord_status == OrdStatus::Rejected && r.cum_qty == 0 && r.ord_rej_reason.has_value()
                && (!r.avg_px6 || r.avg_px6->micros() == 0),
            "a Rejected report is OrdStatus Rejected, with OrdRejReason, CumQty 0 and AvgPx 0");
    break;
  case ExecType::Canceled:
    require(r.ord_status == OrdStatus::Canceled, "a Canceled report is OrdStatus Canceled");
    break;
  case ExecType::Expired:
    require(r.ord_status == OrdStatus::Expired, "an Expired report is OrdStatus Expired");
    break;
  }
  if (r.cum_qty == 0 && r.avg_px6) {
    require(r.avg_px6->micros() == 0, "AvgPx is not 0 with nothing executed");
  }
  const bool answers_request = r.exec_type == ExecType::PendingCancel || r.exec_type == ExecType::PendingReplace
                            || r.exec_type == ExecType::Replaced;
  if (answers_request) {
    require(r.orig_cl_ord_id.has_value() && !r.orig_cl_ord_id->empty(),
            "a report answering a request carries OrigClOrdID (41)");
  } else if (r.exec_type != ExecType::Canceled) {
    require(!r.orig_cl_ord_id.has_value(), "only a report answering a request carries OrigClOrdID (41)");
  }
  if (r.orig_cl_ord_id) {
    require(*r.orig_cl_ord_id != r.cl_ord_id, "OrigClOrdID (41) repeats ClOrdID (11)");
  }
  return out;
}

std::vector<std::string> pre_send_violations(const model::ExecutionReport &r, const model::BookOrder &book,
                                             const model::NewOrder &order) {
  auto out = pre_send_violations(r);
  const auto require = [&](bool ok, std::string rule) {
    if (!ok) {
      out.push_back(std::move(rule));
    }
  };
  // The order as received: what no request can change.
  require(r.symbol == order.symbol, "Symbol (55) is not the order's");
  require(r.side == order.side, std::format("Side (54) {} is not the order's {}", model::to_string(r.side),
                                            model::to_string(order.side)));
  // The terms in force: the last accepted version, which is the order as
  // received until a replace is accepted (M1.2).
  if (book.versions.empty()) {
    out.emplace_back("the book holds no accepted version of the order");
  } else {
    const auto &terms = book.versions.back();
    require(r.order_qty == terms.order_qty,
            std::format("OrderQty (38) {} is not the order's {} in force", r.order_qty, terms.order_qty));
    require(r.price == terms.price, "Price (44) is not the order's limit in force");
    if (book.versions.size() == 1) {
      require(r.order_qty == order.order_qty && r.price == order.price,
              "OrderQty (38) and Price (44) are not the order's as received");
    }
    // Which ClOrdID the report is under, and which it answers.
    switch (r.exec_type) {
    case model::ExecType::PendingCancel:
    case model::ExecType::PendingReplace:
      require(book.request.has_value() && r.cl_ord_id == book.request->cl_ord_id,
              "ClOrdID (11) of a Pending report is not the open request's");
      require(r.orig_cl_ord_id == book.cl_ord_id, "OrigClOrdID (41) of a Pending report is not the order's ClOrdID");
      break;
    case model::ExecType::Replaced:
      require(book.versions.size() >= 2 && r.cl_ord_id == terms.cl_ord_id && r.cl_ord_id == book.cl_ord_id,
              "ClOrdID (11) of a Replaced report is not the accepted version's");
      require(book.versions.size() >= 2 && r.orig_cl_ord_id == book.versions[book.versions.size() - 2].cl_ord_id,
              "OrigClOrdID (41) of a Replaced report is not the replaced version's");
      break;
    case model::ExecType::Canceled:
      if (r.orig_cl_ord_id) {
        // Canceled on request: under the request's ClOrdID, answering the
        // last accepted version's.
        require(r.cl_ord_id == book.cl_ord_id && r.orig_cl_ord_id == terms.cl_ord_id,
                "ClOrdID (11) / OrigClOrdID (41) of a Canceled report are not the request's and the order's");
      } else {
        require(r.cl_ord_id == book.cl_ord_id && book.cl_ord_id == terms.cl_ord_id,
                "ClOrdID (11) is not the order's");
      }
      break;
    case model::ExecType::New:
    case model::ExecType::Trade:
    case model::ExecType::Rejected:
    case model::ExecType::Expired:
      require(r.cl_ord_id == book.cl_ord_id && book.cl_ord_id == terms.cl_ord_id, "ClOrdID (11) is not the order's");
      break;
    }
  }
  // The book after the action.
  require(r.order_id == book.order_id, "OrderID (37) is not the book's");
  require(r.cum_qty == book.cum_qty, std::format("CumQty {} is not the book's {}", r.cum_qty, book.cum_qty));
  require(r.leaves_qty == book.leaves_qty,
          std::format("LeavesQty {} is not the book's {}", r.leaves_qty, book.leaves_qty));
  const auto projected = model::wire_status(book);
  require(r.ord_status == projected, std::format("OrdStatus {} is not the book's {}", model::to_string(r.ord_status),
                                                 model::to_string(projected)));
  require(r.avg_px6 == book.avg_px6, "AvgPx (6) is not the book's");
  require(!book.exec_ids.empty() && book.exec_ids.back() == r.exec_id, "ExecID (17) is not the book's latest");
  return out;
}

std::vector<std::string> cancel_reject_violations(const CancelRejectFacts &c) {
  std::vector<std::string> out;
  const auto require = [&](bool ok, std::string rule) {
    if (!ok) {
      out.push_back(std::move(rule));
    }
  };
  require(!c.order_id.empty(), "OrderID (37) is empty");
  require(!c.cl_ord_id.empty(), "ClOrdID (11) is empty");
  require(!c.orig_cl_ord_id.empty(), "OrigClOrdID (41) is empty");
  require(c.response_to == '1' || c.response_to == '2', "CxlRejResponseTo (434) is neither 1 nor 2");
  constexpr std::array kReasons{0, 1, 2, 3, 6, 99};
  require(std::ranges::find(kReasons, c.reason) != kReasons.end(),
          std::format("CxlRejReason (102) {} is not one the broker uses", c.reason));
  constexpr std::string_view kStatuses = "0124568ACE";
  require(kStatuses.find(c.ord_status) != std::string_view::npos,
          std::format("OrdStatus (39) '{}' is not a status the broker reports", c.ord_status));
  // An unknown order has no OrderID and no status of its own (FIX 4.4 Vol 4, B.1.f).
  require((c.order_id == "NONE") == (c.reason == 1), "OrderID NONE goes with CxlRejReason 1 (unknown order) only");
  if (c.order_id == "NONE") {
    require(c.ord_status == '8', "an unknown order is reported with OrdStatus 8 (Rejected)");
  }
  require(!c.text.empty(), "Text (58) carries no broker code");
  return out;
}

} // namespace faulthex::serve
