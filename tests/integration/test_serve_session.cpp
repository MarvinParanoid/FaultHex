// P1.1-B -- what the pinned QuickFIX actually does with an external
// initiator's orders under the serve acceptor's settings.
//
// These are not a description of what QuickFIX is supposed to do; they pin
// what this build does: which variants of a NewOrderSingle reach the broker
// application, which ones the session layer refuses before it, and what the
// broker records about each. Real loopback sockets, the stock FIX 4.4
// dictionary with validation on, and an initiator that shares no mapping code
// with the broker.

#include "synthetic_initiator.hpp"

#include "faulthex/fixtures/engine.hpp"
#include "faulthex/fixtures/run_directory.hpp"
#include "faulthex/fixtures/session_config.hpp"
#include "faulthex/serve/profile.hpp"
#include "faulthex/serve/runner.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>

using namespace std::chrono_literals;
using namespace faulthex;
using faulthex::test::SyntheticInitiator;

namespace {

constexpr auto kTimeout = 20s;

/// Waits until `pred` -- which may call any of the broker's locking
/// accessors -- holds. It reads the generation first and then waits for it
/// to move, so an event between the check and the wait is not lost.
template <typename Pred>
bool eventually(const fixtures::BrokerEngine &broker, Pred pred, std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  for (;;) {
    const auto seen = broker.generation();
    if (pred()) {
      return true;
    }
    const auto left =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    if (left <= 0ms || !broker.wait_change(seen, left)) {
      return pred();
    }
  }
}

serve::Profile profile() {
  return serve::Profile{
      .name = std::string{serve::kNewThenFill},
      .accept = serve::AcceptRules{.sides = {model::Side::Buy},
                                   .ord_types = {model::OrdType::Market, model::OrdType::Limit},
                                   .max_qty = 1000},
      .fill_price = model::Price::from_scaled(10'000),
  };
}

/// A serve broker and a synthetic initiator, logged on to each other.
struct Session {
  explicit Session(bool allow_user_defined_fields = true, bool reset_on_logon = false)
      : dir(std::filesystem::temp_directory_path(), "faulthex-serve-session",
            fixtures::RunDirectory::OnDestroy::remove) {
    std::string last_error;
    for (int attempt = 0; attempt < 8 && !broker; ++attempt) {
      const auto probed = fixtures::reserve_ephemeral_port();
      REQUIRE(probed.has_value());
      auto engine = std::make_unique<fixtures::BrokerEngine>(
          fixtures::serve_acceptor_settings(
              dir.broker_store(), dir.broker_log(), FAULTHEX_FIX44_DICTIONARY,
              fixtures::AcceptorSession{.sender_comp_id = test::kSimBroker,
                                        .target_comp_id = test::kSimInitiator,
                                        .listen_port = *probed,
                                        .allow_user_defined_fields = allow_user_defined_fields,
                                        .check_latency = true}),
          model::OrderIdentity{.order_id = "SIM-ORD-1", .ack_exec_id = "SIM-EXEC-1"},
          serve::admission(profile()));
      try {
        if (engine->start() == *probed) {
          broker = std::move(engine);
          port = *probed;
        }
      } catch (const std::exception &e) {
        last_error = e.what(); // the probed port was taken; try another
      }
    }
    INFO(last_error);
    REQUIRE(broker);

    initiator = std::make_unique<SyntheticInitiator>(test::InitiatorOptions{
        .store = dir.client_store(),
        .log = dir.client_log(),
        .dictionary = FAULTHEX_FIX44_DICTIONARY,
        .port = port,
        .reset_on_logon = reset_on_logon});
    initiator->start();
    REQUIRE(initiator->wait_logon(kTimeout));
    REQUIRE(broker->wait_logon(kTimeout));
  }

  ~Session() {
    initiator->stop();
    broker->stop();
  }

  /// Sends one message and waits until the broker either received an order
  /// or the session layer refused something -- whichever the message causes.
  void deliver(const FIX::Message &message) {
    const auto before = broker->counters();
    const auto orders = broker->inbound_orders().size();
    REQUIRE(initiator->send(message));
    REQUIRE(eventually(
        *broker,
        [&] {
          const auto now = broker->counters();
          return broker->inbound_orders().size() > orders
              || now.session_rejects_sent > before.session_rejects_sent
              || now.business_rejects_sent > before.business_rejects_sent;
        },
        kTimeout));
  }

  fixtures::RunDirectory dir;
  std::unique_ptr<fixtures::BrokerEngine> broker;
  std::uint16_t port{};
  std::unique_ptr<SyntheticInitiator> initiator;
};

} // namespace

TEST_CASE("serve: a standard synthetic order reaches the broker intact",
          "[serve][session][p1.1]") {
  Session s;
  s.deliver(test::synthetic_order());

  const auto inbound = s.broker->inbound_orders();
  REQUIRE(inbound.size() == 1);
  REQUIRE(inbound[0].order.has_value());
  const auto &order = *inbound[0].order;
  CHECK(order.cl_ord_id == "SYN-ORD-0001");
  CHECK(order.symbol == "SYNX");
  CHECK(order.side == model::Side::Buy);
  CHECK(order.order_qty == 100);
  CHECK(order.ord_type == model::OrdType::Market);
  CHECK_FALSE(order.price.has_value()); // a market order carries none
  CHECK(order.time_in_force == "4");
  CHECK(order.exec_inst == "G");
  CHECK_FALSE(inbound[0].poss_dup);
  CHECK_FALSE(inbound[0].poss_resend);
  CHECK_FALSE(serve::check(profile(), order).has_value());
  CHECK(s.broker->counters().session_rejects_sent == 0);

  // The heartbeat interval in force is the initiator's, from its Logon.
  const auto logon = s.broker->logon_details();
  REQUIRE(logon.has_value());
  CHECK(logon->heartbeat_seconds == 7);
}

TEST_CASE("serve: an order with a standard Parties group is accepted", "[serve][session][p1.1]") {
  Session s;
  auto order = test::synthetic_order();
  test::add_parties(order);
  s.deliver(order);
  const auto inbound = s.broker->inbound_orders();
  REQUIRE(inbound.size() == 1);
  CHECK(inbound[0].order.has_value());
  CHECK(s.broker->counters().session_rejects_sent == 0);
}

TEST_CASE("serve: a user-defined field is accepted only when the configuration allows it",
          "[serve][session][p1.1]") {
  const bool allowed = GENERATE(true, false);
  CAPTURE(allowed);
  Session s{allowed};
  auto order = test::synthetic_order();
  order.setField(test::kSyntheticUserTag, "SYN-VALUE");
  s.deliver(order);

  if (allowed) {
    REQUIRE(s.broker->inbound_orders().size() == 1);
    CHECK(s.broker->inbound_orders()[0].order.has_value());
    CHECK(s.broker->counters().session_rejects_sent == 0);
  } else {
    // Refused by the session layer before the application sees it: the
    // dictionary does not define the tag, and user-defined fields are
    // validated.
    CHECK(s.broker->inbound_orders().empty());
    CHECK(s.broker->counters().session_rejects_sent == 1);
    CHECK(s.initiator->wait_rejects(1, kTimeout));
    CHECK(s.initiator->rejects_received() == 1);
  }
}

TEST_CASE("serve: an order missing a required standard field never reaches the broker",
          "[serve][session][p1.1]") {
  const int missing = GENERATE(FIX::FIELD::TransactTime, FIX::FIELD::OrdType, FIX::FIELD::Side);
  CAPTURE(missing);
  Session s;
  auto order = test::synthetic_order();
  order.removeField(missing);
  s.deliver(order);
  CHECK(s.broker->inbound_orders().empty());
  CHECK(s.broker->counters().session_rejects_sent == 1);
}

TEST_CASE("serve: Price is optional on the wire and its absence is kept",
          "[serve][session][p1.1]") {
  SECTION("a market order without Price") {
    Session s;
    s.deliver(test::synthetic_order());
    const auto order = s.broker->inbound_orders().at(0).order;
    REQUIRE(order.has_value());
    CHECK_FALSE(order->price.has_value());
  }

  SECTION("a limit order without Price reaches the broker, and the profile refuses it") {
    Session s;
    auto limit = test::synthetic_order();
    limit.setField(FIX::FIELD::OrdType, "2");
    limit.removeField(FIX::FIELD::TimeInForce);
    s.deliver(limit);
    const auto order = s.broker->inbound_orders().at(0).order;
    REQUIRE(order.has_value());
    CHECK(order->ord_type == model::OrdType::Limit);
    CHECK_FALSE(order->price.has_value());
    const auto violation = serve::check(profile(), *order);
    REQUIRE(violation.has_value());
    CHECK(violation->code == "missing_limit_price");
  }

  SECTION("a limit order with a Price keeps it exactly") {
    Session s;
    auto limit = test::synthetic_order();
    limit.setField(FIX::FIELD::OrdType, "2");
    limit.setField(FIX::FIELD::Price, "100.25");
    s.deliver(limit);
    const auto order = s.broker->inbound_orders().at(0).order;
    REQUIRE(order.has_value());
    REQUIRE(order->price.has_value());
    CHECK(order->price->to_string() == "100.25");
    CHECK_FALSE(serve::check(profile(), *order).has_value());
  }
}

TEST_CASE("serve: an order outside the model is classified at the mapping boundary",
          "[serve][session][p1.1]") {
  // Revised in P1.1-C (review): these used to be one undifferentiated
  // "unreadable". A correct FIX value the model does not represent is the
  // profile not covering it, and is reported under the profile's own code.
  struct Variant {
    int tag;
    const char *value;
    const char *code;
  };
  // M1.1: Side=2 Sell is read (the legacy profile refuses it in its own
  // check); Side=5 Sell short is still outside the model.
  const auto v = GENERATE(Variant{FIX::FIELD::Side, "5", "unsupported_side"},        // Sell short
                          Variant{FIX::FIELD::OrdType, "3", "unsupported_ord_type"}, // Stop
                          Variant{FIX::FIELD::OrderQty, "100.5", "unsupported_quantity"});
  CAPTURE(v.tag, v.value);
  Session s;
  auto order = test::synthetic_order();
  order.setField(v.tag, v.value);
  if (v.tag == FIX::FIELD::OrdType && std::string{v.value} == "3") {
    order.setField(FIX::FIELD::StopPx, "100.00"); // so the message itself is well formed
  }
  s.deliver(order);
  const auto inbound = s.broker->inbound_orders();
  REQUIRE(inbound.size() == 1);
  REQUIRE_FALSE(inbound[0].order.has_value());
  const auto &error = inbound[0].order.error();
  CHECK(error.kind == fixtures::OrderReadError::Kind::unsupported_value);
  CHECK(error.tag == v.tag);
  CHECK(error.value == v.value);
  const auto violation = serve::check_unreadable(error);
  REQUIRE(violation.has_value());
  CHECK(violation->code == v.code);
  CHECK_FALSE(s.broker->snapshot().order_accepted);
}

TEST_CASE("serve: a negative quantity is read and refused by the profile, not unreadable",
          "[serve][session][p1.1]") {
  // Revised in P1.1-C: "-5" is a correct FIX quantity the profile refuses.
  Session s;
  auto order = test::synthetic_order();
  order.setField(FIX::FIELD::OrderQty, "-5");
  s.deliver(order);
  const auto inbound = s.broker->inbound_orders();
  REQUIRE(inbound.size() == 1);
  REQUIRE(inbound[0].order.has_value());
  CHECK(inbound[0].order->order_qty == -5);
  const auto violation = serve::check(profile(), *inbound[0].order);
  REQUIRE(violation.has_value());
  CHECK(violation->code == "quantity_not_positive");
  CHECK_FALSE(s.broker->snapshot().order_accepted);
}

TEST_CASE("serve: a message type the broker does not handle gets a BusinessMessageReject",
          "[serve][session][p1.1]") {
  Session s;
  FIX::Message cancel;
  cancel.getHeader().setField(FIX::FIELD::MsgType, FIX::MsgType_OrderCancelRequest);
  cancel.setField(FIX::FIELD::OrigClOrdID, "SYN-ORD-0001");
  cancel.setField(FIX::FIELD::ClOrdID, "SYN-CXL-0001");
  cancel.setField(FIX::FIELD::Symbol, "SYNX");
  cancel.setField(FIX::FIELD::Side, "1");
  cancel.setField(FIX::FIELD::TransactTime,
                  FIX::UtcTimeStampConvertor::convert(FIX::UtcTimeStamp::now(), 3));
  cancel.setField(FIX::FIELD::OrderQty, "100");
  s.deliver(cancel);
  const auto counters = s.broker->counters();
  CHECK(counters.unsupported_messages_in == 1);
  CHECK(counters.business_rejects_sent == 1);
  CHECK(s.broker->inbound_orders().empty());
  REQUIRE(s.initiator->wait_app(1, kTimeout));
  CHECK(test::tag_text(s.initiator->received().at(0), FIX::FIELD::MsgType) == "j");
  CHECK(test::tag_text(s.initiator->received().at(0), FIX::FIELD::BusinessRejectReason) == "3");
  // M1.1 (B02): BusinessRejectRefID (379) names the refused message's ClOrdID.
  CHECK(test::tag_text(s.initiator->received().at(0), FIX::FIELD::BusinessRejectRefID) == "SYN-CXL-0001");
}

TEST_CASE("serve: Logon with and without ResetSeqNumFlag", "[serve][session][p1.1]") {
  const bool reset = GENERATE(false, true);
  CAPTURE(reset);
  Session s{true, reset};
  const auto logon = s.broker->logon_details();
  REQUIRE(logon.has_value());
  CHECK(logon->reset_seq_num == reset);
  CHECK(logon->seq_num == 1);
  CHECK(s.broker->logged_on());
}

TEST_CASE("serve: the initiator's Logout is recorded as the initiator's", "[serve][session][p1.1]") {
  Session s;
  REQUIRE(s.initiator->logout(kTimeout));
  REQUIRE(eventually(*s.broker, [&] { return !s.broker->logged_on(); }, kTimeout));
  const auto counters = s.broker->counters();
  CHECK(counters.logouts_received == 1);
  CHECK(counters.logouts_sent == 1); // the acceptor's answering Logout
}

TEST_CASE("serve: a Logout the broker starts is recorded as the broker's", "[serve][session][p1.1]") {
  Session s;
  REQUIRE(s.broker->logout("synthetic run complete").has_value());
  REQUIRE(eventually(*s.broker, [&] { return !s.broker->logged_on(); }, kTimeout));
  const auto counters = s.broker->counters();
  CHECK(counters.logouts_sent == 1);
  CHECK(counters.logouts_received == 1); // the initiator's answer
}

TEST_CASE("serve: QuickFIX accepts a report while logged off and only stores it",
          "[serve][session][p1.1]") {
  // Why the runner does not take a successful send call as evidence: with
  // the session logged off, the call still succeeds -- the report is stored
  // for a resend and nothing is transmitted.
  Session s;
  s.deliver(test::synthetic_order());
  REQUIRE(s.initiator->logout(kTimeout));
  REQUIRE(eventually(*s.broker, [&] { return !s.broker->logged_on(); }, kTimeout));

  const auto sent = s.broker->acknowledge();
  REQUIRE(sent.has_value()); // the API reports success ...
  CHECK(serve::classify_hand_off(sent.has_value(), false, s.broker->logged_on())
        == serve::HandOff::submission_unconfirmed);
  // ... toApp saw the report (M1.3-B.1), with the session logged off: that it
  // reached toApp is not taken as handed over, even beside a "logged on
  // before" that no longer holds ...
  CHECK(sent->observed);
  CHECK_FALSE(sent->logged_on);
  CHECK_FALSE(fixtures::logged_on_at_hand_off(sent));
  CHECK(serve::classify_hand_off(sent.has_value(), true, fixtures::logged_on_at_hand_off(sent))
        == serve::HandOff::submission_unconfirmed);

  // ... the report is in the session store, for a resend ...
  const auto slurp = [](const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  const auto session_file = [&](const std::filesystem::path &dir, std::string_view suffix) {
    return dir / std::format("FIX.4.4-{}-{}{}", test::kSimBroker, test::kSimInitiator, suffix);
  };
  const auto stored = slurp(session_file(s.dir.broker_store(), ".body"));
  CHECK(stored.find("\x01" "35=8\x01") != std::string::npos);
  // ... and it was never written to the wire: QuickFIX logs each outgoing
  // message as it transmits it, and there is no ExecutionReport among them.
  const auto transmitted = slurp(session_file(s.dir.broker_log(), ".messages.current.log"));
  CHECK_FALSE(transmitted.empty());
  CHECK(transmitted.find("\x01" "35=8\x01") == std::string::npos);
  CHECK(s.initiator->received().empty());
}

// M1.3-B.1 (M13B-WIN-01): the order of events that turned a report already
// written into submission_unconfirmed, without a hook or a delay. The report
// is handed over while logged on, the initiator has it, and only then does
// the initiator log out, as SQ-08's does on its last report. A logon state
// read now says "logged off"; the receipt says what the session was while
// QuickFIX held its lock for this report.
TEST_CASE("serve: a Logout after a report was handed over does not unconfirm it",
          "[serve][session][handoff][m1.3-b1]") {
  Session s;
  s.deliver(test::synthetic_order());

  const bool before = s.broker->logged_on();
  REQUIRE(before);
  const auto acked = s.broker->acknowledge();
  REQUIRE(acked.has_value());
  // It was transmitted: the initiator has it, under the number toApp saw.
  REQUIRE(s.initiator->wait_app(1, kTimeout));
  const auto first = s.initiator->received().front();
  CHECK(test::tag_text(first, FIX::FIELD::MsgType) == "8");
  CHECK(test::tag_text(first, FIX::FIELD::ExecID) == "SIM-EXEC-1");
  CHECK(test::tag_text(first, FIX::FIELD::MsgSeqNum) == std::to_string(acked->msg_seq_num));

  REQUIRE(s.initiator->logout(kTimeout));
  REQUIRE(eventually(*s.broker, [&] { return !s.broker->logged_on(); }, kTimeout));

  CHECK(acked->observed);
  CHECK(acked->logged_on);
  CHECK(serve::classify_hand_off(acked.has_value(), before, fixtures::logged_on_at_hand_off(acked))
        == serve::HandOff::handed_to_session);
  // What the runner concluded when its read of the logon state came after
  // the Logout: the false ERROR of SQ-08.
  CHECK(serve::classify_hand_off(acked.has_value(), before, s.broker->logged_on())
        == serve::HandOff::submission_unconfirmed);

  // The next send, logged off: QuickFIX calls toApp and only stores it. Its
  // own receipt says so; nothing of the send before carries over.
  const auto filled = s.broker->fill("SIM-EXEC-2", 40, model::Price::from_scaled(10'000));
  REQUIRE(filled.has_value());
  CHECK(filled->observed);
  CHECK_FALSE(filled->logged_on);
  CHECK(filled->msg_seq_num > acked->msg_seq_num);
  CHECK(serve::classify_hand_off(filled.has_value(), true, fixtures::logged_on_at_hand_off(filled))
        == serve::HandOff::submission_unconfirmed);
  CHECK(s.initiator->received().size() == 1);
}

TEST_CASE("logged_on_at_hand_off: only a send toApp saw while logged on", "[serve][handoff][m1.3-b1]") {
  using Sent = std::expected<fixtures::SendReceipt, std::string>;
  const auto receipt = [](bool observed, bool logged_on) {
    fixtures::SendReceipt r;
    r.observed = observed;
    r.logged_on = logged_on;
    return Sent{r};
  };
  CHECK(fixtures::logged_on_at_hand_off(receipt(true, true)));
  CHECK_FALSE(fixtures::logged_on_at_hand_off(receipt(true, false)));
  // Logged on, but not seen for this send: nothing ties the state to it.
  CHECK_FALSE(fixtures::logged_on_at_hand_off(receipt(false, true)));
  CHECK_FALSE(fixtures::logged_on_at_hand_off(Sent{std::unexpect, "sendToTarget refused ExecID X"}));
}

// P1.1.1 F-18: the engine's side of the refusal_send_failed path. An answer
// the engine cannot hand to a session is reported as an error, before anything
// is counted as requested or reaches the wire; serve's runner turns that error
// into HandOff::refused and internal_error. That last step is covered by a
// negative control only (no hook is added to force it in a whole run).
TEST_CASE("serve: a refusal the engine cannot hand over is an error, and nothing is sent",
          "[serve][session][p1.1.1][g5]") {
  fixtures::OrderRefusal answer{.form = fixtures::OrderRefusal::Form::execution_report,
                                .exec_id = "SIM-EXEC-R",
                                .cl_ord_id = "SYN-1",
                                .symbol = "SYNX",
                                .side = "1",
                                .ord_rej_reason = 3,
                                .ref_seq_num = 2,
                                .business_reject_reason = 0,
                                .text = "quantity_above_max"};

  SECTION("no session exists yet") {
    const fixtures::RunDirectory dir(std::filesystem::temp_directory_path(), "faulthex-serve-refuse",
                                     fixtures::RunDirectory::OnDestroy::remove);
    fixtures::BrokerEngine idle(fixtures::serve_acceptor_settings(
        dir.broker_store(), dir.broker_log(), FAULTHEX_FIX44_DICTIONARY,
        fixtures::AcceptorSession{.sender_comp_id = test::kSimBroker,
                                  .target_comp_id = test::kSimInitiator,
                                  .listen_port = 1,
                                  .allow_user_defined_fields = true,
                                  .check_latency = true}));
    const auto sent = idle.refuse(answer);
    REQUIRE_FALSE(sent.has_value());
    CHECK(sent.error() == "no session has been created");
    CHECK(idle.counters().app_messages_requested == 0);
    CHECK(serve::classify_hand_off(sent.has_value(), false, false) == serve::HandOff::refused);
  }

  SECTION("an ExecutionReport without what it needs is not formed") {
    Session s;
    answer.cl_ord_id.clear();
    const auto before = s.broker->counters();
    const auto sent = s.broker->refuse(answer);
    REQUIRE_FALSE(sent.has_value());
    CHECK(sent.error() == "an ExecutionReport Rejected needs ClOrdID, Symbol and a Side");
    CHECK(s.broker->counters().app_messages_requested == before.app_messages_requested);
    CHECK(serve::classify_hand_off(sent.has_value(), true, true) == serve::HandOff::refused);
    // Nothing reached the initiator: a heartbeat exchange is the only traffic.
    CHECK(s.initiator->received().empty());
  }
}
