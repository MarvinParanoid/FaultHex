#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using RawSocket = SOCKET;
inline constexpr RawSocket kInvalidRawSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using RawSocket = int;
inline constexpr RawSocket kInvalidRawSocket = -1;
#endif

struct OwnListener {
  std::string address;
  uint16_t port = 0;
};

bool PlatformInitSockets();
RawSocket RawTcpSocket();
int CloseRawSocket(RawSocket socket);
int LastSocketError();
int ErrorAddressInUse();
// The text QuickFIX puts into a socket exception for this error code: errno[N] or wsaerror[N].
std::string SocketErrorTag(int error);

std::vector<OwnListener> ListOwnTcpListeners();
int CountTimeWait(uint16_t port);
std::vector<std::string> ListNonLoopbackIpv4();

std::optional<size_t> CountOwnDescriptors();
std::optional<size_t> CountOwnWorkerThreads();
const char* DescriptorKind();
