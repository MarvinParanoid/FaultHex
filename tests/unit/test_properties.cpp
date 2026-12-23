// M0.8 -- properties of the ledgers, over sequences nobody wrote by hand.
//
// The example tests next door each pin one situation someone thought of.
// These run a few thousand short sequences of operations -- valid fills,
// repeats, session replays, conflicts, over-fills, closing fills, fills after
// the order is closed, malformed reports -- and assert the things that must hold after every single step,
// whatever the step was.
//
// The expected outcome of each operation comes from `Shadow`, a few dozen
// lines below that restate the contract independently of the ledger: a set of
// accepted execution identities, a running sum and a running cost. If `ClientLedger` and
// `Shadow` disagree, one of them is wrong, and which one is a question the
// test makes someone answer rather than deciding by consulting the ledger
// about itself.
//
// Determinism: the seeds are a fixed range, not a clock and not Catch2's own
// seed, so a failure here reproduces exactly from the printed seed. On
// failure the seed and the whole operation log are printed. Nothing here
// opens a socket, starts a thread or sleeps.

#include "experiment/checks.hpp"

#include "faulthex/model/ledger.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <cstdint>
#include <format>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace faulthex::model;

namespace {

constexpr Quantity kOrderQty = 100;

NewOrder fixture_order() {
  return NewOrder{.cl_ord_id = "CLIENT-ORDER-001", .symbol = "TEST", .side = Side::Buy,
                  .order_qty = kOrderQty, .price = Price::from_scaled(1000)};
}

/// Reproducible, and the same on every platform: libstdc++'s distributions
/// are not, so the arithmetic is written out rather than borrowed.
class Rng {
public:
  explicit Rng(std::uint64_t seed) noexcept : state_(seed * 2'862'933'555'777'941'757ULL + 1) {}

  std::uint64_t next() noexcept {
    state_ ^= state_ << 13;
    state_ ^= state_ >> 7;
    state_ ^= state_ << 17;
    return state_;
  }

  /// Uniform enough for choosing between a handful of operations.
  std::size_t below(std::size_t bound) noexcept { return next() % bound; }

private:
  std::uint64_t state_;
};

/// What the contract says should happen, written out separately.
///
/// Deliberately not a second ClientLedger: no std::expected, no error kinds,
/// no shared helpers. It knows five things -- which identities were accepted,
/// what each of them said, how much has been executed and at what cost, that
/// nothing may be executed past the ordered quantity, and that once all of it
/// is executed no new execution is taken (C26 as revised in P1.1).
class Shadow {
public:
  enum class Verdict : std::uint8_t { accepted, duplicate, refused };

  struct Decision {
    Verdict verdict{};
    Quantity executed{};
  };

  [[nodiscard]] Decision judge(const ExecutionReport &report, bool dedups) const {
    if (accepted_.contains(report.exec_id)) {
      if (content_.at(report.exec_id) != business_of(report)) {
        return {Verdict::refused, executed_}; // same identity, different story
      }
      if (report.exec_type == ExecType::New || dedups) {
        return {Verdict::duplicate, executed_};
      }
    }
    if (report.exec_type == ExecType::New) {
      return {Verdict::accepted, executed_};
    }
    if (!report.last_qty || *report.last_qty <= 0) {
      return {Verdict::refused, executed_};
    }
    if (executed_ == kOrderQty) { // filled: nothing left to execute
      return {Verdict::refused, executed_};
    }
    // The only arithmetic here, and it is the whole claim of P8: the total
    // comes from LastQty. CumQty is never read.
    if (*report.last_qty > std::numeric_limits<Quantity>::max() - executed_) {
      return {Verdict::refused, executed_};
    }
    const Quantity total = executed_ + *report.last_qty;
    if (total > kOrderQty) { // an over-fill; exactly the ordered quantity fills it
      return {Verdict::refused, executed_};
    }
    return {Verdict::accepted, total};
  }

