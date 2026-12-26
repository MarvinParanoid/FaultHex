#pragma once

// Domain vocabulary for the fixture. Deliberately small: one synthetic buy
// order, its acknowledgement and the executions against it, up to and
// including the one that fills it. This is not a general order model and must
// not grow into one.
//
// Module boundary (spec section 4.1): `model` is pure C++. It must not include
// QuickFIX, Asio or anything from `wire`. Everything here is owned by value, so
// a snapshot handed to another thread cannot alias live state.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace faulthex::model {

/// Share quantities are whole units. No floating point touches the ledger
/// arithmetic: a fill of 40 against 100 must be exactly 60 remaining, and
/// "approximately 60" is not a business invariant.
using Quantity = std::int64_t;

/// A decimal price held as a scaled integer. FIX carries prices as decimal
/// text; parsing them into a double and back is how 10.00 becomes 9.999999.
class Price {
public:
  static constexpr std::int64_t kScale = 100; ///< two decimal places

  constexpr Price() = default;
  static constexpr Price from_scaled(std::int64_t scaled) noexcept {
    Price p;
    p.scaled_ = scaled;
    return p;
  }

  /// Parses plain decimal text, at most two fractional digits. Rejects
  /// anything else rather than rounding it silently.
  [[nodiscard]] static std::expected<Price, std::string> parse(std::string_view text);
  /// A price as it may arrive on the wire (F-M32): like parse(), but the
  /// fraction may run past two digits as long as every digit beyond the
  /// second is zero ("100.0000" is 100.00, "100.1250" is refused). The value
  /// is never rounded. At most kMaxWireFractionDigits fractional digits.
  /// Scenario files and configuration keep the strict form of parse().
  [[nodiscard]] static std::expected<Price, std::string> parse_wire(std::string_view text);
  static constexpr std::size_t kMaxWireFractionDigits = 15;

  [[nodiscard]] std::string to_string() const;
  [[nodiscard]] constexpr std::int64_t scaled() const noexcept { return scaled_; }

  friend constexpr bool operator==(Price, Price) noexcept = default;

private:
  std::int64_t scaled_{};
};

/// Money, held exactly: the sum of LastQty * LastPx over executions, in units
/// of 1 / Price::kScale. It is what AvgPx is derived from, and it is never
/// itself rounded -- an average recomputed from an already rounded average
/// drifts, and the drift is a wrong number on the wire.
///
/// Range: the total must fit in int64, that is at most about 9.2e16 currency
/// units at two decimal places. Anything that would leave that range is
/// refused as quantity_out_of_bounds rather than wrapped.
using Notional = std::int64_t;

/// LastQty * LastPx, or nothing if the product does not fit a Notional.
[[nodiscard]] std::optional<Notional> notional(std::int64_t qty, Price price) noexcept;

/// The volume-weighted average price of `qty` units costing `cost` in total,
/// rounded half-up to Price precision. Requires qty > 0 and cost >= 0.
///
/// Rounding is applied exactly once, here, to the exact total: half-up on the
/// last decimal place, which for non-negative values is also half away from
/// zero. The division is done by quotient and remainder, with no wider
/// intermediate type, so it means the same thing on every compiler.
[[nodiscard]] std::optional<Price> average_price(Notional cost, std::int64_t qty) noexcept;

/// An average price at six decimal places, as the scenario profile reports
/// AvgPx (decision D-02). Legacy profiles keep two decimals; nothing else in
/// the model uses this type.
class PriceE6 {
public:
  static constexpr std::int64_t kScale = 1'000'000;
  constexpr PriceE6() = default;
  static constexpr PriceE6 from_micros(std::int64_t micros) noexcept {
    PriceE6 p;
    p.micros_ = micros;
    return p;
  }
  [[nodiscard]] constexpr std::int64_t micros() const noexcept { return micros_; }
  /// Always six fractional digits: "100.600000".
  [[nodiscard]] std::string to_string() const;
  friend constexpr bool operator==(PriceE6, PriceE6) noexcept = default;

private:
  std::int64_t micros_{};
};

/// The largest cumulative quantity the six-decimal average is defined for.
inline constexpr std::int64_t kMaxAverageQty = 1'000'000'000'000LL; ///< 10^12

/// The exact average of `qty` units costing `cost`, rounded half-up to six
/// decimals: q0 * 10^4 + round_half_up(r0 * 10^4 / qty), where q0 and r0 are
/// the quotient and remainder of cost / qty (cost is in hundredths). Every
/// step is checked int64 arithmetic; nothing if qty is not in 1..10^12, cost
/// is negative, or the result does not fit.
[[nodiscard]] std::optional<PriceE6> average_price_6(Notional cost, std::int64_t qty) noexcept;

enum class Side : std::uint8_t {
  Buy,  ///< FIX 54=1
  Sell, ///< FIX 54=2 (M1.1; the legacy profiles still refuse it)
};

/// The order types the fixture accepts (FIX 40).
enum class OrdType : std::uint8_t {
  Market, ///< 40=1: executed at the profile's price; carries no limit
  Limit,  ///< 40=2: carries a limit price (44)
};

/// The subset of ExecType(150) the fixture produces. Rejected, Canceled and
/// Expired come from the scenario profile only (M1.1); PendingCancel,
/// PendingReplace and Replaced too, answering a client's request (M1.2).
enum class ExecType : std::uint8_t {
  New,            ///< 150=0
  Trade,          ///< 150=F
  Rejected,       ///< 150=8
  Canceled,       ///< 150=4
  Expired,        ///< 150=C
  PendingCancel,  ///< 150=6
  PendingReplace, ///< 150=E
  Replaced,       ///< 150=5
};

