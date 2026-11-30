#include "common/net.hpp"
#include "engine/sockets.hpp"
#include <cstring>

namespace spatia {

constexpr size_t MAX_FRAME = 1024 * 1024;   // (assets go in chunks: protocol.hpp ASSET_CHUNK)

static void setNonBlocking(int fd) {
    sock::setNonBlocking(fd);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
}

Connection::Connection(int fd) : fd_(fd) { setNonBlocking(fd_); }
Connection::~Connection() { close(); }

void Connection::close() {
    if (fd_ >= 0) sock::closeSocket(fd_);
    fd_ = -1;
    in_.clear();
    out_.clear();
}

bool Connection::connectTo(const std::string& host, uint16_t port, std::string& error) {
    sock::startup();
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int rc = getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res);
    if (rc != 0) {
        error = gai_strerror(rc);
        return false;
    }
    for (addrinfo* a = res; a && fd_ < 0; a = a->ai_next) {
        int fd = int(socket(a->ai_family, a->ai_socktype, a->ai_protocol));
        if (fd < 0) continue;
        // non-blocking connect with a timeout so an unreachable host can't hang the game
        sock::setNonBlocking(fd);
        int rc = ::connect(fd, a->ai_addr, int(a->ai_addrlen));
        int err = rc < 0 ? sock::lastError() : 0;
        if (rc < 0 && sock::inProgress(err)) {
            sock::Poll p{};
            p.fd = decltype(p.fd)(fd), p.events = POLLOUT;
            err = sock::TIMED_OUT;
            if (sock::poll(&p, 1, 5000) == 1) {
                socklen_t len = sizeof(err);
                getsockopt(fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len);
            }
            rc = err == 0 ? 0 : -1;
        }
        if (rc == 0) {
            fd_ = fd;
            break;
        }
        error = sock::timedOut(err) ? "connection timed out" : sock::errorText(err);
        sock::closeSocket(fd);
    }
    freeaddrinfo(res);
    if (fd_ < 0) return false;
    setNonBlocking(fd_);
    peer_ = host + ":" + std::to_string(port);
    return true;
}

void Connection::send(Msg type, const Writer& w) {
    uint32_t len = uint32_t(w.buf.size() + 1);
    size_t o = out_.size();
    out_.resize(o + 5);
    std::memcpy(out_.data() + o, &len, 4);
    out_[o + 4] = uint8_t(type);
    out_.insert(out_.end(), w.buf.begin(), w.buf.end());
}

bool Connection::flush() {
    if (fd_ < 0) return false;
    size_t sent = 0;
    while (sent < out_.size()) {
        const auto n = ::send(fd_, reinterpret_cast<const char*>(out_.data() + sent), int(out_.size() - sent), sock::NO_SIGPIPE);
        if (n > 0) {
            sent += size_t(n);
            continue;
        }
        const int err = n < 0 ? sock::lastError() : 0;
        if (n < 0 && sock::wouldBlock(err)) break;
        if (n < 0 && sock::interrupted(err)) continue;
        close();
        return false;
    }
    out_.erase(out_.begin(), out_.begin() + sent);
    return true;
}

bool Connection::receive(std::vector<Packet>& out) {
    if (fd_ < 0) return false;
    uint8_t tmp[65536];
    bool closed = false;   // close only after the frames already received are handed out
    for (;;) {
        const auto n = ::recv(fd_, reinterpret_cast<char*>(tmp), int(sizeof(tmp)), 0);
        if (n > 0) {
            in_.insert(in_.end(), tmp, tmp + n);
            continue;
        }
        if (n == 0) { closed = true; break; }
        const int err = sock::lastError();
        if (sock::wouldBlock(err)) break;
        if (sock::interrupted(err)) continue;
        closed = true;
        break;
    }
    size_t off = 0;
    while (in_.size() - off >= 5) {
        uint32_t len;
        std::memcpy(&len, in_.data() + off, 4);
        if (len == 0 || len > MAX_FRAME) { close(); return false; }
        if (in_.size() - off - 4 < len) break;
        Packet p;
        p.type = Msg(in_[off + 4]);
        p.data.assign(in_.begin() + off + 5, in_.begin() + off + 4 + len);
        out.push_back(std::move(p));
        off += 4 + len;
    }
    in_.erase(in_.begin(), in_.begin() + off);
    if (closed) close();
    return fd_ >= 0;
}

Listener::~Listener() { close(); }

void Listener::close() {
    if (fd_ >= 0) sock::closeSocket(fd_);
    fd_ = -1;
}

