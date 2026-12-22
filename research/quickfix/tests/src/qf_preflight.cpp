#include "qf_common.h"

#include <quickfix/fix44/Logon.h>

#include <map>
#include <memory>
#include <vector>

#include "hooks.h"
#include "platform.h"

namespace fs = std::filesystem;
using namespace std::chrono_literals;

#ifndef QFP_VARIANT
#define QFP_VARIANT "unknown"
#endif

namespace {

enum class Kind { kSocket, kThreaded };

struct Env {
  fs::path dictionary;
  fs::path root;
  Kind kind = Kind::kSocket;
};

const char* KindName(Kind kind) { return kind == Kind::kSocket ? "socket" : "threaded"; }

void Info(std::string_view name, const std::string& detail) {
  std::println("INFO {} : {}", name, detail);
  std::fflush(stdout);
}

void NotApplicable(std::string_view name, const std::string& reason) {
  std::println("N/A {} : {}", name, reason);
  std::fflush(stdout);
}

struct AcceptorConfig {
  std::vector<uint16_t> ports;
  std::string accept_address = "127.0.0.1";
  bool write_accept_address = true;
  std::optional<bool> reuse = false;
  bool reset_on_logon = true;
  size_t target_offset = 0;
  std::map<size_t, std::string> extra_per_session;
};

std::string InitiatorCompId(size_t index) {
  return index == 0 ? std::string(kInitiatorCompId) : std::format("{}{}", kInitiatorCompId, index + 1);
}

std::string AcceptorSettingsText(const AcceptorConfig& config, const SessionPaths& paths,
                                 const std::vector<std::string>& per_session_address = {}) {
  std::ostringstream text;
  text << "[DEFAULT]\nConnectionType=acceptor\nBeginString=FIX.4.4\n"
       << "StartTime=00:00:00\nEndTime=00:00:00\nHeartBtInt=2\n"
       << "UseDataDictionary=Y\nDataDictionary=" << Utf8(paths.dictionary) << "\n"
       << "FileStorePath=" << Utf8(paths.store) << "\n"
       << "FileLogPath=" << Utf8(paths.log) << "\n"
       << "ResetOnLogon=" << (config.reset_on_logon ? "Y" : "N") << "\n";
  for (size_t i = 0; i < config.ports.size(); ++i) {
    text << "[SESSION]\nSenderCompID=" << kAcceptorCompId << "\nTargetCompID=" << InitiatorCompId(i + config.target_offset)
         << "\n"
         << "SocketAcceptPort=" << config.ports[i] << "\n";
    if (i < per_session_address.size()) {
      text << "SocketAcceptAddress=" << per_session_address[i] << "\n";
    } else if (config.write_accept_address) {
      text << "SocketAcceptAddress=" << config.accept_address << "\n";
    }
    if (config.reuse.has_value()) {
      text << "SocketReuseAddress=" << (*config.reuse ? "Y" : "N") << "\n";
    }
    const auto extra = config.extra_per_session.find(i);
    if (extra != config.extra_per_session.end()) {
      text << extra->second << "\n";
    }
  }
  return text.str();
}

FIX::SessionSettings ParseSettings(const std::string& text) {
  std::istringstream stream(text);
  return FIX::SessionSettings(stream);
}

SessionPaths PathsUnder(const Env& env, const fs::path& dir) { return {env.dictionary, dir / "store", dir / "log"}; }

std::unique_ptr<FIX::Acceptor> MakeAcceptor(Kind kind, FIX::Application& app, FIX::MessageStoreFactory& store,
                                            const FIX::SessionSettings& settings, FIX::LogFactory& log) {
  if (kind == Kind::kSocket) {
    return std::make_unique<FIX::SocketAcceptor>(app, store, settings, log);
  }
  return std::make_unique<FIX::ThreadedSocketAcceptor>(app, store, settings, log);
}

struct AcceptorBundle {
  FIX::SessionSettings settings;
  FIX::FileStoreFactory store;
  FIX::FileLogFactory log;
  std::unique_ptr<FIX::Acceptor> acceptor;

  AcceptorBundle(Kind kind, FIX::Application& app, const AcceptorConfig& config, const SessionPaths& paths,
                 const std::vector<std::string>& per_session_address = {})
      : settings(ParseSettings(AcceptorSettingsText(config, paths, per_session_address))), store(settings), log(settings) {
    acceptor = MakeAcceptor(kind, app, store, settings, log);
  }
};

struct InitiatorBundle {
  FIX::SessionSettings settings;
  FIX::FileStoreFactory store;
  FIX::FileLogFactory log;
  std::unique_ptr<FIX::SocketInitiator> initiator;

