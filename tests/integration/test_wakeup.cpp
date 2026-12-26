// QuickFIX patch 0007 and what FaultHex builds on it: the acceptor's thread is
// woken for a Logout or a stop instead of finding out at its next one-second
// poll.
//
// Most of these tests are about what a wakeup must not do: send anything of
// its own, hold up the session's timers, get lost, or touch a server that is
// gone. The three that are about time compare a series with a bound far from
// both sides: the poll would take about ten seconds, the wakeups take a small
// fraction of one.

#include "serve_harness.hpp"

#include "faulthex/fixtures/engine.hpp"
#include "faulthex/fixtures/run_directory.hpp"
#include "faulthex/fixtures/session_config.hpp"

#include <quickfix/Application.h>
#include <quickfix/MessageStore.h>
#include <quickfix/Session.h>
#include <quickfix/SessionSettings.h>
#include <quickfix/SocketAcceptor.h>
#include <quickfix/SocketServer.h>

#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>

#include <catch2/catch_test_macros.hpp>

#ifdef __linux__
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace faulthex::test {
namespace {

using Clock = std::chrono::steady_clock;

std::string acceptor_settings(const fixtures::RunDirectory &dir, std::uint16_t port) {
  return fixtures::serve_acceptor_settings(dir.broker_store(), dir.broker_log(), FAULTHEX_FIX44_DICTIONARY,
                                           fixtures::AcceptorSession{.sender_comp_id = kSimBroker,
                                                                     .target_comp_id = kSimInitiator,
                                                                     .listen_port = port,
                                                                     .allow_user_defined_fields = true,
                                                                     .check_latency = true});
}

/// QuickFIX's acceptor as the serve engine configures it, without the engine.
struct BareAcceptor {
  explicit BareAcceptor(const fixtures::RunDirectory &dir, std::uint16_t port)
      : stream(acceptor_settings(dir, port)), settings(stream), acceptor(application, store, settings) {}

  std::istringstream stream;
  FIX::SessionSettings settings;
  FIX::NullApplication application;
  FIX::MemoryStoreFactory store;
  FIX::SocketAcceptor acceptor;
};

struct Directory : fixtures::RunDirectory {
  Directory()
      : RunDirectory(fixtures::RunDirectory::temporary_parent(), "faulthex-wakeup",
                     fixtures::RunDirectory::OnDestroy::remove) {}
};

std::uint16_t free_port() {
  const auto port = fixtures::reserve_ephemeral_port();
  REQUIRE(port.has_value());
  return *port;
}

/// An acceptor listening on a port of its own. The probed port can be taken
/// again before the bind; only then is another one tried.
std::unique_ptr<BareAcceptor> started_acceptor(const fixtures::RunDirectory &dir, std::uint16_t &port) {
  std::string last_error;
  for (int attempt = 0; attempt < 8; ++attempt) {
    port = free_port();
    auto made = std::make_unique<BareAcceptor>(dir, port);
    try {
      made->acceptor.start();
      return made;
    } catch (const std::exception &e) {
      last_error = e.what();
    }
  }
  FAIL("no acceptor could listen: " << last_error);
  return nullptr;
}

std::unique_ptr<fixtures::BrokerEngine> started_engine(const fixtures::RunDirectory &dir, std::uint16_t &port) {
  std::string last_error;
  for (int attempt = 0; attempt < 8; ++attempt) {
    port = free_port();
    auto made = std::make_unique<fixtures::BrokerEngine>(acceptor_settings(dir, port));
    try {
      REQUIRE(made->start() == port);
      return made;
    } catch (const std::exception &e) {
      last_error = e.what();
    }
  }
  FAIL("no broker could listen: " << last_error);
  return nullptr;
}

/// Counts what a SocketServer calls back.
struct CountingStrategy : FIX::SocketServer::Strategy {
  void onConnect(FIX::SocketServer &, FIX::socket_handle, FIX::socket_handle) override { ++others; }
  void onWrite(FIX::SocketServer &, FIX::socket_handle) override { ++others; }
  bool onData(FIX::SocketServer &, FIX::socket_handle) override {
    ++others;
    return true;
  }
  void onDisconnect(FIX::SocketServer &, FIX::socket_handle) override { ++others; }
  void onError(FIX::SocketServer &) override { ++others; }
  void onTimeout(FIX::SocketServer &) override { ++timeouts; }

  int timeouts{};
  int others{};
};

FIX::Message logon_with_heartbeat(int seconds) {
  FIX::Message logon;
  logon.setField(FIX::FIELD::EncryptMethod, "0");
  logon.setField(FIX::FIELD::HeartBtInt, std::to_string(seconds));
  return logon;
}

std::string example_text(const std::string &name) {
  std::ifstream in(std::filesystem::path{FAULTHEX_SOURCE_DIR} / "examples" / "scenarios" / name, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), {}};
}

} // namespace

