#pragma once

// The serve broker's FIX session sequence policy, and the origin of an order
// within a run.
//
// Every serve run starts with a new message store, so the broker's side of
// the session is known: it expects incoming MsgSeqNum 1 and will send 1. An
// initiator may keep its own store between runs and arrive with other
// numbers. The policy decides, before QuickFIX answers the Logon, whether the
// two sides agree. There is one policy and no mode: a Logon that does not
// agree is refused, with a Logout that says why, and nothing of the session
// is accepted -- no Logon answer, no ResendRequest.
//
// Pure functions: the broker engine applies them in its callbacks, and the
// tests pin them on their own.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace faulthex::fixtures {

/// The policy's name, as the artifacts report it.
inline constexpr std::string_view kSequencePolicyName = "strict";

/// What is known when a Logon reaches the application: the Logon's fields and
/// the session's state at that moment. QuickFIX has by then applied a
/// ResetSeqNumFlag=Y (both numbers back to 1), and nothing else.
struct LogonFacts {
  std::optional<std::uint64_t> msg_seq_num;               ///< 34, if readable
  bool reset_seq_num_flag{};                              ///< 141=Y
  std::optional<std::uint64_t> next_expected_msg_seq_num; ///< 789, if the Logon carried it
  /// The session's state; absent if it could not be read.
  std::optional<std::uint64_t> expected_incoming;
  std::optional<std::uint64_t> next_outgoing;
  /// An earlier Logon of the same run was refused: the run is over.
  bool run_already_refused{};
};

enum class LogonReason : std::uint8_t {
  matches_expected,         ///< accepted: 34 is the number the session expects
  reset_with_seq_num_1,     ///< accepted: an agreed reset, 141=Y and 34=1
  msg_seq_num_mismatch,     ///< no reset, and 34 is not the expected number
  reset_requires_seq_num_1, ///< 141=Y with a 34 other than 1
  next_expected_mismatch,   ///< 789 is not the number the broker will send next
  msg_seq_num_unreadable,   ///< the Logon's 34 could not be read
  session_state_unavailable, ///< the session's own numbers could not be read
  run_already_refused,      ///< the run refused an earlier Logon
};
[[nodiscard]] std::string_view to_string(LogonReason reason) noexcept;

struct LogonPolicyDecision {
  bool accepted{};
  LogonReason reason{};
  /// Why, in words, with the numbers involved. On a refusal it is the
  /// Logout's Text.
  std::string text;
};

/// The strict policy. Accepts a Logon only if
///  - with no ResetSeqNumFlag, its MsgSeqNum is the one the session expects;
///    with ResetSeqNumFlag=Y, its MsgSeqNum is 1;
///  - a NextExpectedMsgSeqNum, if present, is the broker's next outgoing number;
///  - the run has not refused an earlier Logon.
[[nodiscard]] LogonPolicyDecision decide_logon(const LogonFacts &facts);

/// Where an order stands with respect to the run.
enum class OrderOrigin : std::uint8_t {
  confirmed,           ///< the run's first session, no resend flag: the run's own
  outside_run_session, ///< arrived in a later session than the run's first
  poss_dup,            ///< PossDupFlag=Y: a possible duplicate of an order this run never saw
  poss_resend,         ///< PossResend=Y: the same, by the application's own flag
};
[[nodiscard]] std::string_view to_string(OrderOrigin origin) noexcept;

/// The origin of an order as it arrived. `session_ordinal` is the number of
/// the accepted session it arrived in, 1 for the run's first; 0 means no
/// accepted session, which is never confirmed.
[[nodiscard]] OrderOrigin order_origin(bool poss_dup, bool poss_resend, std::size_t session_ordinal) noexcept;

} // namespace faulthex::fixtures