bool Listener::listen(const std::string& bindAddr, uint16_t port, std::string& error) {
    sock::startup();
    fd_ = int(socket(AF_INET, SOCK_STREAM, 0));
    if (fd_ < 0) { error = sock::errorText(sock::lastError()); return false; }
    int one = 1;
#ifndef _WIN32   // (on Windows SO_REUSEADDR would let another server take the same port)
    setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one));
#endif
    (void)one;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, bindAddr.c_str(), &addr.sin_addr) != 1) { error = "bad bind address"; return false; }
    if (bind(fd_, (sockaddr*)&addr, sizeof(addr)) < 0 || ::listen(fd_, 16) < 0) {
        error = sock::errorText(sock::lastError());
        close();
        return false;
    }
    socklen_t len = sizeof(addr);
    getsockname(fd_, (sockaddr*)&addr, &len);
    port_ = ntohs(addr.sin_port);
    sock::setNonBlocking(fd_);
    return true;
}

int Listener::accept(std::string& peer) {
    sockaddr_in addr{};
    socklen_t len = sizeof(addr);
    const auto s = ::accept(fd_, (sockaddr*)&addr, &len);
#ifdef _WIN32
    if (s == INVALID_SOCKET) return -1;
#endif
    const int fd = int(s);
    if (fd < 0) return -1;
    char buf[64];
    inet_ntop(AF_INET, &addr.sin_addr, buf, sizeof(buf));
    peer = std::string(buf) + ":" + std::to_string(ntohs(addr.sin_port));
    return fd;
}

// ------------------------------------------------------------------ LAN discovery

LanAnnouncer::~LanAnnouncer() {
    if (fd_ >= 0) sock::closeSocket(fd_);
}

void LanAnnouncer::announce(const std::string& motd, uint16_t port) {
    if (fd_ < 0) {
        sock::startup();
        fd_ = int(socket(AF_INET, SOCK_DGRAM, 0));
        if (fd_ < 0) return;
        int one = 1;
        setsockopt(fd_, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&one), sizeof(one));
    }
    std::string msg = "SPATIA1;" + std::to_string(port) + ";" + motd.substr(0, 64);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(LAN_DISCOVERY_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    sendto(fd_, msg.data(), int(msg.size()), 0, (sockaddr*)&addr, sizeof(addr));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);   // same machine, even without a network
    sendto(fd_, msg.data(), int(msg.size()), 0, (sockaddr*)&addr, sizeof(addr));
}

LanScanner::~LanScanner() { close(); }

void LanScanner::close() {
    if (fd_ >= 0) sock::closeSocket(fd_);
    fd_ = -1;
}

bool LanScanner::open() {
    if (fd_ >= 0) return true;
    sock::startup();
    fd_ = int(socket(AF_INET, SOCK_DGRAM, 0));
    if (fd_ < 0) return false;
    int one = 1;
    setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one));   // several clients per machine
#ifdef SO_REUSEPORT
    setsockopt(fd_, SOL_SOCKET, SO_REUSEPORT, reinterpret_cast<const char*>(&one), sizeof(one));
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(LAN_DISCOVERY_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd_, (sockaddr*)&addr, sizeof(addr)) < 0) {
        close();
        return false;
    }
    sock::setNonBlocking(fd_);
    return true;
}

void LanScanner::poll(std::vector<LanGame>& games, double now) {
    if (fd_ < 0) return;
    char buf[256];
    for (;;) {
        sockaddr_in from{};
        socklen_t len = sizeof(from);
        const auto n = recvfrom(fd_, buf, int(sizeof(buf) - 1), 0, (sockaddr*)&from, &len);
        if (n <= 0) break;
        std::string msg(buf, size_t(n));
        if (msg.rfind("SPATIA1;", 0) != 0) continue;
        auto semi = msg.find(';', 8);
        if (semi == std::string::npos) continue;
        LanGame g;
        g.port = uint16_t(std::atoi(msg.substr(8, semi - 8).c_str()));
        g.motd = msg.substr(semi + 1);
        char ip[64];
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
        g.host = ip;
        g.lastSeen = now;
        bool found = false;
        for (auto& e : games)
            if (e.port == g.port && (e.host == g.host || e.motd == g.motd)) {
                if (e.host == "127.0.0.1") e.host = g.host;   // prefer the real address
                e.lastSeen = now;
                found = true;
            }
        if (!found) games.push_back(g);
    }
    std::erase_if(games, [now](const LanGame& g) { return now - g.lastSeen > 5.0; });
}

} // namespace spatia