TEST_CASE("wakeup: a signal with the invalid handle ends the wait and calls nothing back", "[wakeup][m1.1-p]") {
  // The timeout is an hour: block() returns here because of the signal.
  FIX::SocketServer server(3600);
  CountingStrategy strategy;
  for (int i = 0; i < 3; ++i) {
    server.getMonitor().signal(INVALID_SOCKET_HANDLE);
    REQUIRE(server.block(strategy));
  }
  CHECK(strategy.timeouts == 0);
  CHECK(strategy.others == 0);
  CHECK(server.getMonitor().numSockets() == 0);
  // Nothing was left behind: a poll finds nothing to do.
  REQUIRE(server.block(strategy, true));
  CHECK(strategy.timeouts == 1);
  CHECK(strategy.others == 0);
}

TEST_CASE("wakeup: an acceptor that is not running ignores it", "[wakeup][m1.1-p]") {
  const Directory dir;
  std::uint16_t port = free_port();
  {
    BareAcceptor never_started(dir, port);
    never_started.acceptor.wakeup();
  }

  auto bare = started_acceptor(dir, port);
  bare->acceptor.stop();
  bare->acceptor.wakeup();
  bare->acceptor.wakeup();

  // Those calls leave no trace in the next start: it serves and stops.
  bare->acceptor.start();
  {
    RawInitiator raw(port);
    raw.logon();
    (void)raw.read_messages(1);
    CHECK(raw.types() == std::vector<std::string>{"A"});
    raw.logout();
    (void)raw.read_messages(2);
    CHECK(raw.types() == std::vector<std::string>{"A", "5"});
  }
  bare->acceptor.stop();
}

TEST_CASE("wakeup: a failed start leaves nothing to wake, and a later start works", "[wakeup][m1.1-p]") {
  const Directory dir;
  const std::uint16_t port = free_port();
  asio::io_context io;
  auto occupier = std::make_unique<asio::ip::tcp::acceptor>(io);
  occupier->open(asio::ip::tcp::v4());
  occupier->bind({asio::ip::make_address("127.0.0.1"), port});
  occupier->listen();

  BareAcceptor bare(dir, port);
  CHECK_THROWS(bare.acceptor.start());
  bare.acceptor.wakeup();
  occupier.reset();
  REQUIRE_NOTHROW(bare.acceptor.start());
  bare.acceptor.wakeup();
  bare.acceptor.stop();
}

TEST_CASE("wakeup: from other threads, across starts and stops", "[wakeup][m1.1-p]") {
  // Two threads call wakeup() all the time while the acceptor is started and
  // stopped: before the server exists, while it is set up, while it runs and
  // while it is deleted. A lost stop would hang here; a server used after its
  // end is for the sanitizer builds to see.
  const Directory dir;
  std::uint16_t port = 0;
  auto bare = started_acceptor(dir, port);
  std::atomic<bool> done{false};
  std::vector<std::thread> callers;
  for (int i = 0; i < 2; ++i) {
    callers.emplace_back([&] {
      while (!done) {
        bare->acceptor.wakeup();
        std::this_thread::yield();
      }
    });
  }
  std::string error;
  try {
    for (int cycle = 0; cycle < 20; ++cycle) {
      bare->acceptor.stop();
      bare->acceptor.start();
    }
    bare->acceptor.stop();
  } catch (const std::exception &e) {
    error = e.what();
  }
  done = true;
  for (auto &caller : callers) {
    caller.join();
  }
  CHECK(error.empty());
  CHECK(bare->acceptor.isStopped());
}

