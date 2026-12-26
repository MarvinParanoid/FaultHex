// M0.4 -- the two independent ledgers.
//
// These are pure-domain tests: no sockets, no QuickFIX, no proxy. What they
// establish is that broker truth and client truth are derived separately and
// can be made to disagree, which is the only reason the experiment's oracle
// means anything.

#include "faulthex/model/ledger.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <format>
#include <limits>
#include <string>
#include <thread>
#include <vector>

using namespace faulthex::model;

namespace {

NewOrder fixture_order() {
  return NewOrder{
      .cl_ord_id = "CLIENT-ORDER-001",
      .symbol = "TEST",
      .side = Side::Buy,
      .order_qty = 100,
      .price = Price::from_scaled(1000),
  };
}

/// Drives a broker and a client through the healthy baseline and hands both
/// back, so each test starts from the same proven state.
struct Paired {
  explicit Paired(ClientMode mode = ClientMode::Healthy)
      : client(mode) {
    client.record_sent_order(fixture_order());
    auto accepted = broker.accept(fixture_order());
    REQUIRE(accepted.has_value());
    acknowledgement = *accepted;
    REQUIRE(client.apply(acknowledgement).has_value());
  }

  ExecutionReport fill() {
    const auto trade = broker.record_trade("TRADE-001", 40, Price::from_scaled(1000));
    REQUIRE(trade.has_value());
    return *trade;
  }

  BrokerLedger broker;
  ClientLedger client;
  ExecutionReport acknowledgement;
};

/// A trade report the broker never issued, so that the client can be fed
/// content the broker would have refused to produce.
ExecutionReport synthetic_trade(std::string exec_id, Quantity last_qty, Quantity cum_qty) {
  return ExecutionReport{
      .order_id = "BROKER-001",
      .cl_ord_id = "CLIENT-ORDER-001",
      .exec_id = std::move(exec_id),
      .exec_type = ExecType::Trade,
      .ord_status = OrdStatus::PartiallyFilled,
      .order_qty = 100,
      .last_qty = last_qty,
      .last_px = Price::from_scaled(1000),
      .cum_qty = cum_qty,
      .leaves_qty = 100 - cum_qty,
      .avg_px = Price::from_scaled(1000),
      .symbol = "TEST",
      .side = Side::Buy,
      .poss_dup = false,
  };
}


} // namespace

// ---------------------------------------------------------------------------
// Price
// ---------------------------------------------------------------------------

TEST_CASE("prices are exact decimals and never floats", "[model][price]") {
  CHECK(Price::parse("10.00")->scaled() == 1000);
  CHECK(Price::parse("10")->scaled() == 1000);
  CHECK(Price::parse("10.5")->scaled() == 1050); // one fractional digit is tenths
  CHECK(Price::parse("0.07")->scaled() == 7);
  CHECK(Price::parse("10.00")->to_string() == "10.00");
  CHECK(Price::parse("0.07")->to_string() == "0.07");

  // Rejected rather than rounded. A price the fixture cannot represent exactly
  // must not become a nearby one it can.
  CHECK_FALSE(Price::parse("10.005").has_value());
  CHECK_FALSE(Price::parse("-10.00").has_value());
  CHECK_FALSE(Price::parse("10.").has_value());
  CHECK_FALSE(Price::parse(".5").has_value());
  CHECK_FALSE(Price::parse("1e2").has_value());
  CHECK_FALSE(Price::parse("").has_value());
  CHECK_FALSE(Price::parse(" 10.00").has_value());
}

// ---------------------------------------------------------------------------
// BrokerLedger
// ---------------------------------------------------------------------------

// F-M32: the wire form of a price may carry zeros beyond the model's scale;
// the value is the same, exactly. Anything else beyond it is refused.
TEST_CASE("a wire price may carry zeros beyond two decimals, and nothing else", "[model][price][f-m32]") {
  CHECK(Price::parse_wire("100")->scaled() == 10000);
  CHECK(Price::parse_wire("100.0")->scaled() == 10000);
  CHECK(Price::parse_wire("100.0000")->scaled() == 10000);
  CHECK(Price::parse_wire("100.1200")->scaled() == 10012);
  CHECK(Price::parse_wire("100.010000")->scaled() == 10001);
  CHECK(Price::parse_wire("0.070")->scaled() == 7);
  CHECK_FALSE(Price::parse_wire("100.1250").has_value());
  CHECK_FALSE(Price::parse_wire("100.001").has_value());
  CHECK_FALSE(Price::parse_wire("100.").has_value());
  CHECK_FALSE(Price::parse_wire("100.00x0").has_value());
  CHECK_FALSE(Price::parse_wire("-100.00").has_value());
  CHECK_FALSE(Price::parse_wire("100.0000000000000000").has_value()); // 16 decimals: beyond the length bound
  CHECK(Price::parse_wire("100.000000000000000")->scaled() == 10000); // 15: within it
  // The scenario file keeps the strict form: two decimals at most.
  CHECK_FALSE(Price::parse("100.0000").has_value());
}

