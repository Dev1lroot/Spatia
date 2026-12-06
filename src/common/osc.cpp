#include "common/osc.hpp"
#include "common/api_server.hpp"
#include "engine/sockets.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace spatia {

namespace {

uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]); }

// an OSC string at off (NUL-ended, padded to 4); false if it runs out
bool oscString(const uint8_t* d, size_t n, size_t& off, std::string& out) {
    size_t e = off;
    while (e < n && d[e]) ++e;
    if (e >= n) return false;
    out.assign(reinterpret_cast<const char*>(d + off), e - off);
    off = (e + 4) & ~size_t(3);
    return off <= n;
}

bool parseMessage(const uint8_t* d, size_t n, std::vector<OscMessage>& out) {
    OscMessage m;
    size_t off = 0;
    if (!oscString(d, n, off, m.address) || m.address.empty() || m.address[0] != '/') return false;
    std::string tags;
    if (off < n && !oscString(d, n, off, tags)) return false;
    if (tags.empty()) tags = ",";   // (old senders: no type tags, no arguments)
    if (tags[0] != ',' || tags.size() > 64) return false;
    for (size_t k = 1; k < tags.size(); ++k) {
        OscArg a;
        a.type = tags[k];
        switch (a.type) {
        case 'f':
        case 'i': {
            if (off + 4 > n) return false;
            const uint32_t v = be32(d + off);
            off += 4;
            if (a.type == 'f') std::memcpy(&a.f, &v, 4);
            else a.i = int32_t(v);
            if (a.type == 'f' && !std::isfinite(a.f)) a.f = 0;
            break;
        }
        case 's':
            if (!oscString(d, n, off, a.s) || a.s.size() > 256) return false;
            break;
        case 'T':
        case 'F': break;
        default: return false;   // (blobs, doubles, timetags ...: not ours)
        }
        m.args.push_back(std::move(a));
    }
    out.push_back(std::move(m));
    return true;
}

bool parsePacket(const uint8_t* d, size_t n, std::vector<OscMessage>& out, int depth) {
    if (n < 4 || n % 4 || depth > 8 || out.size() > 4096) return false;
    if (n >= 16 && std::memcmp(d, "#bundle", 8) == 0) {
        size_t off = 16;   // ("#bundle\0", then its time tag: everything is applied as it comes)
        while (off + 4 <= n) {
            const uint32_t len = be32(d + off);
            off += 4;
            if (len > n - off || !parsePacket(d + off, len, out, depth + 1)) return false;
            off += len;
        }
        return off == n;
    }
    return parseMessage(d, n, out);
}

Quat normalized(Quat q) {
    const float l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(l > 1e-6f) || !std::isfinite(l)) return {};
    return {q.x / l, q.y / l, q.z / l, q.w / l};
}

} // namespace

bool parseOsc(const uint8_t* data, size_t n, std::vector<OscMessage>& out) {
    const size_t before = out.size();
    if (parsePacket(data, n, out, 0)) return true;
    out.resize(before);
    return false;
}

std::vector<uint8_t> oscMessage(const std::string& address, const std::string& firstString, const std::vector<float>& floats) {
    std::vector<uint8_t> b;
    auto str = [&](const std::string& s) {
        b.insert(b.end(), s.begin(), s.end());
        do b.push_back(0);
        while (b.size() % 4);
    };
    str(address);
    str("," + std::string(firstString.empty() ? "" : "s") + std::string(floats.size(), 'f'));
    if (!firstString.empty()) str(firstString);
    for (float f : floats) {
        uint32_t v;
        std::memcpy(&v, &f, 4);
        for (int k = 3; k >= 0; --k) b.push_back(uint8_t(v >> (8 * k)));
    }
    return b;
}

namespace {
// a message of strings, integers and floats (its arguments' types as given)
struct OscOut {
    std::vector<uint8_t> b;
    std::string tags = ",";
    std::vector<uint8_t> args;
    void str(std::vector<uint8_t>& to, const std::string& s) {
        to.insert(to.end(), s.begin(), s.end());
        do to.push_back(0);
        while (to.size() % 4);
    }
    void u32(uint32_t v) {
        for (int k = 3; k >= 0; --k) args.push_back(uint8_t(v >> (8 * k)));
    }
    OscOut& s(const std::string& v) { return tags += 's', str(args, v.substr(0, 48)), *this; }
    OscOut& i(int32_t v) { return tags += 'i', u32(uint32_t(v)), *this; }
    OscOut& f(float v) {
        uint32_t u;
        std::memcpy(&u, &v, 4);
        return tags += 'f', u32(u), *this;
    }
    std::vector<uint8_t> done(const std::string& address) {
        std::vector<uint8_t> out;
        str(out, address);
        str(out, tags);
        out.insert(out.end(), args.begin(), args.end());
        return out;
    }
};
} // namespace