TEST_CASE("wakeup: sends nothing by itself and does not hold up the session's timers", "[wakeup][m1.1-p]") {
  const Directory dir;
  std::uint16_t port = 0;
  auto bare = started_acceptor(dir, port);
  {
    RawInitiator raw(port);
    raw.send(logon_with_heartbeat(60), "A");
    (void)raw.read_messages(1);
    for (int i = 0; i < 200; ++i) {
      bare->acceptor.wakeup();
    }
    // The answer to this comes after whatever the wakeups caused.
    confirm_logon_handled(raw);
    CHECK(raw.types() == std::vector<std::string>{"A", "0"});
    raw.logout();
    (void)raw.read_messages(3);
    CHECK(raw.types() == std::vector<std::string>{"A", "0", "5"});
  }
  bare->acceptor.stop();

  bare->acceptor.start();
  {
    // A one-second heartbeat, and a wakeup every few milliseconds: the poll
    // never times out on its own, and the heartbeats still come.
    RawInitiator raw(port, 4); // the store is kept: 1 to 3 are used
    raw.send(logon_with_heartbeat(1), "A");
    std::atomic<bool> done{false};
    std::thread caller([&] {
      while (!done) {
        bare->acceptor.wakeup();
        std::this_thread::sleep_for(5ms);
      }
    });
    (void)raw.read_for(4s);
    done = true;
    caller.join();
    const auto types = raw.types();
    CHECK(std::ranges::count(types, "0") >= 1);
    // One per second at most, however often the thread was woken.
    CHECK(std::ranges::count(types, "0") <= 5);
    CHECK(std::ranges::count(types, "5") == 0);
    CHECK_FALSE(raw.closed());
    raw.logout();
    (void)raw.read_for(2s, false);
  }
  bare->acceptor.stop();
}

TEST_CASE("wakeup: a requested Logout is sent once, with its reason, also when a stop follows at once",
          "[wakeup][m1.1-p]") {
  const Directory dir;
  std::uint16_t port = 0;
  auto engine = started_engine(dir, port);
  RawInitiator raw(port);
  raw.logon();
  (void)raw.read_messages(1);
  confirm_logon_handled(raw);

  REQUIRE(engine->logout("synthetic reason").has_value());
  std::thread stopper([&] { engine->stop(); });
  (void)raw.read_for(kTimeout); // answers the Logout; ends when the broker closes
  stopper.join();

  CHECK(raw.closed());
  CHECK(raw.types() == std::vector<std::string>{"A", "0", "5"});
  CHECK(RawInitiator::field(raw.messages().back(), 58) == "synthetic reason");
  const auto counters = engine->counters();
  CHECK(counters.logouts_sent == 1);
  CHECK(counters.logouts_received == 1);
}

TEST_CASE("wakeup: stopping an idle broker does not wait for the acceptor's poll", "[wakeup][m1.1-p]") {
  const Directory dir;
  std::uint16_t port = 0;
  auto bare = started_acceptor(dir, port);
  Clock::duration stopping{};
  for (int cycle = 0; cycle < 10; ++cycle) {
    if (cycle > 0) {
      bare->acceptor.start();
    }
    // An answered Logon and Logout prove that the thread is in its loop.
    std::optional<RawInitiator> raw(port);
    raw->logon(true);
    (void)raw->read_messages(1);
    raw->logout();
    (void)raw->read_messages(2);
    raw.reset();
    // stop() sleeps in whole seconds while a session is still logged on; that
    // is not what is measured here.
    const auto deadline = Clock::now() + kTimeout;
    while (bare->acceptor.isLoggedOn() && Clock::now() < deadline) {
      std::this_thread::sleep_for(1ms);
    }
    REQUIRE_FALSE(bare->acceptor.isLoggedOn());
    const auto from = Clock::now();
    bare->acceptor.stop();
    stopping += Clock::now() - from;
  }
  INFO("ten stops took " << std::chrono::duration_cast<std::chrono::milliseconds>(stopping).count() << " ms");
  CHECK(stopping < 5s);
}