TEST_CASE("the broker accepts exactly its one synthetic order", "[model][broker]") {
  BrokerLedger broker;

  SECTION("the fixture order is acknowledged") {
    const auto ack = broker.accept(fixture_order());
    REQUIRE(ack.has_value());
    CHECK(ack->exec_type == ExecType::New);
    CHECK(ack->ord_status == OrdStatus::New);
    CHECK(ack->exec_id == "ACK-001");
    CHECK(ack->order_id == "BROKER-001");
    CHECK(ack->cum_qty == 0);
    CHECK(ack->leaves_qty == 100);
    CHECK_FALSE(ack->last_qty.has_value()); // an acknowledgement is not a fill
    CHECK_FALSE(ack->last_px.has_value());

    const auto state = broker.snapshot();
    CHECK(state.order_accepted);
    CHECK(state.executed_qty == 0);
    CHECK(state.applied_execution_count == 0); // an ACK is not an execution
  }

  SECTION("anything else is refused, field by field") {
    auto wrong_qty = fixture_order();
    wrong_qty.order_qty = 99;
    CHECK(broker.accept(wrong_qty).error().kind == LedgerErrorKind::unsupported_order);

    auto wrong_symbol = fixture_order();
    wrong_symbol.symbol = "OTHER";
    CHECK(broker.accept(wrong_symbol).error().kind == LedgerErrorKind::unsupported_order);

    auto wrong_price = fixture_order();
    wrong_price.price = Price::from_scaled(1001);
    CHECK(broker.accept(wrong_price).error().kind == LedgerErrorKind::unsupported_order);

    auto wrong_id = fixture_order();
    wrong_id.cl_ord_id = "CLIENT-ORDER-002";
    CHECK(broker.accept(wrong_id).error().kind == LedgerErrorKind::unsupported_order);

    // None of the refusals left state behind.
    CHECK_FALSE(broker.snapshot().order_accepted);
  }

  SECTION("a second order is refused") {
    REQUIRE(broker.accept(fixture_order()).has_value());
    CHECK(broker.accept(fixture_order()).error().kind == LedgerErrorKind::duplicate_order);
  }
}

TEST_CASE("the broker records an execution exactly once", "[model][broker]") {
  Paired fx;
  const auto trade = fx.fill();

  CHECK(trade.exec_type == ExecType::Trade);
  CHECK(trade.ord_status == OrdStatus::PartiallyFilled);
  CHECK(trade.last_qty == 40);
  CHECK(trade.cum_qty == 40);
  CHECK(trade.leaves_qty == 60);
  CHECK(trade.last_px->to_string() == "10.00");

  const auto state = fx.broker.snapshot();
  CHECK(state.executed_qty == 40);
  CHECK(state.leaves_qty == 60);
  CHECK(state.applied_execution_count == 1);
  CHECK(state.unique_exec_ids == std::vector<std::string>{"TRADE-001"});

  // Recording the same execution again is an error, not a second trade. This
  // is the broker-side half of the invariant the recovery experiment rests on.
  CHECK(fx.broker.record_trade("TRADE-001", 40, Price::from_scaled(1000)).error().kind
        == LedgerErrorKind::conflicting_execution);
  CHECK(fx.broker.snapshot().executed_qty == 40);
}

TEST_CASE("reissuing a report repeats the message, not the execution", "[model][broker]") {
  Paired fx;
  const auto trade = fx.fill();

  const auto repeat = fx.broker.reissue("TRADE-001");
  REQUIRE(repeat.has_value());

  // The second message says exactly what the first said, including its
  // execution identity, and claims no session provenance: PossDupFlag stays
  // clear, because this is the broker speaking again, not the session
  // replaying. A client cannot dismiss it on session grounds.
  CHECK(repeat->exec_id == trade.exec_id);
  CHECK(repeat->exec_type == trade.exec_type);
  CHECK(repeat->last_qty == trade.last_qty);
  CHECK(repeat->cum_qty == trade.cum_qty);
  CHECK(repeat->leaves_qty == trade.leaves_qty);
  CHECK(repeat->ord_status == trade.ord_status);
  CHECK_FALSE(repeat->poss_dup);

  // And the broker's own books do not move. One execution happened; it has
  // now been described twice.
  const auto state = fx.broker.snapshot();
  CHECK(state.executed_qty == 40);
  CHECK(state.leaves_qty == 60);
  CHECK(state.applied_execution_count == 1);
  CHECK(state.unique_exec_ids == std::vector<std::string>{"TRADE-001"});

  // Reissuing it a dozen more times still moves nothing.
  for (int i = 0; i < 12; ++i) {
    CHECK(fx.broker.reissue("TRADE-001").has_value());
  }
  CHECK(fx.broker.snapshot().applied_execution_count == 1);
  CHECK(fx.broker.snapshot().executed_qty == 40);

  // The acknowledgement is reissuable on the same terms.
  const auto ack_again = fx.broker.reissue("ACK-001");
  REQUIRE(ack_again.has_value());
  CHECK(ack_again->exec_type == ExecType::New);

  // Negative control: a report the broker never issued cannot be repeated.
  // Inventing one would be the broker fabricating an execution.
  const auto unknown = fx.broker.reissue("TRADE-002");
  REQUIRE_FALSE(unknown.has_value());
  CHECK(unknown.error().kind == LedgerErrorKind::no_execution);
}

