#include "faulthex/chaos/one_shot_fault.hpp"

#include <utility>

namespace faulthex::chaos {

OneShotFault::OneShotFault(FaultSpec spec)
    : spec_(std::move(spec)) {}

void OneShotFault::arm() noexcept { armed_.store(true, std::memory_order_release); }
void OneShotFault::disarm() noexcept { armed_.store(false, std::memory_order_release); }

bool OneShotFault::matches(wire::Direction direction, const wire::FrameMeta &meta) const noexcept {
  if (direction != spec_.direction) {
    return false;
  }
  if (spec_.msg_type && meta.msg_type != *spec_.msg_type) {
    return false;
  }
  if (spec_.exec_type && meta.exec_type != spec_.exec_type) {
    return false;
  }
  if (spec_.exec_id && meta.exec_id != spec_.exec_id) {
    return false;
  }
  if (spec_.cum_qty && meta.cum_qty != spec_.cum_qty) {
    return false;
  }
  if (spec_.require_not_poss_dup && meta.poss_dup) {
    return false;
  }
  return true;
}

Decision OneShotFault::evaluate(wire::Direction direction, const wire::FrameMeta &meta) noexcept {
  evaluations_.fetch_add(1, std::memory_order_acq_rel);
  if (!armed()) {
    return Decision::Forward;
  }
  if (hits_.load(std::memory_order_acquire) >= spec_.max_hits) {
    return Decision::Forward;
  }
  if (!matches(direction, meta)) {
    return Decision::Forward;
  }
  // Claim the hit with a compare-exchange rather than a load-then-add. Two
  // threads could both pass the load above at max_hits - 1, both match, and
  // both suppress: "exactly once" is the whole contract of this class, and a
  // check-then-increment does not provide it. Only one io thread calls this
  // today, so the race is not reachable in M0; the guarantee belongs to the
  // class, not to the topology that happens to use it.
  std::size_t claimed = hits_.load(std::memory_order_acquire);
  while (claimed < spec_.max_hits) {
    if (hits_.compare_exchange_weak(
            claimed, claimed + 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
      return Decision::DropAndDisconnect;
    }
  }
  // Another thread took the last hit between the check and the claim.
  return Decision::Forward;
}

wire::FaultPredicate OneShotFault::as_predicate() noexcept {
  return [this](wire::Direction direction, const wire::FrameMeta &meta) {
    return evaluate(direction, meta);
  };
}

} // namespace faulthex::chaos
