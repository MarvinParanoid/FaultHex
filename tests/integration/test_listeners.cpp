// Where the broker and the relay listen, and that they let go of it.
//
// Both endpoints are meant for this machine alone. A listener on every
// interface would hand an experiment's FIX session to the network; a
// listener another socket can bind over would hand it to another program; a
// listener that outlives its owner makes the next run fail for no reason of
// its own. Each of those is checked on a real socket.

#include "experiment_harness.hpp"
#include "proxy_harness.hpp"

#include "faulthex/fixtures/engine.hpp"
#include "faulthex/fixtures/run_directory.hpp"
#include "faulthex/fixtures/session_config.hpp"
#include "faulthex/wire/proxy.hpp"

#include <asio/io_context.hpp>
#include <asio/ip/host_name.hpp>
#include <asio/ip/tcp.hpp>
#include <asio/ip/udp.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace {

using asio::ip::tcp;
using namespace faulthex;

/// How QuickFIX writes the socket error it was given: errno on POSIX, the
/// WinSock code where it is built with MSVC (Utility.cpp, socket_error()).
std::string address_in_use_tag() {
#ifdef _MSC_VER
  return "wsaerror[" + std::to_string(WSAEADDRINUSE) + "]";
#else
  return "errno[" + std::to_string(EADDRINUSE) + "]";
#endif
}

struct Contender {
  asio::io_context io;
  tcp::acceptor acceptor{io};
  asio::error_code error;

  Contender(const asio::ip::address &address, std::uint16_t port, bool reuse_address) {
    const tcp::endpoint endpoint{address, port};
    acceptor.open(endpoint.protocol(), error);
    if (!error && reuse_address) {
      acceptor.set_option(tcp::acceptor::reuse_address(true), error);
    }
    if (!error) {
      acceptor.bind(endpoint, error);
    }
    if (!error) {
      acceptor.listen(asio::socket_base::max_listen_connections, error);
    }
  }

  // The handshake has completed by the time connect() returns, so a
  // connection routed to this listener is already in its queue.
  [[nodiscard]] bool receives_connection_to(const asio::ip::address &address, std::uint16_t port) {
    tcp::socket client(io);
    asio::error_code ec;
    client.connect(tcp::endpoint{address, port}, ec);
    if (ec) {
      return false;
    }
    acceptor.non_blocking(true, ec);
    tcp::socket accepted(io);
    acceptor.accept(accepted, ec);
    return !ec;
  }
};

asio::error_code try_listen(const asio::ip::address &address, std::uint16_t port, bool reuse_address) {
  return Contender(address, port, reuse_address).error;
}

asio::error_code try_connect(const asio::ip::address &address, std::uint16_t port) {
  asio::io_context io;
  tcp::socket socket(io);
  asio::error_code ec;
  socket.connect(tcp::endpoint{address, port}, ec);
  return ec;
}

std::vector<asio::ip::address> non_loopback_ipv4_addresses() {
  asio::io_context io;
  std::vector<asio::ip::address> addresses;
  const auto keep = [&](const asio::ip::address &address) {
    if (!address.is_loopback() && !address.is_unspecified()
        && std::ranges::find(addresses, address) == addresses.end()) {
      addresses.push_back(address);
    }
  };

  tcp::resolver resolver(io);
  asio::error_code ec;
  const auto results = resolver.resolve(tcp::v4(), asio::ip::host_name(ec), "", ec);
  if (!ec) {
    for (const auto &entry : results) {
      keep(entry.endpoint().address());
    }
  }

  // Many Linux hosts resolve their own name to 127.0.1.1 only. The source
  // address of the default route is found by connecting a UDP socket, which
  // sends nothing.
  asio::ip::udp::socket probe(io);
  probe.open(asio::ip::udp::v4(), ec);
  if (!ec) {
    probe.connect({asio::ip::make_address_v4("192.0.2.1"), 9}, ec);
  }
  if (!ec) {
    keep(probe.local_endpoint(ec).address());
  }
  return addresses;
}

const asio::ip::address kLoopback = asio::ip::make_address(fixtures::kLoopbackAddress);
const asio::ip::address kAnyV4 = asio::ip::address_v4::any();

struct BrokerRun {
  explicit BrokerRun(std::string name)
      : run(fixtures::RunDirectory::temporary_parent(), std::move(name), fixtures::RunDirectory::OnDestroy::remove) {}

  [[nodiscard]] std::unique_ptr<fixtures::BrokerEngine> engine_on(std::uint16_t port) const {
    return std::make_unique<fixtures::BrokerEngine>(
        fixtures::broker_settings(run.broker_store(), run.broker_log(), test::dictionary_path(), port));
  }

  fixtures::RunDirectory run;
};

} // namespace