TEST_CASE("the broker refuses quantities it cannot honour", "[model][broker]") {
  Paired fx;
  CHECK(fx.broker.record_trade("T", 0, Price::from_scaled(1000)).error().kind
        == LedgerErrorKind::quantity_out_of_bounds);
  CHECK(fx.broker.record_trade("T", -40, Price::from_scaled(1000)).error().kind
        == LedgerErrorKind::quantity_out_of_bounds);
  CHECK(fx.broker.record_trade("T", 101, Price::from_scaled(1000)).error().kind
        == LedgerErrorKind::quantity_out_of_bounds);
  CHECK(fx.broker.snapshot().executed_qty == 0);

  BrokerLedger fresh;
  CHECK(fresh.record_trade("T", 40, Price::from_scaled(1000)).error().kind
        == LedgerErrorKind::unknown_order);
}

// ---------------------------------------------------------------------------
// ClientLedger
// ---------------------------------------------------------------------------

TEST_CASE("the client derives its total from LastQty, not CumQty", "[model][client]") {
  Paired fx;

  // Positive control: the ACK applied, and moved no quantity.
  const auto after_ack = fx.client.snapshot();
  CHECK(after_ack.order_status == OrdStatus::New);
  CHECK(after_ack.executed_qty == 0);
  CHECK(after_ack.leaves_qty == 100);
  CHECK(after_ack.received_trade_report_count == 0);
  CHECK(after_ack.applied_execution_count == 0);

  REQUIRE(fx.client.apply(fx.fill()) == ApplyOutcome::trade_applied);

  const auto state = fx.client.snapshot();
  CHECK(state.executed_qty == 40);
  CHECK(state.leaves_qty == 60);
  CHECK(state.applied_execution_count == 1);
  CHECK(state.received_trade_report_count == 1);
  CHECK(state.unique_exec_ids == std::vector<std::string>{"TRADE-001"});
  CHECK(state.last_reported_cum_qty == 40);
  CHECK(state.order_status == OrdStatus::PartiallyFilled);
}

TEST_CASE("a report whose CumQty lies does not corrupt the client total", "[model][client]") {
  // The discriminating case for "derives from LastQty". A client that assigned
  // the reported CumQty would read 99 here; one that accumulates LastQty reads
  // 40 and records the disagreement.
  Paired fx;
  auto trade = fx.fill();
  trade.cum_qty = 99;

  REQUIRE(fx.client.apply(trade) == ApplyOutcome::trade_applied);
  const auto state = fx.client.snapshot();
  CHECK(state.executed_qty == 40);           // from LastQty
  CHECK(state.last_reported_cum_qty == 99);  // what was claimed, kept for cross-check
  CHECK(state.leaves_qty == 60);
}

TEST_CASE("a healthy client applies one execution once, however often it arrives", "[model][client]") {
  Paired fx;
  const auto trade = fx.fill();
  REQUIRE(fx.client.apply(trade) == ApplyOutcome::trade_applied);

  SECTION("an identical repeat") {
    CHECK(fx.client.apply(trade) == ApplyOutcome::duplicate_ignored);
  }
  SECTION("a session retransmission of the same report") {
    // PossDupFlag and OrigSendingTime are session-layer differences. A replay
    // must still compare equal to the original, or recovery would look like a
    // conflicting execution.
    auto replay = trade;
    replay.poss_dup = true;
    CHECK(fx.client.apply(replay) == ApplyOutcome::duplicate_ignored);
  }

  const auto state = fx.client.snapshot();
  CHECK(state.executed_qty == 40);
  CHECK(state.leaves_qty == 60);
  CHECK(state.applied_execution_count == 1);
  CHECK(state.received_trade_report_count == 2); // received twice, applied once
  CHECK(state.unique_exec_ids.size() == 1);
}

