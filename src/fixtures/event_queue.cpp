#include "faulthex/fixtures/event_queue.hpp"

#include <algorithm>

namespace faulthex::fixtures {

EventQueue::EventQueue(const Clock &clock, std::size_t inbound_capacity)
    : clock_(clock), capacity_(inbound_capacity == 0 ? 1 : inbound_capacity) {}

bool EventQueue::push(Inbound event) {
  {
    const std::lock_guard lock(mutex_);
    if (inbound_.size() >= capacity_) {
      overflowed_ = true;
      condition_.notify_all();
      return false;
    }
    // The time is read here, under the mutex, and nowhere else: this is the
    // point at which the event exists for the ordering rules.
    inbound_.push_back(Pending{.at = clock_.now(), .seq = next_seq_++, .event = event});
  }
  condition_.notify_all();
  return true;
}

std::uint64_t EventQueue::schedule(Clock::time_point due, std::uint64_t tag) {
  std::uint64_t id = 0;
  {
    const std::lock_guard lock(mutex_);
    id = next_timer_id_++;
    timers_.insert(Timer{.due = due, .seq = next_seq_++, .id = id, .tag = tag});
  }
  condition_.notify_all();
  return id;
}

bool EventQueue::cancel(std::uint64_t timer_id) {
  const std::lock_guard lock(mutex_);
  const auto found = std::ranges::find_if(timers_, [&](const Timer &t) { return t.id == timer_id; });
  if (found == timers_.end()) {
    return false;
  }
  timers_.erase(found);
  return true;
}

std::optional<QueuedEvent> EventQueue::select(Clock::time_point now) {
  const bool have_inbound = !inbound_.empty();
  // Only a timer that is due is available: never early.
  const bool have_timer = !timers_.empty() && timers_.begin()->due <= now;
  if (!have_inbound && !have_timer) {
    return std::nullopt;
  }
  bool take_inbound = have_inbound;
  if (have_inbound && have_timer) {
    const auto &in = inbound_.front();
    const auto &timer = *timers_.begin();
    // (time, priority, sequence): inbound has priority 0, a timer 1, so at
    // an equal time the inbound event wins and the sequence is not reached.
    take_inbound = in.at <= timer.due;
  }
  QueuedEvent out;
  if (take_inbound) {
    const auto in = inbound_.front();
    inbound_.pop_front();
    out.source = QueuedEvent::Source::inbound;
    out.at = in.at;
    out.seq = in.seq;
    out.inbound = in.event;
  } else {
    const auto timer = *timers_.begin();
    timers_.erase(timers_.begin());
    out.source = QueuedEvent::Source::timer;
    out.at = timer.due;
    out.seq = timer.seq;
    out.timer_id = timer.id;
    out.tag = timer.tag;
  }
  return out;
}

std::optional<QueuedEvent> EventQueue::try_next() {
  const std::lock_guard lock(mutex_);
  return select(clock_.now());
}

EventQueue::Waited EventQueue::wait_next(Clock::time_point deadline, const std::atomic<bool> *stop,
                                         std::chrono::milliseconds slice) {
  std::unique_lock lock(mutex_);
  for (;;) {
    if (stop != nullptr && stop->load()) {
      return Waited{.woke = Woke::stopped, .event = std::nullopt};
    }
    const auto now = clock_.now();
    if (auto event = select(now)) {
      return Waited{.woke = Woke::event, .event = event};
    }
    if (now >= deadline) {
      return Waited{.woke = Woke::deadline, .event = std::nullopt};
    }
    auto wake = deadline;
    if (!timers_.empty()) {
      wake = std::min(wake, timers_.begin()->due);
    }
    const auto remaining = std::chrono::duration_cast<std::chrono::nanoseconds>(wake - now);
    const auto bounded = std::min<std::chrono::nanoseconds>(remaining, slice);
    // A spurious or early wake-up only leads to another selection: the
    // selection, not the wait, decides what is due.
    condition_.wait_for(lock, std::max(bounded, std::chrono::nanoseconds{1}));
  }
}

void EventQueue::notify() { condition_.notify_all(); }

bool EventQueue::overflowed() const {
  const std::lock_guard lock(mutex_);
  return overflowed_;
}

std::size_t EventQueue::inbound_pending() const {
  const std::lock_guard lock(mutex_);
  return inbound_.size();
}

std::size_t EventQueue::timers_pending() const {
  const std::lock_guard lock(mutex_);
  return timers_.size();
}

} // namespace faulthex::fixtures
