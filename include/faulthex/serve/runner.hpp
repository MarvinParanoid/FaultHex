#pragma once

// `faulthex serve`: a broker-only FIX 4.4 acceptor for one external initiator.
//
// The run listens on 127.0.0.1, waits for the configured initiator to log on,
// takes the first order the profile accepts, answers it with an
// ExecutionReport New and an ExecutionReport Filled, and then waits for the
// initiator to log out. What it can say at the end is about itself -- the
// simulator -- and nothing more: there is no client ledger here and no relay,
// so whether the external application applied those reports correctly is not
// observed. The summary says so explicitly (external_business: not_evaluated).
//
// Lifecycle, each step with its own evidence event:
//
//   initializing -> listening -> waiting_logon -> waiting_order
//     -> order_accepted -> acknowledged -> filled -> waiting_logout -> done
//
// and `aborted` from any of them, with a termination reason.

#include "faulthex/experiment/scenario.hpp"
#include "faulthex/serve/config.hpp"
#include "faulthex/serve/scenario.hpp"
#include "faulthex/trace/journal.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace faulthex::serve {

/// Why the run ended. Stable names: they are written to summary.json.
enum class Termination : std::uint8_t {
  initiator_logout,           ///< the initiator sent Logout after the reports
  broker_initiated_logout,    ///< the broker ended the session itself
  observation_window_elapsed, ///< logout timeout after Filled; broker logged out
  logon_timeout,              ///< nobody logged on in time
  order_timeout,              ///< logged on, no order in time
  connection_lost,            ///< the session ended without a Logout
  profile_violation,          ///< the initiator sent something the profile refuses
  internal_error,             ///< the simulator itself could not continue
  interrupted,                ///< stopped by a signal before the run completed
  /// session-only: the planned hold completed and the initiator answered the
  /// broker's Logout. A technical failure after the hold is reported as
  /// itself (connection_lost, broker_initiated_logout); that the hold
  /// completed then stays in the evidence (D-5).
  hold_completed,
  /// The run's first Logon did not agree with the broker's session state:
  /// the sequence policy, or the FIX engine before it, refused it with a
  /// Logout. Nothing of the session was accepted.
  logon_rejected,
  /// The run's first order carried PossDupFlag or PossResend: a possible
  /// duplicate of an order this run never saw. It was not executed, not
  /// refused, and the broker ended the session.
  unconfirmed_order_origin,
  /// scenario: timeouts_seconds.scenario elapsed, counted from the confirmed
  /// Logon, before every script had completed.
  scenario_timeout,
  /// scenario: unmatched_orders or on_unexpected is end_run, and an order or
  /// message the scenario does not expect arrived.
  ended_by_policy,
};
[[nodiscard]] std::string_view to_string(Termination termination) noexcept;

/// The verdict about the external application's business handling. In P1.1
/// it is never observed, so it is always not_evaluated; it is a separate
/// value rather than a fourth experiment::Status so that it cannot be
/// mistaken for -- or folded into -- the simulator's own verdict.
enum class ExternalBusiness : std::uint8_t { not_evaluated };
[[nodiscard]] std::string_view to_string(ExternalBusiness verdict) noexcept;

/// What can be said about one mandatory ExecutionReport handed to the FIX
/// engine -- about the hand-off only. None of these values means that the
/// counterparty received, accepted or applied the report.
///
/// QuickFIX's send() also succeeds while the session is not logged on: it
/// then stores the message for a later resend and transmits nothing. The run
/// sees the session's state only through callbacks, before and after the
/// call, so when it was not logged on throughout, neither "sent" nor "not
/// sent" can be proved, and the hand-off is unconfirmed.
enum class HandOff : std::uint8_t {
  not_attempted,          ///< the run never got as far as this report
  handed_to_session,      ///< the engine accepted it; logged on before it and while toApp saw it
  submission_unconfirmed, ///< the engine accepted it; the session was not logged on throughout
  refused,                ///< the engine refused it
};
[[nodiscard]] std::string_view to_string(HandOff hand_off) noexcept;