std::vector<uint8_t> oscAvatarReply(const std::string& avatar, V3 eyes, const std::vector<OscAvatarBone>& bones) {
    std::vector<uint8_t> bundle = {'#', 'b', 'u', 'n', 'd', 'l', 'e', 0, 0, 0, 0, 0, 0, 0, 0, 1};   // (time tag: now)
    auto add = [&](const std::vector<uint8_t>& m) {
        const uint32_t n = uint32_t(m.size());
        for (int k = 3; k >= 0; --k) bundle.push_back(uint8_t(n >> (8 * k)));
        bundle.insert(bundle.end(), m.begin(), m.end());
    };
    const size_t n = std::min(bones.size(), MAX_REPLY_BONES);
    add(OscOut().s(avatar).i(int32_t(n)).f(eyes.x).f(eyes.y).f(eyes.z).done("/spatia/avatar"));
    for (size_t k = 0; k < n; ++k) {
        const OscAvatarBone& b = bones[k];
        add(OscOut().s(b.name).s(b.parent).s(b.humanoid).f(b.head.x).f(b.head.y).f(b.head.z).f(b.tail.x).f(b.tail.y).f(b.tail.z)
                .done("/spatia/avatar/bone"));
    }
    return bundle;
}

bool BodyTracking::apply(const OscMessage& m, double now) {
    static const std::string BONE = "/spatia/body/bone";
    if (m.address == "/spatia/body/clear") {
        bones.clear(), hips = -1;
        return true;
    }
    if (m.address == "/spatia/body/hips") {
        if (m.args.empty()) return false;
        const float h = m.args[0].number();
        if (!std::isfinite(h)) return false;
        hips = std::fmin(std::fmax(h, 0.0f), 1.25f), hipsAt = now;
        return true;
    }
    if (m.address.compare(0, BONE.size(), BONE) != 0) return false;
    std::string name;
    size_t first = 0;
    if (m.address.size() > BONE.size() + 1 && m.address[BONE.size()] == '/') name = m.address.substr(BONE.size() + 1);
    else if (m.address.size() == BONE.size() && !m.args.empty() && m.args[0].type == 's') name = m.args[0].s, first = 1;
    else return false;
    if (name.empty() || name.size() > 128 || m.args.size() < first + 4) return false;
    for (size_t k = first; k < first + 4; ++k)
        if (m.args[k].type != 'f' && m.args[k].type != 'i') return false;
    if (bones.size() >= 256 && !bones.count(name)) return false;   // (a sender gone mad: no more names)
    bones[name] = {normalized({m.args[first].f, m.args[first + 1].f, m.args[first + 2].f, m.args[first + 3].f}), now};
    return true;
}

void BodyTracking::dropStale(double now) {
    for (auto it = bones.begin(); it != bones.end();) it = now - it->second.at > STALE ? bones.erase(it) : std::next(it);
    if (hips >= 0 && now - hipsAt > STALE) hips = -1;
}

OscReceiver::~OscReceiver() { stop(); }

bool OscReceiver::start(uint16_t port, bool lan, std::string& error) {
    stop();
    sock::startup();
    const int fd = int(::socket(AF_INET, SOCK_DGRAM, 0));
    if (fd < 0) {
        error = sock::errorText(sock::lastError());
        return false;
    }
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(lan ? INADDR_ANY : INADDR_LOOPBACK);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        error = "port " + std::to_string(port) + ": " + sock::errorText(sock::lastError());
        sock::closeSocket(fd);
        return false;
    }
    socklen_t al = sizeof a;
    getsockname(fd, reinterpret_cast<sockaddr*>(&a), &al);
    sock::setNonBlocking(fd);
    fd_ = fd, port_ = ntohs(a.sin_port), lan_ = lan;
    return true;
}

bool OscReceiver::send(uint32_t ip, uint16_t port, const std::vector<uint8_t>& packet) {
    if (fd_ < 0 || !ip || !port || packet.empty()) return false;
    sockaddr_in to{};
    to.sin_family = AF_INET, to.sin_addr.s_addr = ip, to.sin_port = port;
    return ::sendto(fd_, reinterpret_cast<const char*>(packet.data()), int(packet.size()), 0, reinterpret_cast<sockaddr*>(&to),
                    sizeof to) == int(packet.size());
}

void OscReceiver::stop() {
    if (fd_ >= 0) sock::closeSocket(fd_);
    fd_ = -1, port_ = 0;
}

std::vector<OscMessage> OscReceiver::poll() {
    std::vector<OscMessage> out;
    if (fd_ < 0) return out;
    uint8_t buf[8192];
    for (int k = 0; k < 512; ++k) {
        sockaddr_in from{};
        socklen_t fl = sizeof from;
        const auto n = ::recvfrom(fd_, reinterpret_cast<char*>(buf), sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &fl);
        if (n <= 0) break;
        char ip[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
        if (lan_ && !privateAddress(ip)) continue;   // (never the internet, whatever a router lets through)
        ++packets_;
        const size_t before = out.size();
        parseOsc(buf, size_t(n), out);
        for (size_t k = before; k < out.size(); ++k) out[k].fromIp = from.sin_addr.s_addr, out[k].fromPort = from.sin_port;
    }
    return out;
}

} // namespace spatia
