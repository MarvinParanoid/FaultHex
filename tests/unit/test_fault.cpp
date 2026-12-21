// M0.3 -- OneShotFault predicate.
//
// D1 discipline: every negative case sits next to a positive control built from
// the same spec, so "did not fire" can only mean the field under test.

#include "faulthex/chaos/one_shot_fault.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <memory>
#include <thread>
#include <vector>

using faulthex::chaos::FaultSpec;
using faulthex::chaos::OneShotFault;
using faulthex::wire::Decision;
using faulthex::wire::Direction;
using faulthex::wire::FrameMeta;

namespace {

/// Exactly the frame the M0 fault contract targets.
FrameMeta target_meta() {
  FrameMeta meta;
  meta.msg_type = "8";
  meta.seq_num = 3;
  meta.exec_id = "TRADE-001";
  meta.exec_type = "F";
  meta.cum_qty = 40;
  meta.poss_dup = false;
  return meta;
}

FaultSpec target_spec() {
  return FaultSpec{
      .id = "drop-first-partial-fill",
      .direction = Direction::BrokerToClient,
      .msg_type = "8",
      .exec_type = "F",
      .exec_id = "TRADE-001",
      .cum_qty = 40,
      .require_not_poss_dup = true,
      .max_hits = 1,
  };
}

/// OneShotFault holds atomic counters, so it is neither copyable nor movable
/// by design: a fault that could be copied could be accidentally re-armed.
std::unique_ptr<OneShotFault> armed_fault() {
  auto fault = std::make_unique<OneShotFault>(target_spec());
  fault->arm();
  return fault;
}

} // namespace

TEST_CASE("an armed fault fires on the targeted frame", "[chaos][fault]") {
  const auto fault = armed_fault();
  REQUIRE_FALSE(fault->fired());

  CHECK(fault->evaluate(Direction::BrokerToClient, target_meta()) == Decision::DropAndDisconnect);
  CHECK(fault->fired());
  CHECK(fault->hits() == 1);
}

TEST_CASE("a disarmed fault forwards the very frame it would match", "[chaos][fault]") {
  const auto fault = std::make_unique<OneShotFault>(target_spec());
  REQUIRE_FALSE(fault->armed());

  CHECK(fault->evaluate(Direction::BrokerToClient, target_meta()) == Decision::Forward);
  CHECK_FALSE(fault->fired());
  CHECK(fault->hits() == 0);
  // The baseline scenario relies on this: same code path, no suppression.
  CHECK(fault->evaluations() == 1);
}

TEST_CASE("the fault fires at most once", "[chaos][fault]") {
  const auto fault = armed_fault();

  CHECK(fault->evaluate(Direction::BrokerToClient, target_meta()) == Decision::DropAndDisconnect);
  for (int i = 0; i < 5; ++i) {
    INFO("repeat " << i);
    CHECK(fault->evaluate(Direction::BrokerToClient, target_meta()) == Decision::Forward);
  }
  CHECK(fault->hits() == 1);
  CHECK(fault->evaluations() == 6);
}

TEST_CASE("fired state survives a simulated reconnect", "[chaos][fault]") {
  // The fault belongs to the experiment, not to a connection. Nothing a
  // connection does may re-arm it; only an explicit arm() could, and the
  // experiment never calls it twice.
  const auto fault = armed_fault();
  REQUIRE(fault->evaluate(Direction::BrokerToClient, target_meta()) == Decision::DropAndDisconnect);

  // "Reconnect": the same frame is retransmitted on a brand-new connection.
  CHECK(fault->evaluate(Direction::BrokerToClient, target_meta()) == Decision::Forward);

  // Even the session-level replay, which differs only by PossDupFlag.
  FrameMeta replay = target_meta();
  replay.poss_dup = true;
  replay.orig_sending_time = "20260101-00:00:00";
  CHECK(fault->evaluate(Direction::BrokerToClient, replay) == Decision::Forward);
  CHECK(fault->hits() == 1);
}

