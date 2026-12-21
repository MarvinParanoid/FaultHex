// Test-only import-slot overrides. A definition of __imp_<name> in an object file wins over the import library,
// so QuickFIX (static lib) and the CRT call these wrappers without any change to their sources.
// windows.h is not included: it declares the same functions dllimport and would clash with these definitions.
#include "hooks.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <set>

extern "C" {
__declspec(dllimport) void* __stdcall LoadLibraryExW(const wchar_t*, void*, unsigned long);
__declspec(dllimport) void* __stdcall GetProcAddress(void*, const char*);
__declspec(dllimport) void __stdcall Sleep(unsigned long);
__declspec(dllimport) unsigned long __stdcall GetCurrentThreadId();
__declspec(dllimport) unsigned long __stdcall GetLastError();
__declspec(dllimport) void __stdcall SetLastError(unsigned long);
}

namespace {

using BindFn = int(__stdcall*)(uintptr_t, const void*, int);
using CloseFn = int(__stdcall*)(uintptr_t);
using SocketFn = uintptr_t(__stdcall*)(int, int, int);
using ThreadProc = unsigned long(__stdcall*)(void*);
using CreateThreadFn = void*(__stdcall*)(void*, size_t, ThreadProc, void*, unsigned long, unsigned long*);

constexpr uint16_t kAfInet = 2;
constexpr int kSockaddrInSize = 16;
constexpr unsigned long kWsaEacces = 10013;
constexpr unsigned long kWsaEafnosupport = 10047;
constexpr unsigned long kWsaEnotsock = 10038;
constexpr uintptr_t kInvalidSocket = ~uintptr_t{0};

constexpr unsigned long kLoadLibrarySearchSystem32 = 0x00000800;

void* Resolve(const wchar_t* module, const char* name) {
  void* handle = LoadLibraryExW(module, nullptr, kLoadLibrarySearchSystem32);
  return GetProcAddress(handle, name);
}

std::mutex bind_mutex;
BindStats bind_stats;

std::atomic<unsigned long> close_delay_thread{0};
std::atomic<unsigned long> close_delay_ms{0};
std::atomic<int> close_not_socket{0};

std::atomic<unsigned long> next_thread_delay_ms{0};

std::mutex tracking_mutex;
bool tracking = false;
std::set<uintptr_t> tracked;

int __stdcall HookedBind(uintptr_t socket, const void* name, int name_len) {
  static const auto real_bind = reinterpret_cast<BindFn>(Resolve(L"ws2_32.dll", "bind"));
  uint16_t family = 0;
  if (name == nullptr || name_len < kSockaddrInSize) {
    SetLastError(kWsaEafnosupport);
    std::lock_guard lk(bind_mutex);
    ++bind_stats.refused;
    bind_stats.requested.emplace_back("non-ipv4");
    return -1;
  }
  std::memcpy(&family, name, sizeof(family));
  unsigned char address[kSockaddrInSize];
  std::memcpy(address, name, sizeof(address));
  const int port = address[2] * 256 + address[3];
  const std::string text = std::format("{}.{}.{}.{}:{}", address[4], address[5], address[6], address[7], port);
  std::lock_guard lk(bind_mutex);
  bind_stats.requested.push_back(text);
  if (family != kAfInet) {
    SetLastError(kWsaEafnosupport);
    ++bind_stats.refused;
    return -1;
  }
  const bool any = address[4] == 0 && address[5] == 0 && address[6] == 0 && address[7] == 0;
  if (any) {
    address[4] = 127;
    address[7] = 1;
    ++bind_stats.rewrites;
    return real_bind(socket, address, kSockaddrInSize);
  }
  if (address[4] != 127) {
    SetLastError(kWsaEacces);
    ++bind_stats.refused;
    return -1;
  }
  ++bind_stats.passed;
  return real_bind(socket, name, name_len);
}

int __stdcall HookedCloseSocket(uintptr_t socket) {
  static const auto real_close = reinterpret_cast<CloseFn>(Resolve(L"ws2_32.dll", "closesocket"));
  const unsigned long self = GetCurrentThreadId();
  unsigned long expected = self;
  if (close_delay_thread.compare_exchange_strong(expected, 0)) {
    Sleep(close_delay_ms.exchange(0));
  }
  {
    std::lock_guard lk(tracking_mutex);
    tracked.erase(socket);
  }
  const int result = real_close(socket);
  if (result != 0) {
    const unsigned long error = GetLastError();
    if (error == kWsaEnotsock) {
      ++close_not_socket;
    }
    SetLastError(error);
  }
  return result;
}

uintptr_t __stdcall HookedSocket(int af, int type, int protocol) {
  static const auto real_socket = reinterpret_cast<SocketFn>(Resolve(L"ws2_32.dll", "socket"));
  const uintptr_t socket = real_socket(af, type, protocol);
  if (socket != kInvalidSocket) {
    std::lock_guard lk(tracking_mutex);
    if (tracking) {
      tracked.insert(socket);
    }
  }
  return socket;
}

struct DelayedStart {
  ThreadProc routine;
  void* parameter;
  unsigned long delay_ms;
};

unsigned long __stdcall DelayedTrampoline(void* raw) {
  const DelayedStart start = *static_cast<DelayedStart*>(raw);
  delete static_cast<DelayedStart*>(raw);
  Sleep(start.delay_ms);
  return start.routine(start.parameter);
}

void* __stdcall HookedCreateThread(void* attributes, size_t stack, ThreadProc routine, void* parameter,
                                   unsigned long flags, unsigned long* thread_id) {
  static const auto real_create = reinterpret_cast<CreateThreadFn>(Resolve(L"kernel32.dll", "CreateThread"));
  const unsigned long delay = next_thread_delay_ms.exchange(0);
  if (delay == 0) {
    return real_create(attributes, stack, routine, parameter, flags, thread_id);
  }
  auto* start = new DelayedStart{routine, parameter, delay};
  void* handle = real_create(attributes, stack, &DelayedTrampoline, start, flags, thread_id);
  if (handle == nullptr) {
    delete start;
  }
  return handle;
}

}  // namespace

extern "C" BindFn __imp_bind = &HookedBind;
extern "C" CloseFn __imp_closesocket = &HookedCloseSocket;
extern "C" SocketFn __imp_socket = &HookedSocket;
extern "C" CreateThreadFn __imp_CreateThread = &HookedCreateThread;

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
  close_delay_thread = GetCurrentThreadId();
}

int CloseOnClosedHandleErrors() { return close_not_socket.load(); }

void DisarmCloseDelay() {
  close_delay_thread = 0;
  close_delay_ms = 0;
}

bool ThreadStartDelaySupported() { return true; }

void ArmNextThreadStartDelay(unsigned long delay_ms) { next_thread_delay_ms = delay_ms; }

void StartSocketTracking() {
  std::lock_guard lk(tracking_mutex);
  tracked.clear();
  tracking = true;
}

size_t TrackedOpenSockets() {
  std::lock_guard lk(tracking_mutex);
  return tracked.size();
}