  void commit(const ExecutionReport &report, const Decision &decision) {
    if (decision.verdict == Verdict::refused) {
      return;
    }
    if (decision.verdict == Verdict::accepted) {
      if (!accepted_.contains(report.exec_id)) {
        accepted_.insert(report.exec_id);
        content_.emplace(report.exec_id, business_of(report));
        if (report.exec_type == ExecType::Trade) {
          identities_.push_back(report.exec_id);
        }
      }
      if (report.exec_type == ExecType::Trade) {
        executed_ = decision.executed;
        applied_ += 1;
        // Prices here are small (see `trade`), so the product is plain.
        cost_ += *report.last_qty * report.last_px->scaled();
        status_ = executed_ == kOrderQty ? OrdStatus::Filled : OrdStatus::PartiallyFilled;
      } else if (executed_ == 0) {
        // An acknowledgement cannot describe a position that moved after it
        // was written.
        status_ = report.ord_status;
      }
    }
  }

  [[nodiscard]] Quantity executed() const noexcept { return executed_; }
  [[nodiscard]] Notional cost() const noexcept { return cost_; }
  [[nodiscard]] OrdStatus status() const noexcept { return status_; }
  [[nodiscard]] std::size_t applied() const noexcept { return applied_; }
  [[nodiscard]] const std::vector<std::string> &identities() const noexcept { return identities_; }

private:
  /// Everything but the session layer. PossDupFlag is not part of what an
  /// execution says it is, which is why a replay is a duplicate and not a
  /// conflict.
  static ExecutionReport business_of(ExecutionReport report) {
    report.poss_dup = false;
    return report;
  }

  Quantity executed_{};
  Notional cost_{};
  OrdStatus status_{OrdStatus::PendingNew};
  std::size_t applied_{};
  std::set<std::string> accepted_;
  std::map<std::string, ExecutionReport> content_;
  std::vector<std::string> identities_;
};

ExecutionReport trade(const std::string &exec_id, Quantity last_qty, Quantity claimed_cum,
                      std::int64_t scaled_px = 1000) {
  return ExecutionReport{
      .order_id = "BROKER-001",
      .cl_ord_id = "CLIENT-ORDER-001",
      .exec_id = exec_id,
      .exec_type = ExecType::Trade,
      .ord_status = OrdStatus::PartiallyFilled,
      .order_qty = kOrderQty,
      .last_qty = last_qty,
      .last_px = Price::from_scaled(scaled_px),
      .cum_qty = claimed_cum,
      .leaves_qty = kOrderQty - claimed_cum,
      .avg_px = Price::from_scaled(1000),
      .symbol = "TEST",
      .side = Side::Buy,
      .poss_dup = false,
  };
}

} // namespace

// ---------------------------------------------------------------------------
// P1-P5, P7, P8 -- the client ledger, over arbitrary sequences
// ---------------------------------------------------------------------------

