#include "faulthex/fixtures/session_config.hpp"

#include <format>

namespace faulthex::fixtures {
namespace {

/// Settings shared by both engines, with the reasoning kept attached.
///
/// PersistMessages=Y is load-bearing. Without it QuickFIX answers a
/// ResendRequest with a SequenceReset-GapFill instead of replaying the stored
/// application message, and the recovery experiment would "pass" without ever
/// recovering anything.
///
/// The three Reset* flags are all N on purpose. Any of them set would start a
/// fresh sequence on reconnect, which is precisely the behaviour the lost
/// message must not be hidden by.
///
/// UseDataDictionary=Y keeps stock FIX 4.4 validation on. Turning it off to
/// make a test pass would mean the messages under test were never checked.
///
/// SendNextExpectedMsgSeqNum=N is stated rather than left to the default
/// (deviation C6). With it set, QuickFIX negotiates the gap through Logon tag
/// 789 and never emits a ResendRequest, so the recovery scenario would
/// complete green without the mechanism it exists to demonstrate ever
/// running. One flag, and the experiment proves nothing.
std::string common(
    const std::filesystem::path &store,
    const std::filesystem::path &log,
    const std::filesystem::path &dictionary,
    SessionTuning tuning) {
  return std::format(
      "StartTime=00:00:00\n"
      "EndTime=00:00:00\n" // equal times mean a 24-hour session
      "UseLocalTime=N\n"
      "HeartBtInt={}\n"
      "ReconnectInterval={}\n"
      "UseDataDictionary=Y\n"
      "DataDictionary={}\n"
      "PersistMessages=Y\n"
      "SendNextExpectedMsgSeqNum=N\n"
      "ResetOnLogon=N\n"
      "ResetOnLogout=N\n"
      "ResetOnDisconnect=N\n"
      "CheckLatency=Y\n"
      "FileStorePath={}\n"
      "FileLogPath={}\n",
      tuning.heartbeat_seconds,
      tuning.reconnect_interval_seconds,
      dictionary.string(),
      store.string(),
      log.string());
}

/// SocketAcceptAddress comes from QuickFIX patch 0002: without it the
/// acceptor listens on every interface. On Windows SocketReuseAddress=N makes
/// patch 0003 take the port with SO_EXCLUSIVEADDRUSE, so no other socket can
/// bind it while the broker listens. Linux keeps QuickFIX's default: there
/// SO_REUSEADDR does not let a second socket take a listening port.
#ifdef _WIN32
constexpr const char *kAcceptorReuse = "SocketReuseAddress=N\n";
#else
constexpr const char *kAcceptorReuse = "";
#endif

} // namespace

std::string broker_settings(
    const std::filesystem::path &store,
    const std::filesystem::path &log,
    const std::filesystem::path &dictionary,
    std::uint16_t accept_port,
    SessionTuning tuning) {
  return std::format(
      "[DEFAULT]\n"
      "ConnectionType=acceptor\n"
      "SocketAcceptAddress={}\n"
      "SocketAcceptPort={}\n"
      "{}"
      "{}"
      "\n[SESSION]\n"
      "BeginString={}\n"
      "SenderCompID={}\n"
      "TargetCompID={}\n",
      kLoopbackAddress,
      accept_port,
      kAcceptorReuse,
      common(store, log, dictionary, tuning),
      kBeginString,
      kBrokerCompId,
      kClientCompId);
}

std::string serve_acceptor_settings(
    const std::filesystem::path &store,
    const std::filesystem::path &log,
    const std::filesystem::path &dictionary,
    const AcceptorSession &session) {
  // The common block is the demo's, on purpose: PersistMessages=Y so a
  // ResendRequest from the initiator is answered from the store, all Reset*
  // flags N so nothing resets behind the initiator's back. An initiator that
  // sends ResetSeqNumFlag on Logon gets QuickFIX's standard handling of it;
  // the acceptor never asks for one. The heartbeat interval in effect is the
  // one the initiator's Logon proposes, as QuickFIX does for any acceptor;
  // HeartBtInt here is only the value QuickFIX requires to be present.
  //
  // SocketNodelay: Reduce latency between consecutive execution reports.
  return std::format(
      "[DEFAULT]\n"
      "ConnectionType=acceptor\n"
      "SocketAcceptAddress={}\n"
      "SocketAcceptPort={}\n"
      "SocketNodelay=Y\n"
      "{}"
      "{}"
      "ValidateUserDefinedFields={}\n"
      "\n[SESSION]\n"
      "BeginString={}\n"
      "SenderCompID={}\n"
      "TargetCompID={}\n"
      "CheckLatency={}\n",
      kLoopbackAddress,
      session.listen_port,
      kAcceptorReuse,
      common(store, log, dictionary, SessionTuning{}),
      session.allow_user_defined_fields ? "N" : "Y",
      kBeginString,
      session.sender_comp_id,
      session.target_comp_id,
      session.check_latency ? "Y" : "N");
}

std::string client_settings(
    const std::filesystem::path &store,
    const std::filesystem::path &log,
    const std::filesystem::path &dictionary,
    std::uint16_t connect_port,
    SessionTuning tuning) {
  return std::format(
      "[DEFAULT]\n"
      "ConnectionType=initiator\n"
      "{}"
      "\n[SESSION]\n"
      "BeginString={}\n"
      "SenderCompID={}\n"
      "TargetCompID={}\n"
      "SocketConnectHost={}\n"
      "SocketConnectPort={}\n",
      common(store, log, dictionary, tuning),
      kBeginString,
      kClientCompId,
      kBrokerCompId,
      kLoopbackAddress,
      connect_port);
}

} // namespace faulthex::fixtures
