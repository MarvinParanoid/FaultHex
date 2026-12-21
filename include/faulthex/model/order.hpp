#pragma once

// Domain vocabulary for the M0 fixture. Deliberately tiny: one synthetic limit
// buy order, an acknowledgement and one partial fill. This is not a general
// order model and must not grow into one.
//
// Module boundary (spec section 4.1): `model` is pure C++. It must not include
// QuickFIX, Asio or anything from `wire`. Everything here is owned by value, so
// a snapshot handed to another thread cannot alias live state.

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

  [[nodiscard]] std::string to_string() const;
  [[nodiscard]] constexpr std::int64_t scaled() const noexcept { return scaled_; }

  friend constexpr bool operator==(Price, Price) noexcept = default;

private:
  std::int64_t scaled_{};
};

enum class Side : std::uint8_t {
  Buy, ///< FIX 54=1
};

/// The subset of ExecType(150) the M0 fixture produces.
enum class ExecType : std::uint8_t {
  New,   ///< 150=0
  Trade, ///< 150=F
};

/// The subset of OrdStatus(39) the M0 fixture produces.
enum class OrdStatus : std::uint8_t {
  PendingNew, ///< local only: the client has sent the order, nothing came back
  New,        ///< 39=0
  PartiallyFilled, ///< 39=1
};

[[nodiscard]] std::string_view to_string(Side side) noexcept;
[[nodiscard]] std::string_view to_string(ExecType type) noexcept;
[[nodiscard]] std::string_view to_string(OrdStatus status) noexcept;

/// NewOrderSingle, reduced to what the fixture accepts.
struct NewOrder {
  std::string cl_ord_id; ///< 11
  std::string symbol;    ///< 55
  Side side{Side::Buy};  ///< 54
  Quantity order_qty{};  ///< 38
  Price price;           ///< 44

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

  friend bool operator==(const ExecutionReport &, const ExecutionReport &) = default;
};

enum class LedgerErrorKind : std::uint8_t {
  unsupported_order,      ///< not the one synthetic order this fixture accepts
  duplicate_order,        ///< the fixture already holds an order
  unknown_order,          ///< a report arrived for an order never sent
  unsupported_report,     ///< an ExecType the fixture does not model
  unsupported_fill,       ///< a fill that would close the order; see OrdStatus
  conflicting_execution,  ///< same ExecID, different business content
  quantity_out_of_bounds, ///< negative, overflowing, or more than was ordered
  no_execution,           ///< asked about an execution that was never recorded
};

struct LedgerError {
  LedgerErrorKind kind{};
  std::string detail;

  friend bool operator==(const LedgerError &, const LedgerError &) = default;
};

[[nodiscard]] std::string_view to_string(LedgerErrorKind kind) noexcept;

} // namespace faulthex::model
