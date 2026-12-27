#pragma once

// The configuration file of `faulthex serve`.
//
// Small and strict on purpose. Every key is known, every value has exactly
// one type, decimals are strings so they convert exactly, and the whole file
// is checked before anything listens. A mistake is reported with the name of
// the parameter it is in, and the run does not start (exit 64).
//
// The output directory is not here: it is a property of one run and comes
// from the command line. The session store and logs live inside it.

#include "faulthex/serve/profile.hpp"

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

namespace faulthex::serve {

struct SessionConfig {
  std::string begin_string;    ///< "FIX.4.4", and nothing else
  std::string sender_comp_id;  ///< the simulated broker
  std::string target_comp_id;  ///< the external initiator
  /// On 127.0.0.1 only. 0: the run takes a free port itself and says which.
  std::uint16_t listen_port{};
  bool allow_user_defined_fields{};
  bool check_latency{};
};

struct Timeouts {
  std::chrono::seconds logon{};  ///< from listening to Logon
  /// new-then-fill: from Logon to the first order. Zero for session-only,
  /// which takes no order and has no such timeout in its configuration.
  std::chrono::seconds order{};
  /// new-then-fill: from Filled to the initiator's Logout.
  /// session-only: from the broker's Logout to the initiator's answer.
  /// scenario: from the broker's Logout to the answer, or, with
  /// end.logout = await_initiator, how long the broker waits for the
  /// initiator's own Logout.
  std::chrono::seconds logout{};
  /// scenario only: from the confirmed Logon to the end of the last script
  /// (F-M11). Zero for the other profiles.
  std::chrono::seconds scenario{};
};

struct ServeConfig {
  SessionConfig session;
  Profile profile;
  Timeouts timeouts;
};

/// What is wrong, and where: `parameter` is the dotted path of the offending
/// key ("session.listen_port"), or empty for the document as a whole.
struct ConfigError {
  std::string parameter;
  std::string message;
};

/// Inclusive bounds, stated once so the documentation and the checks agree.
inline constexpr std::int64_t kMaxTimeoutSeconds = 86'400;
inline constexpr std::int64_t kMaxOrderQty = 1'000'000'000'000LL;
inline constexpr std::size_t kMaxCompIdLength = 32;

[[nodiscard]] std::expected<ServeConfig, ConfigError> parse_config(std::string_view text);
[[nodiscard]] std::expected<ServeConfig, ConfigError> load_config(const std::filesystem::path &path);

/// The configuration as it was understood, in the same shape as the file,
/// with every decimal in its canonical form. This is what a run records.
[[nodiscard]] std::string normalized_json(const ServeConfig &config);

} // namespace faulthex::serve
