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

#include <atomic>
#include <filesystem>
#include <functional>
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
};
[[nodiscard]] std::string_view to_string(Termination termination) noexcept;

/// The verdict about the external application's business handling. In P1.1
/// it is never observed, so it is always not_evaluated; it is a separate
/// value rather than a fourth experiment::Status so that it cannot be
/// mistaken for -- or folded into -- the simulator's own verdict.
enum class ExternalBusiness : std::uint8_t { not_evaluated };
[[nodiscard]] std::string_view to_string(ExternalBusiness verdict) noexcept;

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
};

struct ServeOutcome {
  experiment::Status simulator{experiment::Status::error};
  ExternalBusiness external_business{ExternalBusiness::not_evaluated};
  Termination termination{Termination::internal_error};
  /// One line, matching summary.json.
  std::string summary;
  std::vector<experiment::Check> checks;
  std::filesystem::path artifacts;
  /// True when the run never started because the output directory could
  /// not be taken: the caller reports that as a usage error, not a run.
  bool refused_output{};
};

/// Human-readable progress, one line per call, for the terminal. Called on
/// the caller's thread, in order.
using ProgressSink = std::function<void(std::string_view line)>;

/// Runs one serve session to completion and writes its artifacts. Never
/// throws: a failure is an outcome with Status::error.
[[nodiscard]] ServeOutcome serve(const ServeOptions &options, const ProgressSink &progress) noexcept;

} // namespace faulthex::serve
