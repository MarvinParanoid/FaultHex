#include "faulthex/fixtures/engine.hpp"

#include <asio/ip/tcp.hpp>

#include <format>
#include <system_error>

namespace faulthex::fixtures {

std::expected<std::uint16_t, std::string> reserve_ephemeral_port() {
  asio::io_context context;
  asio::ip::tcp::acceptor probe(context);
  std::error_code ec;
  probe.open(asio::ip::tcp::v4(), ec);
  if (ec) {
    return std::unexpected(std::format("socket: {}", ec.message()));
  }
  probe.bind({asio::ip::address_v4::loopback(), 0}, ec);
  std::uint16_t port = 0;
  if (!ec) {
    port = probe.local_endpoint(ec).port();
  }
  const std::error_code failure = ec;
  probe.close(ec);

  if (port == 0) {
    return std::unexpected(std::format("could not reserve a loopback port: {}", failure.message()));
  }
  // Deliberately not held open. Closing it is what makes the port available
  // to the acceptor, and that is also what makes this a race: the caller
  // retries rather than treating one probe as a guarantee.
  return port;
}

} // namespace faulthex::fixtures
