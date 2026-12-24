// P1.1.1 Stage I -- the serve broker's strict Logon sequence policy and the
// origin of an order within a run, as pure functions.

#include "faulthex/fixtures/sequence_policy.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>

using namespace faulthex::fixtures;

namespace {

/// A fresh run's first Logon: the broker expects 1 and sends 1.
LogonFacts fresh(std::uint64_t seq, bool reset = false) {
  return LogonFacts{.msg_seq_num = seq,
                    .reset_seq_num_flag = reset,
                    .next_expected_msg_seq_num = std::nullopt,
                    .expected_incoming = 1,
                    .next_outgoing = 1,
                    .run_already_refused = false};
}

bool mentions(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

} // namespace

TEST_CASE("sequence policy: the expected MsgSeqNum is accepted", "[sequence][policy][p1.1.1]") {
  const auto d = decide_logon(fresh(1));
  CHECK(d.accepted);
  CHECK(d.reason == LogonReason::matches_expected);
}

TEST_CASE("sequence policy: any other MsgSeqNum without a reset is refused, higher or lower",
          "[sequence][policy][p1.1.1]") {
  for (const std::uint64_t seq : {0U, 2U, 5U, 1000U}) {
    CAPTURE(seq);
    const auto d = decide_logon(fresh(seq));
    CHECK_FALSE(d.accepted);
    CHECK(d.reason == LogonReason::msg_seq_num_mismatch);
    CHECK(mentions(d.text, std::format("MsgSeqNum {} does not match the expected 1", seq)));
  }
}

TEST_CASE("sequence policy: the comparison is with the session's current expectation",
          "[sequence][policy][p1.1.1]") {
  // A later Logon in the same run meets a session that has moved on.
  auto facts = fresh(3);
  facts.expected_incoming = 3;
  facts.next_outgoing = 4;
  CHECK(decide_logon(facts).accepted);
  facts.msg_seq_num = 1;
  const auto d = decide_logon(facts);
  CHECK_FALSE(d.accepted);
  CHECK(d.reason == LogonReason::msg_seq_num_mismatch);
}

TEST_CASE("sequence policy: ResetSeqNumFlag=Y is accepted only with MsgSeqNum 1", "[sequence][policy][p1.1.1]") {
  const auto ok = decide_logon(fresh(1, true));
  CHECK(ok.accepted);
  CHECK(ok.reason == LogonReason::reset_with_seq_num_1);
  for (const std::uint64_t seq : {0U, 2U, 5U}) {
    CAPTURE(seq);
    const auto d = decide_logon(fresh(seq, true));
    CHECK_FALSE(d.accepted);
    CHECK(d.reason == LogonReason::reset_requires_seq_num_1);
    CHECK(mentions(d.text, std::format("received {}", seq)));
  }
}

TEST_CASE("sequence policy: NextExpectedMsgSeqNum must be the broker's next number", "[sequence][policy][p1.1.1]") {
  auto facts = fresh(1);
  facts.next_expected_msg_seq_num = 1;
  CHECK(decide_logon(facts).accepted);
  for (const std::uint64_t next : {0U, 2U, 5U}) {
    CAPTURE(next);
    facts.next_expected_msg_seq_num = next;
    const auto d = decide_logon(facts);
    CHECK_FALSE(d.accepted);
    CHECK(d.reason == LogonReason::next_expected_mismatch);
  }
  // A reset does not excuse it either.
  auto reset = fresh(1, true);
  reset.next_expected_msg_seq_num = 7;
  CHECK(decide_logon(reset).reason == LogonReason::next_expected_mismatch);
}

TEST_CASE("sequence policy: what cannot be read is refused, never assumed", "[sequence][policy][p1.1.1]") {
  auto no_seq = fresh(1);
  no_seq.msg_seq_num = std::nullopt;
  CHECK(decide_logon(no_seq).reason == LogonReason::msg_seq_num_unreadable);
  CHECK_FALSE(decide_logon(no_seq).accepted);

  auto no_state = fresh(1);
  no_state.expected_incoming = std::nullopt;
  CHECK(decide_logon(no_state).reason == LogonReason::session_state_unavailable);
  auto no_out = fresh(1);
  no_out.next_outgoing = std::nullopt;
  CHECK(decide_logon(no_out).reason == LogonReason::session_state_unavailable);
}

TEST_CASE("sequence policy: after a refusal the run refuses every Logon, even a good one",
          "[sequence][policy][p1.1.1]") {
  auto facts = fresh(1);
  facts.run_already_refused = true;
  const auto d = decide_logon(facts);
  CHECK_FALSE(d.accepted);
  CHECK(d.reason == LogonReason::run_already_refused);
  facts.reset_seq_num_flag = true;
  CHECK(decide_logon(facts).reason == LogonReason::run_already_refused);
}

TEST_CASE("sequence policy: reason names are stable", "[sequence][policy][p1.1.1]") {
  CHECK(to_string(LogonReason::matches_expected) == "matches_expected");
  CHECK(to_string(LogonReason::reset_with_seq_num_1) == "reset_with_seq_num_1");
  CHECK(to_string(LogonReason::msg_seq_num_mismatch) == "msg_seq_num_mismatch");
  CHECK(to_string(LogonReason::reset_requires_seq_num_1) == "reset_requires_seq_num_1");
  CHECK(to_string(LogonReason::next_expected_mismatch) == "next_expected_mismatch");
  CHECK(to_string(LogonReason::msg_seq_num_unreadable) == "msg_seq_num_unreadable");
  CHECK(to_string(LogonReason::session_state_unavailable) == "session_state_unavailable");
  CHECK(to_string(LogonReason::run_already_refused) == "run_already_refused");
  CHECK(kSequencePolicyName == "strict");
}

TEST_CASE("order origin: only the run's first session without resend flags is confirmed",
          "[sequence][origin][p1.1.1]") {
  CHECK(order_origin(false, false, 1) == OrderOrigin::confirmed);
  CHECK(order_origin(true, false, 1) == OrderOrigin::poss_dup);
  CHECK(order_origin(false, true, 1) == OrderOrigin::poss_resend);
  CHECK(order_origin(true, true, 1) == OrderOrigin::poss_dup);
  for (const std::size_t session : {0U, 2U, 3U}) {
    CAPTURE(session);
    CHECK(order_origin(false, false, session) == OrderOrigin::outside_run_session);
    CHECK(order_origin(true, false, session) == OrderOrigin::outside_run_session);
    CHECK(order_origin(false, true, session) == OrderOrigin::outside_run_session);
  }
  CHECK(to_string(OrderOrigin::confirmed) == "confirmed");
  CHECK(to_string(OrderOrigin::outside_run_session) == "outside_run_session");
  CHECK(to_string(OrderOrigin::poss_dup) == "poss_dup");
  CHECK(to_string(OrderOrigin::poss_resend) == "poss_resend");
}
