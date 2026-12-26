#pragma once

// The scenario broker's single source of "what happens next" (M1.1, F-M07).
//
// Two kinds of event meet here: inbound events, which QuickFIX callbacks
// register as they happen, and timers, which the runner schedules for its own
// planned steps. Every event has a logical key
//
//     (time, priority, sequence)
//
//   time      inbound: the clock read *under this queue's mutex* at the
//             moment the event was registered; timer: its due time
//   priority  inbound 0, timer 1: at equal time an inbound event goes first
//   sequence  a counter shared by both kinds, increasing per registration
//
// and the runner always takes the smallest key among the events that are
// available: every inbound event registered so far, and every timer whose
// due time has passed. Selection reads the clock under the same mutex as
// registration, which makes the mutex the single point of linearisation:
//
//   * an event registered after a selection gets a time no earlier than the
//     clock read by that selection, which is no earlier than the due time of
//     the timer it selected -- so a late wake-up of the runner can never let
//     a later event overtake an earlier timer, and a callback cannot slip in
//     an event "from the past" after the runner has moved on;
//   * equal times are resolved among the events available at the moment of
//     selection; an event with an equal time registered afterwards is simply
//     taken by the next selection;
//   * a timer is never taken before its due time.
//
// Nothing is called under the mutex except the clock: the runner processes
// an event -- sends, records, writes -- after taking it out. Inbound events
// are bounded; a registration beyond the bound is refused and the overflow is
// latched, so the run can end as an error rather than lose an event silently.
//
// Pure C++: no QuickFIX, no I/O. The clock is injected, so the ordering rules
// are tested with a manual clock, deterministically.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <set>

namespace faulthex::fixtures {

/// The time source of the queue and of its users. Monotonic by contract.
class Clock {
public:
  using time_point = std::chrono::steady_clock::time_point;
  using duration = std::chrono::steady_clock::duration;
  Clock() = default;
  Clock(const Clock &) = delete;
  Clock &operator=(const Clock &) = delete;
  virtual ~Clock() = default;
  [[nodiscard]] virtual time_point now() const = 0;
};

/// std::chrono::steady_clock.
class SteadyClock final : public Clock {
public:
  [[nodiscard]] time_point now() const override { return std::chrono::steady_clock::now(); }
};

/// A clock that moves only when told to. For tests.
class ManualClock final : public Clock {
public:
  explicit ManualClock(time_point start = time_point{}) : ticks_(start.time_since_epoch().count()) {}
  [[nodiscard]] time_point now() const override { return time_point{duration{ticks_.load()}}; }
  /// Moves the clock forward. A negative step is ignored: the clock is monotonic.
  void advance(duration step) {
    if (step.count() > 0) {
      ticks_.fetch_add(step.count());
    }
  }

private:
  std::atomic<duration::rep> ticks_;
};

/// What an inbound event is about. The details live where the callback
/// recorded them (the engine's own lists); the event carries the index.
enum class InboundKind : std::uint8_t {
  order,               ///< a NewOrderSingle, by index into the engine's inbound orders
  cancel_request,      ///< an OrderCancelRequest (35=F), by index
  replace_request,     ///< an OrderCancelReplaceRequest (35=G), by index
  unsupported_message, ///< another application message, answered by the FIX engine
  logon,               ///< a Logon was accepted
  logon_refused,       ///< a Logon was refused, and the Logout saying so is being sent; by decision ordinal
  session_ended,       ///< a Logout or a disconnect ended a logged-on session
  session_message,     ///< a session-level record (a Reject above all), by index into the log
  test,                ///< typed test event; never produced by the engine
};

struct Inbound {
  InboundKind kind{InboundKind::test};
  std::size_t index{};
  friend bool operator==(const Inbound &, const Inbound &) = default;
};

/// One event taken from the queue.
struct QueuedEvent {
  enum class Source : std::uint8_t { inbound, timer };
  Source source{Source::inbound};
  Clock::time_point at{}; ///< registration time (inbound) or due time (timer)
  std::uint64_t seq{};
  Inbound inbound{};        ///< inbound only
  std::uint64_t timer_id{}; ///< timer only
  std::uint64_t tag{};      ///< timer only: the runner's own meaning
};

class EventQueue {
public:
  static constexpr std::size_t kDefaultCapacity = 1024;

  explicit EventQueue(const Clock &clock, std::size_t inbound_capacity = kDefaultCapacity);
  EventQueue(const EventQueue &) = delete;
  EventQueue &operator=(const EventQueue &) = delete;

  /// Registers an inbound event, stamped with the clock under the mutex.
  /// False if the bound is reached: the event is not queued and the overflow
  /// stays latched.
  bool push(Inbound event);

  /// Schedules a timer; returns its id (never 0).
  std::uint64_t schedule(Clock::time_point due, std::uint64_t tag);
  /// Removes a pending timer. False if it is no longer pending.
  bool cancel(std::uint64_t timer_id);

  /// The next event available now, by (time, priority, sequence), or nothing.
  [[nodiscard]] std::optional<QueuedEvent> try_next();

  enum class Woke : std::uint8_t { event, deadline, stopped };
  struct Waited {
    Woke woke{Woke::deadline};
    std::optional<QueuedEvent> event;
  };
  /// Blocks until an event is available, `deadline` passes with none, or
  /// `stop` is set. The stop flag is checked first, so it takes priority.
  /// The wait is cut into slices of at most `slice` so a stop set from a
  /// signal handler, which cannot notify, is noticed promptly.
  [[nodiscard]] Waited wait_next(Clock::time_point deadline, const std::atomic<bool> *stop,
                                 std::chrono::milliseconds slice = std::chrono::milliseconds{100});

  /// Wakes a waiter, e.g. after setting a stop flag.
  void notify();

  [[nodiscard]] bool overflowed() const;
  [[nodiscard]] std::size_t inbound_pending() const;
  [[nodiscard]] std::size_t timers_pending() const;
  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

private:
  struct Timer {
    Clock::time_point due;
    std::uint64_t seq;
    std::uint64_t id;
    std::uint64_t tag;
    friend bool operator<(const Timer &a, const Timer &b) noexcept {
      return a.due != b.due ? a.due < b.due : a.seq < b.seq;
    }
  };
  struct Pending {
    Clock::time_point at;
    std::uint64_t seq;
    Inbound event;
  };

  /// Under the mutex.
  [[nodiscard]] std::optional<QueuedEvent> select(Clock::time_point now);

  const Clock &clock_;
  const std::size_t capacity_;
  mutable std::mutex mutex_;
  std::condition_variable condition_;
  std::deque<Pending> inbound_;
  std::set<Timer> timers_;
  std::uint64_t next_seq_{1};
  std::uint64_t next_timer_id_{1};
  bool overflowed_{};
};

} // namespace faulthex::fixtures