TEST_CASE("the broker settings bind the acceptor to the loopback address", "[listeners][m0.9]") {
  const std::string settings = fixtures::broker_settings("store", "log", "FIX44.xml", 4242);

  CHECK(settings.find("SocketAcceptAddress=127.0.0.1\n") != std::string::npos);
  CHECK(settings.find("SocketAcceptPort=4242\n") != std::string::npos);
#ifdef _WIN32
  CHECK(settings.find("SocketReuseAddress=N\n") != std::string::npos);
#else
  CHECK(settings.find("SocketReuseAddress") == std::string::npos);
#endif
}

TEST_CASE("the broker is reachable on loopback and nowhere else", "[listeners][m0.9]") {
  const BrokerRun broker_run("listeners-broker-address");
  auto started = fixtures::start_broker(
      broker_run.run.broker_store(), broker_run.run.broker_log(), test::dictionary_path());
  REQUIRE(started.has_value());

  CHECK_FALSE(try_connect(kLoopback, started->port));

  const auto addresses = non_loopback_ipv4_addresses();
  if (addresses.empty()) {
    started->engine->stop();
    SKIP("this host has no non-loopback IPv4 address to probe the broker from");
  }
  for (const auto &address : addresses) {
    INFO("probing " << address.to_string() << ":" << started->port);
    CHECK(try_connect(address, started->port));
  }
  started->engine->stop();
}

TEST_CASE("no second socket can take a port the broker or the relay listens on", "[listeners][m0.9]") {
  const BrokerRun broker_run("listeners-exclusive");
  auto started = fixtures::start_broker(
      broker_run.run.broker_store(), broker_run.run.broker_log(), test::dictionary_path());
  REQUIRE(started.has_value());

  test::RecordingObserver observer;
  wire::Proxy proxy(wire::ProxyConfig{}, started->port, {}, observer);
  const std::uint16_t relay_port = proxy.start();
  REQUIRE(relay_port != 0);

  for (const std::uint16_t port : {started->port, relay_port}) {
    for (const bool reuse : {false, true}) {
      INFO("port " << port << ", SO_REUSEADDR " << reuse);
      CHECK(try_listen(kLoopback, port, reuse));

      // Windows lets a wildcard listener share the port with a specific
      // one and keeps routing connections for the specific address to the
      // specific listener; Linux refuses the bind. Either way the
      // connections the experiment makes stay with their owner.
      Contender wildcard(kAnyV4, port, reuse);
      INFO("wildcard bind: " << wildcard.error.message());
      CHECK_FALSE(wildcard.receives_connection_to(kLoopback, port));
    }
  }

  proxy.stop();
  started->engine->stop();
}

TEST_CASE("a stopped broker gives its port back and can listen on it again", "[listeners][m0.9]") {
  const BrokerRun broker_run("listeners-release");
  auto started = fixtures::start_broker(
      broker_run.run.broker_store(), broker_run.run.broker_log(), test::dictionary_path());
  REQUIRE(started.has_value());
  const std::uint16_t port = started->port;

  started->engine->stop();
  // Nothing connected, so nothing is left in TIME_WAIT: a plain bind without
  // SO_REUSEADDR succeeds once the listener is really closed.
  CHECK_FALSE(try_listen(kLoopback, port, false));

  auto again = broker_run.engine_on(port);
  CHECK(again->start() == port);
  again->stop();
  CHECK_FALSE(try_listen(kLoopback, port, false));
}

TEST_CASE("a broker port that is already taken is reported and leaves nothing behind", "[listeners][m0.9]") {
  auto port = fixtures::reserve_ephemeral_port();
  REQUIRE(port.has_value());

  const BrokerRun broker_run("listeners-in-use");
  {
    asio::io_context io;
    tcp::acceptor occupier(io);
    occupier.open(tcp::v4());
    occupier.bind(tcp::endpoint{kLoopback, *port});
    occupier.listen();

    auto engine = broker_run.engine_on(*port);
    std::string error;
    try {
      static_cast<void>(engine->start());
    } catch (const std::exception &e) {
      error = e.what();
    }
    INFO("start() reported: " << error);
    // QF-06. The listener could not be created, and the reason it gives is
    // the one bind() failed with. Before patch 0003, closing the socket on
    // that path ran shutdown() first and the reason became ENOTCONN: still an
    // exception, still non-zero, and wrong. So the code itself is checked,
    // in the words QuickFIX reports it, inside the listener's own message.
    const std::string listener = "Unable to create, bind, or listen to port " + std::to_string(*port) + " (";
    const auto creating = error.find(listener);
    REQUIRE(creating != std::string::npos);
    INFO("expected " << address_in_use_tag());
    CHECK(error.find(address_in_use_tag(), creating + listener.size()) != std::string::npos);
    engine->stop();
  }

  // The failed start released whatever it had created, and the occupier is
  // gone: the port is free again.
  CHECK_FALSE(try_listen(kLoopback, *port, false));
}