TEST_CASE("the client ledger holds its properties over arbitrary sequences",
          "[model][property]") {
  const auto seed = static_cast<std::uint64_t>(GENERATE(range(1, 97)));
  const auto mode = GENERATE(ClientMode::Healthy, ClientMode::Buggy);
  CAPTURE(seed, to_string(mode));

  Rng rng{seed * 7 + (mode == ClientMode::Buggy ? 1U : 0U)};
  ClientLedger ledger{mode};
  ledger.record_sent_order(fixture_order());
  Shadow shadow;

  BrokerLedger broker;
  const auto ack = broker.accept(fixture_order());
  REQUIRE(ack.has_value());

  std::vector<ExecutionReport> accepted_before;
  std::string log;
  ClientSnapshot previous = ledger.snapshot();
  std::size_t deliveries = 0;

  for (int step = 0; step < 40; ++step) {
    // Build one operation. Every branch is reachable from any state.
    ExecutionReport report = *ack;
    std::string what = "acknowledgement";
    switch (rng.below(7)) {
    case 0: // the acknowledgement again
      break;
    case 1: { // a fresh execution, small enough to usually fit, at a varying price
      const auto qty = static_cast<Quantity>(1 + rng.below(30));
      const auto price = static_cast<std::int64_t>(990 + rng.below(21));
      report = trade(std::format("T{}", step), qty, shadow.executed() + qty, price);
      what = std::format("fresh trade {} of {}", report.exec_id, qty);
      break;
    }
    case 2: { // a repeat of something already accepted
      if (accepted_before.empty()) { continue; }
      report = accepted_before[rng.below(accepted_before.size())];
      what = std::format("repeat of {}", report.exec_id);
      break;
    }
    case 3: { // a session retransmission of something already accepted
      if (accepted_before.empty()) { continue; }
      report = accepted_before[rng.below(accepted_before.size())];
      report.poss_dup = true;
      what = std::format("session replay of {}", report.exec_id);
      break;
    }
    case 4: { // the same identity, a different story
      if (accepted_before.empty()) { continue; }
      report = accepted_before[rng.below(accepted_before.size())];
      report.last_qty = report.last_qty.value_or(0) + 1;
      what = std::format("conflicting {}", report.exec_id);
      break;
    }
    case 5: { // a fill that closes the order, or something the ledger must refuse
      switch (rng.below(5)) {
      case 0:
        // The whole order at once: accepted from an untouched order, an
        // over-fill from a partly filled one, order_closed from a filled one.
        report = trade(std::format("X{}", step), kOrderQty, kOrderQty);
        what = "whole-order fill";
        break;
      case 4: {
        // Exactly what remains -- or, once filled, one more unit.
        const Quantity rest = kOrderQty - shadow.executed();
        const Quantity qty = rest > 0 ? rest : 1;
        report = trade(std::format("C{}", step), qty, kOrderQty, 1005);
        what = std::format("closing fill {} of {}", report.exec_id, qty);
        break;
      }
      case 1:
        report = trade(std::format("X{}", step), kOrderQty + 50, kOrderQty + 50);
        what = "over-fill";
        break;
      case 2:
        report = trade(std::format("X{}", step), std::numeric_limits<Quantity>::max(), 0);
        what = "overflowing fill";
        break;
      default:
        report = trade(std::format("X{}", step), 0, 0);
        what = "zero fill";
        break;
      }
      break;
    }
    default: { // a truthful fill whose CumQty lies, which must change nothing
      const auto qty = static_cast<Quantity>(1 + rng.below(30));
      report = trade(std::format("L{}", step), qty, 7); // CumQty is nonsense
      what = std::format("fresh trade {} of {} claiming CumQty 7", report.exec_id, qty);
      break;
    }
    }
    if (report.exec_type == ExecType::Trade) {
      deliveries += 1;
    }

    const auto expected = shadow.judge(report, mode == ClientMode::Healthy);
    const auto outcome = ledger.apply(report);
    log += std::format(
        "\n  {:2}: {} -> expected {} / got {}", step, what,
        expected.verdict == Shadow::Verdict::accepted    ? "accepted"
            : expected.verdict == Shadow::Verdict::duplicate ? "duplicate"
                                                             : "refused",
        outcome ? to_string(*outcome) : std::string{to_string(outcome.error().kind)});
    INFO("seed " << seed << ", mode " << to_string(mode) << ", operations:" << log);

    // The two models agree about what just happened.
    switch (expected.verdict) {
    case Shadow::Verdict::accepted:
      REQUIRE(outcome.has_value());
      CHECK(*outcome != ApplyOutcome::duplicate_ignored);
      break;
    case Shadow::Verdict::duplicate:
      REQUIRE(outcome.has_value());
      CHECK(*outcome == ApplyOutcome::duplicate_ignored);
      break;
    case Shadow::Verdict::refused:
      REQUIRE_FALSE(outcome.has_value());
      break;
    }
    shadow.commit(report, expected);
    const auto state = ledger.snapshot();

    // P8 -- the total is the client's own, accumulated from LastQty. The
    // shadow never looked at a CumQty, and some of these reports lied.
    CHECK(state.executed_qty == shadow.executed());
    CHECK(state.applied_execution_count == shadow.applied());
    CHECK(state.unique_exec_ids == shadow.identities());

    // The cost of the position is the client's own exact sum over the
    // executions it applied.
    CHECK(state.executed_cost == shadow.cost());

    // P3 -- conservation.
    CHECK(state.executed_qty + state.leaves_qty == state.original_qty);
    // P4 -- bounds. The total may reach the ordered quantity -- that is a
    // fill -- and never pass it.
    CHECK(state.executed_qty >= 0);
    CHECK(state.executed_qty <= state.original_qty);
    CHECK(state.leaves_qty >= 0);
    // P5 -- identities are distinct, and every applied execution has one.
    const std::set<std::string> distinct(
        state.unique_exec_ids.begin(), state.unique_exec_ids.end());
    CHECK(distinct.size() == state.unique_exec_ids.size());
    CHECK(state.applied_execution_count >= state.unique_exec_ids.size());
    // P7 -- the status follows the quantities, and never runs backwards.
    CHECK(state.order_status == shadow.status());
    if (state.executed_qty > 0 && state.executed_qty < state.original_qty) {
      CHECK(state.order_status == OrdStatus::PartiallyFilled);
    }
    if (state.executed_qty == state.original_qty) {
      CHECK(state.order_status == OrdStatus::Filled);
    }
    // Filled implies no leaves, and -- for this order of positive quantity --
    // no leaves implies Filled.
    CHECK((state.order_status == OrdStatus::Filled) == (state.leaves_qty == 0));
    if (previous.order_status == OrdStatus::PartiallyFilled) {
      CHECK((state.order_status == OrdStatus::PartiallyFilled
             || state.order_status == OrdStatus::Filled));
    }
    // Filled cannot regress, and is terminal for new executions.
    if (previous.order_status == OrdStatus::Filled) {
      CHECK(state.order_status == OrdStatus::Filled);
      CHECK(state.executed_qty == previous.executed_qty);
      CHECK(state.unique_exec_ids == previous.unique_exec_ids);
    }
    // A duplicate never increases the executed quantity, and a refusal never
    // changes the set of accepted executions.
    if (expected.verdict != Shadow::Verdict::accepted) {
      CHECK(state.executed_qty == previous.executed_qty);
      CHECK(state.unique_exec_ids == previous.unique_exec_ids);
      CHECK(state.executed_cost == previous.executed_cost);
    }
    // P1 and P2 -- a duplicate and a refusal both change nothing but the
    // count of what was delivered.
    if (expected.verdict != Shadow::Verdict::accepted) {
      auto unchanged = state;
      unchanged.received_trade_report_count = previous.received_trade_report_count;
      CHECK(unchanged == previous);
    }
    // The delivery counter is the one thing that moves on every trade report.
    CHECK(state.received_trade_report_count == deliveries);

    if (expected.verdict == Shadow::Verdict::accepted) {
      auto clean = report;
      clean.poss_dup = false;
      accepted_before.push_back(clean);
    }
    previous = state;
  }
}

