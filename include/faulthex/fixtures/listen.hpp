#pragma once

// Starting a broker on the port a run asked for.
//
// A fixed port is tried once and never replaced. Port 0 asks for any free
// port. QuickFIX cannot be given 0 itself: it would listen, but it finds a
// connection's session by the configured port and would refuse every Logon
// (docs/M0-deviations.md C1). So the operating system names a free port and
// QuickFIX binds it. The name is only a suggestion: another process can take
// the port in between, and then the next one is tried. What makes the port
// this run's own is QuickFIX's successful bind and nothing before it.

#include "faulthex/fixtures/engine.hpp"

#include <atomic>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace faulthex::fixtures {

/// Enough for an accident to repeat itself several times in a row; a machine
/// on which eight suggested ports are all taken has another problem, and the
/// run says so instead of trying for ever. Each attempt takes milliseconds.
inline constexpr int kPortAttempts = 8;

/// Whether `what`, thrown by BrokerEngine::start(), says that binding `port`
/// failed because the port is taken. Read from the error code QuickFIX puts
/// into its own listener message; anything else is not a conflict.
[[nodiscard]] bool port_was_taken(std::string_view what, std::uint16_t port);

struct Listening {
  /// The broker of the last attempt, never null. It listens if `port` is set.
  std::unique_ptr<BrokerEngine> engine;
  std::uint16_t port{};  ///< the port it bound; 0 if it does not listen
  int attempts{};
  bool port_in_use{};    ///< the last attempt failed because its port was taken
  bool stopped{};        ///< `stop` was set before a port was bound
  std::string error;     ///< why it does not listen
};

struct ListenRequest {
  std::uint16_t port{}; ///< 0: any free one
  /// Makes a broker configured for the given port. A failed attempt's broker
  /// is destroyed, with its session, before the next one is made.
  std::function<std::unique_ptr<BrokerEngine>(std::uint16_t)> make;
  const std::atomic<bool> *stop{nullptr};
  /// Told of each automatic port that turned out to be taken.
  std::function<void(std::uint16_t port, int attempt, std::string_view detail)> on_taken{};
  std::function<std::expected<std::uint16_t, std::string>()> suggest{reserve_ephemeral_port};
};

[[nodiscard]] Listening listen(const ListenRequest &request);

} // namespace faulthex::fixtures