TEST_CASE("wakeup: the broker's Logout does not wait for the acceptor's poll", "[wakeup][m1.1-p]") {
  Clock::duration waiting{};
  for (int cycle = 0; cycle < 10; ++cycle) {
    const Directory dir;
    std::uint16_t port = 0;
    auto engine = started_engine(dir, port);
    RawInitiator raw(port);
    raw.logon();
    (void)raw.read_messages(1);
    confirm_logon_handled(raw);
    const auto from = Clock::now();
    REQUIRE(engine->logout("synthetic").has_value());
    (void)raw.read_messages(3);
    waiting += Clock::now() - from;
    CHECK(raw.types() == std::vector<std::string>{"A", "0", "5"});
    raw.logout();
    (void)raw.read_for(kTimeout, false); // until the broker closes
    engine->stop();
  }
  INFO("ten Logouts took " << std::chrono::duration_cast<std::chrono::milliseconds>(waiting).count() << " ms");
  CHECK(waiting < 5s);
}

TEST_CASE("wakeup: every wakeup of a series is taken, not only the first", "[wakeup][m1.1-p]") {
  const Directory dir;
  std::uint16_t port = 0;
  auto bare = started_acceptor(dir, port);
  const FIX::SessionID id("FIX.4.4", kSimBroker, kSimInitiator);
  Clock::duration waiting{};
  for (int cycle = 0; cycle < 10; ++cycle) {
    FIX::Session *session = FIX::Session::lookupSession(id);
    REQUIRE(session != nullptr);
    session->logon(); // enabled again after the previous cycle's Logout
    auto [raw, answer] = answered_reconnect(port, true);
    confirm_logon_handled(*raw);
    const auto from = Clock::now();
    session->logout("synthetic");
    bare->acceptor.wakeup();
    (void)raw->read_messages(3);
    waiting += Clock::now() - from;
    CHECK(raw->types() == std::vector<std::string>{"A", "0", "5"});
    raw->logout();
    (void)raw->read_for(kTimeout, false); // until the acceptor closes
  }
  INFO("ten Logouts took " << std::chrono::duration_cast<std::chrono::milliseconds>(waiting).count() << " ms");
  CHECK(waiting < 5s);
  bare->acceptor.stop();
}

TEST_CASE("serve connections have TCP_NODELAY, the demo's settings are unchanged", "[wakeup][nodelay][m1.1-p]") {
  const Directory dir;
  CHECK(acceptor_settings(dir, 4242).find("SocketNodelay=Y\n") != std::string::npos);
  CHECK(fixtures::broker_settings("store", "log", "FIX44.xml", 4242).find("SocketNodelay") == std::string::npos);
  CHECK(fixtures::client_settings("store", "log", "FIX44.xml", 4242).find("SocketNodelay") == std::string::npos);

#ifdef __linux__
  // On the accepted socket itself, found among this process's descriptors by
  // the port of its peer.
  std::uint16_t port = 0;
  auto bare = started_acceptor(dir, port);
  asio::io_context io;
  asio::ip::tcp::socket client(io);
  client.connect({asio::ip::make_address("127.0.0.1"), port});
  const std::uint16_t client_port = client.local_endpoint().port();
  std::optional<int> nodelay;
  const auto deadline = Clock::now() + kTimeout;
  // The option is set right after accept(), so an unset one is looked at
  // again until the deadline.
  while (nodelay.value_or(0) == 0 && Clock::now() < deadline) {
    for (int fd = 0; fd < 1024; ++fd) {
      sockaddr_in peer{};
      socklen_t size = sizeof(peer);
      if (::getpeername(fd, reinterpret_cast<sockaddr *>(&peer), &size) != 0 || peer.sin_family != AF_INET
          || ntohs(peer.sin_port) != client_port) {
        continue;
      }
      int value = 0;
      socklen_t length = sizeof(value);
      if (::getsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &value, &length) == 0) {
        nodelay = value;
      }
    }
    std::this_thread::sleep_for(1ms);
  }
  REQUIRE(nodelay.has_value());
  CHECK(*nodelay != 0);
  client.close();
  bare->acceptor.stop();
