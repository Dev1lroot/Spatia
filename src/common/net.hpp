#pragma once
// The wire: non-blocking TCP, each message a frame (u32 length, u8 type, its body), as Strata's (common/net.cpp came
// from there). What the messages are and what is in them: Msg below; how a session goes: docs/protocol.md.
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace spatia {

constexpr uint32_t PROTOCOL_VERSION = 17;   // (17: the Magnet. 16: protected avatars. 15: strokes on walls; streams from the host's computer. 14: the host's physics: PropStates, friction and bounce in PropPhysics. 13: each player's own abilities in their policy, the phys wand, PropPhysics. 12: the editor in the policy. 11: pens' strokes; mirrors, browsers and pens in the policy. 2: visemes and fingers in poses; avatar params; screens. 3: world scripts. 4: props' scripts and physics. 5: avatars' heights. 6: the world changed. 7: tracked fingers in poses. 8: screens pinned and locked. 9: poses' postures. 10: body trackers in poses)
constexpr uint16_t DEFAULT_PORT = 27770;
constexpr uint16_t LAN_DISCOVERY_PORT = 27771;
constexpr size_t ASSET_CHUNK = 256 * 1024;   // an asset (an avatar, a prop, the level) goes in pieces this big
constexpr size_t MAX_NAME = 32;

enum class Msg : uint8_t {
    // ---- joining ----
    Hello = 1,      // C->S  u32 version, str name, 32 bytes public key (the character's signature)
    Challenge,      // S->C  32 bytes nonce, str server id, u8 needs a password
    Auth,           // C->S  64 bytes Ed25519 signature over authMessage(server id, nonce, name, key),
                    //       32 bytes password proof (passwordProof(nonce, password); zeros without one)
    Welcome,        // S->C  u32 your id, str server name, Policy, str level hash ("" = the flat world), u64 its size
    Refused,        // S->C  str why (then the host closes): a wrong password, banned, full, an old version ...
    Kicked,         // S->C  str why
    PolicyUpdate,   // S->C  Policy (the host changed its limits)
    // ---- who is here ----
    PeerJoin,       // S->C  u32 id, str name, str uuid, 32 bytes key
    PeerLeave,      // S->C  u32 id (gone, or hidden from you: one of you blocked the other)
    // ---- assets (avatars, props, the level), by the SHA-256 of their bytes ----
    AssetWanted,    // S->C  str hash: send it (it is not on the host yet)
    AssetRequest,   // C->S  str hash: send it to me
    AssetChunk,     // both  str hash, u64 total size, u64 offset, bytes (ASSET_CHUNK at most)
    AssetMissing,   // S->C  str hash: the host does not have it (no longer)
    // ---- avatars ----
    AvatarOffer,    // C->S  str hash ("" = the default avatar), u64 size, u8 protected (sealed: common/avatar_seal), f32 cm as made (a protected one's)
    AvatarSet,      // S->C  u32 id, str hash ("" = the default), u64 size, ModelStats (the host's own count), u8 protected
                    //       (then the host can't count: only its size and its height as said; each player counts it)
    AvatarRejected, // S->C  str why (yours: you are shown with the default avatar)
    // ---- being there ----
    Pose,           // C->S  Pose
    PeerPose,       // S->C  u32 id, Pose
    Voice,          // C->S  bytes (an Opus packet)
    PeerVoice,      // S->C  u32 id, bytes
    Chat,           // C->S  str
    PeerChat,       // S->C  u32 id (0 = the host), str
    // ---- props: models players bring and place ----
    PropPlace,      // C->S  u32 your request number, str hash, u64 size, Transform
    PropSpawn,      // S->C  u32 prop id, u32 owner, str hash, u64 size, Transform, ModelStats
    PropRejected,   // S->C  u32 request number, str why
    PropMove,       // C->S  u32 prop id, Transform, u32 held (0: let go; else the hand: 1 left, 2 right)
    PropMoved,      // S->C  u32 prop id, Transform, u32 holder (player id, 0 none)
    PropRemove,     // C->S  u32 prop id (yours; the admin's: any)
    PropGone,       // S->C  u32 prop id
    // ---- between players ----
    Block,          // C->S  str uuid, u8 on: you and they no longer see or hear each other (on), or again (off)
    // ---- the avatar's own menu (its toggles and sliders), passed on as it is ----
    AvatarParams,   // C->S  bytes (u64 toggles on, a bit each; u8 n, n sliders 0..255): 256 bytes at most
    PeerParams,     // S->C  u32 id, bytes (as AvatarParams)
    // ---- floating screens for everyone: mirrors, browsers ----
    ScreenPlace,    // C->S  u32 your request number, Screen (writeScreen)
    ScreenSpawn,    // S->C  u32 id, u32 owner, Screen
    ScreenRejected, // S->C  u32 request number, str why
    ScreenUpdate,   // C->S  u32 id, Screen (yours, or the admin's: any)
    ScreenMoved,    // S->C  u32 id, Screen
    ScreenRemove,   // C->S  u32 id
    ScreenGone,     // S->C  u32 id
    // ---- the world's entities (Forma's doors, buttons, actors; the host runs their scripts) ----
    WorldPoses,     // S->C  u32 n, n x (u32 entity, i16 state a, i16 state b, f32 t): where each is between two of its states
    WorldUse,       // C->S  u32 entity: pressed (E, or the trigger)
    WorldTouch,     // C->S  u32 entity, u8 on: walked into it (or out)
    PropPoses,      // S->C  u32 prop id, u32 n, n x (u32 entity, i16 a, i16 b, f32 t): a .prop's entities moved
    PropUse,        // C->S  u32 prop id, u32 entity: pressed
    AvatarHeight,   // C->S  f32 cm: how tall the player wants their avatar (0: as made)
    PeerHeight,     // S->C  u32 id, f32 cm: how tall that avatar is shown (the host's limits applied; to its player too)
    LevelChange,    // S->C  str level hash ("" = the flat world), u64 its size: the admin changed the world
    // ---- 3D pens (props with "pen": true): lines drawn in the air with the one in hand ----
    StrokeDraw,     // C->S  u32 pen prop id, u32 your stroke number, u32 rgba, f32 width, u8 on a wall, u16 n, n x V3
                    //       (on a wall: each followed by the wall's normal there, V3): points added to it
    StrokeGrow,     // S->C  u32 stroke id, u32 pen, u32 author, u32 their stroke number, u32 rgba, f32 width, u8 on a wall, u32 first, u16 n, n x V3 (as above)
    StrokeErase,    // C->S  u32 pen (in hand), u8 all (1: every stroke drawn with it), u16 n, n x u32 stroke ids (touched by its back)
    StrokeGone,     // S->C  u16 n, n x u32 stroke ids
    // ---- the phys wand (a prop with "wand": true): a prop made to fall, weigh and collide ----
    PropPhysics,    // C->S  u32 prop id, f32 mass, u8 flags (1 gravity, 2 collision), f32 friction, f32 bounce: set with
                    //       the wand in hand
                    // S->C  the same: how it is now (after each PropSpawn, and when set)
    // ---- the host's physics (server/physics) ----
    PropStates,     // S->C  u16 n, n x (u32 prop id, transform, V3 velocity (m/s), V3 spin (rad/s, about each axis)):
                    //       the props that move on their own, as the host has them, 30 times a second; at rest: 0, 0
    // ---- what runs on the host's computer, watched by all (common/stream_relay): screens at host://<port>/ ----
    StreamToken,    // S->C  bytes (32): what a player's connections for streams show the host (after Welcome)
    StreamOpen,     // C->S  the first (and only) message of a connection of its own: u32 version, bytes token, u16 port
    StreamReady,    // S->C  nothing: let in; from here on the connection's bytes are that port's (else: closed)
    // ---- protected avatars (common/avatar_seal): their keys, from player to player; the host can't read them ----
    BoxKey,         // C->S  32 bytes X25519 public key, 64 bytes signature over seal::boxMessage (after Welcome, once)
    PeerBox,        // S->C  u32 id, the same
    AvatarKey,      // C->S  u32 to, str hash, bytes (seal::wrap): the key to my protected avatar, for that player ("" for
                    //       the hash: to my avatar's stream, which is all they get)
                    // S->C  u32 from, the same
    // ---- streamed avatars (common/avatar_stream): what those who don't get the model see of it, sealed ----
    AvatarStream,   // C->S  u8 n, n x u32 to, u8 whole (1: not to be left out when a player's line is slow), bytes
                    // S->C  u32 from, bytes
    AvatarStreamAsk,// C->S  u32 of: I haven't got your avatar's surface (or not this one): send it
                    // S->C  u32 from
};

struct Writer {
    std::vector<uint8_t> buf;
    template <class T> void raw(T v) {
        size_t o = buf.size();
        buf.resize(o + sizeof(T));
        std::memcpy(buf.data() + o, &v, sizeof(T));   // little-endian hosts only
    }
    void u8(uint8_t v) { raw(v); }
    void u16(uint16_t v) { raw(v); }
    void u32(uint32_t v) { raw(v); }
    void u64(uint64_t v) { raw(v); }
    void f32(float v) { raw(v); }
    void str(const std::string& s) { u32(uint32_t(s.size())); buf.insert(buf.end(), s.begin(), s.end()); }
    void bytes(const uint8_t* d, size_t n) { u32(uint32_t(n)); buf.insert(buf.end(), d, d + n); }
    void bytes(const std::vector<uint8_t>& b) { bytes(b.data(), b.size()); }
    void fixed(const uint8_t* d, size_t n) { buf.insert(buf.end(), d, d + n); }
};

struct Reader {
    const uint8_t* p;
    size_t n, off = 0;
    bool ok = true;
    Reader(const std::vector<uint8_t>& v) : p(v.data()), n(v.size()) {}
    template <class T> T raw() {
        T v{};
        if (off + sizeof(T) > n) { ok = false; return v; }
        std::memcpy(&v, p + off, sizeof(T));
        off += sizeof(T);
        return v;
    }
    uint8_t u8() { return raw<uint8_t>(); }
    uint16_t u16() { return raw<uint16_t>(); }
    uint32_t u32() { return raw<uint32_t>(); }
    uint64_t u64() { return raw<uint64_t>(); }
    float f32() {   // (never a NaN or an infinity from the wire)
        const float v = raw<float>();
        if (!std::isfinite(v)) { ok = false; return 0; }
        return v;
    }
    std::string str(size_t maxLen = 4096) {
        uint32_t len = u32();
        if (!ok || len > maxLen || off + len > n) { ok = false; return {}; }
        std::string s((const char*)p + off, len);
        off += len;
        return s;
    }
    std::vector<uint8_t> bytes(size_t maxLen) {
        uint32_t len = u32();
        if (!ok || len > maxLen || off + len > n) { ok = false; return {}; }
        std::vector<uint8_t> b(p + off, p + off + len);
        off += len;
        return b;
    }
    bool fixed(uint8_t* out, size_t len) {
        if (off + len > n) { ok = false; return false; }
        std::memcpy(out, p + off, len);
        off += len;
        return true;
    }
    bool done() const { return ok && off == n; }
};

struct Packet {
    Msg type;
    std::vector<uint8_t> data;
};

class Connection {
public:
    Connection() = default;
    explicit Connection(int fd);
    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    // Blocking connect (5 s at most), then switches to non-blocking. Returns false + error.
    bool connectTo(const std::string& host, uint16_t port, std::string& error);

    void send(Msg type, const Writer& w);
    size_t queuedBytes() const { return out_.size(); }
    bool flush();                              // false if connection died
    bool receive(std::vector<Packet>& out);    // false if connection died
    bool isOpen() const { return fd_ >= 0; }
    int fd() const { return fd_; }
    int release();                             // (the socket, no longer this one's)
    std::string peer() const { return peer_; }
    void close();

private:
    int fd_ = -1;
    std::string peer_;
    std::vector<uint8_t> in_, out_;
};

class Listener {
public:
    ~Listener();
    bool listen(const std::string& bindAddr, uint16_t port, std::string& error);
    int accept(std::string& peer);            // -1 if none pending
    uint16_t port() const { return port_; }
    bool isOpen() const { return fd_ >= 0; }
    void close();

private:
    int fd_ = -1;
    uint16_t port_ = 0;
};

// LAN games announce themselves with a UDP broadcast now and then: the host's name and port, and what a player
// choosing one wants to know (the world, how many are there, whether it takes a password, the protocol it speaks).
struct LanGame {
    std::string host, motd, world;
    uint16_t port = 0;
    uint32_t players = 0, most = 0, protocol = 0;
    bool password = false;
    double lastSeen = 0;
};

class LanAnnouncer {
public:
    ~LanAnnouncer();
    void announce(const LanGame& g);   // (its host: known from where it comes)
private:
    int fd_ = -1;
};

std::string lanMessage(const LanGame& g);
bool readLanMessage(const std::string& msg, LanGame& g);   // (false: not one; anyone on the network can send anything)

class LanScanner {
public:
    ~LanScanner();
    bool open();
    void close();
    void poll(std::vector<LanGame>& games, double now);   // adds / refreshes entries; `now`: any monotonic seconds
private:
    int fd_ = -1;
};

} // namespace spatia
