#pragma once

#include "faulthex/wire/decision.hpp"
#include "faulthex/wire/frame.hpp"

#include <atomic>
#include <cstdint>
#include <optional>
#include <string>

namespace faulthex::chaos {

using wire::Decision;

/// Declarative description of the single M0 fault (spec section 5.3).
///
/// Every field that is engaged must match for the fault to fire; a field left
/// unset is a wildcard. The default value matches nothing by itself -- a spec
/// with no engaged field would match the first frame in the chosen direction,
/// so callers state what they mean.
struct FaultSpec {
  std::string id = "drop-first-partial-fill";
  wire::Direction direction = wire::Direction::BrokerToClient;
  std::optional<std::string> msg_type;
  std::optional<std::string> exec_type;
  std::optional<std::string> exec_id;
  std::optional<std::int64_t> cum_qty;
  /// When true, a frame carrying PossDupFlag(43)=Y is never matched, so a
  /// session-level retransmission cannot be mistaken for the original.
  bool require_not_poss_dup = true;
  std::size_t max_hits = 1;
};

/// One-shot fault predicate.
///
/// Owned by the experiment, never by a connection: reconnecting does not
/// re-arm it, which is what makes "suppress exactly one transmission, then let
/// the engine recover" expressible at all.
///
/// evaluate() runs on the proxy io thread. The observable state is atomic so a
/// test or experiment thread can read it without a lock, but the counters are
/// only ever advanced from the io thread.
class OneShotFault {
public:
  explicit OneShotFault(FaultSpec spec);

  /// Arms the fault. A disarmed fault forwards everything, which is how the
  /// baseline scenario runs through the identical code path.
  void arm() noexcept;
  void disarm() noexcept;

  [[nodiscard]] Decision evaluate(wire::Direction direction, const wire::FrameMeta &meta) noexcept;

  /// Adapts to the relay's seam. The returned predicate holds a raw pointer to
  /// this object, which must outlive the proxy it is handed to.
  [[nodiscard]] wire::FaultPredicate as_predicate() noexcept;

  [[nodiscard]] bool armed() const noexcept { return armed_.load(std::memory_order_acquire); }
  [[nodiscard]] bool fired() const noexcept { return hits_.load(std::memory_order_acquire) > 0; }
  [[nodiscard]] std::size_t hits() const noexcept { return hits_.load(std::memory_order_acquire); }
  [[nodiscard]] std::size_t evaluations() const noexcept {
    return evaluations_.load(std::memory_order_acquire);
  }
  [[nodiscard]] const FaultSpec &spec() const noexcept { return spec_; }

private:
  [[nodiscard]] bool matches(wire::Direction direction, const wire::FrameMeta &meta) const noexcept;

  FaultSpec spec_;
  std::atomic<bool> armed_{false};
  std::atomic<std::size_t> hits_{0};
  std::atomic<std::size_t> evaluations_{0};
};

} // namespace faulthex::chaos