  InitiatorBundle(FIX::Application& app, uint16_t port, const SessionPaths& paths, bool reset_on_logon)
      : settings(MakeSettings(false, port, paths, reset_on_logon)), store(settings), log(settings) {
    initiator = std::make_unique<FIX::SocketInitiator>(app, store, settings, log);
  }
};

bool HasOwnListenerOn(uint16_t port) {
  for (const auto& listener : ListOwnTcpListeners()) {
    if (listener.port == port) {
      return true;
    }
  }
  return false;
}

std::string DescribeOwnListeners() {
  std::string text;
  for (const auto& listener : ListOwnTcpListeners()) {
    text += std::format("{}:{} ", listener.address, listener.port);
  }
  return text.empty() ? "none" : text;
}

bool ListenerGone(uint16_t port) {
  return WaitFor([&] { return !HasOwnListenerOn(port); }, 500ms);
}

void FinalListenerCheck() {
  const bool clean = WaitFor([] { return ListOwnTcpListeners().empty(); }, 2s);
  Check("r4.no_listeners_after_shutdown", clean, DescribeOwnListeners());
}

bool StartThrows(FIX::Acceptor& acceptor, std::string* message) {
  try {
    acceptor.start();
  } catch (const std::exception& ex) {
    *message = ex.what();
    return true;
  }
  return false;
}

// QF-06: the exception must carry the error bind() failed with (EADDRINUSE on Linux, WSAEADDRINUSE on Windows).
// Checking only for a non-zero code is not enough: on Linux a plain socket_close() on the error path calls
// shutdown() first, which replaces EADDRINUSE with ENOTCONN, and the code is still non-zero.
bool ReportsAddressInUse(const std::string& message) {
  return message.contains(SocketErrorTag(ErrorAddressInUse()));
}

std::string ExpectedAddressInUse(const std::string& message) {
  return std::format("expected {} in: {}", SocketErrorTag(ErrorAddressInUse()), message);
}

std::string JoinRequested(const BindStats& stats) {
  std::string text;
  for (const auto& entry : stats.requested) {
    text += entry + " ";
  }
  return std::format("requested=[{}] rewrites={} passed={} refused={}", text, stats.rewrites, stats.passed,
                     stats.refused);
}

bool AnyInaddrAnyRequested(const BindStats& stats) {
  for (const auto& entry : stats.requested) {
    if (entry.starts_with("0.0.0.0:")) {
      return true;
    }
  }
  return false;
}

RawSocket RawLoopbackSocket(uint16_t port, bool reuse, int* bind_error) {
  const RawSocket raw = RawTcpSocket();
  if (reuse) {
    const int on = 1;
    ::setsockopt(raw, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof(on));
  }
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(port);
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  *bind_error = ::bind(raw, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 ? 0 : LastSocketError();
  return raw;
}

RawSocket RawListeningBlocker(uint16_t port) {
  const RawSocket blocker = RawTcpSocket();
#ifdef _WIN32
  const BOOL on = TRUE;
  ::setsockopt(blocker, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof(on));
#endif
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(port);
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  ::bind(blocker, reinterpret_cast<sockaddr*>(&address), sizeof(address));
  ::listen(blocker, 1);
  return blocker;
}

RawSocket RawConnect(uint16_t port) {
  const RawSocket raw = RawTcpSocket();
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(port);
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (::connect(raw, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
    CloseRawSocket(raw);
    return kInvalidRawSocket;
  }
  return raw;
}

void ResetOnClose(RawSocket raw) {
  linger option{};
  option.l_onoff = 1;
  option.l_linger = 0;
  ::setsockopt(raw, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&option), sizeof(option));
}

bool SendAll(RawSocket raw, const std::string& data) {
  size_t sent = 0;
  while (sent < data.size()) {
    const auto chunk = ::send(raw, data.data() + sent, static_cast<int>(data.size() - sent), 0);
    if (chunk <= 0) {
      return false;
    }
    sent += static_cast<size_t>(chunk);
  }
  return true;
}

std::string RawLogonText() {
  FIX44::Logon logon(FIX::EncryptMethod(0), FIX::HeartBtInt(2));
  logon.set(FIX::ResetSeqNumFlag(true));
  FIX44::Header& header = logon.getHeader();
  header.setField(FIX::SenderCompID(kInitiatorCompId));
  header.setField(FIX::TargetCompID(kAcceptorCompId));
  header.setField(FIX::MsgSeqNum(1));
  header.setField(FIX::SendingTime(FIX::UtcTimeStamp::now()));
  return logon.toString();
}

int ReproQf01a(const Env& env, unsigned long close_delay_ms) {
  SynthApp broker(true);
  const uint16_t port = PickLoopbackPort();
  AcceptorBundle bundle(Kind::kSocket, broker, {.ports = {port}}, PathsUnder(env, env.root / "qf01a"));
  bundle.acceptor->start();
  const bool listening = WaitFor([&] { return HasOwnListenerOn(port); }, 5s);
  Check("qf01a.listening", listening, DescribeOwnListeners());
  std::this_thread::sleep_for(200ms);
  ArmCloseDelayOnThisThread(close_delay_ms);
  const auto started = std::chrono::steady_clock::now();
  bundle.acceptor->stop(true);
  DisarmCloseDelay();
  Check("qf01a.stop_returned", true, std::format("{} ms; a sanitizer report, if any, is in stderr", MillisSince(started)));
  bundle.acceptor.reset();
  FinalListenerCheck();
  return 0;
}

int ReproQf07(const Env& env, int cycles, unsigned long thread_start_delay_ms) {
  if (thread_start_delay_ms != 0 && !ThreadStartDelaySupported()) {
    NotApplicable("qf07.no_listener_left_after_early_stop",
                  "thread start delay is a Windows-only hook (CreateThread import slot); run with delay 0");
    return 0;
  }
  int leaked = 0;
  for (int cycle = 0; cycle < cycles; ++cycle) {
    SynthApp broker(true);
    const uint16_t port = PickLoopbackPort();
    AcceptorBundle bundle(Kind::kThreaded, broker, {.ports = {port}},
                          PathsUnder(env, env.root / std::format("qf07-{}", cycle)));
    if (thread_start_delay_ms != 0) {
      ArmNextThreadStartDelay(thread_start_delay_ms);
    }
    bundle.acceptor->start();
    bundle.acceptor->stop(true);
    bundle.acceptor.reset();
    if (!ListenerGone(port)) {
      ++leaked;
    }
  }
  Check("qf07.no_listener_left_after_early_stop", leaked == 0,
        std::format("leaked {} of {} (thread start delay {} ms)", leaked, cycles, thread_start_delay_ms));
  return 0;
}

int ReproQf03(const Env& env) {
  {
    SynthApp broker(true);
    const uint16_t port = PickLoopbackPort();
    ResetBindStats();
    AcceptorBundle bundle(env.kind, broker, {.ports = {port}, .accept_address = "127.0.0.1", .reuse = false},
                          PathsUnder(env, env.root / "qf03a"));
    bundle.acceptor->start();
    WaitFor([&] { return HasOwnListenerOn(port); }, 5s);
    const BindStats stats = GetBindStats();
    Check("qf03.no_inaddr_any_requested", !AnyInaddrAnyRequested(stats), JoinRequested(stats));
    bundle.acceptor->stop(true);
  }
  {
    SynthApp first_app(true);
    SynthApp second_app(true);
    const uint16_t port = PickLoopbackPort();
    AcceptorBundle first(env.kind, first_app,
                         {.ports = {port}, .write_accept_address = false, .reuse = std::nullopt},
                         PathsUnder(env, env.root / "qf03b1"));
    AcceptorBundle second(env.kind, second_app,
                          {.ports = {port}, .write_accept_address = false, .reuse = std::nullopt, .target_offset = 1},
                          PathsUnder(env, env.root / "qf03b2"));
    first.acceptor->start();
    std::string message;
    const bool rejected = StartThrows(*second.acceptor, &message);
    Info("qf08.second_acceptor_same_port_default_reuse",
         rejected ? "rejected: " + message : "accepted (SocketReuseAddress defaults to Y and the OS let both bind)");
    if (!rejected) {
      second.acceptor->stop(true);
    }
    first.acceptor->stop(true);
  }
  {
    SynthApp broker(true);
    const uint16_t port = PickLoopbackPort();
    AcceptorBundle bundle(env.kind, broker, {.ports = {port}, .accept_address = "127.0.0.1", .reuse = false},
                          PathsUnder(env, env.root / "qf03c"));
    bundle.acceptor->start();
    WaitFor([&] { return HasOwnListenerOn(port); }, 5s);
    int bind_error = 0;
    const RawSocket thief = RawLoopbackSocket(port, true, &bind_error);
    Check("qf03.reuseaddr_socket_cannot_take_listening_port", bind_error != 0,
          bind_error == 0 ? "second bind with SO_REUSEADDR succeeded" : std::format("socket error {}", bind_error));
    CloseRawSocket(thief);
    bundle.acceptor->stop(true);
  }
  FinalListenerCheck();
  return 0;
}

struct ValidationCase {
  const char* name;
  std::vector<uint16_t> ports;
  std::vector<std::string> addresses;
  bool expect_config_error;
};

int ConfigValidation(const Env& env) {
  const uint16_t port_a = PickLoopbackPort();
  const uint16_t port_b = PickLoopbackPort();
  const std::vector<ValidationCase> cases = {
      {"loopback_accepted", {port_a}, {"127.0.0.1"}, false},
      {"empty_rejected", {port_a}, {""}, true},
      {"zero_rejected", {port_a}, {"0"}, true},
      {"short_form_rejected", {port_a}, {"127.1"}, true},
      {"octal_form_rejected", {port_a}, {"0177.0.0.1"}, true},
      {"hostname_rejected", {port_a}, {"localhost"}, true},
      {"out_of_range_rejected", {port_a}, {"256.0.0.1"}, true},
      {"ipv6_rejected", {port_a}, {"::1"}, true},
      {"conflict_same_port_rejected", {port_a, port_a}, {"127.0.0.1", "127.0.0.2"}, true},
      {"same_address_same_port_accepted", {port_a, port_a}, {"127.0.0.1", "127.0.0.1"}, false},
      {"different_ports_accepted", {port_a, port_b}, {"127.0.0.1", "127.0.0.1"}, false},
  };
  int index = 0;
  for (const auto& test : cases) {
    SynthApp broker(true);
    ResetBindStats();
    std::unique_ptr<AcceptorBundle> bundle;
    std::string message;
    bool config_error = false;
    bool other_error = false;
    try {
      bundle = std::make_unique<AcceptorBundle>(env.kind, broker,
                                                AcceptorConfig{.ports = test.ports, .write_accept_address = false},
                                                PathsUnder(env, env.root / std::format("cv-{}", index++)),
                                                test.addresses);
      bundle->acceptor->start();
    } catch (const FIX::ConfigError& ex) {
      config_error = true;
      message = ex.what();
    } catch (const std::exception& ex) {
      other_error = true;
      message = ex.what();
    }
    const bool rejected_by_start = bundle != nullptr && config_error;
    const BindStats stats = GetBindStats();
    const std::string detail = std::format(
        "{}{} | {}", bundle == nullptr ? "settings parser: " : "",
        config_error ? "ConfigError: " + message : other_error ? "other: " + message : "started", JoinRequested(stats));
    if (test.expect_config_error) {
      Check(std::format("cv.{}", test.name), rejected_by_start && stats.requested.empty(), detail);
    } else {
      Check(std::format("cv.{}", test.name), !config_error && !other_error && !AnyInaddrAnyRequested(stats), detail);
    }
    if (!config_error && !other_error) {
      bundle->acceptor->stop(true);
    }
  }
  FinalListenerCheck();
  return 0;
}

struct LiveSession {
  SynthApp broker{true};
  SynthApp client{false};
  std::unique_ptr<AcceptorBundle> acceptor;
  std::unique_ptr<InitiatorBundle> initiator;
};

bool StartPair(LiveSession& live, const Env& env, uint16_t port, const fs::path& dir, bool reset_on_logon,
               std::optional<bool> reuse = false) {
  live.acceptor = std::make_unique<AcceptorBundle>(
      env.kind, live.broker, AcceptorConfig{.ports = {port}, .reuse = reuse, .reset_on_logon = reset_on_logon},
      PathsUnder(env, dir / "acceptor"));
  live.acceptor->acceptor->start();
  live.initiator = std::make_unique<InitiatorBundle>(live.client, port, PathsUnder(env, dir / "initiator"),
                                                     reset_on_logon);
  live.initiator->initiator->start();
  return WaitFor([&] { return live.broker.logons >= 1 && live.client.logons >= 1; }, 10s);
}

bool OrderRoundTrip(LiveSession& live, const std::string& id) {
  const int before = live.client.exec_reports.load();
  auto order = MakeOrder(id);
  FIX::Session::sendToTarget(order, InitiatorSessionId());
  return WaitFor([&] { return live.client.exec_reports >= before + 2; }, 10s);
}

void StopPair(LiveSession& live) {
  if (live.initiator) {
    live.initiator->initiator->stop();
  }
  if (live.acceptor) {
    live.acceptor->acceptor->stop();
  }
  live.initiator.reset();
  live.acceptor.reset();
}

int R1Repeat(const Env& env, int cycles) {
  int failures = 0;
  long long max_stop_ms = 0;
  for (int cycle = 0; cycle < cycles; ++cycle) {
    const uint16_t port = PickLoopbackPort();
    LiveSession live;
    const fs::path dir = env.root / std::format("r1-{}", cycle);
    const bool logon = StartPair(live, env, port, dir, true);
    const bool round_trip = logon && OrderRoundTrip(live, std::format("R1-{}", cycle));
    const bool acceptor_first = cycle % 4 == 3;
    const auto started = std::chrono::steady_clock::now();
    if (acceptor_first) {
      live.acceptor->acceptor->stop(true);
      live.initiator->initiator->stop();
    } else {
      live.initiator->initiator->stop();
      live.acceptor->acceptor->stop();
    }
    max_stop_ms = std::max(max_stop_ms, MillisSince(started));
    live.initiator.reset();
    live.acceptor.reset();
    const bool released = ListenerGone(port);
    if (!logon || !round_trip || !released) {
      ++failures;
      std::println("INFO r1 cycle {} logon={} round_trip={} released={} acceptor_first={}", cycle, logon, round_trip,
                   released, acceptor_first);
    }
  }
  Check("r1.repeated_start_stop", failures == 0,
        std::format("{} of {} cycles failed, max stop {} ms", failures, cycles, max_stop_ms));

  {
    const uint16_t port = PickLoopbackPort();
    SynthApp broker(true);
    SynthApp client(false);
    AcceptorBundle bundle(env.kind, broker, {.ports = {port}}, PathsUnder(env, env.root / "r1-same"));
    bundle.acceptor->start();
    bundle.acceptor->stop(true);
    std::string message;
    const bool threw = StartThrows(*bundle.acceptor, &message);
    bool logon = false;
    if (!threw) {
      InitiatorBundle initiator(client, port, PathsUnder(env, env.root / "r1-same-ini"), true);
      initiator.initiator->start();
      logon = WaitFor([&] { return client.logons >= 1; }, 10s);
      initiator.initiator->stop();
      bundle.acceptor->stop(true);
    }
    Info("r1.same_object_restart",
         threw ? "second start threw: " + message : std::format("second start ok, logon after restart={}", logon));
  }
  FinalListenerCheck();
  return 0;
}

int R2StopActive(const Env& env, bool force) {
  const uint16_t port = PickLoopbackPort();
  LiveSession live;
  const bool logon = StartPair(live, env, port, env.root / "r2", true);
  Check("r2.logon", logon);
  Check("r2.round_trip", logon && OrderRoundTrip(live, "R2"));
  const auto started = std::chrono::steady_clock::now();
  live.acceptor->acceptor->stop(force);
  const auto stop_ms = MillisSince(started);
  const bool client_saw_logout = WaitFor([&] { return live.client.logouts >= 1; }, 10s);
  Check("r2.stop_active_session", client_saw_logout,
        std::format("force={} stop {} ms, client logouts={}", force, stop_ms, live.client.logouts.load()));
  Check("r2.listener_closed_after_stop", ListenerGone(port), DescribeOwnListeners());
  StopPair(live);
  FinalListenerCheck();
  return 0;
}

int EarlyStopCycles(const Env& env, int cycles, unsigned long thread_delay_ms, unsigned long close_delay_ms,
                    const char* tag) {
  int leaked = 0;
  for (int cycle = 0; cycle < cycles; ++cycle) {
    SynthApp broker(true);
    const uint16_t port = PickLoopbackPort();
    AcceptorBundle bundle(env.kind, broker, {.ports = {port}},
                          PathsUnder(env, env.root / std::format("r3-{}-{}", tag, cycle)));
    if (thread_delay_ms != 0) {
      ArmNextThreadStartDelay(thread_delay_ms);
    }
    bundle.acceptor->start();
    if (close_delay_ms != 0) {
      std::this_thread::sleep_for(200ms);
      ArmCloseDelayOnThisThread(close_delay_ms);
    }
    bundle.acceptor->stop(true);
    DisarmCloseDelay();
    bundle.acceptor.reset();
    if (!ListenerGone(port)) {
      ++leaked;
    }
  }
  return leaked;
}

int R3StopEarly(const Env& env, int cycles) {
  const int plain = EarlyStopCycles(env, cycles, 0, 0, "plain");
  Check("r3.stop_right_after_start", plain == 0, std::format("leaked {} of {}", plain, cycles));
  if (ThreadStartDelaySupported()) {
    const int delayed = EarlyStopCycles(env, 20, 300, 0, "thread-delay");
    Check("r3.stop_before_acceptor_thread_runs", delayed == 0, std::format("leaked {} of 20", delayed));
  } else {
    NotApplicable("r3.stop_before_acceptor_thread_runs", "thread start delay hook exists only on Windows");
  }
  if (env.kind == Kind::kSocket) {
    const int close_delayed = EarlyStopCycles(env, 3, 0, 3000, "close-delay");
    Check("r3.stop_while_acceptor_thread_exits", close_delayed == 0, std::format("leaked {} of 3", close_delayed));
  } else {
    NotApplicable("r3.stop_while_acceptor_thread_exits", "QF-01a path exists only in SocketAcceptor");
  }
  FinalListenerCheck();
  return 0;
}

int R5Rebind(const Env& env) {
  for (const bool reuse : {true, false}) {
    const uint16_t port = PickLoopbackPort();
    const std::string tag = reuse ? "reuse_y" : "reuse_n";
    SynthApp first_broker(true);
    SynthApp client(false);
    auto first = std::make_unique<AcceptorBundle>(env.kind, first_broker, AcceptorConfig{.ports = {port}, .reuse = reuse},
                                                  PathsUnder(env, env.root / ("r5-a-" + tag)));
    first->acceptor->start();
    InitiatorBundle initiator(client, port, PathsUnder(env, env.root / ("r5-ini-" + tag)), true);
    initiator.initiator->start();
    const bool logon = WaitFor([&] { return client.logons >= 1; }, 10s);
    first->acceptor->stop(true);
    first.reset();
    const int time_wait = CountTimeWait(port);

    SynthApp second_broker(true);
    AcceptorBundle second(env.kind, second_broker, {.ports = {port}, .reuse = reuse},
                          PathsUnder(env, env.root / ("r5-b-" + tag)));
    std::string message;
    const bool threw = StartThrows(*second.acceptor, &message);
    bool relogon = false;
    if (!threw) {
      relogon = WaitFor([&] { return client.logons >= 2; }, 15s);
    }
    const std::string detail = std::format("SocketReuseAddress={} first logon={} TIME_WAIT on port={} rebind={} relogon={}",
                                           reuse ? "Y" : "N", logon, time_wait, threw ? message : "bound", relogon);
    if (reuse) {
      Check("r5.logon_first", logon);
      Check("r5.rebind_same_port_after_stop", !threw, detail);
      Check("r5.logon_after_rebind", relogon, detail);
    } else {
      Info("r5.rebind_with_reuse_n", detail + " (a failure with TIME_WAIT>0 is TCP TIME_WAIT, not a leaked listener)");
    }
    initiator.initiator->stop();
    if (!threw) {
      second.acceptor->stop(true);
    }
  }
  FinalListenerCheck();
  return 0;
}

int R6Loopback(const Env& env) {
  const uint16_t port = PickLoopbackPort();
  ResetBindStats();
  LiveSession live;
  const bool logon = StartPair(live, env, port, env.root / "r6", true);
  Check("r6.logon_over_loopback", logon);
  const BindStats stats = GetBindStats();
  Check("r6.quickfix_requested_loopback_itself", stats.rewrites == 0 && !AnyInaddrAnyRequested(stats),
        JoinRequested(stats));
  bool only_loopback = true;
  for (const auto& listener : ListOwnTcpListeners()) {
    if (listener.port == port && listener.address != "127.0.0.1") {
      only_loopback = false;
    }
  }
  Check("r6.listener_is_127_0_0_1", only_loopback && HasOwnListenerOn(port), DescribeOwnListeners());
  const auto external = ListNonLoopbackIpv4();
  if (external.empty()) {
    NotApplicable("r6.not_reachable_on_host_address", "no non-loopback IPv4 address (isolated network namespace?)");
  }
  for (const auto& address_text : external) {
    const RawSocket probe = RawTcpSocket();
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    inet_pton(AF_INET, address_text.c_str(), &address.sin_addr);
    const bool connected = ::connect(probe, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
    const int error = connected ? 0 : LastSocketError();
    CloseRawSocket(probe);
    Check("r6.not_reachable_on_host_address", !connected,
          std::format("{}:{} -> {}", address_text, port, connected ? "connected" : std::format("error {}", error)));
  }
  StopPair(live);
  FinalListenerCheck();
  return 0;
}

int R7SecondBind(const Env& env) {
  const uint16_t port = PickLoopbackPort();
  LiveSession live;
  Check("r7.logon_first", StartPair(live, env, port, env.root / "r7", true));

  SynthApp second_app(true);
  AcceptorBundle second(env.kind, second_app, {.ports = {port}, .target_offset = 1},
                        PathsUnder(env, env.root / "r7-second"));
  StartSocketTracking();
  std::string message;
  const bool rejected = StartThrows(*second.acceptor, &message);
  Check("r7.second_acceptor_rejected", rejected, rejected ? message : "second acceptor bound the same port");
  Check("r7.rejection_reports_address_in_use", rejected && ReportsAddressInUse(message),
        ExpectedAddressInUse(message));
  if (!rejected) {
    second.acceptor->stop(true);
  }
  Check("r7.rejected_start_leaves_no_socket", TrackedOpenSockets() == 0,
        std::format("{} sockets created during the failed start are still open", TrackedOpenSockets()));

  int bind_error = 0;
  const RawSocket thief = RawLoopbackSocket(port, true, &bind_error);
  Check("r7.reuseaddr_socket_rejected", bind_error != 0,
        bind_error == 0 ? "SO_REUSEADDR socket bound the listening port" : std::format("error {}", bind_error));
  CloseRawSocket(thief);

  Check("r7.first_acceptor_still_serves", OrderRoundTrip(live, "R7"));
  StopPair(live);
  FinalListenerCheck();
  return 0;
}

constexpr int kQueued = 3;

void QueueOffline(const char* prefix) {
  for (int i = 0; i < kQueued; ++i) {
    SynthApp::SendExecutionReport(AcceptorSessionId(), std::format("{}-{}", prefix, i), FIX::ExecType_TRADE,
                                  FIX::OrdStatus_FILLED, 100);
  }
}

FIX::SEQNUM ExpectedSenderNum(const FIX::SessionID& id) {
  FIX::Session* session = FIX::Session::lookupSession(id);
  return session ? session->getExpectedSenderNum() : 0;
}

int R8Resend(const Env& env) {
  const uint16_t port = PickLoopbackPort();
  LiveSession live;
  const fs::path dir = env.root / "r8";
  Check("r8.logon", StartPair(live, env, port, dir, false));
  Check("r8.round_trip", OrderRoundTrip(live, "R8"));
  live.initiator->initiator->stop();
  live.initiator.reset();
  Check("r8.acceptor_saw_logout", WaitFor([&] { return live.broker.logouts >= 1; }, 10s));
  QueueOffline("R8-OFFLINE");
  live.initiator = std::make_unique<InitiatorBundle>(live.client, port, PathsUnder(env, dir / "initiator"), false);
  live.initiator->initiator->start();
  Check("r8.reconnect", WaitFor([&] { return live.client.logons >= 2; }, 15s));
  const bool replayed = WaitFor([&] { return live.client.possdup_exec_reports >= kQueued; }, 15s);
  Check("r8.native_resend_recovery", replayed, std::format("possdup={}", live.client.possdup_exec_reports.load()));
  StopPair(live);
  FinalListenerCheck();
  return 0;
}

int R9FileStore(const Env& env) {
  const uint16_t port = PickLoopbackPort();
  LiveSession live;
  const fs::path dir = env.root / "r9";
  Check("r9.logon", StartPair(live, env, port, dir, false, true));
  Check("r9.round_trip", OrderRoundTrip(live, "R9"));
  live.initiator->initiator->stop();
  live.initiator.reset();
  WaitFor([&] { return live.broker.logouts >= 1; }, 10s);
  QueueOffline("R9-OFFLINE");
  const FIX::SEQNUM acceptor_next_before = ExpectedSenderNum(AcceptorSessionId());
  live.acceptor->acceptor->stop();
  live.acceptor.reset();
  Check("r9.listener_closed", ListenerGone(port));

  {
    FIX::FileStoreFactory reopen(Utf8(dir / "acceptor" / "store"));
    std::unique_ptr<FIX::MessageStore> store(reopen.create(FIX::UtcTimeStamp::now(), AcceptorSessionId()));
    Check("r9.store_reopened_with_seqnums", store && store->getNextSenderMsgSeqNum() == acceptor_next_before,
          std::format("persisted next sender {} expected {}", store ? store->getNextSenderMsgSeqNum() : 0,
                      acceptor_next_before));
  }

  live.acceptor = std::make_unique<AcceptorBundle>(
      env.kind, live.broker, AcceptorConfig{.ports = {port}, .reuse = true, .reset_on_logon = false},
      PathsUnder(env, dir / "acceptor"));
  std::string message;
  const bool threw = StartThrows(*live.acceptor->acceptor, &message);
  Check("r9.acceptor_restart_same_port", !threw,
        threw ? std::format("{} (TIME_WAIT on port={})", message, CountTimeWait(port)) : "bound");
  live.initiator = std::make_unique<InitiatorBundle>(live.client, port, PathsUnder(env, dir / "initiator"), false);
  live.initiator->initiator->start();
  Check("r9.reconnect_after_acceptor_restart", WaitFor([&] { return live.client.logons >= 2; }, 15s));
  const bool replayed = WaitFor([&] { return live.client.possdup_exec_reports >= kQueued; }, 15s);
  Check("r9.messages_from_persisted_store_replayed", replayed,
        std::format("possdup={}", live.client.possdup_exec_reports.load()));
  Check("r9.sender_seq_continues", ExpectedSenderNum(AcceptorSessionId()) > acceptor_next_before,
        std::format("before {} after {}", acceptor_next_before, ExpectedSenderNum(AcceptorSessionId())));
  live.initiator->initiator->stop();
  if (!threw) {
    live.acceptor->acceptor->stop();
  }
  live.initiator.reset();
  live.acceptor.reset();
  FinalListenerCheck();
  return 0;
}

void RetryAfterFailure(const Env& env, AcceptorBundle& bundle, uint16_t serving_port, const char* prefix) {
  std::string message;
  const bool threw = StartThrows(*bundle.acceptor, &message);
  Check(std::format("{}.retry_start_after_failure", prefix), !threw, threw ? message : "started");
  if (threw) {
    return;
  }
  SynthApp client(false);
  InitiatorBundle initiator(client, serving_port, PathsUnder(env, env.root / (std::string(prefix) + "-retry-ini")), true);
  initiator.initiator->start();
  Check(std::format("{}.logon_after_retry", prefix), WaitFor([&] { return client.logons >= 1; }, 10s));
  initiator.initiator->stop();
  bundle.acceptor->stop(true);
}

int PartialInit(const Env& env) {
  const uint16_t free_port = PickLoopbackPort();
  const uint16_t taken_port = PickLoopbackPort();
  RawSocket blocker = RawListeningBlocker(taken_port);

  SynthApp broker(true);
  {
    AcceptorBundle bundle(env.kind, broker, {.ports = {free_port, taken_port}}, PathsUnder(env, env.root / "pi"));
    StartSocketTracking();
    std::string message;
    const bool threw = StartThrows(*bundle.acceptor, &message);
    Check("pi.start_fails_on_taken_port", threw, threw ? message : "start succeeded");
    Check("pi.failure_reports_address_in_use", threw && ReportsAddressInUse(message),
          ExpectedAddressInUse(message));
    Check("pi.first_listener_closed_after_failed_start", ListenerGone(free_port), DescribeOwnListeners());
    Check("pi.no_socket_left_from_failed_start", TrackedOpenSockets() == 0,
          std::format("{} sockets created during the failed start are still open", TrackedOpenSockets()));
    CloseRawSocket(blocker);
    blocker = kInvalidRawSocket;
    RetryAfterFailure(env, bundle, free_port, "pi");
  }
  FinalListenerCheck();
  return 0;
}

int PartialInitException(const Env& env) {
  const uint16_t first_port = PickLoopbackPort();
  const uint16_t second_port = PickLoopbackPort();
  SynthApp broker(true);
  AcceptorConfig config{.ports = {first_port, second_port}, .extra_per_session = {{1, "SocketSendBufferSize=abc"}}};
  {
    AcceptorBundle bundle(env.kind, broker, config, PathsUnder(env, env.root / "pie"));
    StartSocketTracking();
    std::string message;
    bool config_error = false;
    try {
      bundle.acceptor->start();
    } catch (const FIX::ConfigError& ex) {
      config_error = true;
      message = ex.what();
    } catch (const std::exception& ex) {
      message = std::string("unexpected exception type: ") + ex.what();
    }
    Check("pie.start_throws_config_error", config_error, message.empty() ? "start succeeded" : message);
    Check("pie.first_listener_closed_after_exception", ListenerGone(first_port), DescribeOwnListeners());
    Check("pie.no_socket_left_after_exception", TrackedOpenSockets() == 0,
          std::format("{} sockets created during the failed start are still open", TrackedOpenSockets()));
    if (!config_error && message.empty()) {
      bundle.acceptor->stop(true);
    }
  }
  {
    AcceptorBundle bundle(env.kind, broker, config, PathsUnder(env, env.root / "pie-retry"));
    std::string ignored;
    StartThrows(*bundle.acceptor, &ignored);
    std::string message;
    const bool threw = StartThrows(*bundle.acceptor, &message);
    Check("pie.retry_fails_the_same_way", threw && message.contains("SocketSendBufferSize"),
          threw ? message : "retry started although the configuration is unchanged");
    Check("pie.first_listener_closed_after_retry", ListenerGone(first_port), DescribeOwnListeners());
    if (!threw) {
      bundle.acceptor->stop(true);
    }
  }
  FinalListenerCheck();
  return 0;
}

int ClientDisconnect(const Env& env) {
  const uint16_t port = PickLoopbackPort();
  SynthApp broker(true);
  AcceptorBundle bundle(env.kind, broker, {.ports = {port}}, PathsUnder(env, env.root / "cd"));
  bundle.acceptor->start();
  Check("cd.listening", WaitFor([&] { return HasOwnListenerOn(port); }, 5s), DescribeOwnListeners());

  {
    const RawSocket silent = RawConnect(port);
    Check("cd.raw_connect", silent != kInvalidRawSocket);
    std::this_thread::sleep_for(200ms);
    if (silent != kInvalidRawSocket) {
      CloseRawSocket(silent);
    }
  }
  {
    const RawSocket garbage = RawConnect(port);
    if (garbage != kInvalidRawSocket) {
      SendAll(garbage, "this is not FIX\x01");
      std::this_thread::sleep_for(200ms);
      ResetOnClose(garbage);
      CloseRawSocket(garbage);
    }
  }

  const std::string logon_text = RawLogonText();
  int expected_logouts = 0;
  for (const bool reset : {false, true}) {
    const std::string tag = reset ? "rst" : "fin";
    const int logons_before = broker.logons.load();
    const RawSocket raw = RawConnect(port);
    const bool sent = raw != kInvalidRawSocket && SendAll(raw, logon_text);
    const bool logged_on = sent && WaitFor([&] { return broker.logons > logons_before; }, 10s);
    Check(std::format("cd.raw_logon_{}", tag), logged_on);
    if (raw != kInvalidRawSocket) {
      if (reset) {
        ResetOnClose(raw);
      }
      CloseRawSocket(raw);
    }
    if (logged_on) {
      ++expected_logouts;
    }
    const bool noticed = WaitFor([&] { return broker.logouts >= expected_logouts; }, 10s);
    Check(std::format("cd.acceptor_noticed_abrupt_close_{}", tag), noticed,
          std::format("acceptor logouts={} expected {}", broker.logouts.load(), expected_logouts));
  }

  SynthApp client(false);
  InitiatorBundle initiator(client, port, PathsUnder(env, env.root / "cd-ini"), true);
  initiator.initiator->start();
  Check("cd.real_client_logon_after_drops", WaitFor([&] { return client.logons >= 1; }, 10s));
  auto order = MakeOrder("CD-1");
  FIX::Session::sendToTarget(order, InitiatorSessionId());
  Check("cd.round_trip_after_drops", WaitFor([&] { return client.exec_reports >= 2; }, 10s));
  initiator.initiator->stop();
  const auto started = std::chrono::steady_clock::now();
  bundle.acceptor->stop();
  Check("cd.stop_after_drops", ListenerGone(port), std::format("stop {} ms", MillisSince(started)));
  FinalListenerCheck();
  return 0;
}

struct ResourceSnapshot {
  std::optional<size_t> descriptors;
  std::optional<size_t> threads;
  size_t listeners = 0;
};

ResourceSnapshot TakeSnapshot() {
  return {CountOwnDescriptors(), CountOwnWorkerThreads(), ListOwnTcpListeners().size()};
}

std::string Describe(const ResourceSnapshot& snapshot) {
  return std::format("{}={} threads={} listeners={}", DescriptorKind(),
                     snapshot.descriptors ? std::to_string(*snapshot.descriptors) : "n/a",
                     snapshot.threads ? std::to_string(*snapshot.threads) : "n/a", snapshot.listeners);
}

int ResourceStability(const Env& env, int cycles) {
  auto one_cycle = [&](int cycle, int* time_wait) {
    const uint16_t port = PickLoopbackPort();
    LiveSession live;
    const bool ok = StartPair(live, env, port, env.root / std::format("rs-{}", cycle), true)
                    && OrderRoundTrip(live, std::format("RS-{}", cycle));
    StopPair(live);
    *time_wait += CountTimeWait(port);
    return ok;
  };
  int time_wait = 0;
  one_cycle(-1, &time_wait);
  one_cycle(-2, &time_wait);
  WaitFor([] { return ListOwnTcpListeners().empty(); }, 2s);
  std::this_thread::sleep_for(300ms);
  const ResourceSnapshot baseline = TakeSnapshot();
  StartSocketTracking();
  time_wait = 0;
  int failed = 0;
  std::vector<std::string> trail;
  for (int cycle = 0; cycle < cycles; ++cycle) {
    if (!one_cycle(cycle, &time_wait)) {
      ++failed;
    }
    if (cycle % 5 == 4 || cycle == cycles - 1) {
      trail.push_back(Describe(TakeSnapshot()));
    }
  }
  Check("rs.cycles_completed", failed == 0, std::format("{} of {} cycles failed", failed, cycles));
  const bool threads_back = WaitFor(
      [&] {
        const auto now = CountOwnWorkerThreads();
        return now && baseline.threads && *now <= *baseline.threads;
      },
      5s);
  std::this_thread::sleep_for(300ms);
  const ResourceSnapshot after = TakeSnapshot();
  std::string trail_text;
  for (const auto& entry : trail) {
    trail_text += "[" + entry + "] ";
  }
  Info("rs.trail", trail_text);
  Check("rs.listeners_released", after.listeners == 0, DescribeOwnListeners());
  Check("rs.sockets_created_in_cycles_all_closed", TrackedOpenSockets() == 0,
        std::format("{} sockets created by the cycles are still open", TrackedOpenSockets()));
  Check("rs.threads_back_to_baseline", threads_back,
        std::format("baseline [{}] after [{}]", Describe(baseline), Describe(after)));
#ifdef _WIN32
  const size_t slack = 16;
#else
  const size_t slack = 0;
#endif
  const bool descriptors_stable =
      baseline.descriptors && after.descriptors && *after.descriptors <= *baseline.descriptors + slack;
  Check(std::format("rs.{}_stable", DescriptorKind()), descriptors_stable,
        std::format("baseline [{}] after [{}] slack {}", Describe(baseline), Describe(after), slack));
  Info("rs.time_wait", std::format("{} TIME_WAIT entries on the {} cycle ports right after stop (kernel state, not "
                                   "owned by the process)",
                                   time_wait, cycles));
  FinalListenerCheck();
  return 0;
}

int VptrProbe(const Env& env) {
  const uint16_t port = PickLoopbackPort();
  LiveSession live;
  const bool logon = StartPair(live, env, port, env.root / "vptr", true);
  Check("vptr.logon", logon);
  Check("vptr.round_trip_through_session_persist", logon && OrderRoundTrip(live, "VPTR-1"));
  FIX44::NewOrderSingle order = MakeOrder("VPTR-2");
  FIX44::Header& header = order.getHeader();
  header.setField(FIX::SenderCompID(kInitiatorCompId));
  Check("vptr.fix44_header_access", header.isSetField(FIX::FIELD::SenderCompID));
  Info("vptr.paths", "exercised Session::persist (getField<MsgSeqNum>) and FIX44::Message::getHeader; a UBSan vptr "
                     "build reports QF-02a/QF-02b in stderr if the defects are present");
  StopPair(live);
  FinalListenerCheck();
  return 0;
}

int DoubleClose(const Env& env, int cycles) {
  const int before = CloseOnClosedHandleErrors();
  for (int cycle = 0; cycle < cycles; ++cycle) {
    const uint16_t port = PickLoopbackPort();
    LiveSession live;
    StartPair(live, env, port, env.root / std::format("dc-{}", cycle), true);
    StopPair(live);
  }
  const int errors = CloseOnClosedHandleErrors() - before;
  Check("dc.no_close_on_closed_handle", errors == 0,
        std::format("{} close calls failed with WSAENOTSOCK/EBADF in {} cycles", errors, cycles));
  FinalListenerCheck();
  return 0;
}

int Usage() {
  std::println(
      "usage: qf_preflight <FIX44.xml> <runtime dir> <socket|threaded> <command> [args]\n"
      "commands: repro_qf01a <close delay ms> | repro_qf07 <cycles> <thread start delay ms> | repro_qf03 |\n"
      "  config_validation | r1_repeat <cycles> | r2_stop_active <force 0|1> | r3_stop_early <cycles> | r5_rebind |\n"
      "  r6_loopback | r7_second_bind | r8_resend | r9_filestore | partial_init | partial_init_exception |\n"
      "  client_disconnect | resource_stability <cycles> | vptr_probe | double_close <cycles>");
  return 2;
}

int ArgInt(int argc, char** argv, int index, int fallback) {
  return argc > index ? std::stoi(std::string(argv[index])) : fallback;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 5) {
    return Usage();
  }
  PlatformInitSockets();
  Env env;
  env.dictionary = fs::path(argv[1]);
  env.kind = std::string(argv[3]) == "threaded" ? Kind::kThreaded : Kind::kSocket;
  const std::string command = argv[4];
  env.root = fs::path(argv[2]) / KindName(env.kind) / command;
  fs::remove_all(env.root);
  fs::create_directories(env.root);
  std::println("VARIANT {} KIND {} COMMAND {}", QFP_VARIANT, KindName(env.kind), command);

  if (command == "repro_qf01a") {
    ReproQf01a(env, static_cast<unsigned long>(ArgInt(argc, argv, 5, 3000)));
  } else if (command == "repro_qf07") {
    ReproQf07(env, ArgInt(argc, argv, 5, 20), static_cast<unsigned long>(ArgInt(argc, argv, 6, 0)));
  } else if (command == "repro_qf03") {
    ReproQf03(env);
  } else if (command == "config_validation") {
    ConfigValidation(env);
  } else if (command == "r1_repeat") {
    R1Repeat(env, ArgInt(argc, argv, 5, 20));
  } else if (command == "r2_stop_active") {
    R2StopActive(env, ArgInt(argc, argv, 5, 0) != 0);
  } else if (command == "r3_stop_early") {
    R3StopEarly(env, ArgInt(argc, argv, 5, 200));
  } else if (command == "r5_rebind") {
    R5Rebind(env);
  } else if (command == "r6_loopback") {
    R6Loopback(env);
  } else if (command == "r7_second_bind") {
    R7SecondBind(env);
  } else if (command == "r8_resend") {
    R8Resend(env);
  } else if (command == "r9_filestore") {
    R9FileStore(env);
  } else if (command == "partial_init") {
    PartialInit(env);
  } else if (command == "partial_init_exception") {
    PartialInitException(env);
  } else if (command == "client_disconnect") {
    ClientDisconnect(env);
  } else if (command == "resource_stability") {
    ResourceStability(env, ArgInt(argc, argv, 5, 20));
  } else if (command == "vptr_probe") {
    VptrProbe(env);
  } else if (command == "double_close") {
    DoubleClose(env, ArgInt(argc, argv, 5, 5));
  } else {
    return Usage();
  }
  std::println("RESULT {} failures", check_failures);
  return check_failures == 0 ? 0 : 1;
}
