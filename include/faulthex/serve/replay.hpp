#pragma once

// M1.3 Application Replay: what became of one repeat_report step, decided
// from what the run observed around its send and nothing else. Kept apart
// from the runner so that every branch can be reached by a unit test (the
// unconfirmed ones cannot be provoked on demand in a live session).

#include "faulthex/serve/runner.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace faulthex::serve {

/// The state of one repeat_report step. Stable names: they are written to
/// summary.json and broker_state.json.
enum class RepeatState : std::uint8_t {
  not_reached, ///< the script never got to the step
  not_sent,    ///< reached, and nothing was handed to the session
  unconfirmed, ///< something was handed over, but not provably this repeat
  sent,        ///< handed to a logged-on session as a new message: report_repeated
};
[[nodiscard]] std::string_view to_string(RepeatState state) noexcept;

/// What the run saw around one replay: the engine's answer, the session's
/// state before and after, and the number toApp saw the message go out
/// under, beside the source's own first transmission.
struct RepeatObservation {
  bool engine_accepted{};     ///< sendToTarget returned true
  bool logged_on_before{};
  bool logged_on_after{};     ///< while toApp saw this repeat (fixtures::logged_on_at_hand_off)
  bool observed{};            ///< toApp saw it on the sending thread
  std::size_t session_ordinal{};
  std::uint64_t msg_seq_num{};
  std::string msg_type;
  std::size_t source_session_ordinal{};
  std::uint64_t source_msg_seq_num{};
  std::string source_msg_type;
  /// That number already stands for another transmission of this run.
  bool msg_seq_num_taken{};
};

struct RepeatOutcome {
  RepeatState state{RepeatState::not_sent};
  HandOff hand_off{HandOff::not_attempted};
  std::string detail; ///< empty when sent
};

/// sent only when the engine took the message for a session that was logged
/// on throughout, toApp saw it go out under a number of its own in the
/// source's session, after the source, with the source's MsgType. Anything
/// less is unconfirmed (or not_sent, when the engine refused it).
[[nodiscard]] RepeatOutcome repeat_outcome(const RepeatObservation &seen);

} // namespace faulthex::serve