#endif
}

TEST_CASE("the fast-ci example: the client's Logout ends the run, and its reject is still seen",
          "[wakeup][serve][scenario][m1.1-p]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, example_text("fast-ci.json"));
  RawInitiator raw(run.port());
  raw.logon();
  (void)raw.read_messages(1);
  auto order = synthetic_order("SYN-FAST-1", "SYNX", "100");
  order.removeField(FIX::FIELD::TimeInForce);
  order.removeField(FIX::FIELD::ExecInst);
  raw.send(order, "D");
  (void)raw.read_messages(3); // Logon, New, Filled
  FIX::Message reject;
  reject.setField(FIX::FIELD::RefSeqNum, RawInitiator::field(raw.messages().back(), 34));
  reject.setField(FIX::FIELD::RefMsgType, "8");
  reject.setField(FIX::FIELD::BusinessRejectReason, "0");
  raw.send(reject, "j");
  raw.logout();
  (void)raw.read_for(kTimeout, false);
  const auto &outcome = run.finish();
  INFO(outcome.summary);

  CHECK(raw.types() == std::vector<std::string>{"A", "8", "8", "5"});
  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.termination == Termination::initiator_logout);
  CHECK(outcome.external_business == serve::ExternalBusiness::not_evaluated);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("scenario").at("outcome") == "completed");
  const auto &rejects = summary.at("session").at("business_message_rejects");
  CHECK(rejects.at("inbound") == 1);
  CHECK(rejects.at("inbound_references").at("confirmed") == 1);
  CHECK(std::ranges::any_of(outcome.warnings, [](const std::string &w) {
    return w.find("BusinessMessageReject") != std::string::npos;
  }));
}

TEST_CASE("the fast-ci example: a client that never logs out meets the logout timeout",
          "[wakeup][serve][scenario][m1.1-p]") {
  Timeouts timeouts;
  timeouts.logout = 1;
  ServeRun run(timeouts, std::nullopt, {}, {}, example_text("fast-ci.json"));
  RawInitiator raw(run.port());
  raw.logon();
  (void)raw.read_messages(1);
  auto order = synthetic_order("SYN-FAST-2", "SYNX", "100");
  order.removeField(FIX::FIELD::TimeInForce);
  order.removeField(FIX::FIELD::ExecInst);
  raw.send(order, "D");
  (void)raw.read_for(kTimeout); // the broker's Logout, answered
  const auto &outcome = run.finish();

  CHECK(raw.types() == std::vector<std::string>{"A", "8", "8", "5"});
  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.termination == Termination::observation_window_elapsed);
}

TEST_CASE("the default observation window after the last report is still one second",
          "[wakeup][serve][scenario][m1.1-p]") {
  ServeRun run(Timeouts{}, std::nullopt, {}, {}, example_text("market-buy-fill.json"));
  RawInitiator raw(run.port());
  raw.logon();
  (void)raw.read_messages(1);
  auto order = synthetic_order("SYN-WINDOW-1", "SYNX", "100");
  order.removeField(FIX::FIELD::TimeInForce);
  order.removeField(FIX::FIELD::ExecInst);
  raw.send(order, "D");
  (void)raw.read_messages(3);
  const auto filled = Clock::now();
  (void)raw.read_messages(4); // the broker's Logout
  // A lower bound: the window can only be longer on a busy machine. The
  // margin is for this test's own late reading of the last report.
  CHECK(Clock::now() - filled > 500ms);
  raw.logout();
  (void)raw.read_for(kTimeout, false);
  const auto &outcome = run.finish();

  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.termination == Termination::broker_initiated_logout);
  const auto scenario = read_json(run.out() / "scenario.json");
  CHECK(scenario.at("end").at("after_last_step_ms") == 1000);
}

} // namespace faulthex::test
