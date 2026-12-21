#include "faulthex/fixtures/engine.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <format>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace faulthex::fixtures {

std::expected<std::uint16_t, std::string> reserve_ephemeral_port() {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    return std::unexpected(std::format("socket: {}", std::strerror(errno)));
  }

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
  address.sin_port = 0; // ask the OS

  std::uint16_t port = 0;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast) -- POSIX API
  if (::bind(fd, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) == 0) {
    sockaddr_in bound{};
    socklen_t length = sizeof(bound);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast) -- POSIX API
    if (::getsockname(fd, reinterpret_cast<sockaddr *>(&bound), &length) == 0) {
      port = ::ntohs(bound.sin_port);
    }
  }
  const int saved = errno;
  ::close(fd);

  if (port == 0) {
    return std::unexpected(std::format("could not reserve a loopback port: {}", std::strerror(saved)));
  }
  // Deliberately not held open. Closing it is what makes the port available
  // to the acceptor, and that is also what makes this a race: the caller
  // retries rather than treating one probe as a guarantee.
  return port;
}

} // namespace faulthex::fixtures
