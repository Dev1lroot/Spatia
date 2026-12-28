#pragma once
// A player's side of a session with a host (no drawing here: the game shows what this knows; the tests drive it as
// a player). It joins (the character's signature, the password proved), says what avatar it brings, places props,
// sends where its head and hands are and its voice; it keeps who else is here, their avatars and poses, the props,
// and fetches the models it hasn't got (by hash, into the asset cache) and sends those the host asks for.
#include "common/avatar_seal.hpp"
#include "common/net.hpp"
#include "common/store.hpp"
#include "common/types.hpp"
#include "common/stream_relay.hpp"
#include "common/world_scripts.hpp"
#include "engine/identity.hpp"
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace spatia {

class Session {
public:
    enum class State { Idle, Connecting, Joined, Closed };
    struct Peer {
        uint32_t id = 0;
        std::string name, uuid;
        std::string avatarHash;   // "" default
        ModelStats avatarStats;   // (a protected one's: counted here, once opened)
        bool avatarSealed = false;     // protected: shown only if they gave us its key (Session::avatarKey)
        PublicKey key{}, box{};        // their character's, and what keys are sent to them with
        bool hasBox = false, seesMine = false;   // (seesMine: given the key to our protected avatar)
        bool seesStream = false;       // (given the key to its stream instead)
        bool streams = false;          // they gave us the key to theirs
        seal::Key streamKey{};
        bool posed = false;
        Pose pose, shown;         // the latest, and where it is drawn (eased towards the latest)
        double heardAt = -1;      // (voice)
        std::vector<uint8_t> params;   // their avatar's toggles and sliders (as they sent them)
        float heightCm = 0;            // how tall their avatar is shown (the host's word; 0 not yet told)
    };
    struct Prop {
        uint32_t id = 0, owner = 0;
        std::string hash;
        ModelStats stats;
        Transform xf;
        bool refused = false;             // (taken in hand, and the host put it back: let go of it)
        uint32_t holder = 0;
        // its physics as the host has it (its prop.json's, or the phys wand's): others land on it and players bump
        // into it when it collides
        float mass = 1, friction = 0.5f, bounce = 0.2f;
        bool gravity = false, collide = false;
        // how it moves on its own (the host's physics, or another's hand), and where it is drawn: smoothed towards
        // where it is now, a little ahead by its speed (Session::smooth)
        V3 vel, spin;
        double movedAt = 0;
        Transform shown;
        bool shownSet = false;
    };
    void smooth(double now, double dt);   // (each frame: props drawn where they are going)
    // a line drawn in the air with a pen (the host's, by its id; ours too, once the host has it)
    struct Stroke {
        uint32_t pen = 0, author = 0, key = 0, rgba = 0xffffffff;
        float width = 0.006f;
        bool wall = false;               // (painted on a wall: normals, one a point)
        std::vector<V3> pts, normals;
    };
    struct Event {
        enum Kind { Chat, Info, Error } kind;
        std::string text;
        uint32_t from = 0;
    };

    Session();
    ~Session();
    // starts joining (connects now: a few seconds at most); false and why if it couldn't reach the host
    bool connect(const std::string& host, uint16_t port, const std::string& name, const std::string& keyPath,
                 const std::string& password, std::string& error);
    void close();
    void reset();   // closed, and everything about the last session forgotten
    void tick(double now);
    State state() const { return state_; }
    // what runs on the host's computer (a screen at host://<port>/...), as an address this computer's browsers open
    // ("" none, or not joined); and an address back to what the screen says
    std::string streamAddress(const std::string& url);
    std::string streamOrigin(const std::string& url) const;   // ("http://127.0.0.1:<door>": what of it is the stream's)
    std::string closedWhy;          // why it ended (refused, kicked, the host gone)

    uint32_t myId = 0;
    std::string myUuid;
    std::string serverName;
    Policy policy;
    std::string levelHash;          // "" the flat world
    uint64_t levelSize = 0;
    std::map<uint32_t, Peer> peers;
    std::map<uint32_t, Prop> props;
    std::map<uint32_t, Screen> screens;   // the shared ones (everyone's)
    std::map<uint32_t, Stroke> strokes;   // pens' lines
    uint32_t strokesRevision = 0;         // (changed whenever they are: the game makes their mesh again)
    std::vector<std::pair<uint32_t, EntityPose>> worldPoses;   // the world's entities moved (taken by the game)
    struct PropPose {
        uint32_t prop = 0, entity = 0;
        EntityPose pose;
    };
    std::vector<PropPose> propPoses;                           // props' entities moved (taken by the game)
    std::deque<Event> events;       // (taken by the game: chat, rejections)
    std::string myAvatarHash;       // what we offered ("" default)
    std::string avatarProblem;      // why the host turned our avatar down ("" it didn't)

    // what we bring (the bytes kept, to send when the host asks)
    // (empty: the default; protect: sealed under a new key, given only to those mayShow says may see it)
    void offerAvatar(const std::vector<uint8_t>& forma, bool protect = false, bool stream = false);   // (stream: the rest get the key to what sendStream sends)
    std::function<bool(const std::string& uuid)> mayShow;   // (none: everyone here)
    void shareAvatar();                                     // the key, to those who may have it now and haven't
    bool avatarProtected() const { return mySealed_; }
    // our avatar as those who don't get it see it (common/avatar_stream; sealed with myStreamKey): to these players;
    // whole: never left out for a slow line. False: not sent, ours is slow now
    bool sendStream(const std::vector<uint32_t>& to, const std::vector<uint8_t>& sealed, bool whole);
    void askStream(uint32_t of);
    const seal::Key& myStreamKey() const { return myStreamKey_; }
    const PublicKey& myKey() const { return id_.publicKey(); }
    size_t queued() const { return conn_ ? conn_->queuedBytes() : 0; }
    std::function<void(uint32_t from, std::vector<uint8_t>&& sealed)> onStream;
    std::function<void(uint32_t from)> onStreamAsk;
    // another's avatar as it may be shown: its name for the game's own caches ("" the default: theirs, or a protected
    // one not opened, not for us, or over the host's limits), why not ("" no reason), its bytes, how far along it is
    std::string avatarKey(const Peer& p) const;
    std::string avatarWhyNot(const Peer& p) const;
    bool avatarBytes(const Peer& p, std::vector<uint8_t>& out) const;
    float avatarProgress(const Peer& p) const;
    uint32_t placeProp(const std::vector<uint8_t>& forma, const Transform& xf);   // the request's number
    void moveProp(uint32_t id, const Transform& xf, int hand);   // hand 0: let go, 1 left, 2 right
    void removeProp(uint32_t id);
    void setPropPhysics(uint32_t id, float mass, bool gravity, bool collide, float friction, float bounce);   // (the phys wand in hand)
    void sendPose(const Pose& p);
    void sendVoice(const std::vector<uint8_t>& opus);
    void chat(const std::string& text);
    void block(const std::string& uuid, bool on);           // (the PeerBook keeps it; this tells the host)
    void sendParams(const std::vector<uint8_t>& params);    // our avatar's toggles and sliders
    void placeScreen(const Screen& sc);                     // for everyone
    void updateScreen(const Screen& sc);
    void removeScreen(uint32_t id);
    void worldUse(int entity);
    // a pen in hand (its prop id): points added to our stroke `key` (a number of ours, new for each line), and
    // strokes rubbed out (all: every one drawn with it)
    void drawStroke(uint32_t pen, uint32_t key, uint32_t rgba, float width, const std::vector<V3>& pts, const std::vector<V3>& normals = {});   // (normals: on a wall)
    void eraseStrokes(uint32_t pen, const std::vector<uint32_t>& ids, bool all);
    void propUse(uint32_t prop, int entity);   // a .prop's button pressed
    void setHeight(float cm);                  // how tall I want my avatar (0: as made); the host answers with myHeightCm
    float myHeightCm = 0;                      // (the host's word on mine; 0 not yet told)
    void worldTouch(int entity, bool on);

    // models: have it (in the asset cache) or ask for it; how far along a download is (0..1, 1 had)
    bool want(const std::string& hash);
    float progress(const std::string& hash) const;
    std::function<void(uint32_t from, const std::vector<uint8_t>& opus)> onVoice;
    std::function<void(const std::string& hash)> onAsset;   // a model just arrived

private:
    void handle(const Packet& pk, double now);
    void sendBlocks();

    std::unique_ptr<Connection> conn_;
    State state_ = State::Idle;
    Identity id_;
    std::string name_, password_;
    std::map<std::string, std::vector<uint8_t>> mine_;      // our models, by hash: sent when asked (a protected avatar: sealed)
    std::set<std::string> placed_;                          // (those we placed as props)
    std::string serverId_;
    seal::BoxKey box_;
    seal::Key myKey_{};                                     // (our protected avatar's)
    bool mySealed_ = false, myStreams_ = false;
    seal::Key myStreamKey_{};
    float myMadeCm_ = 0;
    // others' protected avatars, by player and by the sealed bytes' hash: the key they gave us, then the avatar opened.
    // Only ever in memory
    struct Opened {
        bool ok = false;
        std::vector<uint8_t> bytes;
        ModelStats stats;
        std::string error;
    };
    struct Theirs {
        seal::Key key{};
        std::future<Opened> opening;
        bool begun = false, done = false;
        Opened avatar;
    };
    std::map<uint32_t, std::map<std::string, Theirs>> theirs_;
    const Theirs* theirsOf(const Peer& p) const;
    void fetchSealed(const Peer& p);
    void openSealed(const std::string& hash, const std::vector<uint8_t>& sealed);
    void pollSealed();
    void sendOffer();
    struct Upload {
        std::string hash;
        uint64_t offset = 0;
    };
    std::deque<Upload> uploads_;
    struct Download {
        uint64_t total = 0;
        std::vector<uint8_t> data;
        bool asked = false;
        // all here: checked against its name and written on a thread (a big one took a fifth of a second)
        struct Checked { bool ok = false, sealed = false; std::vector<uint8_t> bytes; };   // (bytes: a sealed one's)
        std::future<Checked> checking;
    };
    void pollDownloads();
    std::map<std::string, Download> downloads_;
    std::set<std::string> missing_;                         // the host said it hasn't got them
    uint32_t nextRequest_ = 1;
    std::map<uint32_t, Transform> pendingProps_;
    std::vector<uint8_t> streamToken_;
    std::map<uint16_t, std::unique_ptr<StreamDoor>> doors_;   // (by the host's port)
    double lastHeard_ = 0, lastSent_ = 0, now_ = 0;
    Pose lastPose_;
public:
    std::vector<std::string> blockList;                     // (set before connect: told to the host on joining)
};

} // namespace spatia
