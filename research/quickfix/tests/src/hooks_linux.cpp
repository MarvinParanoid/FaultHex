// Test-only symbol wrappers. The executable is linked with -Wl,--wrap=bind,--wrap=socket,--wrap=close, so every
// reference from QuickFIX (static library) and from the test code resolves to __wrap_<name>; __real_<name> is the
// libc function (or the sanitizer interceptor in front of it). Calls made inside shared libraries are not wrapped.
#include "hooks.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <format>
#include <mutex>
#include <set>
#include <thread>

extern "C" {
int __real_bind(int socket, const sockaddr* address, socklen_t length);
int __real_socket(int domain, int type, int protocol);
int __real_close(int descriptor);
int __wrap_bind(int socket, const sockaddr* address, socklen_t length);
int __wrap_socket(int domain, int type, int protocol);
int __wrap_close(int descriptor);
}

namespace {

std::mutex bind_mutex;
BindStats bind_stats;

std::atomic<pid_t> close_delay_thread{0};
std::atomic<unsigned long> close_delay_ms{0};
std::atomic<int> close_bad_descriptor{0};

std::mutex tracking_mutex;
bool tracking = false;
std::set<int> tracked;

}  // namespace

extern "C" int __wrap_bind(int socket, const sockaddr* address, socklen_t length) {
  if (address == nullptr || length < static_cast<socklen_t>(sizeof(sockaddr_in)) || address->sa_family != AF_INET) {
    std::lock_guard lk(bind_mutex);
    bind_stats.requested.emplace_back(address != nullptr && address->sa_family == AF_UNIX ? "unix" : "non-ipv4");
    if (address != nullptr && address->sa_family == AF_UNIX) {
      ++bind_stats.passed;
      return __real_bind(socket, address, length);
    }
    ++bind_stats.refused;
    errno = EAFNOSUPPORT;
    return -1;
  }
  sockaddr_in copy{};
  std::memcpy(&copy, address, sizeof(copy));
  const uint32_t host_order = ntohl(copy.sin_addr.s_addr);
  const std::string text = std::format("{}.{}.{}.{}:{}", host_order >> 24, (host_order >> 16) & 0xFF,
                                       (host_order >> 8) & 0xFF, host_order & 0xFF, ntohs(copy.sin_port));
  std::lock_guard lk(bind_mutex);
  bind_stats.requested.push_back(text);
  if (host_order == INADDR_ANY) {
    copy.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ++bind_stats.rewrites;
    return __real_bind(socket, reinterpret_cast<const sockaddr*>(&copy), sizeof(copy));
  }
  if (host_order >> 24 != 127) {
    ++bind_stats.refused;
    errno = EACCES;
    return -1;
  }
  ++bind_stats.passed;
  return __real_bind(socket, address, length);
}

extern "C" int __wrap_close(int descriptor) {
  pid_t expected = ::gettid();
  if (close_delay_thread.compare_exchange_strong(expected, 0)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(close_delay_ms.exchange(0)));
  }
  {
    std::lock_guard lk(tracking_mutex);
    tracked.erase(descriptor);
  }
  const int result = __real_close(descriptor);
  if (result != 0) {
    const int error = errno;
    if (error == EBADF) {
      ++close_bad_descriptor;
    }
    errno = error;
  }
  return result;
}

extern "C" int __wrap_socket(int domain, int type, int protocol) {
  const int descriptor = __real_socket(domain, type, protocol);
  if (descriptor >= 0) {
    std::lock_guard lk(tracking_mutex);
    if (tracking) {
      tracked.insert(descriptor);
    }
  }
  return descriptor;
}

BindStats GetBindStats() {
  std::lock_guard lk(bind_mutex);
  return bind_stats;
}

void ResetBindStats() {
  std::lock_guard lk(bind_mutex);
  bind_stats = {};
}

void ArmCloseDelayOnThisThread(unsigned long delay_ms) {
  close_delay_ms = delay_ms;
  close_delay_thread = ::gettid();
}

void DisarmCloseDelay() {
  close_delay_thread = 0;
  close_delay_ms = 0;
}

int CloseOnClosedHandleErrors() { return close_bad_descriptor.load(); }

bool ThreadStartDelaySupported() { return false; }

void ArmNextThreadStartDelay(unsigned long) {}

void StartSocketTracking() {
  std::lock_guard lk(tracking_mutex);
  tracked.clear();
  tracking = true;
}

size_t TrackedOpenSockets() {
  std::lock_guard lk(tracking_mutex);
  return tracked.size();
}
