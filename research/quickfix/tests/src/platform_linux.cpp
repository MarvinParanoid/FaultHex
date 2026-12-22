#include "platform.h"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

#include <ifaddrs.h>
#include <net/if.h>

namespace {

constexpr int kTcpListen = 0x0A;
constexpr int kTcpTimeWait = 0x06;

struct ProcTcpRow {
  std::string local_address;
  uint16_t local_port = 0;
  uint16_t remote_port = 0;
  int state = 0;
  unsigned long inode = 0;
};

bool ParseEndpoint(const std::string& text, bool ipv6, std::string* address, uint16_t* port) {
  const auto colon = text.find(':');
  if (colon == std::string::npos) {
    return false;
  }
  const std::string hex_address = text.substr(0, colon);
  *port = static_cast<uint16_t>(std::stoul(text.substr(colon + 1), nullptr, 16));
  char buffer[INET6_ADDRSTRLEN]{};
  if (!ipv6) {
    in_addr parsed{};
    parsed.s_addr = static_cast<in_addr_t>(std::stoul(hex_address, nullptr, 16));
    inet_ntop(AF_INET, &parsed, buffer, sizeof(buffer));
    *address = buffer;
    return true;
  }
  if (hex_address.size() != 32) {
    return false;
  }
  in6_addr parsed{};
  for (int word = 0; word < 4; ++word) {
    const uint32_t value = static_cast<uint32_t>(std::stoul(hex_address.substr(word * 8, 8), nullptr, 16));
    std::memcpy(&parsed.s6_addr[word * 4], &value, sizeof(value));
  }
  inet_ntop(AF_INET6, &parsed, buffer, sizeof(buffer));
  *address = std::string("[") + buffer + "]";
  return true;
}

std::vector<ProcTcpRow> ReadProcTcp(const char* path, bool ipv6) {
  std::vector<ProcTcpRow> rows;
  std::ifstream file(path);
  std::string line;
  std::getline(file, line);
  while (std::getline(file, line)) {
    std::istringstream fields(line);
    std::string slot, local, remote, state, queues, timer, retransmits, uid, timeout;
    unsigned long inode = 0;
    if (!(fields >> slot >> local >> remote >> state >> queues >> timer >> retransmits >> uid >> timeout >> inode)) {
      continue;
    }
    ProcTcpRow row;
    std::string remote_address;
    if (!ParseEndpoint(local, ipv6, &row.local_address, &row.local_port)
        || !ParseEndpoint(remote, ipv6, &remote_address, &row.remote_port)) {
      continue;
    }
    row.state = static_cast<int>(std::stoul(state, nullptr, 16));
    row.inode = inode;
    rows.push_back(row);
  }
  return rows;
}

std::set<unsigned long> OwnSocketInodes() {
  std::set<unsigned long> inodes;
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd", error)) {
    std::error_code link_error;
    const auto target = std::filesystem::read_symlink(entry.path(), link_error).string();
    unsigned long inode = 0;
    if (!link_error && std::sscanf(target.c_str(), "socket:[%lu]", &inode) == 1) {
      inodes.insert(inode);
    }
  }
  return inodes;
}

std::optional<size_t> CountDirectoryEntries(const char* path) {
  std::error_code error;
  size_t count = 0;
  for (std::filesystem::directory_iterator it(path, error), end; !error && it != end; it.increment(error)) {
    ++count;
  }
  if (error) {
    return std::nullopt;
  }
  return count;
}

}  // namespace

bool PlatformInitSockets() { return true; }

RawSocket RawTcpSocket() { return ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); }

int CloseRawSocket(RawSocket socket) { return ::close(socket); }

int LastSocketError() { return errno; }

int ErrorAddressInUse() { return EADDRINUSE; }

std::string SocketErrorTag(int error) { return "errno[" + std::to_string(error) + "]"; }

std::vector<OwnListener> ListOwnTcpListeners() {
  const auto inodes = OwnSocketInodes();
  std::vector<OwnListener> result;
  for (const bool ipv6 : {false, true}) {
    for (const auto& row : ReadProcTcp(ipv6 ? "/proc/net/tcp6" : "/proc/net/tcp", ipv6)) {
      if (row.state == kTcpListen && inodes.contains(row.inode)) {
        result.push_back({row.local_address, row.local_port});
      }
    }
  }
  return result;
}

int CountTimeWait(uint16_t port) {
  int count = 0;
  for (const bool ipv6 : {false, true}) {
    for (const auto& row : ReadProcTcp(ipv6 ? "/proc/net/tcp6" : "/proc/net/tcp", ipv6)) {
      if (row.state == kTcpTimeWait && (row.local_port == port || row.remote_port == port)) {
        ++count;
      }
    }
  }
  return count;
}

std::vector<std::string> ListNonLoopbackIpv4() {
  std::vector<std::string> result;
  ifaddrs* list = nullptr;
  if (::getifaddrs(&list) != 0) {
    return result;
  }
  for (ifaddrs* item = list; item != nullptr; item = item->ifa_next) {
    if (item->ifa_addr == nullptr || item->ifa_addr->sa_family != AF_INET || (item->ifa_flags & IFF_UP) == 0) {
      continue;
    }
    const auto* address = reinterpret_cast<const sockaddr_in*>(item->ifa_addr);
    if (ntohl(address->sin_addr.s_addr) >> 24 == 127) {
      continue;
    }
    char text[INET_ADDRSTRLEN]{};
    inet_ntop(AF_INET, &address->sin_addr, text, sizeof(text));
    result.emplace_back(text);
  }
  ::freeifaddrs(list);
  return result;
}

std::optional<size_t> CountOwnDescriptors() { return CountDirectoryEntries("/proc/self/fd"); }

std::optional<size_t> CountOwnWorkerThreads() { return CountDirectoryEntries("/proc/self/task"); }

const char* DescriptorKind() { return "fd"; }