TEST_CASE("a buggy client applies the same execution twice", "[model][client]") {
  // The negative control. The defect is the missing dedup and nothing else:
  // the arithmetic still runs off LastQty, so a client that overwrote its
  // total with the reported CumQty would accidentally land on the right answer
  // and prove nothing.
  Paired fx{ClientMode::Buggy};
  const auto trade = fx.fill();
  REQUIRE(fx.client.apply(trade) == ApplyOutcome::trade_applied);
  REQUIRE(fx.client.apply(trade) == ApplyOutcome::trade_applied);

  const auto state = fx.client.snapshot();
  CHECK(state.executed_qty == 80);
  CHECK(state.leaves_qty == 20);
  CHECK(state.applied_execution_count == 2);
  CHECK(state.received_trade_report_count == 2);
  CHECK(state.unique_exec_ids.size() == 1);     // still one execution identity
  CHECK(state.last_reported_cum_qty == 40);     // the broker never claimed 80

  // And the broker is untouched by the client's defect.
  CHECK(fx.broker.snapshot().executed_qty == 40);
  CHECK(fx.broker.snapshot().applied_execution_count == 1);
}

TEST_CASE("the same ExecID with different content is an error, not a duplicate", "[model][client]") {
  Paired fx;
  const auto trade = fx.fill();
  REQUIRE(fx.client.apply(trade) == ApplyOutcome::trade_applied);

  auto conflicting = trade;
  conflicting.last_qty = 50;
  const auto outcome = fx.client.apply(conflicting);
  REQUIRE_FALSE(outcome.has_value());
  CHECK(outcome.error().kind == LedgerErrorKind::conflicting_execution);

  // The error did not half-apply anything.
  const auto state = fx.client.snapshot();
  CHECK(state.executed_qty == 40);
  CHECK(state.applied_execution_count == 1);
}

TEST_CASE("a buggy client still refuses a conflicting execution", "[model][client]") {
  // The injected defect is the missing dedup. It is not licence to accept
  // self-contradictory input, which would make the negative control fail for
  // the wrong reason.
  Paired fx{ClientMode::Buggy};
  const auto trade = fx.fill();
  REQUIRE(fx.client.apply(trade) == ApplyOutcome::trade_applied);

  auto conflicting = trade;
  conflicting.last_qty = 50;
  CHECK(fx.client.apply(conflicting).error().kind == LedgerErrorKind::conflicting_execution);
  CHECK(fx.client.snapshot().executed_qty == 40);
}

TEST_CASE("the client refuses reports it has no order for", "[model][client]") {
  ClientLedger client;
  ExecutionReport stray{};
  stray.cl_ord_id = "CLIENT-ORDER-001";
  stray.exec_id = "TRADE-001";
  CHECK(client.apply(stray).error().kind == LedgerErrorKind::unknown_order);

  client.record_sent_order(fixture_order());
  stray.cl_ord_id = "SOMEONE-ELSES-ORDER";
  CHECK(client.apply(stray).error().kind == LedgerErrorKind::unknown_order);
}

TEST_CASE("the client refuses trades it cannot apply", "[model][client]") {
  Paired fx;

  SECTION("a trade with no LastQty") {
    auto trade = fx.fill();
    trade.last_qty.reset();
    CHECK(fx.client.apply(trade).error().kind == LedgerErrorKind::unsupported_report);
    CHECK(fx.client.snapshot().executed_qty == 0);
  }
  SECTION("a non-positive LastQty") {
    auto trade = fx.fill();
    trade.last_qty = 0;
    CHECK(fx.client.apply(trade).error().kind == LedgerErrorKind::quantity_out_of_bounds);
    CHECK(fx.client.snapshot().executed_qty == 0);
  }
  SECTION("more than was ordered") {
    auto trade = fx.fill();
    trade.last_qty = 101;
    CHECK(fx.client.apply(trade).error().kind == LedgerErrorKind::quantity_out_of_bounds);
    CHECK(fx.client.snapshot().executed_qty == 0);
  }
  SECTION("a LastQty that would overflow the running total") {
    const auto good = fx.fill();
    REQUIRE(fx.client.apply(good) == ApplyOutcome::trade_applied);
    auto absurd = good;
    absurd.exec_id = "TRADE-OVERFLOW";
    absurd.last_qty = std::numeric_limits<Quantity>::max();
    CHECK(fx.client.apply(absurd).error().kind == LedgerErrorKind::quantity_out_of_bounds);
    CHECK(fx.client.snapshot().executed_qty == 40); // the good fill survives
  }

  CHECK(fx.client.snapshot().leaves_qty + fx.client.snapshot().executed_qty == 100);
}

TEST_CASE("the two ledgers share no state", "[model]") {
  Paired fx;
  REQUIRE(fx.client.apply(fx.fill()) == ApplyOutcome::trade_applied);

  // A second client, fed nothing, knows nothing -- the broker's record is not
  // visible to it by any route.
  ClientLedger bystander;
  bystander.record_sent_order(fixture_order());
  CHECK(bystander.snapshot().executed_qty == 0);
  CHECK(bystander.snapshot().applied_execution_count == 0);
  CHECK(fx.broker.snapshot().executed_qty == 40);
}

