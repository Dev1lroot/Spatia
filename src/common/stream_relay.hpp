#pragma once
// What runs on the host's own computer (a film's server, OBS, any web page on its localhost), watched by the players:
// a browser screen whose address is host://<port>/<path>. Each player's browser opens it through a door of the
// player's own game (StreamDoor, on their loopback); every connection made to it becomes one more connection to the
// host, on the port the session itself uses, which the host joins to its own 127.0.0.1:<port>. So nothing but the
// session's port need be reachable, and voices and poses never wait behind a film.
//
// The host lets through only who is in the session (each player is given a token on joining: Msg::StreamToken), and
// only ports a screen that is up now shows, put there by its admin: Host::streamPort.
#include <atomic>
#include <cstdint>
#include <functional>
#include <list>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace spatia {

// host://8080/live -> 8080 and "/live"; false: not such an address
bool parseStreamUrl(const std::string& url, uint16_t& port, std::string& path);
bool isStreamUrl(const std::string& url);
// "localhost:8080/live", "http://127.0.0.1:8080" as typed by the one who hosts -> host://8080/live ("" if it isn't one)
std::string localToStreamUrl(const std::string& typed);

// pairs of sockets, what comes from one sent on to the other, on a thread of its own (started with the first pair)
class StreamRelay {
public:
    ~StreamRelay();
    // both are the relay's to close from here on. toB: sent to b before what a says; b may still be connecting
    // (non-blocking); awaitReady: b answers with a frame of the session's (Msg::StreamReady) first, taken out
    void add(int a, int b, uint32_t who, uint16_t port, std::vector<uint8_t> toB = {}, bool awaitReady = false);
    void closeWhere(const std::function<bool(uint32_t who, uint16_t port)>& gone);
    size_t count() const;
    size_t countOf(uint32_t who) const;
    void stop();

private:
    struct Pair {
        int a = -1, b = -1;
        uint32_t who = 0;
        uint16_t port = 0;
        std::vector<uint8_t> toA, toB, head;
        bool connecting = false, await = false, aDone = false, bDone = false, aShut = false, bShut = false, dead = false;
        double since = 0;
    };
    void run();
    void step(Pair& p, short ea, short eb);
    mutable std::mutex mu_;
    std::list<Pair> pairs_;
    std::thread thread_;
    std::atomic<bool> quit_{false};
};

// a non-blocking connection begun to an IPv4 address (network order); -1 if it can't be
int beginConnect(uint32_t addr, uint16_t port);

// a player's door to one of the host's ports: http://127.0.0.1:<port()>/ is the host's 127.0.0.1:<that port>
class StreamDoor {
public:
    StreamDoor(uint32_t hostAddr, uint16_t hostPort, uint16_t streamPort, const std::vector<uint8_t>& token);
    ~StreamDoor();
    uint16_t port() const { return port_; }   // (0: it couldn't be opened)
    uint16_t streamPort() const { return stream_; }

private:
    void run();
    uint32_t addr_;
    uint16_t hostPort_, stream_, port_ = 0;
    std::vector<uint8_t> hello_;
    int fd_ = -1;
    StreamRelay relay_;
    std::thread thread_;
    std::atomic<bool> quit_{false};
};

} // namespace spatia
