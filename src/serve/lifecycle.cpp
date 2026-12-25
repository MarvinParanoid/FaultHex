#include "faulthex/serve/lifecycle.hpp"

namespace faulthex::serve {

std::string_view to_string(State state) noexcept {
  switch (state) {
  case State::initializing:        return "initializing";
  case State::listening:           return "listening";
  case State::waiting_logon:       return "waiting_logon";
  case State::session_established: return "session_established";
  case State::waiting_order:       return "waiting_order";
  case State::order_accepted:      return "order_accepted";
  case State::acknowledged:        return "acknowledged";
  case State::filled:              return "filled";
  case State::refused:             return "refused";
  case State::waiting_logout:      return "waiting_logout";
  case State::holding:             return "holding";
  case State::hold_completed:      return "hold_completed";
  case State::closing:             return "closing";
  case State::running_scenario:    return "running_scenario";
  case State::done:                return "done";
  }
  return "unknown";
}

bool allowed(ProfileKind profile, State from, State to) noexcept {
  if (from == State::done) {
    return false; // terminal
  }
  if (to == State::done) {
    return true; // a run may end in any state
  }
  if (profile == ProfileKind::scenario) {
    switch (from) {
    case State::initializing:        return to == State::listening;
    case State::listening:           return to == State::waiting_logon;
    case State::waiting_logon:       return to == State::session_established;
    case State::session_established: return to == State::running_scenario || to == State::closing;
    case State::running_scenario:    return to == State::waiting_logout || to == State::closing;
    case State::waiting_logout:      return to == State::closing;
    default:                         return false;
    }
  }
  const bool orders = profile == ProfileKind::new_then_fill;
  switch (from) {
  case State::initializing:        return to == State::listening;
  case State::listening:           return to == State::waiting_logon;
  case State::waiting_logon:       return to == State::session_established;
  case State::session_established: return orders ? to == State::waiting_order : to == State::holding;
  case State::waiting_order:
    return orders && (to == State::order_accepted || to == State::refused || to == State::closing);
  case State::order_accepted:      return orders && (to == State::acknowledged || to == State::closing);
  case State::acknowledged:        return orders && to == State::filled;
  case State::filled:              return orders && to == State::waiting_logout;
  case State::refused:             return orders && to == State::closing;
  case State::waiting_logout:      return orders && to == State::closing;
  case State::holding:             return !orders && (to == State::hold_completed || to == State::closing);
  case State::hold_completed:      return !orders && to == State::closing;
  case State::running_scenario:    return false;
  case State::closing:             return false; // only done follows
  case State::done:                return false;
  }
  return false;
}

} // namespace faulthex::serve
