#pragma once
// The little that differs between POSIX sockets and Winsock, so net.cpp and the server read the same on both.
// Sockets are kept as int (Winsock handles fit).
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600   // (WSAPoll)
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <string>
#undef near   // (windows.h leftovers from 16-bit days that would eat these names)
#undef far
#else
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace spatia::sock {

#ifdef _WIN32
inline void startup() {   // Winsock wants this once before any socket
    static const bool done = [] {
        WSADATA d;
        return WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }();
    (void)done;
}
using Poll = WSAPOLLFD;
inline int poll(Poll* fds, size_t n, int timeoutMs) { return WSAPoll(fds, ULONG(n), timeoutMs); }
inline void closeSocket(int fd) { closesocket(SOCKET(fd)); }
inline void setNonBlocking(int fd) {
    u_long on = 1;
    ioctlsocket(SOCKET(fd), FIONBIO, &on);
}
inline int lastError() { return WSAGetLastError(); }
inline bool wouldBlock(int e) { return e == WSAEWOULDBLOCK; }
inline bool inProgress(int e) { return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS; }
inline bool interrupted(int e) { return e == WSAEINTR; }
inline bool timedOut(int e) { return e == WSAETIMEDOUT; }
inline std::string errorText(int e) {
    char buf[256] = {};
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, DWORD(e), 0, buf, sizeof(buf), nullptr);
    std::string s = buf;
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == '.')) s.pop_back();
    return s.empty() ? "socket error " + std::to_string(e) : s;
}
constexpr int NO_SIGPIPE = 0;   // (Windows sockets don't raise signals)
constexpr int TIMED_OUT = WSAETIMEDOUT;
#else
inline void startup() {}
using Poll = pollfd;
inline int poll(Poll* fds, size_t n, int timeoutMs) { return ::poll(fds, nfds_t(n), timeoutMs); }
inline void closeSocket(int fd) { ::close(fd); }
inline void setNonBlocking(int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK); }
inline int lastError() { return errno; }
inline bool wouldBlock(int e) { return e == EAGAIN || e == EWOULDBLOCK; }
inline bool inProgress(int e) { return e == EINPROGRESS; }
inline bool interrupted(int e) { return e == EINTR; }
inline bool timedOut(int e) { return e == ETIMEDOUT; }
inline std::string errorText(int e) { return std::strerror(e); }
constexpr int NO_SIGPIPE = MSG_NOSIGNAL;
constexpr int TIMED_OUT = ETIMEDOUT;
#endif

} // namespace spatia::sock