/// The classification above, from what the run can observe around one send.
/// "After" is the session's state when toApp saw that very message
/// (fixtures::logged_on_at_hand_off), not a read taken once the send call has
/// returned: by then a Logout sent in answer to the message can already have
/// been processed (M1.3-B.1). Only handed_to_session counts as evidence that the report was submitted
/// for transmission; even that is not evidence the initiator received or
/// processed it.
[[nodiscard]] HandOff classify_hand_off(bool engine_accepted, bool logged_on_before,
                                        bool logged_on_after) noexcept;

/// summary.json -> evidence.completeness, from how the journal finished:
/// "complete" when it finished cleanly; "unknown" when its writer had to be
/// abandoned, so what reached the files cannot be established; "incomplete"
/// for any failure the writer itself reported.
[[nodiscard]] std::string_view evidence_completeness(bool journal_finished,
                                                     bool writer_abandoned) noexcept;

struct ServeOptions {
  ServeConfig config;
  /// The configuration file as named on the command line. Only its file name
  /// is recorded in the manifest; where it lives is not provenance.
  std::filesystem::path config_file;
  /// The run's own directory. Created; refused if it exists and is not empty.
  std::filesystem::path out;
  /// Set from outside (a signal handler) to end the run early. The run then
  /// ends as `interrupted`, with its artifacts written.
  const std::atomic<bool> *stop_requested{nullptr};
  /// Bounds of the run's journal (events.jsonl). The defaults are the
  /// product's, and the command line never changes them. A library caller
  /// may tighten them: a journal that runs out of room fails, and a run
  /// whose journal failed never reports PASS or FAIL (journal.complete).
  trace::JournalLimits journal_limits{};
  /// The scenario profile only: the validated scenario, and its file as
  /// named on the command line (only the file name is recorded).
  std::optional<Scenario> scenario{};
  std::filesystem::path scenario_file{};
};

struct ServeOutcome {
  experiment::Status simulator{experiment::Status::error};
  /// The run's verdict, which decides the exit code. The simulator's, except
  /// that a failed client expectation (M1.2, scenario `expect`) makes it FAIL
  /// when the simulator itself has no ERROR. Without expectations it is the
  /// simulator's.
  experiment::Status status{experiment::Status::error};
  /// Why the run did not pass, in a few lines for the terminal and
  /// summary.json: a failed client expectation (M1.2), an order that matched
  /// no script, a Logon that never became a session. Empty for PASS, and
  /// when the summary already says all there is. Never raw FIX: values go
  /// through the evidence allow-list.
  std::vector<std::string> diagnosis;
  ExternalBusiness external_business{ExternalBusiness::not_evaluated};
  Termination termination{Termination::internal_error};
  /// One line, matching summary.json.
  std::string summary;
  std::vector<experiment::Check> checks;
  /// Things the user must know that do not change the verdict: above all,
  /// a session that did not end with a Logout. Also in summary.json.
  std::vector<std::string> warnings;
  std::filesystem::path artifacts;
  /// True when the run never started because the output directory could
  /// not be taken: the caller reports that as a usage error, not a run.
  bool refused_output{};
  /// M1.3: messages the broker's engine kept a copy of for repeat_report --
  /// one per step a repeat names, none in a scenario without repeats. In
  /// memory only; never written.
  std::size_t retained_messages{};
};

/// Human-readable progress, one line per call, for the terminal. Called on
/// the caller's thread, in order.
using ProgressSink = std::function<void(std::string_view line)>;

/// Runs one serve session to completion and writes its artifacts. Never
/// throws: a failure is an outcome with Status::error.
[[nodiscard]] ServeOutcome serve(const ServeOptions &options, const ProgressSink &progress) noexcept;

/// The scenario profile's run (scenario_run.cpp). serve() calls it for that
/// profile; the output directory is already claimed.
[[nodiscard]] ServeOutcome run_scenario(const ServeOptions &options, const ProgressSink &progress);

} // namespace faulthex::serve
