#pragma once
// The host: the one machine everyone in a session talks to. It runs inside the game of the player who hosts (a
// singleplayer game is a host that listens only on this machine) or on its own (spatia-server).
//
// What it does:
//   * lets players in: the right version, the password (proved, never sent: identity.hpp passwordProof), a signature
//     (the character's Ed25519 key: the same name from another key is another player), not banned, not full
//   * takes each player's avatar and the props they place only if its policy allows them: it has the model's bytes
//     sent to it, checks they are what was named (SHA-256), counts what the model costs itself (triangles, size, file
//     size, shaders) and only then shows it to everyone; a policy changed later is applied to what is there already
//   * hands every model to whoever asks for it (only those in use: the level, avatars, props)
//   * passes on where everyone is (their head and hands), their voice and their chat, except between two players of
//     whom one blocked the other: those two are never told about each other (nor each other's props)
//   * kicks and bans (by signature: a ban holds whatever name they come back with)
#include "common/net.hpp"
#include "common/store.hpp"
#include "common/stream_relay.hpp"
#include "common/types.hpp"
#include "common/world_scripts.hpp"
#include "common/ground.hpp"
#include "common/prop.hpp"
#include "common/level_shape.hpp"
#include "server/physics.hpp"
#include "engine/identity.hpp"
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <tuple>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace spatia {

class Host {
public:
    struct PeerInfo {
        uint32_t id;
        std::string name, uuid, address, avatarHash;
        ModelStats avatar;
        bool sealed = false;   // (protected: only its size known)
        int props = 0;
        bool admin = false;
        Abilities abilities;   // (what they may do now: the admin's, unlimited)
    };
    struct PropInfo {
        uint32_t id, owner;
        std::string hash;
        ModelStats stats;
        Transform xf;
    };

    Host();
    ~Host();
    // bindAddr "127.0.0.1": only this machine (singleplayer); port 0: any free one
    bool start(const HostConfig& cfg, std::string& error, const std::string& bindAddr = "0.0.0.0");
    void stop();
    bool running() const { return listener_.isOpen(); }
    void tick(double now);
    uint16_t port() const { return listener_.port(); }
    const Policy& policy() const { return cfg_.policy; }
    const HostConfig& config() const { return cfg_; }

    // ---- the admin's (the hosting player's menu, or the server's console) ----
    void setPolicy(const Policy& p);
    void setPassword(const std::string& pw);
    // a world's game rules, as the admin confirmed them, for everyone there (common/game_rules)
    void setRules(const GameRules& confirmed, const GameRules& asked);
    // the world changed for everyone there ("" the flat world); false (and nothing changed) if it can't be read
    bool setLevel(const std::string& path, std::string& error);
    bool kick(uint32_t id, const std::string& reason);
    bool ban(uint32_t id, const std::string& reason);
    bool unban(const std::string& uuid);
    const BanList& bans() const { return bans_; }
    bool removeProp(uint32_t propId);
    bool removeScreen(uint32_t screenId);
    std::vector<Screen> screens() const;
    void clearProps(uint32_t owner);              // (0: everyone's)
    void say(const std::string& text);            // chat from the host
    std::vector<PeerInfo> peers() const;
    std::vector<PropInfo> props() const;
    // what the admin puts in this world kept in this folder between runs (server/keep.cpp: a player's home); set before
    // they come in
    void keepIn(const std::string& dir);
    // the player with this signature is the admin (the hosting player): they may remove anyone's props
    void setAdmin(const std::string& uuid) { adminUuid_ = uuid; }
    // what each player may do (by signature): as set for them, else the defaults; the admin anything. Changed: applied
    // at once to what they have up (Host::recheck), and they are told (their policy)
    Abilities abilitiesOf(const std::string& uuid) const;
    Policy policyFor(const std::string& uuid) const;   // (the world's, their abilities in it)
    void setDefaultAbilities(const Abilities& a);
    void setAbilities(const std::string& uuid, const std::string& name, const Abilities& a);
    void forgetAbilities(const std::string& uuid);     // (back to the defaults)

    std::function<void(const std::string&)> log;  // what happens (joins, kicks, refusals ...)
    std::string assetsDir;                        // (where the default avatar is: its height; "" = the built-in one's)
    std::string bansFile;                         // ("" = the data folder's bans.json; tests use their own)

private:
    struct Upload {
        uint64_t total = 0;
        std::vector<uint8_t> data;
        bool sealed = false;   // (a protected avatar)
    };
    struct Send {
        std::string hash;
        std::vector<uint8_t> data;
        uint64_t offset = 0;
    };
    struct PendingProp {
        uint32_t request;
        std::string hash;
        uint64_t size;
        Transform xf;
    };
    struct Peer {
        uint32_t id = 0;
        std::unique_ptr<Connection> conn;
        std::string address;
        enum Stage { Greeting, Challenged, Joined } stage = Greeting;
        std::vector<uint8_t> nonce;
        std::string name, uuid;
        PublicKey key{};
        std::string avatarHash;                    // "" the default
        ModelStats avatarStats;
        bool avatarSealed = false;                 // (protected: avatarStats has its size and the height they said)
        float wantCm = 0, heightCm = 0;            // the height asked for (0: as made), and the one shown
        std::string wantedAvatar;                  // offered, being sent
        bool wantedSealed = false;
        double streamBudget = 0, streamAt = 0;     // (bytes of their avatar's stream they may still send now)
        float wantedMadeCm = 0;
        std::vector<uint8_t> box;                  // their box key and its signature, for others to send them keys
        std::set<std::string> blocks;              // the uuids this one blocked
        bool posed = false;
        Pose pose;
        std::vector<uint8_t> params;               // their avatar's toggles and sliders, passed on as they are
        std::set<int> touching;                    // the world's entities they stand in
        std::map<std::string, Upload> uploads;     // assets coming from them
        std::vector<PendingProp> pendingProps;     // waiting for their asset
        std::deque<Send> sends;                    // assets going to them
        double since = 0, lastHeard = 0;
        std::vector<uint8_t> streamToken;          // (theirs, for the host's streams: Msg::StreamOpen)
        bool closing = false;
    };
    struct Prop {
        uint32_t id = 0, owner = 0;
        std::string hash;
        uint64_t size = 0;
        Transform xf;
        ModelStats stats;
        uint32_t holder = 0;
        // a .prop's: what it is (its physics), its scripts running here; how it moves when let go
        PropConfig cfg;
        std::shared_ptr<WorldScripts> scripts;
        V3 vel, spin;                  // (how it moves on its own: the physics')
        V3 lastPos, prevPos;           // (where the hand had it last, and before: how fast it was thrown, and spun)
        spatia::Quat lastRot, prevRot;
        double lastAt = -1, prevAt = -1;
    };
    // the physics (server/physics): one world for everyone, stepped here; what moved goes out 30 times a second
    std::unique_ptr<Physics> phys_;
    std::vector<LevelPart> levelParts_;
    std::map<uint32_t, bool> statesDue_;   // (moved since sent; true: come to rest)
    double statesAt_ = 0;
    void physicsLevel(const Files& files, Model&& full);
    void physicsProp(const Prop& pr, V3 vel = {}, V3 spin = {});
    void sendStates();
public:
    Physics* physics() { return phys_.get(); }
private:
    bool loadLevel(const std::string& path, std::string& error);
    void stepProps(double now, double dt);
    void sizeAvatar(Peer& p, bool tell);           // its height within the limits; everyone told when it changed
    float madeCm(const Peer& p) const;
    float defaultMadeCm_ = 170;
    void sendPropPoses(Peer* to, const Prop& pr, const std::set<int>& which);
    void sendPropMoved(const Prop& pr);

    void accept(double now);
    void handle(Peer& p, const Packet& pk, double now);
    void onHello(Peer& p, Reader& r);
    void onAuth(Peer& p, Reader& r, double now);
    void onAvatarOffer(Peer& p, Reader& r);
    void onAssetChunk(Peer& p, Reader& r);
    void onPropPlace(Peer& p, Reader& r);
    void assetArrived(Peer& p, const std::string& hash);
    bool statsOf(const std::string& hash, ModelStats& out, std::string& error);
    void setAvatar(Peer& p, const std::string& hash, const ModelStats& s, bool sealed = false);
    // protected avatars, as they came: only in memory, only while someone wears them
    std::map<std::string, std::vector<uint8_t>> sealed_;
    void sealedArrived(Peer& p, const std::string& hash);
    void forgetSealed();
    void sendBox(Peer& to, const Peer& who);
    void onBoxKey(Peer& p, Reader& r);
    void onAvatarKey(Peer& p, Reader& r);
    void onAvatarStream(Peer& p, Reader& r, double now);
    void onAvatarStreamAsk(Peer& p, Reader& r);
    void spawnProp(Peer& p, const PendingProp& pp, const ModelStats& s);
    void refuse(Peer& p, const std::string& why);
    void drop(Peer& p, Msg type, const std::string& why);
    bool sees(const Peer& a, const Peer& b) const;   // neither blocked the other
    void introduce(Peer& to, const Peer& who);       // PeerJoin, its avatar, its pose, its props
    void hideFrom(Peer& to, const Peer& who);        // PeerLeave, its props gone
    void sendProp(Peer& to, const Prop& pr);
    void sendPhysics(Peer* to, const Prop& pr);   // (to null: all who see its owner)
    void sendPolicy(Peer& p);
    Abilities ownerAbilities(uint32_t owner) const;
    void toAll(Msg t, const Writer& w, const Peer* about = nullptr, const Peer* except = nullptr);   // (about: only those who see them)
    bool inUse(const std::string& hash) const;
    void recheck();
    void leave(Peer& p);
    Peer* find(uint32_t id);
    const Peer* find(uint32_t id) const;
    Peer* findUuid(const std::string& uuid);

    HostConfig cfg_;
    Listener listener_;
    LanAnnouncer lan_;
    double lanAt_ = 0;
    std::string serverId_;
    std::string levelHash_;
    uint64_t levelSize_ = 0;
    std::vector<std::unique_ptr<Peer>> peers_;
    std::map<uint32_t, Prop> props_;
    std::map<uint32_t, Screen> screens_;
    std::unique_ptr<WorldScripts> world_;          // the level's entities and scripts (a .world or a .forma with entities)
    double lastTick_ = -1;
    double propTick_ = -1;
    void sendWorldPoses(Peer* to, const std::set<int>& which);
public:
    const std::vector<std::string>* worldErrors() const { return world_ ? &world_->errors : nullptr; }
private:
    uint32_t nextScreen_ = 1;
    void sendScreen(Peer& to, const Screen& sc);
    // a world's own things (world.json "screens" and "pens": common/world_extras), put up with it, owned by no one
    std::set<uint32_t> worldScreens_, worldProps_;
    void placeWorldThings();
    void clearWorldThings();
    // streams from this computer (common/stream_relay)
    StreamRelay relay_;
    void onStreamOpen(Peer& p, Reader& r);
    void checkStreams();                           // (those whose player or screen is gone: closed)
    // pens' strokes: lines drawn in the air, or on a wall, with a pen prop, kept while the pen is
    struct Stroke {
        uint32_t id = 0, pen = 0, author = 0, key = 0, rgba = 0;
        float width = 0.006f;
        bool wall = false;             // (painted on a wall: normals, one a point)
        std::vector<V3> pts, normals;
    };
    std::map<uint32_t, Stroke> strokes_;
    std::map<std::tuple<uint32_t, uint32_t, uint32_t>, uint32_t> strokeOf_;   // (pen, author, their number) -> id
    uint32_t nextStroke_ = 1;
    size_t strokePoints_ = 0;
    struct Kept {
        struct Thing {
            std::string hash;
            Transform xf;
            PropConfig cfg;
        };
        std::vector<Thing> props;
        std::vector<Stroke> strokes;   // (pen: its place in props)
        std::vector<Screen> screens;
    };
    std::string keepDir_;
    bool keptBack_ = false;            // (brought back: from here on what is there is kept)
    uint64_t keptHash_ = 0;
    double keepAt_ = 0;
    std::future<bool> keeping_;
    void gatherKept(const Peer& admin, Kept& k) const;
    void keepTick(double now, bool last = false);
    void bringKept(Peer& admin);
    void onStrokeDraw(Peer& p, Reader& r);
    void onStrokeErase(Peer& p, Reader& r);
    void sendStroke(Peer* to, const Stroke& s, uint32_t first);   // (to null: all who see its pen's owner and its author)
    void eraseStrokes(const std::vector<uint32_t>& ids);
public:
    // limits: points a stroke, a pen, the host
    static constexpr size_t MAX_STROKE_POINTS = 4096, MAX_PEN_POINTS = 15000, MAX_ALL_POINTS = 60000;
    size_t strokeCount() const { return strokes_.size(); }
    // may players watch this port of this computer: a screen up now shows it (host://port/...). Only the admin (or the
    // server's console: setScreenUrl) can put such an address on one
    bool streamPort(uint16_t port) const;
    size_t streamCount() const { return relay_.count(); }
    bool setScreenUrl(uint32_t screenId, const std::string& url);
private:
    BanList bans_;
    std::map<std::string, ModelStats> statsCache_;
    std::string adminUuid_;
    uint32_t nextId_ = 1, nextProp_ = 1;
};

} // namespace spatia
