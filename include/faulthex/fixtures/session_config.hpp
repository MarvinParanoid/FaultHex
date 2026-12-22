#pragma once

// QuickFIX session settings for the two M0 engines.
//
// Every flag here is chosen for a reason the experiment depends on, and the
// reasons are recorded next to them: a silently flipped reset flag would turn
// a genuine recovery into a fresh session that never needed to recover.

#include <cstdint>
#include <filesystem>
#include <string>

namespace faulthex::fixtures {

/// The CompIDs of the single M0 session, from the client's point of view.
inline constexpr const char *kClientCompId = "CLIENT";
inline constexpr const char *kBrokerCompId = "BROKER";
inline constexpr const char *kBeginString = "FIX.4.4";

/// Every M0 endpoint is local: the broker listens here and the client
/// connects here.
inline constexpr const char *kLoopbackAddress = "127.0.0.1";

struct SessionTuning {
  int heartbeat_seconds = 5;
  int reconnect_interval_seconds = 1;
};

/// Builds the acceptor's settings. `accept_port` of 0 asks the OS for a port;
/// the bound value is then read back from the acceptor rather than assumed.
[[nodiscard]] std::string broker_settings(
    const std::filesystem::path &store,
    const std::filesystem::path &log,
    const std::filesystem::path &dictionary,
    std::uint16_t accept_port,
    SessionTuning tuning = {});

/// Builds the initiator's settings, pointed at the proxy rather than at the
/// broker: in M0 no application message ever reaches the broker except through
/// the relay.
[[nodiscard]] std::string client_settings(
    const std::filesystem::path &store,
    const std::filesystem::path &log,
    const std::filesystem::path &dictionary,
    std::uint16_t connect_port,
    SessionTuning tuning = {});

} // namespace faulthex::fixtures