TEST_CASE("each critical field is load-bearing", "[chaos][fault]") {
  // Positive control first: the unmodified frame fires. Every case below
  // changes exactly one field, so a Forward can only be attributed to it.
  {
    const auto control = armed_fault();
    REQUIRE(control->evaluate(Direction::BrokerToClient, target_meta()) == Decision::DropAndDisconnect);
  }

  SECTION("wrong direction") {
    const auto fault = armed_fault();
    CHECK(fault->evaluate(Direction::ClientToBroker, target_meta()) == Decision::Forward);
    CHECK_FALSE(fault->fired());
  }

  SECTION("wrong MsgType") {
    const auto fault = armed_fault();
    FrameMeta meta = target_meta();
    meta.msg_type = "0"; // Heartbeat
    CHECK(fault->evaluate(Direction::BrokerToClient, meta) == Decision::Forward);
    CHECK_FALSE(fault->fired());
  }

  SECTION("wrong ExecType") {
    const auto fault = armed_fault();
    FrameMeta meta = target_meta();
    meta.exec_type = "0"; // New, i.e. the ACK
    CHECK(fault->evaluate(Direction::BrokerToClient, meta) == Decision::Forward);
  }

  SECTION("wrong ExecID") {
    const auto fault = armed_fault();
    FrameMeta meta = target_meta();
    meta.exec_id = "TRADE-002";
    CHECK(fault->evaluate(Direction::BrokerToClient, meta) == Decision::Forward);
  }

  SECTION("wrong CumQty") {
    const auto fault = armed_fault();
    FrameMeta meta = target_meta();
    meta.cum_qty = 100;
    CHECK(fault->evaluate(Direction::BrokerToClient, meta) == Decision::Forward);
  }

  SECTION("PossDupFlag set") {
    const auto fault = armed_fault();
    FrameMeta meta = target_meta();
    meta.poss_dup = true;
    CHECK(fault->evaluate(Direction::BrokerToClient, meta) == Decision::Forward);
    CHECK_FALSE(fault->fired());
  }

  SECTION("field absent where the spec requires a value") {
    for (int which = 0; which < 4; ++which) {
      INFO("missing field index " << which);
      const auto fault = armed_fault();
      FrameMeta meta = target_meta();
      switch (which) {
      case 0: meta.exec_id.reset(); break;
      case 1: meta.exec_type.reset(); break;
      case 2: meta.cum_qty.reset(); break;
      default: meta.msg_type.clear(); break;
      }
      CHECK(fault->evaluate(Direction::BrokerToClient, meta) == Decision::Forward);
      CHECK_FALSE(fault->fired());
    }
  }
}

TEST_CASE("unset spec fields are wildcards", "[chaos][fault]") {
  FaultSpec spec;
  spec.direction = Direction::BrokerToClient;
  spec.msg_type = "8";
  spec.exec_id.reset();
  spec.exec_type.reset();
  spec.cum_qty.reset();
  const auto fault = std::make_unique<OneShotFault>(spec);
  fault->arm();

  FrameMeta meta = target_meta();
  meta.exec_id = "ANYTHING";
  meta.cum_qty = 999;
  CHECK(fault->evaluate(Direction::BrokerToClient, meta) == Decision::DropAndDisconnect);
}

TEST_CASE("disarming after firing does not reset the hit count", "[chaos][fault]") {
  const auto fault = armed_fault();
  REQUIRE(fault->evaluate(Direction::BrokerToClient, target_meta()) == Decision::DropAndDisconnect);
  fault->disarm();
  CHECK(fault->fired());
  CHECK(fault->hits() == 1);
  fault->arm();
  CHECK(fault->evaluate(Direction::BrokerToClient, target_meta()) == Decision::Forward);
  CHECK(fault->hits() == 1);
}

TEST_CASE("the predicate adapter preserves semantics", "[chaos][fault]") {
  const auto fault = armed_fault();
  const auto predicate = fault->as_predicate();

  CHECK(predicate(Direction::ClientToBroker, target_meta()) == Decision::Forward);
  CHECK(predicate(Direction::BrokerToClient, target_meta()) == Decision::DropAndDisconnect);
  CHECK(predicate(Direction::BrokerToClient, target_meta()) == Decision::Forward);
  CHECK(fault->hits() == 1);
  CHECK(fault->evaluations() == 3);
}

// "Exactly once" has to be a property of the fault, not of the topology.
//
// evaluate() used to check `hits_ < max_hits` and then fetch_add. Two threads
// could both pass that check at max_hits - 1, both match, and both suppress a
// frame. M0 runs one io thread so the race is unreachable today, but the class
// documents its state as atomic for cross-thread readers, and a second relay
// or a second connection would make the race real -- in the one place where
// firing twice silently invalidates the experiment.
TEST_CASE("a one-shot fault fires once under contention, not once per thread", "[fault]") {
  constexpr std::size_t kThreads = 16;
  constexpr int kRounds = 200;

  // Many rounds, because this is a race: a single round would pass on a
  // broken implementation most of the time.
  std::size_t total_fired = 0;
  for (int round = 0; round < kRounds; ++round) {
    OneShotFault fault{target_spec()};
    fault.arm();
    const auto frame = target_meta();

    std::atomic<std::size_t> fired{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (std::size_t t = 0; t < kThreads; ++t) {
      threads.emplace_back([&] {
        // Released together, so the threads reach evaluate() at the same time
        // instead of in a queue.
        while (!go.load(std::memory_order_acquire)) {
          std::this_thread::yield();
        }
        if (fault.evaluate(Direction::BrokerToClient, frame) == Decision::DropAndDisconnect) {
          fired.fetch_add(1, std::memory_order_acq_rel);
        }
      });
    }
    go.store(true, std::memory_order_release);
    for (auto &thread : threads) {
      thread.join();
    }

    const std::size_t count = fired.load(std::memory_order_acquire);
    INFO("round " << round << " fired " << count << " times");
    REQUIRE(count == 1);
    // The fault's own counter has to agree with what the callers were told.
    REQUIRE(fault.hits() == 1);
    REQUIRE(fault.fired());
    total_fired += count;
  }
  REQUIRE(total_fired == kRounds);
}
