#pragma once

// The serve run's lifecycle as an explicit state machine (P1.1.1 G2).
//
// Every run moves through these states and records each transition as a
// `state_changed` event; summary.json lists the sequence. Transitions are
// checked against one table, so a run can never claim a step it skipped.
//
// The states are driven by facts the engine latches -- a Logon counted, the
// first session over -- never by "logged on right now" alone, which a Logon
// followed at once by a disconnect makes false although a session was
// established (W-2).
//
//   new-then-fill:
//     initializing -> listening -> waiting_logon -> session_established
//       -> waiting_order -> order_accepted -> acknowledged -> filled
//       -> waiting_logout -> [closing] -> done
//     waiting_order -> refused -> closing -> done
//
//   session-only:
//     initializing -> listening -> waiting_logon -> session_established
//       -> holding -> hold_completed -> closing -> done
//
// `closing` is the broker ending the session itself. `done` may follow any
// state: a run can end anywhere, and the termination reason says why.

#include "faulthex/serve/profile.hpp"

#include <cstdint>
#include <string_view>

namespace faulthex::serve {

enum class State : std::uint8_t {
  initializing,
  listening,
  waiting_logon,
  session_established,
  waiting_order,
  order_accepted,
  acknowledged,
  filled,
  refused,
  waiting_logout,
  holding,
  hold_completed,
  /// scenario: the scripts are being executed (M1.1).
  running_scenario,
  closing,
  done,
};
[[nodiscard]] std::string_view to_string(State state) noexcept;

/// Whether a run of the given profile may go from `from` to `to`.
[[nodiscard]] bool allowed(ProfileKind profile, State from, State to) noexcept;

} // namespace faulthex::serve