TEST_CASE("a snapshot is an owned copy, safe to read while the ledger moves on", "[model]") {
  Paired fx;
  const auto before = fx.client.snapshot();
  REQUIRE(fx.client.apply(fx.fill()) == ApplyOutcome::trade_applied);
  CHECK(before.executed_qty == 0); // unaffected by the later apply
  CHECK(fx.client.snapshot().executed_qty == 40);
}

TEST_CASE("concurrent appliers produce one execution, not a race", "[model][client]") {
  // The engine delivers on its own threads. Eight of them racing the same
  // execution must still leave exactly one application behind.
  Paired fx;
  const auto trade = fx.fill();

  std::atomic<int> applied{0};
  std::atomic<int> ignored{0};
  std::atomic<int> failed{0};
  std::vector<std::thread> threads;
  threads.reserve(8);
  for (int i = 0; i < 8; ++i) {
    threads.emplace_back([&] {
      const auto outcome = fx.client.apply(trade);
      // Counted, not asserted here. Catch2's assertion macros write
      // unsynchronised globals, so a REQUIRE on a worker thread is itself a
      // data race -- which under ThreadSanitizer drowns out whatever the code
      // under test might really be doing.
      if (!outcome) {
        failed.fetch_add(1);
      } else if (*outcome == ApplyOutcome::trade_applied) {
        applied.fetch_add(1);
      } else {
        ignored.fetch_add(1);
      }
    });
  }
  for (auto &t : threads) {
    t.join();
  }
  REQUIRE(failed.load() == 0);

  CHECK(applied.load() == 1);
  CHECK(ignored.load() == 7);
  const auto state = fx.client.snapshot();
  CHECK(state.executed_qty == 40);
  CHECK(state.applied_execution_count == 1);
  CHECK(state.received_trade_report_count == 8);
}

// ---------------------------------------------------------------------------
// M0.8 -- FH-R03: one ExecID, one report
// ---------------------------------------------------------------------------

TEST_CASE("the broker never issues two reports under one ExecID", "[model][broker][fh-r03]") {
  Paired fx;

  SECTION("the acknowledgement's ExecID cannot be spent again as a trade") {
    const auto before = fx.broker.snapshot();
    const auto collision = fx.broker.record_trade("ACK-001", 40, Price::from_scaled(1000));
    REQUIRE_FALSE(collision.has_value());
    CHECK(collision.error().kind == LedgerErrorKind::conflicting_execution);
    // The books did not move, and ACK-001 still means the acknowledgement.
    CHECK(fx.broker.snapshot() == before);
    const auto repeated = fx.broker.reissue("ACK-001");
    REQUIRE(repeated.has_value());
    CHECK(repeated->exec_type == ExecType::New);
    CHECK(*repeated == fx.acknowledgement);
  }

  SECTION("an execution's ExecID cannot be spent again either") {
    const auto trade = fx.fill();
    const auto before = fx.broker.snapshot();
    const auto collision = fx.broker.record_trade("TRADE-001", 10, Price::from_scaled(1000));
    REQUIRE_FALSE(collision.has_value());
    CHECK(collision.error().kind == LedgerErrorKind::conflicting_execution);
    CHECK(fx.broker.snapshot() == before);
    CHECK(*fx.broker.reissue("TRADE-001") == trade);
  }

  SECTION("a refused collision does not spoil the executions after it") {
    REQUIRE_FALSE(fx.broker.record_trade("ACK-001", 40, Price::from_scaled(1000)).has_value());
    const auto trade = fx.broker.record_trade("TRADE-001", 40, Price::from_scaled(1000));
    REQUIRE(trade.has_value());
    const auto state = fx.broker.snapshot();
    CHECK(state.executed_qty == 40);
    CHECK(state.applied_execution_count == 1);
    CHECK(state.unique_exec_ids == std::vector<std::string>{"TRADE-001"});
  }

  SECTION("every ExecID the broker hands out is distinct") {
    REQUIRE(fx.broker.record_trade("TRADE-001", 30, Price::from_scaled(1000)).has_value());
    REQUIRE(fx.broker.record_trade("TRADE-002", 30, Price::from_scaled(1000)).has_value());
    std::vector<std::string> issued{"ACK-001", "TRADE-001", "TRADE-002"};
    for (const auto &id : issued) {
      const auto report = fx.broker.reissue(id);
      REQUIRE(report.has_value());
      CHECK(report->exec_id == id);
    }
  }
}


// ---------------------------------------------------------------------------
// M0.8 -- FH-R01: a stale acknowledgement must not roll the client back
// ---------------------------------------------------------------------------

