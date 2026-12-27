#pragma once

// Internal to the serve module: how a run gets its port and says that it is
// ready (docs/serve.md, "Readiness"), and what a run without a session can
// tell about why. Shared by both runs.

#include "run_support.hpp"

#include "faulthex/fixtures/engine.hpp"
#include "faulthex/serve/config.hpp"
#include "faulthex/serve/runner.hpp"
#include "faulthex/trace/journal.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace faulthex::serve::detail {

/// The port the configuration asked for and the one the run got.
struct Endpoint {
  std::uint16_t requested{}; ///< 0: any free port
  std::uint16_t effective{}; ///< 0: the run never listened
  int attempts{};

  /// The port for a reader who does not care which: the bound one, or, if
  /// none was, what was asked for.
  [[nodiscard]] std::uint16_t port() const { return effective != 0 ? effective : requested; }
  [[nodiscard]] json effective_json() const { return effective != 0 ? json(effective) : json(nullptr); }
  /// manifest.json -> listen
  [[nodiscard]] json manifest() const;
  /// For the serve.listening check.
  [[nodiscard]] std::string statement() const;
};

struct Opened {
  std::unique_ptr<fixtures::BrokerEngine> engine; ///< never null
  Endpoint endpoint;
  bool ready{};                 ///< listening, and ready.json is in place
  bool stopped{};               ///< asked to stop before it was ready
  std::uint64_t listening_id{}; ///< the `listening` event
  std::string error;            ///< why it is not ready
};

/// Makes the run's broker, binds its port and publishes ready.json, in that
/// order. The caller announces "Listening" only if `ready`.
[[nodiscard]] Opened open_endpoint(
    const SessionConfig &session, const std::filesystem::path &out, trace::Journal &journal,
    const std::atomic<bool> *stop, const SessionEvidence::Note &note,
    const std::function<std::unique_ptr<fixtures::BrokerEngine>(std::string settings)> &make);

/// "OrderQty (38)" for a tag serve models, "tag 9999" for any other.
[[nodiscard]] std::string field_name(int tag);

/// summary.json -> session.arrivals, and the logon_timeout event.
[[nodiscard]] json arrivals_json(const fixtures::ArrivalObservation &arrivals);

/// What is known when the run ended without a session: what the broker
/// expected, and what it saw. A guess is worded as something to check.
/// Empty if a Logon was not what the run was waiting for when it ended.
[[nodiscard]] std::vector<std::string> explain_no_session(Termination termination, const SessionConfig &session,
                                                          const Endpoint &endpoint,
                                                          const fixtures::ArrivalObservation &arrivals,
                                                          const std::optional<fixtures::LogonDecision> &decision,
                                                          TextNotes &text);

} // namespace faulthex::serve::detail
