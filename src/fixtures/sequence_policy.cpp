#include "faulthex/fixtures/sequence_policy.hpp"

#include <format>
#include <utility>

namespace faulthex::fixtures {

std::string_view to_string(LogonReason reason) noexcept {
  switch (reason) {
  case LogonReason::matches_expected:          return "matches_expected";
  case LogonReason::reset_with_seq_num_1:      return "reset_with_seq_num_1";
  case LogonReason::msg_seq_num_mismatch:      return "msg_seq_num_mismatch";
  case LogonReason::reset_requires_seq_num_1:  return "reset_requires_seq_num_1";
  case LogonReason::next_expected_mismatch:    return "next_expected_mismatch";
  case LogonReason::msg_seq_num_unreadable:    return "msg_seq_num_unreadable";
  case LogonReason::session_state_unavailable: return "session_state_unavailable";
  case LogonReason::run_already_refused:       return "run_already_refused";
  }
  return "unknown";
}

LogonPolicyDecision decide_logon(const LogonFacts &facts) {
  const auto refuse = [](LogonReason reason, std::string text) {
    return LogonPolicyDecision{.accepted = false, .reason = reason, .text = std::move(text)};
  };
  if (facts.run_already_refused) {
    return refuse(LogonReason::run_already_refused,
                  "this run already refused a Logon; start a new run");
  }
  if (!facts.msg_seq_num) {
    return refuse(LogonReason::msg_seq_num_unreadable, "the Logon's MsgSeqNum could not be read");
  }
  if (!facts.expected_incoming || !facts.next_outgoing) {
    return refuse(LogonReason::session_state_unavailable,
                  "the broker could not read its own session sequence numbers");
  }
  const auto seq = *facts.msg_seq_num;
  LogonReason accepted_by = LogonReason::matches_expected;
  if (facts.reset_seq_num_flag) {
    if (seq != 1) {
      return refuse(LogonReason::reset_requires_seq_num_1,
                    std::format("ResetSeqNumFlag=Y requires MsgSeqNum 1, received {}", seq));
    }
    accepted_by = LogonReason::reset_with_seq_num_1;
  } else if (seq != *facts.expected_incoming) {
    return refuse(LogonReason::msg_seq_num_mismatch,
                  std::format("MsgSeqNum {} does not match the expected {}: each run starts a new "
                              "FIX session state; log on with MsgSeqNum {} or with "
                              "ResetSeqNumFlag=Y and MsgSeqNum 1",
                              seq, *facts.expected_incoming, *facts.expected_incoming));
  }
  if (facts.next_expected_msg_seq_num && *facts.next_expected_msg_seq_num != *facts.next_outgoing) {
    return refuse(LogonReason::next_expected_mismatch,
                  std::format("NextExpectedMsgSeqNum {} does not match the broker's next MsgSeqNum {}",
                              *facts.next_expected_msg_seq_num, *facts.next_outgoing));
  }
  return LogonPolicyDecision{
      .accepted = true,
      .reason = accepted_by,
      .text = accepted_by == LogonReason::reset_with_seq_num_1
                  ? std::string{"ResetSeqNumFlag=Y with MsgSeqNum 1: both sides start at 1"}
                  : std::format("MsgSeqNum {} is the expected number", seq)};
}

std::string_view to_string(OrderOrigin origin) noexcept {
  switch (origin) {
  case OrderOrigin::confirmed:           return "confirmed";
  case OrderOrigin::outside_run_session: return "outside_run_session";
  case OrderOrigin::poss_dup:            return "poss_dup";
  case OrderOrigin::poss_resend:         return "poss_resend";
  }
  return "unknown";
}

OrderOrigin order_origin(bool poss_dup, bool poss_resend, std::size_t session_ordinal) noexcept {
  if (session_ordinal != 1) {
    return OrderOrigin::outside_run_session;
  }
  if (poss_dup) {
    return OrderOrigin::poss_dup;
  }
  if (poss_resend) {
    return OrderOrigin::poss_resend;
  }
  return OrderOrigin::confirmed;
}

} // namespace faulthex::fixtures
