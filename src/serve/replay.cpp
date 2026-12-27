#include "faulthex/serve/replay.hpp"

#include <format>

namespace faulthex::serve {

std::string_view to_string(RepeatState state) noexcept {
  switch (state) {
  case RepeatState::not_reached: return "not_reached";
  case RepeatState::not_sent:    return "not_sent";
  case RepeatState::unconfirmed: return "unconfirmed";
  case RepeatState::sent:        return "sent";
  }
  return "unknown";
}

RepeatOutcome repeat_outcome(const RepeatObservation &seen) {
  const auto hand_off = classify_hand_off(seen.engine_accepted, seen.logged_on_before, seen.logged_on_after);
  const auto unconfirmed = [&](std::string detail) {
    return RepeatOutcome{.state = RepeatState::unconfirmed, .hand_off = hand_off, .detail = std::move(detail)};
  };
  if (!seen.engine_accepted) {
    return RepeatOutcome{.state = RepeatState::not_sent, .hand_off = hand_off, .detail = "the FIX engine refused it"};
  }
  if (hand_off != HandOff::handed_to_session) {
    return unconfirmed("the session was not logged on throughout the hand-off");
  }
  if (!seen.observed || seen.msg_seq_num == 0) {
    return unconfirmed("the MsgSeqNum it went out under was not observed");
  }
  if (seen.session_ordinal != seen.source_session_ordinal) {
    return unconfirmed(std::format("it went out in session {}, the source in session {}", seen.session_ordinal,
                                   seen.source_session_ordinal));
  }
  if (seen.msg_seq_num <= seen.source_msg_seq_num) {
    return unconfirmed(std::format("MsgSeqNum {} is not after the source's {}", seen.msg_seq_num,
                                   seen.source_msg_seq_num));
  }
  if (seen.msg_type != seen.source_msg_type) {
    return unconfirmed(std::format("MsgType {} is not the source's {}", seen.msg_type, seen.source_msg_type));
  }
  if (seen.msg_seq_num_taken) {
    return unconfirmed(std::format("MsgSeqNum {} already stands for another transmission", seen.msg_seq_num));
  }
  return RepeatOutcome{.state = RepeatState::sent, .hand_off = hand_off, .detail = {}};
}

} // namespace faulthex::serve