TEST_CASE("a repeated acknowledgement moves nothing at all", "[model][client][fh-r01]") {
  auto mode = GENERATE(ClientMode::Healthy, ClientMode::Buggy);
  CAPTURE(to_string(mode));
  Paired fx{mode};

  SECTION("before any execution") {
    const auto before = fx.client.snapshot();
    REQUIRE(fx.client.apply(fx.acknowledgement) == ApplyOutcome::duplicate_ignored);
    CHECK(fx.client.snapshot() == before);
  }

  SECTION("after an execution, which is where it used to be destructive") {
    REQUIRE(fx.client.apply(fx.fill()) == ApplyOutcome::trade_applied);
    const auto before = fx.client.snapshot();
    // The discriminating assertions: the acknowledgement carries OrdStatus
    // New and CumQty 0, so a ledger that applies it unconditionally reports a
    // partially filled order as newly accepted with nothing claimed against
    // it, while the broker still says PartiallyFilled and 40.
    REQUIRE(before.order_status == OrdStatus::PartiallyFilled);
    REQUIRE(before.last_reported_cum_qty == 40);
    REQUIRE(fx.acknowledgement.ord_status == OrdStatus::New);
    REQUIRE(fx.acknowledgement.cum_qty == 0);

    REQUIRE(fx.client.apply(fx.acknowledgement) == ApplyOutcome::duplicate_ignored);
    const auto after = fx.client.snapshot();
    CHECK(after.order_status == OrdStatus::PartiallyFilled);
    CHECK(after.last_reported_cum_qty == 40);
    CHECK(after.executed_qty == 40);
    CHECK(after.leaves_qty == 60);
    CHECK(after == before);
  }

  SECTION("as a session retransmission") {
    REQUIRE(fx.client.apply(fx.fill()) == ApplyOutcome::trade_applied);
    const auto before = fx.client.snapshot();
    auto replay = fx.acknowledgement;
    replay.poss_dup = true;
    REQUIRE(fx.client.apply(replay) == ApplyOutcome::duplicate_ignored);
    CHECK(fx.client.snapshot() == before);
  }

  SECTION("after a duplicate execution report") {
    const auto trade = fx.fill();
    REQUIRE(fx.client.apply(trade) == ApplyOutcome::trade_applied);
    (void)fx.client.apply(trade); // ignored by Healthy, applied again by Buggy
    const auto before = fx.client.snapshot();
    REQUIRE(fx.client.apply(fx.acknowledgement) == ApplyOutcome::duplicate_ignored);
    CHECK(fx.client.snapshot() == before);
  }

  SECTION("a dozen times over") {
    REQUIRE(fx.client.apply(fx.fill()) == ApplyOutcome::trade_applied);
    const auto before = fx.client.snapshot();
    for (int i = 0; i < 12; ++i) {
      CHECK(fx.client.apply(fx.acknowledgement) == ApplyOutcome::duplicate_ignored);
    }
    CHECK(fx.client.snapshot() == before);
  }
}

TEST_CASE("an acknowledgement that contradicts the one already seen is an error",
          "[model][client][fh-r01]") {
  Paired fx;
  REQUIRE(fx.client.apply(fx.fill()) == ApplyOutcome::trade_applied);
  const auto before = fx.client.snapshot();

  auto contradictory = fx.acknowledgement;
  contradictory.order_qty = 500; // same ExecID, different business content

  const auto outcome = fx.client.apply(contradictory);
  REQUIRE_FALSE(outcome.has_value());
  CHECK(outcome.error().kind == LedgerErrorKind::conflicting_execution);
  CHECK(fx.client.snapshot() == before);
}

// ---------------------------------------------------------------------------
// M0.8 -- FH-R02: a refused execution leaves no trace
// ---------------------------------------------------------------------------

TEST_CASE("a refused execution is not remembered as one that happened",
          "[model][client][fh-r02]") {
  Paired fx;
  REQUIRE(fx.client.apply(fx.fill()) == ApplyOutcome::trade_applied);
  const auto before = fx.client.snapshot();

  // Each of these is refused for a different reason, and each is offered
  // twice. The second offer is the discriminating one: a ledger that files
  // the report under "seen" before validating it reports the repeat as a
  // duplicate it has already dealt with, which is a quiet success.
  auto refused = GENERATE(
      synthetic_trade("TRADE-OVERFILL", 70, 110),   // over the ordered total
      synthetic_trade("TRADE-OVERFLOW", std::numeric_limits<Quantity>::max(), 40),
      synthetic_trade("TRADE-ZERO", 0, 40),         // not a positive quantity
      synthetic_trade("TRADE-NEGATIVE", -5, 35),
      synthetic_trade("TRADE-OVER-BY-ONE", 61, 101)); // one past what remains
  CAPTURE(refused.exec_id);

  const auto first = fx.client.apply(refused);
  REQUIRE_FALSE(first.has_value());
  const auto second = fx.client.apply(refused);
  REQUIRE_FALSE(second.has_value());
  CHECK(second.error().kind == first.error().kind);

  auto after = fx.client.snapshot();
  // Deliveries are counted; nothing about the position is.
  CHECK(after.received_trade_report_count == before.received_trade_report_count + 2);
  after.received_trade_report_count = before.received_trade_report_count;
  CHECK(after == before);
}

