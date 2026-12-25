#include "faulthex/serve/report_check.hpp"

#include <format>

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

  const bool open = r.ord_status == OrdStatus::New || r.ord_status == OrdStatus::PartiallyFilled;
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
    require(r.ord_status == (r.leaves_qty == 0 ? OrdStatus::Filled : OrdStatus::PartiallyFilled),
            "a Trade report is PartiallyFilled with quantity left, Filled with none");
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
  // The order as received.
  require(r.cl_ord_id == order.cl_ord_id, "ClOrdID (11) is not the order's");
  require(r.symbol == order.symbol, "Symbol (55) is not the order's");
  require(r.side == order.side, std::format("Side (54) {} is not the order's {}", model::to_string(r.side),
                                            model::to_string(order.side)));
  require(r.order_qty == order.order_qty,
          std::format("OrderQty (38) {} is not the order's {}", r.order_qty, order.order_qty));
  require(r.price == order.price, "Price (44) is not echoed as the order gave it");
  // The book after the action.
  require(r.order_id == book.order_id, "OrderID (37) is not the book's");
  require(r.cum_qty == book.cum_qty, std::format("CumQty {} is not the book's {}", r.cum_qty, book.cum_qty));
  require(r.leaves_qty == book.leaves_qty,
          std::format("LeavesQty {} is not the book's {}", r.leaves_qty, book.leaves_qty));
  require(r.ord_status == book.status, std::format("OrdStatus {} is not the book's {}",
                                                   model::to_string(r.ord_status), model::to_string(book.status)));
  require(r.avg_px6 == book.avg_px6, "AvgPx (6) is not the book's");
  require(!book.exec_ids.empty() && book.exec_ids.back() == r.exec_id, "ExecID (17) is not the book's latest");
  return out;
}

} // namespace faulthex::serve
