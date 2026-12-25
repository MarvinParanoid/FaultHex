// M1.1 F-M07 -- the event queue's ordering rules, on a manual clock.
//
// Each case is one of the T-FM07 tests of the implementation contract. No
// sleeps decide an outcome: time moves only when a test moves it.

#include "faulthex/fixtures/event_queue.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

using faulthex::fixtures::EventQueue;
using faulthex::fixtures::Inbound;
using faulthex::fixtures::InboundKind;
using faulthex::fixtures::ManualClock;
using faulthex::fixtures::QueuedEvent;
using namespace std::chrono_literals;

namespace {

Inbound order(std::size_t index) { return Inbound{.kind = InboundKind::order, .index = index}; }

} // namespace

TEST_CASE("T-FM07-01 a timer is never taken before its due time", "[m1.1][queue]") {
  ManualClock clock;
  EventQueue queue(clock);
  queue.schedule(clock.now() + 100ms, 7);
  CHECK_FALSE(queue.try_next().has_value());
  clock.advance(99ms);
  CHECK_FALSE(queue.try_next().has_value());
  clock.advance(1ms);
  const auto event = queue.try_next();
  REQUIRE(event.has_value());
  CHECK(event->source == QueuedEvent::Source::timer);
  CHECK(event->tag == 7);
}

TEST_CASE("T-FM07-02 at equal time an inbound event goes before a timer", "[m1.1][queue]") {
  ManualClock clock;
  EventQueue queue(clock);
  queue.schedule(clock.now() + 50ms, 1);
  clock.advance(50ms);
  REQUIRE(queue.push(order(0))); // stamped at exactly the timer's due time
  const auto first = queue.try_next();
  REQUIRE(first.has_value());
  CHECK(first->source == QueuedEvent::Source::inbound);
  const auto second = queue.try_next();
  REQUIRE(second.has_value());
  CHECK(second->source == QueuedEvent::Source::timer);
}

TEST_CASE("T-FM07-03 a timer due earlier goes before a later inbound event, however late the runner looks",
          "[m1.1][queue]") {
  ManualClock clock;
  EventQueue queue(clock);
  queue.schedule(clock.now() + 10ms, 1);
  clock.advance(500ms); // the runner was slow to look
  REQUIRE(queue.push(order(0)));
  const auto first = queue.try_next();
  REQUIRE(first.has_value());
  CHECK(first->source == QueuedEvent::Source::timer);
  CHECK(queue.try_next()->source == QueuedEvent::Source::inbound);
}

TEST_CASE("T-FM07-04 inbound events keep their registration order", "[m1.1][queue]") {
  ManualClock clock;
  EventQueue queue(clock);
  for (std::size_t i = 0; i < 5; ++i) {
    REQUIRE(queue.push(order(i)));
  }
  for (std::size_t i = 0; i < 5; ++i) {
    const auto event = queue.try_next();
    REQUIRE(event.has_value());
    CHECK(event->inbound.index == i);
  }
}

TEST_CASE("T-FM07-05 timers with the same due time keep their scheduling order", "[m1.1][queue]") {
  ManualClock clock;
  EventQueue queue(clock);
  const auto due = clock.now() + 20ms;
  queue.schedule(due, 1);
  queue.schedule(due, 2);
  queue.schedule(due, 3);
  clock.advance(20ms);
  CHECK(queue.try_next()->tag == 1);
  CHECK(queue.try_next()->tag == 2);
  CHECK(queue.try_next()->tag == 3);
}

TEST_CASE("T-FM07-06 an event registered after a selection never takes a time before it", "[m1.1][queue]") {
  ManualClock clock;
  EventQueue queue(clock);
  queue.schedule(clock.now() + 30ms, 1);
  clock.advance(40ms);
  const auto timer = queue.try_next();
  REQUIRE(timer.has_value());
  REQUIRE(queue.push(order(0)));
  const auto later = queue.try_next();
  REQUIRE(later.has_value());
  CHECK(later->at >= timer->at);
  CHECK(later->seq > timer->seq);
}

TEST_CASE("T-FM07-07 the inbound bound refuses and latches the overflow", "[m1.1][queue]") {
  ManualClock clock;
  EventQueue queue(clock, 2);
  CHECK(queue.push(order(0)));
  CHECK(queue.push(order(1)));
  CHECK_FALSE(queue.overflowed());
  CHECK_FALSE(queue.push(order(2)));
  CHECK(queue.overflowed());
  CHECK(queue.inbound_pending() == 2);
  (void)queue.try_next();
  CHECK(queue.push(order(3))); // room again, but the overflow stays latched
  CHECK(queue.overflowed());
}

TEST_CASE("T-FM07-08 a cancelled timer is never delivered", "[m1.1][queue]") {
  ManualClock clock;
  EventQueue queue(clock);
  const auto id = queue.schedule(clock.now() + 5ms, 1);
  CHECK(queue.timers_pending() == 1);
  CHECK(queue.cancel(id));
  CHECK_FALSE(queue.cancel(id));
  clock.advance(10ms);
  CHECK_FALSE(queue.try_next().has_value());
}

TEST_CASE("T-FM07-09 stop takes priority over an available event", "[m1.1][queue]") {
  ManualClock clock;
  EventQueue queue(clock);
  REQUIRE(queue.push(order(0)));
  std::atomic<bool> stop{true};
  const auto waited = queue.wait_next(clock.now() + 1h, &stop, 1ms);
  CHECK(waited.woke == EventQueue::Woke::stopped);
  CHECK(queue.inbound_pending() == 1);
}

TEST_CASE("T-FM07-10 a waiter wakes for an event registered from another thread", "[m1.1][queue]") {
  ManualClock clock;
  EventQueue queue(clock);
  std::atomic<bool> stop{false};
  std::jthread producer([&] {
    std::this_thread::sleep_for(20ms);
    (void)queue.push(order(4));
  });
  // The deadline is on the manual clock, which does not move: only the event can end the wait.
  const auto waited = queue.wait_next(clock.now() + 1ms, &stop, 5ms);
  REQUIRE(waited.woke == EventQueue::Woke::event);
  REQUIRE(waited.event.has_value());
  CHECK(waited.event->inbound.index == 4);
}

TEST_CASE("the deadline ends a wait with nothing available", "[m1.1][queue]") {
  ManualClock clock;
  EventQueue queue(clock);
  std::atomic<bool> stop{false};
  clock.advance(10ms);
  const auto waited = queue.wait_next(clock.now() - 1ms, &stop, 1ms);
  CHECK(waited.woke == EventQueue::Woke::deadline);
  CHECK_FALSE(waited.event.has_value());
}
