#pragma once

// The broker's answer to an order it refuses (P1.1.1 G5, decision D-1 R1).
// Plain data, free of QuickFIX, so the decision can be made and tested
// outside the engine; BrokerEngine::refuse() turns it into FIX.

#include <cstdint>
#include <optional>
#include <string>

namespace faulthex::fixtures {

/// The order that goes by the refused order's ClOrdID, as the refusal states it.
struct RefusalStatus {
  std::string order_id;   ///< 37
  char ord_status{'0'};   ///< 39
  std::string cum_qty;    ///< 14
  std::string leaves_qty; ///< 151
  std::string avg_px;     ///< 6

  friend bool operator==(const RefusalStatus &, const RefusalStatus &) = default;
};

/// The broker's answer to an order it will not take. It is sent outside the
/// ledger: nothing is accepted or executed, so no ledger report describes it.
///
/// execution_report: an ExecutionReport with ExecType=8 and OrdStatus=8
/// (Rejected), CumQty=0, LeavesQty=0, AvgPx=0 and OrderID "NONE", correlated
/// by the order's own ClOrdID. Only ClOrdID, Symbol and Side are taken from
/// the order, because the message requires them; nothing else is echoed. With
/// `about`, the refused order reused the ClOrdID of an order the broker has:
/// the report then combines the reject with that order's status (FIX 4.4
/// Vol 4, matrix F.1.a), and Symbol, Side and OrderQty are that order's too.
///
/// business_reject: a BusinessMessageReject (35=j) with RefMsgType=D and
/// RefSeqNum, for an order that lacks what an ExecutionReport needs.
struct OrderRefusal {
  enum class Form : std::uint8_t { execution_report, business_reject };
  Form form{Form::execution_report};
  std::string exec_id;       ///< 17 (execution_report)
  std::string cl_ord_id;     ///< 11, as received (execution_report)
  std::string symbol;        ///< 55, as received (execution_report)
  std::string side;          ///< 54, as received: a FIX 4.4 Side value (execution_report)
  int ord_rej_reason{};      ///< 103 (execution_report)
  /// 38 as received (execution_report): FIX 4.4 requires OrderQty on a
  /// Rejected report unless CashOrderQty (152) was given. Empty: omitted,
  /// which the caller allows only when the order carried 152.
  std::string order_qty{};
  std::optional<RefusalStatus> about{};
  /// 379 (business_reject): the ClOrdID of the refused order, if it had one.
  std::string business_reject_ref_id{};
  std::uint64_t ref_seq_num{};     ///< 45 (business_reject)
  /// 372 (business_reject): the refused message's type; D unless a replace
  /// request (G) is being refused (M1.2).
  std::string ref_msg_type{"D"};
  int business_reject_reason{};    ///< 380 (business_reject)
  std::string text;          ///< 58: the broker's stable reason code, never text from the wire

  friend bool operator==(const OrderRefusal &, const OrderRefusal &) = default;
};

} // namespace faulthex::fixtures
