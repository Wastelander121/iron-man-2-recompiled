#pragma once
// Socket primitives of the tests' scripted loopback servers. Include before anything that includes windows.h.

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace iron_man_2::test_loopback {

#ifdef _WIN32
using Socket = SOCKET;
inline constexpr Socket kNoSocket = INVALID_SOCKET;
inline constexpr int kNoSignal = 0;
inline void CloseSocket(Socket s) { closesocket(s); }
#else
using Socket = int;
inline constexpr Socket kNoSocket = -1;
inline constexpr int kNoSignal = MSG_NOSIGNAL;
inline void CloseSocket(Socket s) { close(s); }
#endif

inline bool Readable(Socket socket, int milliseconds) {
  fd_set set;
  FD_ZERO(&set);
  FD_SET(socket, &set);
  timeval timeout{milliseconds / 1000, (milliseconds % 1000) * 1000};
  return select(int(socket) + 1, &set, nullptr, nullptr, &timeout) > 0;
}

// Listens on 127.0.0.1 and a port the system picks, for as long as it lives.
class Listener {
 public:
  Listener() {
#ifdef _WIN32
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    socket_ = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    bind(socket_, reinterpret_cast<sockaddr*>(&address), sizeof(address));
    listen(socket_, 8);
    socklen_t length = sizeof(address);
    getsockname(socket_, reinterpret_cast<sockaddr*>(&address), &length);
    port_ = ntohs(address.sin_port);
  }
  ~Listener() {
    CloseSocket(socket_);
#ifdef _WIN32
    WSACleanup();
#endif
  }
  Listener(const Listener&) = delete;
  Listener& operator=(const Listener&) = delete;

  Socket socket_handle() const { return socket_; }
  int port() const { return port_; }

 private:
  Socket socket_ = kNoSocket;
  int port_ = 0;
};

}  // namespace iron_man_2::test_loopback