// ---------------------------------------------------------------------------
// P6 -- what the broker reissues is what it issued
// ---------------------------------------------------------------------------

TEST_CASE("every report the broker reissues is the one it issued", "[model][property]") {
  const auto seed = static_cast<std::uint64_t>(GENERATE(range(1, 65)));
  CAPTURE(seed);
  Rng rng{seed * 13 + 5};

  BrokerLedger broker;
  const auto ack = broker.accept(fixture_order());
  REQUIRE(ack.has_value());
  std::map<std::string, ExecutionReport> issued{{ack->exec_id, *ack}};
  std::string log;

  for (int step = 0; step < 24; ++step) {
    // Half the operations collide on purpose, with an identity already spent.
    std::string exec_id = std::format("T{}", step);
    if (!issued.empty() && rng.below(2) == 0) {
      auto it = issued.begin();
      std::advance(it, static_cast<std::ptrdiff_t>(rng.below(issued.size())));
      exec_id = it->first;
    }
    auto qty = static_cast<Quantity>(1 + rng.below(12));
    const auto before = broker.snapshot();
    if (rng.below(6) == 0) {
      // Exactly what remains, which fills the order -- or, once it is filled,
      // one unit more, which must be refused.
      qty = before.leaves_qty > 0 ? before.leaves_qty : 1;
    }
    const auto recorded = broker.record_trade(exec_id, qty, Price::from_scaled(1000));
    log += std::format("\n  {:2}: record {} of {} -> {}", step, exec_id, qty,
                       recorded ? "accepted" : std::string{to_string(recorded.error().kind)});
    INFO("seed " << seed << ", operations:" << log);

    if (recorded) {
      CHECK_FALSE(issued.contains(exec_id)); // a spent identity is never reused
      CHECK(before.order_status != OrdStatus::Filled); // Filled is terminal
      issued.emplace(exec_id, *recorded);
    } else {
      CHECK(broker.snapshot() == before); // a refusal moved nothing
      if (before.order_status == OrdStatus::Filled && !issued.contains(exec_id)) {
        CHECK(recorded.error().kind == LedgerErrorKind::order_closed);
      }
    }

    // P6 -- every identity ever issued still repeats, byte for byte, and
    // repeating it does not move the books.
    const auto snapshot = broker.snapshot();
    for (const auto &[id, original] : issued) {
      const auto again = broker.reissue(id);
      REQUIRE(again.has_value());
      CHECK(*again == original);
    }
    CHECK(broker.snapshot() == snapshot);

    // And the broker's own accounting stays whole.
    CHECK(snapshot.executed_qty + snapshot.leaves_qty == snapshot.original_qty);
    CHECK(snapshot.executed_qty <= snapshot.original_qty);
    CHECK((snapshot.order_status == OrdStatus::Filled) == (snapshot.leaves_qty == 0));
    CHECK(snapshot.applied_execution_count == snapshot.unique_exec_ids.size());
    CHECK(snapshot.executed_cost == snapshot.executed_qty * 1000);
  }
}

