// M0.4 -- the two independent ledgers.
//
// These are pure-domain tests: no sockets, no QuickFIX, no proxy. What they
// establish is that broker truth and client truth are derived separately and
// can be made to disagree, which is the only reason the experiment's oracle
// means anything.

#include "faulthex/model/ledger.hpp"

#include <catch2/catch_test_macros.hpp>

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

