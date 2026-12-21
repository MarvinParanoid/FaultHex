#pragma once

#include "faulthex/wire/frame.hpp"

#include <cstdint>
#include <functional>
#include <string_view>

namespace faulthex::wire {

/// What the relay does with a complete, checksum-verified frame.
enum class Decision : std::uint8_t {
  Forward,           ///< Relay the frame's original bytes to the peer socket.
  DropAndDisconnect, ///< Never write any byte of it; close both sides.
};

[[nodiscard]] constexpr std::string_view to_string(Decision d) noexcept {
  return d == Decision::Forward ? "forward" : "drop_and_disconnect";
}

/// The seam between the relay and the chaos engine.
///
/// Declared here, in `wire`, rather than in `chaos`, so the relay has no
/// dependency on the chaos module at all: `chaos` supplies an implementation,
/// `wire` never knows it exists. The predicate is invoked on the proxy's single
/// io thread, once per complete frame, and must not block.
///
/// It receives metadata only. It cannot alter the frame, and the relay forwards
/// the original bytes regardless of what the predicate inspected.
using FaultPredicate = std::function<Decision(Direction, const FrameMeta &)>;

} // namespace faulthex::wire
