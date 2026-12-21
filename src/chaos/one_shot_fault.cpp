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
  hits_.fetch_add(1, std::memory_order_acq_rel);
  return Decision::DropAndDisconnect;
}

wire::FaultPredicate OneShotFault::as_predicate() noexcept {
  return [this](wire::Direction direction, const wire::FrameMeta &meta) {
    return evaluate(direction, meta);
  };
}

} // namespace faulthex::chaos
