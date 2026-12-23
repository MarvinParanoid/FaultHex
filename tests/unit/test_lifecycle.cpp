// P1.1.1 (G2): the serve lifecycle's transition table.

#include "faulthex/serve/lifecycle.hpp"

#include <catch2/catch_test_macros.hpp>

#include <vector>

using faulthex::serve::allowed;
using faulthex::serve::ProfileKind;
using faulthex::serve::State;

namespace {

bool walk(ProfileKind profile, const std::vector<State> &path) {
  for (std::size_t i = 1; i < path.size(); ++i) {
    if (!allowed(profile, path[i - 1], path[i])) {
      return false;
    }
  }
  return true;
}

} // namespace

TEST_CASE("lifecycle: the documented paths are allowed", "[p1.1.1][lifecycle]") {
  using enum State;
  const auto ntf = ProfileKind::new_then_fill;
  const auto so = ProfileKind::session_only;
  CHECK(walk(ntf, {initializing, listening, waiting_logon, session_established, waiting_order,
                   order_accepted, acknowledged, filled, waiting_logout, done}));
  CHECK(walk(ntf, {initializing, listening, waiting_logon, session_established, waiting_order,
                   order_accepted, acknowledged, filled, waiting_logout, closing, done}));
  CHECK(walk(ntf, {initializing, listening, waiting_logon, session_established, waiting_order,
                   refused, closing, done}));
  CHECK(walk(ntf, {initializing, listening, waiting_logon, session_established, waiting_order,
                   closing, done}));
  CHECK(walk(ntf, {initializing, listening, waiting_logon, done}));
  CHECK(walk(ntf, {initializing, done}));
  CHECK(walk(so, {initializing, listening, waiting_logon, session_established, holding,
                  hold_completed, closing, done}));
  CHECK(walk(so, {initializing, listening, waiting_logon, session_established, holding, done}));
  CHECK(walk(so, {initializing, listening, waiting_logon, session_established, holding, closing, done}));
}

TEST_CASE("lifecycle: a step cannot be skipped, repeated out of order or taken after the end",
          "[p1.1.1][lifecycle]") {
  using enum State;
  const auto ntf = ProfileKind::new_then_fill;
  const auto so = ProfileKind::session_only;
  CHECK_FALSE(allowed(ntf, waiting_logon, order_accepted));
  CHECK_FALSE(allowed(ntf, waiting_order, filled));
  CHECK_FALSE(allowed(ntf, order_accepted, filled));
  CHECK_FALSE(allowed(ntf, refused, order_accepted));
  CHECK_FALSE(allowed(ntf, refused, filled));
  CHECK_FALSE(allowed(ntf, filled, acknowledged));
  CHECK_FALSE(allowed(ntf, closing, waiting_logout));
  CHECK_FALSE(allowed(ntf, listening, session_established));
  for (const auto to : {initializing, listening, waiting_order, done}) {
    CHECK_FALSE(allowed(ntf, done, to));
  }
  // Each profile has its own states.
  CHECK_FALSE(allowed(ntf, session_established, holding));
  CHECK_FALSE(allowed(so, session_established, waiting_order));
  CHECK_FALSE(allowed(so, holding, order_accepted));
  CHECK_FALSE(allowed(ntf, holding, hold_completed));
  // A completed hold is not reached without holding first.
  CHECK_FALSE(allowed(so, session_established, hold_completed));
}
