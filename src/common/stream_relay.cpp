#include "common/stream_relay.hpp"
#include "common/net.hpp"
#include "engine/sockets.hpp"
#include <algorithm>
#include <chrono>
#include <cstring>

namespace spatia {

namespace {
constexpr size_t WINDOW = 512 * 1024;   // what may wait for one side before the other is read again
constexpr double PATIENCE = 10;         // seconds to connect and be let in
constexpr size_t MAX_PAIRS = 256;

double clockNow() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
void shutWrite(int fd) {
#ifdef _WIN32
    ::shutdown(SOCKET(fd), SD_SEND);
#else
    ::shutdown(fd, SHUT_WR);
#endif
}
// what waits, sent as far as it goes; false: the line is gone
bool push(int fd, std::vector<uint8_t>& out) {
    size_t sent = 0;
    while (sent < out.size()) {
        const auto n = ::send(fd, reinterpret_cast<const char*>(out.data() + sent), int(std::min<size_t>(out.size() - sent, 1 << 20)), sock::NO_SIGPIPE);
        if (n > 0) {
            sent += size_t(n);
            continue;
        }
        const int e = sock::lastError();
        if (n < 0 && sock::interrupted(e)) continue;
        if (n < 0 && sock::wouldBlock(e)) break;
        return false;
    }
    out.erase(out.begin(), out.begin() + long(sent));
    return true;
}
// what has come, up to the window; done: the other end has said all it will. false: the line is gone
bool pull(int fd, std::vector<uint8_t>& in, bool& done) {
    char buf[65536];
    while (in.size() < WINDOW) {
        const auto n = ::recv(fd, buf, int(sizeof buf), 0);
        if (n > 0) {
            in.insert(in.end(), buf, buf + n);
            continue;
        }
        if (n == 0) return done = true;
        const int e = sock::lastError();
        if (sock::interrupted(e)) continue;
        return sock::wouldBlock(e);
    }
    return true;
}
} // namespace

bool parseStreamUrl(const std::string& url, uint16_t& port, std::string& path) {
    if (url.rfind("host://", 0) != 0) return false;
    size_t i = 7;
    uint32_t n = 0;
    while (i < url.size() && url[i] >= '0' && url[i] <= '9' && n < 100000) n = n * 10 + uint32_t(url[i++] - '0');
    if (i == 7 || n == 0 || n > 65535 || (i < url.size() && url[i] != '/' && url[i] != '?' && url[i] != '#')) return false;
    port = uint16_t(n);
    path = url.substr(i);
    if (path.empty() || path[0] != '/') path = "/" + path;
    return true;
}

bool isStreamUrl(const std::string& url) {
    uint16_t port;
    std::string path;
    return parseStreamUrl(url, port, path);
}

std::string localToStreamUrl(const std::string& typed) {
    std::string t = typed;
    if (isStreamUrl(t)) return t;
    if (t.rfind("http://", 0) == 0) t = t.substr(7);
    std::string rest;
    for (const char* h : {"localhost", "127.0.0.1"})
        if (t.rfind(h, 0) == 0) rest = t.substr(std::strlen(h));
        else continue;
    if (rest.empty() && t != "localhost" && t != "127.0.0.1") return "";
    if (rest.empty() || rest[0] == '/') rest = ":80" + rest;
    if (rest[0] != ':') return "";   // (localhost.example.org)
    const std::string url = "host://" + rest.substr(1);
    return isStreamUrl(url) ? url : "";
}

int beginConnect(uint32_t addr, uint16_t port) {
    sock::startup();
    const int fd = int(socket(AF_INET, SOCK_STREAM, 0));
    if (fd < 0) return -1;
    sock::setNonBlocking(fd);
    sockaddr_in a{};
    a.sin_family = AF_INET, a.sin_addr.s_addr = addr, a.sin_port = htons(port);
    if (::connect(fd, (sockaddr*)&a, sizeof a) != 0 && !sock::inProgress(sock::lastError())) {
        sock::closeSocket(fd);
        return -1;
    }
    return fd;
}

StreamRelay::~StreamRelay() { stop(); }

void StreamRelay::stop() {
    quit_ = true;
    if (thread_.joinable()) thread_.join();
    std::lock_guard<std::mutex> l(mu_);
    for (Pair& p : pairs_) sock::closeSocket(p.a), sock::closeSocket(p.b);
    pairs_.clear();
    quit_ = false;
}

void StreamRelay::add(int a, int b, uint32_t who, uint16_t port, std::vector<uint8_t> toB, bool awaitReady) {
    std::lock_guard<std::mutex> l(mu_);
    if (a < 0 || b < 0 || pairs_.size() >= MAX_PAIRS) {
        if (a >= 0) sock::closeSocket(a);
        if (b >= 0) sock::closeSocket(b);
        return;
    }
    int one = 1;
    for (int fd : {a, b}) sock::setNonBlocking(fd), setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
    Pair p;
    p.a = a, p.b = b, p.who = who, p.port = port, p.toB = std::move(toB), p.connecting = true, p.await = awaitReady, p.since = clockNow();
    pairs_.push_back(std::move(p));
    if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
}

void StreamRelay::closeWhere(const std::function<bool(uint32_t, uint16_t)>& gone) {
    std::lock_guard<std::mutex> l(mu_);
    for (Pair& p : pairs_)
        if (gone(p.who, p.port)) p.dead = true;
}

size_t StreamRelay::count() const {
    std::lock_guard<std::mutex> l(mu_);
    return pairs_.size();
}

size_t StreamRelay::countOf(uint32_t who) const {
    std::lock_guard<std::mutex> l(mu_);
    return size_t(std::count_if(pairs_.begin(), pairs_.end(), [&](const Pair& p) { return p.who == who; }));
}

void StreamRelay::step(Pair& p, short ea, short eb) {
    constexpr short BAD = POLLERR | POLLHUP | POLLNVAL;
    if (p.connecting) {
        if (!(eb & (POLLOUT | BAD))) {
            if (clockNow() - p.since > PATIENCE) p.dead = true;
            return;
        }
        int err = 0;
        socklen_t n = sizeof err;
        getsockopt(p.b, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &n);
        if (err != 0 || (eb & (POLLERR | POLLNVAL))) return void(p.dead = true);
        p.connecting = false;
    }
    if ((ea & (POLLIN | BAD)) && !p.await && !p.aDone && !pull(p.a, p.toB, p.aDone)) return void(p.dead = true);
    if ((eb & (POLLIN | BAD)) && !p.bDone) {
        if (!pull(p.b, p.await ? p.head : p.toA, p.bDone)) return void(p.dead = true);
        if (p.await && p.head.size() >= 5) {   // (the host's word: u32 length, u8 type, its body)
            uint32_t len = 0;
            std::memcpy(&len, p.head.data(), 4);
            if (Msg(p.head[4]) != Msg::StreamReady || len != 1) return void(p.dead = true);
            p.toA.insert(p.toA.end(), p.head.begin() + 5, p.head.end());
            p.head.clear(), p.await = false;
        }
        if (p.await && p.bDone) return void(p.dead = true);
    }
    if (p.await && clockNow() - p.since > PATIENCE) return void(p.dead = true);
    if (!push(p.a, p.toA) || !push(p.b, p.toB)) return void(p.dead = true);
    if (p.aDone && p.toB.empty() && !p.bShut) shutWrite(p.b), p.bShut = true;
    if (p.bDone && p.toA.empty() && !p.aShut) shutWrite(p.a), p.aShut = true;
    if (p.aShut && p.bShut) p.dead = true;
}

void StreamRelay::run() {
    std::vector<sock::Poll> fds;
    std::vector<Pair*> of;
    while (!quit_) {
        fds.clear(), of.clear();
        {
            std::lock_guard<std::mutex> l(mu_);
            for (auto it = pairs_.begin(); it != pairs_.end();) {
                if (it->dead) {
                    sock::closeSocket(it->a), sock::closeSocket(it->b);
                    it = pairs_.erase(it);
                    continue;
                }
                Pair& p = *it++;
                short a = 0, b = 0;
                if (p.connecting) b = POLLOUT;
                else {
                    // (till let in, nothing more is sent: the host would read it as the session's)
                    if (!p.await && !p.aDone && p.toB.size() < WINDOW) a |= POLLIN;
                    if (!p.bDone && p.toA.size() < WINDOW) b |= POLLIN;
                    if (!p.toA.empty()) a |= POLLOUT;
                    if (!p.toB.empty()) b |= POLLOUT;
                }
                sock::Poll fa{}, fb{};
                fa.fd = decltype(fa.fd)(p.a), fa.events = a;
                fb.fd = decltype(fb.fd)(p.b), fb.events = b;
#ifndef _WIN32   // (nothing asked of a side that has hung up: not told of it again and again)
                if (!a) fa.fd = -1;
                if (!b) fb.fd = -1;
#endif
                fds.push_back(fa), fds.push_back(fb), of.push_back(&p);
            }
        }
        if (of.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        sock::poll(fds.data(), fds.size(), 10);   // (briefly: new pairs are seen the next time round)
        std::lock_guard<std::mutex> l(mu_);       // (only this thread takes a pair out: `of` still points at them)
        for (size_t i = 0; i < of.size(); ++i)
            if (!of[i]->dead) step(*of[i], fds[i * 2].revents, fds[i * 2 + 1].revents);
    }
}

StreamDoor::StreamDoor(uint32_t hostAddr, uint16_t hostPort, uint16_t streamPort, const std::vector<uint8_t>& token)
    : addr_(hostAddr), hostPort_(hostPort), stream_(streamPort) {
    Writer w;
    w.u32(PROTOCOL_VERSION);
    w.bytes(token);
    w.u16(streamPort);
    Writer head;
    head.u32(uint32_t(w.buf.size() + 1)), head.u8(uint8_t(Msg::StreamOpen));
    hello_ = head.buf;
    hello_.insert(hello_.end(), w.buf.begin(), w.buf.end());
    sock::startup();
    fd_ = int(socket(AF_INET, SOCK_STREAM, 0));
    if (fd_ < 0) return;
    sockaddr_in a{};
    a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK), a.sin_port = 0;
    socklen_t n = sizeof a;
    if (bind(fd_, (sockaddr*)&a, sizeof a) != 0 || ::listen(fd_, 32) != 0 || getsockname(fd_, (sockaddr*)&a, &n) != 0) {
        sock::closeSocket(fd_), fd_ = -1;
        return;
    }
    port_ = ntohs(a.sin_port);
    thread_ = std::thread([this] { run(); });
}

StreamDoor::~StreamDoor() {
    quit_ = true;
    if (thread_.joinable()) thread_.join();
    if (fd_ >= 0) sock::closeSocket(fd_);
}

void StreamDoor::run() {
    while (!quit_) {
        sock::Poll p{};
        p.fd = decltype(p.fd)(fd_), p.events = POLLIN;
        if (sock::poll(&p, 1, 50) <= 0) continue;
        const auto s = ::accept(fd_, nullptr, nullptr);
        const int fd = int(s);
        if (fd < 0) continue;
        relay_.add(fd, beginConnect(addr_, hostPort_), 0, stream_, hello_, true);
    }
}

} // namespace spatia