TEST_CASE("a trade with no LastQty is refused the same way twice", "[model][client][fh-r02]") {
  Paired fx;
  auto malformed = fx.fill();
  malformed.last_qty.reset();

  const auto first = fx.client.apply(malformed);
  const auto second = fx.client.apply(malformed);
  REQUIRE_FALSE(first.has_value());
  REQUIRE_FALSE(second.has_value());
  CHECK(first.error().kind == LedgerErrorKind::unsupported_report);
  CHECK(second.error().kind == LedgerErrorKind::unsupported_report);
  CHECK(fx.client.snapshot().applied_execution_count == 0);
  CHECK(fx.client.snapshot().executed_qty == 0);
}

TEST_CASE("a refusal does not block the executions that follow it", "[model][client][fh-r02]") {
  Paired fx;

  SECTION("a different execution still applies") {
    REQUIRE_FALSE(fx.client.apply(synthetic_trade("TRADE-OVERFILL", 200, 200)).has_value());
    REQUIRE(fx.client.apply(fx.fill()) == ApplyOutcome::trade_applied);
    CHECK(fx.client.snapshot().executed_qty == 40);
    CHECK(fx.client.snapshot().unique_exec_ids == std::vector<std::string>{"TRADE-001"});
  }

  SECTION("a correction under the same ExecID applies, and is not a conflict") {
    // The identity was never spent: `seen_` holds accepted reports only. A
    // counterparty that corrects itself under the same ExecID is making its
    // first acceptable statement about that execution. The alternative --
    // remembering refused identities -- would let one malformed message
    // permanently bar the correct execution behind it, which is a FAIL this
    // harness would have manufactured itself.
    REQUIRE_FALSE(fx.client.apply(synthetic_trade("TRADE-001", 200, 200)).has_value());
    const auto corrected = synthetic_trade("TRADE-001", 40, 40);
    REQUIRE(fx.client.apply(corrected) == ApplyOutcome::trade_applied);
    CHECK(fx.client.snapshot().executed_qty == 40);
    CHECK(fx.client.snapshot().applied_execution_count == 1);
    // And it is now the accepted content, so the original repeat is a duplicate.
    CHECK(fx.client.apply(corrected) == ApplyOutcome::duplicate_ignored);
  }

  SECTION("a conflict does not stop the report it conflicted with replaying") {
    const auto trade = fx.fill();
    REQUIRE(fx.client.apply(trade) == ApplyOutcome::trade_applied);
    auto conflicting = trade;
    conflicting.last_qty = 50;
    REQUIRE_FALSE(fx.client.apply(conflicting).has_value());

    auto replay = trade;
    replay.poss_dup = true;
    CHECK(fx.client.apply(replay) == ApplyOutcome::duplicate_ignored);
    CHECK(fx.client.snapshot().executed_qty == 40);
  }
}


// ---------------------------------------------------------------------------
// P1.1 -- FH-R04 revisited: a closing fill is Filled, and Filled is terminal
// (C26 revised). M0.8 refused these fills because OrdStatus had no Filled.
// ---------------------------------------------------------------------------