/// The subset of OrdStatus(39) the fixture produces.
///
/// Filled, Rejected, Canceled and Expired are terminal: nothing more is
/// executed (order_closed). Trade corrections and trade cancellations are
/// not modelled.
enum class OrdStatus : std::uint8_t {
  PendingNew, ///< local only: received (broker) or sent (client), nothing reported yet
  New,        ///< 39=0
  PartiallyFilled, ///< 39=1
  Filled,     ///< 39=2
  Rejected,   ///< 39=8 (scenario profile)
  Canceled,   ///< 39=4 (scenario profile)
  Expired,    ///< 39=C (scenario profile)
  /// 39=6 and 39=E (M1.2). Values of the wire projection only: what a report
  /// says while the broker has acknowledged a client's request and not yet
  /// answered it. Never the status a book order holds -- that stays its base
  /// lifecycle, so a fill during Pending Cancel is not lost to the projection.
  PendingCancel,  ///< 39=6
  PendingReplace, ///< 39=E
};

/// Whether no further execution can happen on an order in this status.
[[nodiscard]] constexpr bool is_terminal(OrdStatus status) noexcept {
  return status == OrdStatus::Filled || status == OrdStatus::Rejected || status == OrdStatus::Canceled
      || status == OrdStatus::Expired;
}

[[nodiscard]] std::string_view to_string(Side side) noexcept;
[[nodiscard]] std::string_view to_string(OrdType type) noexcept;
[[nodiscard]] std::string_view to_string(ExecType type) noexcept;
[[nodiscard]] std::string_view to_string(OrdStatus status) noexcept;

/// NewOrderSingle, reduced to what the fixture accepts.
///
/// `price` is optional because a market order has none, and an absent price
/// is not a price of zero: a limit of 0.00 is a statement about the order,
/// its absence is the lack of one. TimeInForce and ExecInst are recorded as
/// received -- raw FIX values -- so that evidence can say what was asked for;
/// whether a value is acceptable is a policy question, not a model one.
struct NewOrder {
  std::string cl_ord_id;               ///< 11
  std::string symbol;                  ///< 55
  Side side{Side::Buy};                ///< 54
  Quantity order_qty{};                ///< 38
  std::optional<Price> price{};        ///< 44, absent on a market order
  OrdType ord_type{OrdType::Limit};    ///< 40
  std::optional<std::string> time_in_force{}; ///< 59, as received
  std::optional<std::string> exec_inst{};     ///< 18, as received

  friend bool operator==(const NewOrder &, const NewOrder &) = default;
};

/// ExecutionReport, reduced to the fields the M0 oracle reads.
///
/// `last_qty` is the authoritative quantity for an execution. `cum_qty` is
/// recorded for cross-checking what the counterparty claims the running total
/// is -- it is never used to assign the client's own total, because doing so
/// would make a duplicate report indistinguishable from a correct one.
struct ExecutionReport {
  std::string order_id;             ///< 37
  std::string cl_ord_id;            ///< 11
  std::string exec_id;              ///< 17
  ExecType exec_type{};             ///< 150
  OrdStatus ord_status{};           ///< 39
  Quantity order_qty{};             ///< 38
  std::optional<Quantity> last_qty; ///< 32, absent on an acknowledgement
  std::optional<Price> last_px;     ///< 31, absent on an acknowledgement
  Quantity cum_qty{};               ///< 14
  Quantity leaves_qty{};            ///< 151
  Price avg_px;                     ///< 6
  std::string symbol;               ///< 55
  Side side{Side::Buy};             ///< 54
  bool poss_dup{};                  ///< 43
  // Scenario profile only (M1.1); absent on every legacy report.
  std::optional<PriceE6> avg_px6{}; ///< 6 at six decimals; replaces avg_px on the wire when set
  std::optional<Price> price{};     ///< 44, echoed from the order
  std::optional<int> ord_rej_reason{}; ///< 103 on a Rejected report
  std::string text{};               ///< 58, from the scenario; empty means absent
  /// 41 (M1.2): on a report that answers a client's request -- Pending
  /// Cancel, Pending Replace, Replaced, Canceled on request -- the ClOrdID
  /// the order was known by until then. Absent on every other report.
  std::optional<std::string> orig_cl_ord_id{};

  friend bool operator==(const ExecutionReport &, const ExecutionReport &) = default;
};

enum class LedgerErrorKind : std::uint8_t {
  unsupported_order,      ///< refused by the ledger's admission rule
  duplicate_order,        ///< the fixture already holds an order
  unknown_order,          ///< a report arrived for an order never sent
  unsupported_report,     ///< an ExecType the fixture does not model
  order_closed,           ///< a new execution against an order already Filled
  conflicting_execution,  ///< same ExecID, different business content
  quantity_out_of_bounds, ///< negative, overflowing, or more than was ordered
  no_execution,           ///< asked about an execution that was never recorded
  invalid_transition,     ///< an action the order's current status does not allow (M1.1)
};

struct LedgerError {
  LedgerErrorKind kind{};
  std::string detail;

  friend bool operator==(const LedgerError &, const LedgerError &) = default;
};

[[nodiscard]] std::string_view to_string(LedgerErrorKind kind) noexcept;

} // namespace faulthex::model
