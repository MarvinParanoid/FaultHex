#include "faulthex/fixtures/listen.hpp"

#include "faulthex/fixtures/session_config.hpp"

#include <array>
#include <cerrno>
#include <exception>
#include <format>

#ifdef _WIN32
#include <winsock2.h>
#endif

namespace faulthex::fixtures {

bool port_was_taken(std::string_view what, std::uint16_t port) {
  const auto listener = std::format("Unable to create, bind, or listen to port {} (", port);
  const auto at = what.find(listener);
  if (at == std::string_view::npos) {
    return false;
  }
  const auto reason = what.substr(at + listener.size());
#ifdef _WIN32
  // WSAEACCES: another socket holds the port with SO_EXCLUSIVEADDRUSE.
  const std::array codes{std::format("wsaerror[{}]", WSAEADDRINUSE), std::format("wsaerror[{}]", WSAEACCES)};
#else
  const std::array codes{std::format("errno[{}]", EADDRINUSE)};
#endif
  for (const auto &code : codes) {
    if (reason.find(code) != std::string_view::npos) {
      return true;
    }
  }
  return false;
}

Listening listen(const ListenRequest &request) {
  Listening out;
  const bool any = request.port == 0;
  const int most = any ? kPortAttempts : 1;
  while (out.attempts < most) {
    if (request.stop != nullptr && request.stop->load()) {
      out.stopped = true;
      break;
    }
    std::uint16_t port = request.port;
    if (any) {
      const auto suggested = request.suggest();
      if (!suggested) {
        out.port_in_use = false;
        out.error = std::format("no free port on {}: {}", kLoopbackAddress, suggested.error());
        break;
      }
      port = *suggested;
    }
    ++out.attempts;
    out.engine.reset(); // its session's name must be free for the next broker
    out.engine = request.make(port);
    try {
      const auto bound = out.engine->start();
      if (bound == port) {
        out.port = bound;
        out.port_in_use = false;
        out.error.clear();
        return out;
      }
      out.port_in_use = false;
      out.error = std::format("the acceptor bound {} instead of {}", bound, port);
      break;
    } catch (const std::exception &e) {
      out.port_in_use = port_was_taken(e.what(), port);
      out.error = std::format("cannot listen on {}:{}: {}", kLoopbackAddress, port, e.what());
    }
    if (!out.port_in_use) {
      break;
    }
    if (any && request.on_taken) {
      request.on_taken(port, out.attempts, out.error);
    }
  }
  if (!out.engine) {
    out.engine = request.make(request.port);
  }
  return out;
}

} // namespace faulthex::fixtures
