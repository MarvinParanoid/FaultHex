#pragma once

// What an experiment is, and what it is allowed to conclude.
//
// The classification here is the project's central contract, so it is stated
// once, in types, rather than re-derived at each call site:
//
//   pass   every check held, and the evidence for them was written
//   fail   a business invariant was violated, with the evidence to show it
//   error  the run could not produce an answer worth trusting
//
// "Could not produce an answer" covers a timeout, a broken transport, a
// harness mistake and a journal that failed to record. None of those is a
// pass, and none of them is a proven violation either -- a negative control
// that failed because something timed out proves nothing about the invariant
// it claims to test.

#include "faulthex/model/ledger.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace faulthex::experiment {

enum class Scenario : std::uint8_t {
  /// A healthy order, acknowledged and filled once. Nothing is injected.
  baseline,
  /// The fill is suppressed on the wire and recovered by native FIX resend.
  recovery,
  /// The same execution is reported twice as two application messages.
  duplicate,
};

[[nodiscard]] std::string_view to_string(Scenario scenario) noexcept;
[[nodiscard]] std::optional<Scenario> parse_scenario(std::string_view name) noexcept;

enum class Status : std::uint8_t { pass, fail, error };
[[nodiscard]] std::string_view to_string(Status status) noexcept;

/// What a check is for, which is what decides how its failure is classified.
enum class CheckKind : std::uint8_t {
  /// Something the experiment must have observed for its verdict to mean
  /// anything. A failed evidence check is an ERROR: the run did not happen
  /// as described, so neither pass nor fail can be claimed.
  evidence,
  /// A business invariant. A failed invariant check is a FAIL: the run did
  /// happen as described, and the system under test got the answer wrong.
  invariant,
  /// An expectation the user declared about the client (M1.2, `expect` in a
  /// scenario). A failed one is a FAIL, like an invariant; an ERROR still
  /// outranks it. Only the scenario profile produces this kind.
  expectation,
};

[[nodiscard]] std::string_view to_string(CheckKind kind) noexcept;

/// One claim, with what was actually observed and where to read it.
struct Check {
  std::string id;        ///< stable, so a diff between runs is meaningful
  CheckKind kind{CheckKind::evidence};
  std::string statement; ///< what was claimed, in words
  bool satisfied{};
  std::string observed;  ///< the numbers behind the verdict, pass or fail
  /// Journal event ids backing this check. A claim with no citation is a
  /// claim nobody can check.
  std::vector<std::uint64_t> evidence;
};

struct Options {
  Scenario scenario{Scenario::baseline};
  model::ClientMode client_mode{model::ClientMode::Healthy};
  /// Where the artifacts go. Required: an experiment that writes nowhere
  /// leaves nothing to audit.
  std::filesystem::path out;
  /// Upper bound on the whole run. Every wait inside is bounded by it, so a
  /// scenario that cannot complete ends in an ERROR rather than a hang.
  std::chrono::milliseconds timeout{std::chrono::seconds{60}};
};

struct Outcome {
  Status status{Status::error};
  /// One line a human can act on. Matches the status; never softens it.
  std::string summary;
  std::vector<Check> checks;
  std::filesystem::path artifacts;
};

/// Runs one experiment to completion and writes its artifacts.
///
/// Never throws: a failure to run is an Outcome with Status::error, because
/// the caller has to report something and an exception escaping into main
/// would report nothing.
[[nodiscard]] Outcome run(const Options &options) noexcept;

} // namespace faulthex::experiment
