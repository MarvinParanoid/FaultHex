#pragma once

// The broker profile `faulthex serve` runs: which orders it takes, and what it
// answers with.
//
// One profile exists, `new-then-fill`: accept the first order that satisfies
// the acceptance rules, acknowledge it, fill all of it at the profile's
// price, and stop. There is no matching engine and no market: a limit order
// is filled only if the fixed fill price is at or better than its limit, and
// is otherwise not executed at all.
//
// This module is policy only. The bookkeeping -- identities, quantities,
// AvgPx, the terminal state -- is BrokerLedger's, unchanged and shared with
// the demo broker; the profile hands the ledger an admission rule and tells
// the runner what to execute.

#include "faulthex/fixtures/order_read.hpp"
#include "faulthex/model/ledger.hpp"
#include "faulthex/model/order.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>

namespace faulthex::serve {

inline constexpr std::string_view kNewThenFill = "new-then-fill";
/// A session and nothing else: log on, stay logged on for a planned period,
/// log out. No order is taken and nothing is executed.
inline constexpr std::string_view kSessionOnly = "session-only";

/// The broker's behaviour comes from a separate scenario file
/// (faulthex.scenario/1, M1.1); the configuration names only the profile.
inline constexpr std::string_view kScenario = "scenario";

enum class ProfileKind : std::uint8_t {
  new_then_fill,
  session_only,
  scenario,
};

struct AcceptRules {
  std::set<model::Side> sides{model::Side::Buy};
  std::set<model::OrdType> ord_types{model::OrdType::Market, model::OrdType::Limit};
  model::Quantity max_qty{};
};

struct Profile {
  std::string name{kNewThenFill};
  ProfileKind kind{ProfileKind::new_then_fill};
  /// new-then-fill only.
  AcceptRules accept;
  model::Price fill_price;
  /// session-only only: how long the session is to stay logged on, from the
  /// Logon. Zero for new-then-fill.
  std::chrono::seconds hold{};
};

/// Why an order is not one this profile will take. `code` is stable and
/// machine-readable; `detail` is for people.
struct ProfileViolation {
  std::string code;
  std::string detail;

  friend bool operator==(const ProfileViolation &, const ProfileViolation &) = default;
};

/// TimeInForce values the profile accepts when the order carries one: Day,
/// GTC, IOC and FOK. All four are satisfied by an immediate complete fill.
/// Values that need more than this profile has -- OPG, GTD with its
/// ExpireTime, at-the-close -- are refused rather than silently ignored.
[[nodiscard]] bool supported_time_in_force(std::string_view value) noexcept;

/// The order as this profile sees it: nothing if it would be accepted.
///
/// Checked here: non-empty ClOrdID and Symbol, the side, the order type, a
/// positive quantity no greater than max_qty, a limit price on a limit order
/// and a limit the fill price satisfies, and a supported TimeInForce. A
/// market order needs no price; one that carries a price is accepted and the
/// price is recorded but not used. ExecInst is recorded and not judged.
[[nodiscard]] std::optional<ProfileViolation> check(const Profile &profile,
                                                    const model::NewOrder &order);

/// The profile's answer to an order that could not be read at all.
///
/// A correct FIX value the model does not represent is the profile not
/// covering it, under the same code `check` would use: Side=5 Sell short is
/// unsupported_side, OrdType=3 Stop is unsupported_ord_type. (Side=2 Sell is
/// read since M1.1; a profile that does not take it refuses it in `check`.) A missing tag is
/// missing_required_field; an invalid representation is malformed_value.
/// An internal conversion failure is not the initiator's doing and is no
/// violation: nothing is returned, and the caller reports an internal error.
[[nodiscard]] std::optional<ProfileViolation> check_unreadable(const fixtures::OrderReadError &error);

/// The admission rule BrokerLedger applies: `check`, with a violation turned
/// into a refusal. The ledger's own floor -- one order, positive quantity --
/// applies on top.
[[nodiscard]] model::OrderAdmission admission(const Profile &profile);

/// The one execution new-then-fill records against an accepted order: all of
/// it, at the profile's price.
struct PlannedFill {
  model::Quantity qty{};
  model::Price price;
};
[[nodiscard]] PlannedFill planned_fill(const Profile &profile, const model::NewOrder &order);

/// How a NewOrderSingle that arrives after one has been accepted relates to
/// it. A repeated delivery of the same order is not a second order, and must
/// not be treated as one; a different order is a profile violation and is
/// never executed.
enum class LaterOrder : std::uint8_t {
  repeated_delivery, ///< same ClOrdID, same content
  second_order,      ///< anything else
};
[[nodiscard]] LaterOrder classify_later(const model::NewOrder &accepted,
                                        const model::NewOrder &later) noexcept;

} // namespace faulthex::serve
