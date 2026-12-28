#include "common/net.hpp"
#include "engine/sockets.hpp"
#include <algorithm>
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

int Connection::release() {
    const int fd = fd_;
    fd_ = -1;
    return fd;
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

// "SPATIA2;port;protocol;players;most;password;world;name": the texts last, neither with a ';' of its own
std::string lanMessage(const LanGame& g) {
    auto text = [](std::string s) {
        std::erase_if(s, [](char c) { return static_cast<unsigned char>(c) < 32 || c == 127 || c == ';'; });
        return s.substr(0, 64);
    };
    return "SPATIA2;" + std::to_string(g.port) + ";" + std::to_string(g.protocol) + ";" + std::to_string(g.players) + ";" + std::to_string(g.most) + ";" +
           (g.password ? "1" : "0") + ";" + text(g.world) + ";" + text(g.motd);
}

bool readLanMessage(const std::string& msg, LanGame& g) {
    if (msg.size() > 256 || msg.rfind("SPATIA2;", 0) != 0) return false;
    if (std::any_of(msg.begin(), msg.end(), [](char c) { return static_cast<unsigned char>(c) < 32 || c == 127; })) return false;
    std::vector<std::string> f;
    for (size_t at = 8;;) {
        const size_t e = msg.find(';', at);
        f.push_back(msg.substr(at, e == std::string::npos ? e : e - at));
        if (e == std::string::npos) break;
        at = e + 1;
    }
    if (f.size() != 7) return false;
    uint32_t n[5];
    for (size_t i = 0; i < 5; ++i) {
        if (f[i].empty() || f[i].size() > 6 || !std::all_of(f[i].begin(), f[i].end(), [](char c) { return c >= '0' && c <= '9'; })) return false;
        n[i] = uint32_t(std::stoul(f[i]));
    }
    if (n[0] == 0 || n[0] > 65535 || n[4] > 1) return false;
    g.port = uint16_t(n[0]), g.protocol = n[1], g.players = n[2], g.most = n[3], g.password = n[4] == 1;
    g.world = f[5].substr(0, 64), g.motd = f[6].substr(0, 64);
    return true;
}

void LanAnnouncer::announce(const LanGame& g) {
    if (fd_ < 0) {
        sock::startup();
        fd_ = int(socket(AF_INET, SOCK_DGRAM, 0));
        if (fd_ < 0) return;
        int one = 1;
        setsockopt(fd_, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&one), sizeof(one));
    }
    const std::string msg = lanMessage(g);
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
    char buf[512];
    for (int left = 256; left > 0; --left) {   // (a flood of them: some now, some the next time)
        sockaddr_in from{};
        socklen_t len = sizeof(from);
        const auto n = recvfrom(fd_, buf, int(sizeof(buf) - 1), 0, (sockaddr*)&from, &len);
        if (n <= 0) break;
        LanGame g;
        if (!readLanMessage(std::string(buf, size_t(n)), g)) continue;
        char ip[64];
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
        g.host = ip;
        g.lastSeen = now;
        bool found = false;
        for (auto& e : games)
            if (e.port == g.port && (e.host == g.host || e.motd == g.motd)) {
                const std::string host = g.host == "127.0.0.1" ? e.host : g.host;   // (the real address rather)
                e = g;
                e.host = host;
                found = true;
            }
        if (!found && games.size() < 64) games.push_back(g);
    }
    std::erase_if(games, [now](const LanGame& g) { return now - g.lastSeen > 5.0; });
}

} // namespace spatia