// ---------------------------------------------------------------------------
// P9 -- missing evidence outranks a violated invariant, always
// ---------------------------------------------------------------------------

TEST_CASE("a checklist with any evidence gap is an error, however it fails elsewhere",
          "[experiment][property]") {
  using faulthex::experiment::Check;
  using faulthex::experiment::CheckKind;
  using faulthex::experiment::classify;
  using faulthex::experiment::Status;

  const auto seed = static_cast<std::uint64_t>(GENERATE(range(1, 257)));
  CAPTURE(seed);
  Rng rng{seed * 31 + 11};

  std::vector<Check> checks;
  bool evidence_gap = false;
  bool invariant_violated = false;
  std::string log;
  const auto count = 1 + rng.below(12);
  for (std::size_t i = 0; i < count; ++i) {
    const bool is_evidence = rng.below(2) == 0;
    const bool satisfied = rng.below(3) != 0;
    checks.push_back(Check{.id = std::format("c{}", i),
                           .kind = is_evidence ? CheckKind::evidence : CheckKind::invariant,
                           .statement = "generated",
                           .satisfied = satisfied,
                           .observed = {},
                           .evidence = {}});
    evidence_gap = evidence_gap || (is_evidence && !satisfied);
    invariant_violated = invariant_violated || (!is_evidence && !satisfied);
    log += std::format("\n  {} {} {}", i, is_evidence ? "evidence " : "invariant",
                       satisfied ? "ok" : "FAILED");
  }
  INFO("seed " << seed << ", checklist:" << log);

  const auto status = classify(checks);
  if (evidence_gap) {
    // Whatever else is wrong, a run that could not establish what happened
    // has proved no violation. This is the one ordering that may never bend.
    CHECK(status == Status::error);
  } else if (invariant_violated) {
    CHECK(status == Status::fail);
  } else {
    CHECK(status == Status::pass);
  }
  // Stated the other way round as well, so a classify that returned ERROR
  // for everything would not pass this test.
  CHECK((status == Status::pass) == (!evidence_gap && !invariant_violated));
  CHECK((status == Status::fail) == (!evidence_gap && invariant_violated));
}