TEST_CASE("a fill that closes the order is Filled, not refused and not mislabelled",
          "[model][broker][fh-r04][p1.1]") {
  Paired fx;

  SECTION("less than remains is an ordinary partial fill") {
    const auto trade = fx.broker.record_trade("TRADE-001", 99, Price::from_scaled(1000));
    REQUIRE(trade.has_value());
    CHECK(trade->ord_status == OrdStatus::PartiallyFilled);
    CHECK(trade->cum_qty == 99);
    CHECK(trade->leaves_qty == 1);
    CHECK(trade->leaves_qty > 0); // which is what makes PartiallyFilled true
  }

  SECTION("exactly what remains fills the order") {
    // T1: was unsupported_fill in M0.8.
    const auto trade = fx.broker.record_trade("TRADE-001", 100, Price::from_scaled(1000));
    REQUIRE(trade.has_value());
    CHECK(trade->exec_type == ExecType::Trade);
    CHECK(trade->ord_status == OrdStatus::Filled);
    CHECK(trade->last_qty == 100);
    CHECK(trade->cum_qty == 100);
    CHECK(trade->leaves_qty == 0);
    const auto state = fx.broker.snapshot();
    CHECK(state.order_status == OrdStatus::Filled);
    CHECK(state.executed_qty == 100);
    CHECK(state.leaves_qty == 0);
    CHECK(state.applied_execution_count == 1);
  }

  SECTION("more than remains is still out of bounds") {
    const auto before = fx.broker.snapshot();
    const auto trade = fx.broker.record_trade("TRADE-001", 101, Price::from_scaled(1000));
    REQUIRE_FALSE(trade.has_value());
    CHECK(trade.error().kind == LedgerErrorKind::quantity_out_of_bounds);
    CHECK(fx.broker.snapshot() == before);
  }

  SECTION("the boundary moves with what is already executed") {
    // T2: the remaining 40 after 60 was unsupported_fill in M0.8.
    REQUIRE(fx.broker.record_trade("TRADE-001", 60, Price::from_scaled(1000)).has_value());
    CHECK(fx.broker.record_trade("TRADE-002", 41, Price::from_scaled(1000)).error().kind
          == LedgerErrorKind::quantity_out_of_bounds);
    const auto closing = fx.broker.record_trade("TRADE-003", 40, Price::from_scaled(1000));
    REQUIRE(closing.has_value());
    CHECK(closing->ord_status == OrdStatus::Filled);
    CHECK(closing->cum_qty == 100);
    CHECK(closing->leaves_qty == 0);

    // Filled is terminal: even one more unit is a new execution against a
    // closed order, which is a different thing from an over-fill.
    const auto before = fx.broker.snapshot();
    const auto after_close = fx.broker.record_trade("TRADE-004", 1, Price::from_scaled(1000));
    REQUIRE_FALSE(after_close.has_value());
    CHECK(after_close.error().kind == LedgerErrorKind::order_closed);
    CHECK(fx.broker.snapshot() == before);
  }

  SECTION("consecutive partial fills stay consistent, up to and including the last") {
    Quantity running = 0;
    for (const Quantity qty : {10, 20, 30, 25, 15}) {
      const auto trade = fx.broker.record_trade(
          std::format("TRADE-{}", qty), qty, Price::from_scaled(1000));
      REQUIRE(trade.has_value());
      running += qty;
      CHECK(trade->cum_qty == running);
      CHECK(trade->leaves_qty == 100 - running);
      CHECK(trade->ord_status
            == (running == 100 ? OrdStatus::Filled : OrdStatus::PartiallyFilled));
      const auto state = fx.broker.snapshot();
      CHECK(state.executed_qty == running);
      CHECK(state.leaves_qty == 100 - running);
      CHECK(state.executed_qty + state.leaves_qty == state.original_qty);
    }
    CHECK(fx.broker.snapshot().order_status == OrdStatus::Filled);
  }
}

TEST_CASE("the client applies a closing fill on the same terms", "[model][client][fh-r04][p1.1]") {
  // T3: was refused as unsupported_fill in M0.8.
  Paired fx;
  const auto closing = synthetic_trade("TRADE-CLOSE", 100, 100);
  REQUIRE(fx.client.apply(closing) == ApplyOutcome::trade_applied);

  const auto after = fx.client.snapshot();
  CHECK(after.order_status == OrdStatus::Filled);
  CHECK(after.executed_qty == 100);
  CHECK(after.leaves_qty == 0);
  CHECK(after.applied_execution_count == 1);
  CHECK(after.last_reported_cum_qty == 100);
  CHECK(after.unique_exec_ids == std::vector<std::string>{"TRADE-CLOSE"});
}

TEST_CASE("an acknowledgement that arrives late does not un-fill the order",
          "[model][client][fh-r01]") {
  // Found by the property tests, not by hand: the repeated-acknowledgement
  // fix covered reports the ledger had already accepted, and this one has
  // never been seen before. It is new as an identity and stale as a
  // description -- OrdStatus New, CumQty 0, about an order that has since
  // been partially filled.
  ClientLedger client;
  client.record_sent_order(fixture_order());

  BrokerLedger broker;
  const auto ack = broker.accept(fixture_order());
  REQUIRE(ack.has_value());
  const auto trade = broker.record_trade("TRADE-001", 40, Price::from_scaled(1000));
  REQUIRE(trade.has_value());

  REQUIRE(client.apply(*trade) == ApplyOutcome::trade_applied);
  REQUIRE(client.snapshot().order_status == OrdStatus::PartiallyFilled);

  // Accepted -- the identity is new and the broker's order id is worth
  // learning -- but the position it describes is out of date.
  REQUIRE(client.apply(*ack) == ApplyOutcome::order_acknowledged);
  const auto state = client.snapshot();
  CHECK(state.order_status == OrdStatus::PartiallyFilled);
  CHECK(state.last_reported_cum_qty == 40);
  CHECK(state.executed_qty == 40);
  CHECK(state.leaves_qty == 60);
  CHECK(state.order_id == "BROKER-001");

  // And it is a duplicate from here on, as any accepted report is.
  CHECK(client.apply(*ack) == ApplyOutcome::duplicate_ignored);
  CHECK(client.snapshot() == state);
}
