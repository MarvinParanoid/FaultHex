#include "platform.h"

#include <iphlpapi.h>
#include <tlhelp32.h>
#include <windows.h>

#include <cstring>

namespace {

std::vector<unsigned char> QueryTable(ULONG family, TCP_TABLE_CLASS table_class) {
  ULONG size = 0;
  GetExtendedTcpTable(nullptr, &size, FALSE, family, table_class, 0);
  std::vector<unsigned char> buffer(size + 4096);
  size = static_cast<ULONG>(buffer.size());
  if (GetExtendedTcpTable(buffer.data(), &size, FALSE, family, table_class, 0) != NO_ERROR) {
    buffer.clear();
  }
  return buffer;
}

}  // namespace

bool PlatformInitSockets() {
  static const bool ready = [] {
    WSADATA data{};
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
  }();
  return ready;
}

RawSocket RawTcpSocket() { return ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); }

int CloseRawSocket(RawSocket socket) { return ::closesocket(socket); }

int LastSocketError() { return WSAGetLastError(); }

int ErrorAddressInUse() { return WSAEADDRINUSE; }

std::string SocketErrorTag(int error) { return "wsaerror[" + std::to_string(error) + "]"; }

std::vector<OwnListener> ListOwnTcpListeners() {
  const DWORD own_pid = GetCurrentProcessId();
  std::vector<OwnListener> result;

  const auto v4 = QueryTable(AF_INET, TCP_TABLE_OWNER_PID_LISTENER);
  if (!v4.empty()) {
    const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(v4.data());
    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
      const auto& row = table->table[i];
      if (row.dwOwningPid != own_pid) {
        continue;
      }
      in_addr addr{};
      addr.S_un.S_addr = row.dwLocalAddr;
      char text[INET_ADDRSTRLEN]{};
      inet_ntop(AF_INET, &addr, text, sizeof(text));
      result.push_back({text, ntohs(static_cast<u_short>(row.dwLocalPort))});
    }
  }

  const auto v6 = QueryTable(AF_INET6, TCP_TABLE_OWNER_PID_LISTENER);
  if (!v6.empty()) {
    const auto* table = reinterpret_cast<const MIB_TCP6TABLE_OWNER_PID*>(v6.data());
    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
      const auto& row = table->table[i];
      if (row.dwOwningPid != own_pid) {
        continue;
      }
      in6_addr addr{};
      std::memcpy(&addr, row.ucLocalAddr, sizeof(addr));
      char text[INET6_ADDRSTRLEN]{};
      inet_ntop(AF_INET6, &addr, text, sizeof(text));
      result.push_back({std::string("[") + text + "]", ntohs(static_cast<u_short>(row.dwLocalPort))});
    }
  }
  return result;
}

int CountTimeWait(uint16_t port) {
  int count = 0;
  const auto v4 = QueryTable(AF_INET, TCP_TABLE_OWNER_PID_ALL);
  if (!v4.empty()) {
    const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(v4.data());
    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
      const auto& row = table->table[i];
      const bool on_port = ntohs(static_cast<u_short>(row.dwLocalPort)) == port
                           || ntohs(static_cast<u_short>(row.dwRemotePort)) == port;
      if (on_port && row.dwState == MIB_TCP_STATE_TIME_WAIT) {
        ++count;
      }
    }
  }
  return count;
}

std::vector<std::string> ListNonLoopbackIpv4() {
  std::vector<std::string> result;
  char host[256]{};
  if (::gethostname(host, sizeof(host)) != 0) {
    return result;
  }
  addrinfo hints{};
  hints.ai_family = AF_INET;
  addrinfo* list = nullptr;
  if (::getaddrinfo(host, nullptr, &hints, &list) != 0) {
    return result;
  }
  for (addrinfo* item = list; item != nullptr; item = item->ai_next) {
    const auto* address = reinterpret_cast<const sockaddr_in*>(item->ai_addr);
    if (ntohl(address->sin_addr.s_addr) >> 24 == 127) {
      continue;
    }
    char text[INET_ADDRSTRLEN]{};
    inet_ntop(AF_INET, &address->sin_addr, text, sizeof(text));
    result.emplace_back(text);
  }
  freeaddrinfo(list);
  return result;
}

std::optional<size_t> CountOwnDescriptors() {
  DWORD count = 0;
  if (!GetProcessHandleCount(GetCurrentProcess(), &count)) {
    return std::nullopt;
  }
  return count;
}

std::optional<size_t> CountOwnWorkerThreads() {
  const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snapshot == INVALID_HANDLE_VALUE) {
    return std::nullopt;
  }
  const DWORD own_pid = GetCurrentProcessId();
  size_t count = 0;
  THREADENTRY32 entry{};
  entry.dwSize = sizeof(entry);
  for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
    if (entry.th32OwnerProcessID == own_pid) {
      ++count;
    }
  }
  CloseHandle(snapshot);
  return count;
}

const char* DescriptorKind() { return "handles"; }
