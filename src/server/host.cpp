#include "server/host.hpp"
#include "common/avatar_seal.hpp"
#include "common/model.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include "common/archive.hpp"
#include <nlohmann/json.hpp>
#include "common/world_extras.hpp"
#include "engine/sockets.hpp"

namespace spatia {

namespace {
constexpr double IDLE_TIMEOUT = 30;     // seconds without a word: gone
constexpr double GREET_TIMEOUT = 10;    // to say who they are
constexpr size_t SEND_WINDOW = 1u << 20;   // what may wait unsent to one player before more asset chunks are queued
// avatars' streams: what one player may send a second (each viewer's copy counted), and how much may wait for one player
// before what is only the latest look of someone is left out for them (what must come whole: later)
constexpr double STREAM_RATE = 24e6;
constexpr size_t STREAM_WAIT = 256u << 10, STREAM_WAIT_WHOLE = 8u << 20;
constexpr size_t MAX_UPLOADS = 4;       // assets coming from one player at once
const char* const NO_PROTECTED = "this host doesn't take protected avatars";
}

Host::Host() = default;
Host::~Host() { stop(); }

bool Host::start(const HostConfig& cfg, std::string& error, const std::string& bindAddr) {
    stop();
    cfg_ = cfg;
    bans_.file = bansFile;
    bans_.load();
    serverId_ = toHex(randomBytes(16).data(), 16);
    {   // (the default avatar's height as made: those who wear it are sized from it)
        const float tall = loadDefaultAvatar(assetsDir).stats.size.y;
        if (tall > 0.1f) defaultMadeCm_ = tall * 100;
    }
    phys_ = std::make_unique<Physics>();
    if (!loadLevel(cfg_.level, error)) return false;
    bool open = listener_.listen(bindAddr, cfg_.port, error);
    for (int i = 1; !open && cfg_.portMayMove && i <= 20 && cfg_.port + i <= 65535; ++i) {
        std::string why;   // (the first one's reason is the one told)
        open = listener_.listen(bindAddr, uint16_t(cfg_.port + i), why);
    }
    if (!open) return false;
    placeWorldThings();
    if (log) log("hosting \"" + cfg_.policy.serverName + "\" on port " + std::to_string(port()) + (cfg_.password.empty() ? "" : " (password)"));
    return true;
}

// the level: into the assets, by its hash; what props fall onto; its entities and their scripts (run here)
bool Host::loadLevel(const std::string& path, std::string& error) {
    levelHash_.clear(), levelSize_ = 0;
    world_.reset();
    if (path.empty()) physicsLevel({}, Model());
    if (!path.empty()) {   // the level: into the assets, by its hash
        std::vector<uint8_t> bytes;
        if (!packModelFile(path, bytes, error)) return error = "can't read the level " + path + ": " + error, false;
        Model full;   // (read once: checked, and what props fall onto, the level's floors)
        if (!loadModel(bytes, full, error)) return error = "the level: " + error, false;
        levelHash_ = assets::put(bytes);
        levelSize_ = bytes.size();
        // its entities and scripts: run here, for everyone
        std::map<std::string, std::vector<uint8_t>> files;
        std::string levelName, werr;
        std::vector<uint8_t> levelForma = bytes;
        std::vector<std::pair<std::string, std::string>> scripts;
        if (isPackage(bytes) && readPackage(bytes, files, levelName, werr)) {
            levelForma = files[levelName];
            if (auto wj = files.find("world.json"); wj != files.end()) {
                const auto j = nlohmann::json::parse(wj->second.begin(), wj->second.end(), nullptr, false);
                if (j.is_object() && j.contains("scripts") && j["scripts"].is_array())
                    for (const auto& sj : j["scripts"])
                        if (sj.is_string())
                            if (const auto* d = findIn(files, sj.get<std::string>())) scripts.push_back({sj.get<std::string>(), std::string(d->begin(), d->end())});
            }
        }
        world_ = std::make_unique<WorldScripts>();
        if (!world_->load(levelForma, scripts, werr)) {
            if (!werr.empty() && log) log("the level's scripts: " + werr);
            world_.reset();
        } else if (log) {
            log("the world: " + std::to_string(world_->count()) + " entities, " + std::to_string(scripts.size()) + " world script(s)");
            for (const std::string& e : world_->errors) log("script error: " + e);
        }
        physicsLevel(files, std::move(full));
    }
    return true;
}

// what props meet: the level as it stands (its moving parts apart, each where its entity has it), and its water
void Host::physicsLevel(const Files& files, Model&& full) {
    if (!phys_) return;
    static const WorldEntities none;
    const WorldEntities& ents = world_ ? world_->world() : none;
    phys_->clearParts();
    levelParts_.clear();
    if (full.batches.empty() && ents.entities.empty()) return phys_->setLevel({}, {});   // (the flat world)
    Model shown;
    std::string err;
    std::vector<float> tris;
    if (!staticLevel(ents, files, std::move(full), shown, err) && log) log("the level's physics: " + err);
    solidTriangles(shown, tris);
    if (tris.empty()) tris = {-1e4f, -1e4f, -1e4f, -1e4f, -1e4f, -1e4f + 1, -1e4f + 1, -1e4f, -1e4f};   // (nothing solid: nothing to stand on)
    phys_->setLevel(tris, shown.water);
    levelParts_ = levelParts(ents);
    for (size_t i = 0; i < levelParts_.size(); ++i) {
        std::vector<float> t;
        partTriangles(ents, levelParts_[i], t);
        float m[16];
        partPlacement(ents, levelParts_[i], m);
        phys_->addPart(int(i), t, m);
    }
    if (log) log("physics: the level's " + std::to_string(tris.size() / 9) + " triangles, " + std::to_string(levelParts_.size()) + " moving parts");
}

// a prop into the physics as it is now (its shape read once, by its model's hash)
void Host::physicsProp(const Prop& pr, V3 vel, V3 spin) {
    if (!phys_) return;
    if ((pr.cfg.gravity || pr.cfg.collide) && !phys_->hasShape(pr.hash)) {
        std::vector<uint8_t> bytes;
        Model m;
        std::string err;
        if (!assets::get(pr.hash, bytes) || !loadModel(bytes, m, err)) m = Model();   // (unreadable: a box its size)
        if (m.batches.empty()) {
            ModelBatch b;
            const V3 lo = pr.stats.lo, hi{lo.x + pr.stats.size.x, lo.y + pr.stats.size.y, lo.z + pr.stats.size.z};
            for (int i = 0; i < 8; ++i) {
                ModelVertex v{};
                v.pos[0] = i & 1 ? hi.x : lo.x, v.pos[1] = i & 2 ? hi.y : lo.y, v.pos[2] = i & 4 ? hi.z : lo.z;
                b.verts.push_back(v);
            }
            b.indices = {0, 1, 3, 0, 3, 2, 4, 6, 7, 4, 7, 5, 0, 4, 5, 0, 5, 1, 2, 3, 7, 2, 7, 6, 0, 2, 6, 0, 6, 4, 1, 5, 7, 1, 7, 3};
            m.batches.push_back(std::move(b));
        }
        phys_->addShape(pr.hash, m);
    }
    Physics::PropBody b;
    b.xf = pr.xf, b.mass = pr.cfg.mass, b.friction = pr.cfg.friction, b.bounce = pr.cfg.bounce;
    b.gravity = pr.cfg.gravity, b.collide = pr.cfg.collide, b.holder = pr.holder;
    phys_->setProp(pr.id, pr.hash, b, vel, spin);
}

// the props that moved on their own, to each who sees them (their owner not blocked), at most 1000 a message
void Host::sendStates() {
    for (auto& q : peers_) {
        if (q->stage != Peer::Joined || q->closing) continue;
        std::vector<const Prop*> list;
        for (const auto& [id, rest] : statesDue_) {
            auto it = props_.find(id);
            if (it == props_.end() || it->second.holder) continue;
            const Peer* owner = find(it->second.owner);
            if (owner && owner != q.get() && !sees(*q, *owner)) continue;
            list.push_back(&it->second);
        }
        for (size_t at = 0; at < list.size(); at += 1000) {
            const size_t n = std::min<size_t>(1000, list.size() - at);
            Writer w;
            w.u16(uint16_t(n));
            for (size_t k = at; k < at + n; ++k) {
                w.u32(list[k]->id);
                writeTransform(w, list[k]->xf);
                writeV3(w, list[k]->vel);
                writeV3(w, list[k]->spin);
            }
            q->conn->send(Msg::PropStates, w);
        }
    }
    statesDue_.clear();
}

bool Host::setLevel(const std::string& path, std::string& error) {
    // (what was, kept: a level that can't be read changes nothing)
    const std::string hash = levelHash_;
    const uint64_t size = levelSize_;
    std::unique_ptr<WorldScripts> world = std::move(world_);
    if (!loadLevel(path, error)) {   // (the physics is changed only by a level read whole: the old one stands)
        levelHash_ = hash, levelSize_ = size, world_ = std::move(world);
        return false;
    }
    cfg_.level = path;
    clearWorldThings();
    for (auto& p : peers_) p->touching.clear();
    Writer w;
    w.str(levelHash_);
    w.u64(levelSize_);
    toAll(Msg::LevelChange, w);
    if (world_) {
        std::set<int> all;
        for (int i = 0; i < world_->count(); ++i) all.insert(i);
        sendWorldPoses(nullptr, all);
    }
    placeWorldThings();
    if (log) log(path.empty() ? "the world is now the flat world" : "the world is now " + path);
    return true;
}

void Host::stop() {
    keepTick(0, true);
    for (auto& p : peers_)
        if (p->conn && p->conn->isOpen()) {
            Writer w;
            w.str("the host closed the session");
            p->conn->send(Msg::Kicked, w);
            p->conn->flush();
        }
    relay_.stop();
    peers_.clear();
    sealed_.clear();
    props_.clear();
    screens_.clear();
    strokes_.clear(), strokeOf_.clear(), strokePoints_ = 0;
    worldScreens_.clear(), worldProps_.clear();
    world_.reset();
    lastTick_ = -1;
    phys_.reset();
    levelParts_.clear(), statesDue_.clear();
    listener_.close();
}

Host::Peer* Host::find(uint32_t id) {
    for (auto& p : peers_)
        if (p->id == id && !p->closing) return p.get();
    return nullptr;
}
const Host::Peer* Host::find(uint32_t id) const {
    for (auto& p : peers_)
        if (p->id == id && !p->closing) return p.get();
    return nullptr;
}
Host::Peer* Host::findUuid(const std::string& uuid) {
    for (auto& p : peers_)
        if (p->stage == Peer::Joined && !p->closing && p->uuid == uuid) return p.get();
    return nullptr;
}

bool Host::sees(const Peer& a, const Peer& b) const { return !a.blocks.count(b.uuid) && !b.blocks.count(a.uuid); }

void Host::toAll(Msg t, const Writer& w, const Peer* about, const Peer* except) {
    for (auto& p : peers_) {
        if (p->stage != Peer::Joined || p->closing || p.get() == except) continue;
        if (about && about != p.get() && !sees(*p, *about)) continue;
        p->conn->send(t, w);
    }
}

void Host::accept(double now) {
    for (;;) {
        std::string addr;
        const int fd = listener_.accept(addr);
        if (fd < 0) break;
        auto p = std::make_unique<Peer>();
        p->id = nextId_++;
        p->conn = std::make_unique<Connection>(fd);
        p->address = addr;
        p->since = p->lastHeard = now;
        peers_.push_back(std::move(p));
    }
}

void Host::refuse(Peer& p, const std::string& why) {
    Writer w;
    w.str(why);
    p.conn->send(Msg::Refused, w);
    p.conn->flush();
    p.closing = true;
    if (log) log("refused " + (p.name.empty() ? p.address : p.name + " (" + p.address + ")") + ": " + why);
}

void Host::drop(Peer& p, Msg type, const std::string& why) {
    Writer w;
    w.str(why);
    p.conn->send(type, w);
    p.conn->flush();
    leave(p);
}

void Host::leave(Peer& p) {
    if (p.closing) return;
    p.closing = true;
    if (phys_) phys_->removePlayer(p.id);
    if (p.stage != Peer::Joined) return;
    if (world_)
        for (int i : p.touching) world_->touch(i, false);
    Writer w;
    w.u32(p.id);
    toAll(Msg::PeerLeave, w, &p, &p);
    for (auto it = screens_.begin(); it != screens_.end();) {   // their screens go with them
        if (it->second.owner == p.id) {
            Writer g;
            g.u32(it->first);
            toAll(Msg::ScreenGone, g, &p, &p);
            it = screens_.erase(it);
        } else ++it;
    }
    std::vector<uint32_t> lines;   // (their pens' lines go with the pens; what they drew with others' stays, no one's now)
    for (auto& [id, s] : strokes_) {
        auto pr = props_.find(s.pen);
        if (pr == props_.end() || pr->second.owner == p.id) lines.push_back(id);
        else if (s.author == p.id) strokeOf_.erase({s.pen, s.author, s.key}), s.author = 0, sendStroke(nullptr, s, 0);
    }
    eraseStrokes(lines);
    for (auto it = props_.begin(); it != props_.end();) {   // their props go with them; what they held is let go
        if (it->second.owner == p.id) {
            Writer g;
            g.u32(it->first);
            toAll(Msg::PropGone, g, &p, &p);
            if (phys_) phys_->removeProp(it->first);
            statesDue_.erase(it->first);
            it = props_.erase(it);
        } else {
            if (it->second.holder == p.id) it->second.holder = 0, physicsProp(it->second);   // (dropped)
            ++it;
        }
    }
    if (log) log(p.name + " left");
}

void Host::tick(double now) {
    if (!running()) return;
    accept(now);
    keepTick(now);
    std::vector<Packet> in;
    for (size_t i = 0; i < peers_.size(); ++i) {
        Peer& p = *peers_[i];
        if (p.closing) continue;
        in.clear();
        const bool alive = p.conn->receive(in);
        if (!in.empty()) p.lastHeard = now;
        for (const Packet& pk : in) {
            if (p.closing) break;
            handle(p, pk, now);
        }
        if (!alive && !p.closing) leave(p);
        if (!p.closing && now - p.lastHeard > IDLE_TIMEOUT) drop(p, Msg::Kicked, "timed out");
        if (!p.closing && p.stage != Peer::Joined && now - p.since > GREET_TIMEOUT) refuse(p, "took too long to join");
    }
    // the world's scripts, and what moved, to everyone
    if (world_) {
        const double dt = lastTick_ < 0 ? 0 : std::min(0.1, now - lastTick_);
        lastTick_ = now;
        const size_t errs = world_->errors.size();
        world_->update(dt);
        for (size_t k = errs; k < world_->errors.size(); ++k)
            if (log) log("script error: " + world_->errors[k]);
        const std::set<int> moved = world_->takeChanged();
        if (!moved.empty()) sendWorldPoses(nullptr, moved);
        if (!moved.empty() && phys_)   // (the level's moving parts where their entities are now: a lift carries, a door pushes)
            for (size_t i = 0; i < levelParts_.size(); ++i) {
                float m[16];
                partPlacement(world_->world(), levelParts_[i], m);
                phys_->movePart(int(i), m, now);
            }
    }
    {   // the props: their scripts, and those let go falling
        const double dt = propTick_ < 0 ? 0 : std::min(0.1, now - propTick_);
        propTick_ = now;
        stepProps(now, dt);
    }
    // assets going out, a piece at a time while the line keeps up
    for (auto& pp : peers_) {
        Peer& p = *pp;
        while (!p.closing && !p.sends.empty() && p.conn->queuedBytes() < SEND_WINDOW) {
            Send& s = p.sends.front();
            const size_t n = std::min<size_t>(ASSET_CHUNK, s.data.size() - size_t(s.offset));
            Writer w;
            w.str(s.hash);
            w.u64(s.data.size());
            w.u64(s.offset);
            w.bytes(s.data.data() + s.offset, n);
            p.conn->send(Msg::AssetChunk, w);
            s.offset += n;
            if (s.offset >= s.data.size()) p.sends.pop_front();
        }
        if (!p.conn->flush() && !p.closing) leave(p);
    }
    if (std::erase_if(peers_, [](const std::unique_ptr<Peer>& p) { return p->closing; })) forgetSealed();
    checkStreams();
    if (cfg_.lan && now - lanAt_ > 1.5 && cfg_.port != 0) {
        lanAt_ = now;
        LanGame g;
        g.motd = cfg_.policy.serverName, g.world = std::filesystem::path(cfg_.level).stem().string(), g.port = port(), g.protocol = PROTOCOL_VERSION;
        g.players = uint32_t(peers_.size()), g.most = cfg_.policy.maxPlayers, g.password = !cfg_.password.empty();
        lan_.announce(g);
    }
}

void Host::handle(Peer& p, const Packet& pk, double now) {
    Reader r(pk.data);
    if (p.stage == Peer::Greeting) {
        if (pk.type == Msg::StreamOpen) return onStreamOpen(p, r);
        if (pk.type != Msg::Hello) return refuse(p, "say hello first");
        return onHello(p, r);
    }
    if (p.stage == Peer::Challenged) {
        if (pk.type != Msg::Auth) return refuse(p, "expected the signature");
        return onAuth(p, r, now);
    }
    switch (pk.type) {
    case Msg::AvatarOffer: onAvatarOffer(p, r); break;
    case Msg::AssetChunk: onAssetChunk(p, r); break;
    case Msg::BoxKey: onBoxKey(p, r); break;
    case Msg::AvatarKey: onAvatarKey(p, r); break;
    case Msg::AvatarStream: onAvatarStream(p, r, now); break;
    case Msg::AvatarStreamAsk: onAvatarStreamAsk(p, r); break;
    case Msg::AssetRequest: {
        const std::string h = r.str(64);
        if (!r.ok || !assets::validHash(h)) break;
        std::vector<uint8_t> bytes;
        if (auto it = sealed_.find(h); it != sealed_.end()) bytes = it->second;
        else if (!inUse(h) || !assets::get(h, bytes)) {
            Writer w;
            w.str(h);
            p.conn->send(Msg::AssetMissing, w);
            break;
        }
        if (std::none_of(p.sends.begin(), p.sends.end(), [&](const Send& s) { return s.hash == h; }) && p.sends.size() < 64)
            p.sends.push_back({h, std::move(bytes), 0});
        break;
    }
    case Msg::Pose: {
        Pose pose = readPose(r);
        if (!r.ok) break;
        p.pose = pose, p.posed = true;
        if (phys_) phys_->setPlayer(p.id, pose, now);
        Writer w;
        w.u32(p.id);
        writePose(w, pose);
        toAll(Msg::PeerPose, w, &p, &p);
        break;
    }
    case Msg::Voice: {
        const std::vector<uint8_t> b = r.bytes(1500);
        if (!r.ok || b.empty()) break;
        Writer w;
        w.u32(p.id);
        w.bytes(b);
        toAll(Msg::PeerVoice, w, &p, &p);
        break;
    }
    case Msg::Chat: {
        std::string t = r.str(512);
        if (!r.ok || t.empty()) break;
        for (char& c : t)
            if (static_cast<unsigned char>(c) < 32) c = ' ';
        Writer w;
        w.u32(p.id);
        w.str(t);
        toAll(Msg::PeerChat, w, &p);
        if (log) log("<" + p.name + "> " + t);
        break;
    }
    case Msg::PropPlace: onPropPlace(p, r); break;
    case Msg::PropPhysics: {   // the phys wand: a prop given its holder's physics
        const uint32_t id = r.u32();
        const float mass = r.f32();
        const uint8_t flags = r.u8();
        const float friction = r.f32(), bounce = r.f32();
        auto it = props_.find(id);
        if (!r.ok || it == props_.end() || !std::isfinite(mass) || !std::isfinite(friction) || !std::isfinite(bounce)) break;
        Prop& pr = it->second;
        const Abilities ab = abilitiesOf(p.uuid);
        if (!ab.physWand || !ab.interact || !cfg_.policy.props) break;
        bool wandInHand = false;   // (only with a wand in their hand)
        for (const auto& [wid, w] : props_) wandInHand = wandInHand || (w.cfg.wand && w.holder == p.id);
        const Peer* owner = find(pr.owner);
        if (!wandInHand || pr.cfg.wand || (owner && !sees(p, *owner))) break;
        if (!pr.cfg.grab && pr.owner != p.id && p.uuid != adminUuid_) break;   // (as moving it: a prop that says so, its owner's only)
        pr.cfg.mass = std::clamp(mass, 0.01f, 10000.0f);
        pr.cfg.gravity = flags & 1, pr.cfg.collide = (flags & 2) != 0;
        pr.cfg.friction = std::clamp(friction, 0.0f, 1.0f), pr.cfg.bounce = std::clamp(bounce, 0.0f, 1.0f);
        pr.vel = {}, pr.spin = {};
        physicsProp(pr);
        sendPhysics(nullptr, pr);
        if (log) log(p.name + " set a prop's physics");
        break;
    }
    case Msg::StrokeDraw: onStrokeDraw(p, r); break;
    case Msg::StrokeErase: onStrokeErase(p, r); break;
    case Msg::PropMove: {
        const uint32_t id = r.u32();
        const Transform xf = readTransform(r);
        const uint32_t held = r.u32();
        auto it = props_.find(id);
        if (!r.ok || it == props_.end()) break;
        Prop& pr = it->second;
        const Peer* owner = find(pr.owner);
        if (owner && !sees(p, *owner)) break;   // (one they can't see: not theirs to move)
        auto putBack = [&] {   // (it stays, and their copy is put back)
            Writer w;
            w.u32(id);
            writeTransform(w, pr.xf);
            w.u32(pr.holder);
            p.conn->send(Msg::PropMoved, w);
        };
        if (!abilitiesOf(p.uuid).interact) return putBack();   // (only walking)
        if (pr.holder && pr.holder != p.id && find(pr.holder)) break;   // (someone else has it in hand)
        if (!pr.cfg.grab && pr.owner != p.id && p.uuid != adminUuid_) return putBack();   // (a prop that says so: only its owner moves it)
        if (pr.holder != p.id && pr.owner != p.id && p.uuid != adminUuid_ && p.posed) {   // (another's, or the world's: within their hands' reach, or by a magnet)
            const V3 a = p.pose.headPos, b = pr.xf.pos, s = pr.stats.size;
            const float far = std::hypot(a.x - b.x, a.y - b.y, a.z - b.z) - std::hypot(s.x, s.y, s.z) * pr.xf.scale;
            constexpr float HANDS = 4.5f, MAGNET = 20;   // (a lively step and a slow line allowed for)
            bool magnet = false;
            if (far > HANDS && far < MAGNET && abilitiesOf(p.uuid).magnet)
                for (const auto& [mid, m] : props_) magnet = magnet || (m.cfg.magnet && m.holder == p.id);
            if (far > HANDS && !magnet) return putBack();
        }
        const bool letGo = !held && pr.holder == p.id, wasHeld = pr.holder == p.id;
        if (held) {   // (where the hand has it: how fast it goes when let go)
            pr.prevPos = pr.lastPos, pr.prevRot = pr.lastRot, pr.prevAt = pr.lastAt;
            pr.lastPos = xf.pos, pr.lastRot = xf.rot, pr.lastAt = now;
        }
        V3 vel, spin;
        if (letGo && pr.cfg.gravity) {   // thrown: as fast as the hand moved it (a heavy one less), turning as it turned it
            const double dt = pr.lastAt - pr.prevAt;
            if (pr.prevAt > 0 && dt > 0.004 && now - pr.lastAt < 0.25) {
                const float k = std::clamp(1.6f / std::sqrt(pr.cfg.mass), 0.15f, 1.0f) / float(dt);
                vel = {(pr.lastPos.x - pr.prevPos.x) * k, (pr.lastPos.y - pr.prevPos.y) * k, (pr.lastPos.z - pr.prevPos.z) * k};
                const float sp = std::sqrt(vel.x * vel.x + vel.y * vel.y + vel.z * vel.z);
                if (sp > 25) vel = {vel.x * 25 / sp, vel.y * 25 / sp, vel.z * 25 / sp};
                // (its turn between the last two: last * prev^-1, as an axis times its angle, a second)
                const spatia::Quat a = pr.lastRot, b = pr.prevRot;
                spatia::Quat dq{a.w * -b.x + a.x * b.w + a.y * -b.z - a.z * -b.y, a.w * -b.y - a.x * -b.z + a.y * b.w + a.z * -b.x,
                                a.w * -b.z + a.x * -b.y - a.y * -b.x + a.z * b.w, a.w * b.w - a.x * -b.x - a.y * -b.y - a.z * -b.z};
                if (dq.w < 0) dq = {-dq.x, -dq.y, -dq.z, -dq.w};
                const float s = std::sqrt(dq.x * dq.x + dq.y * dq.y + dq.z * dq.z);
                if (s > 1e-5f && std::isfinite(s)) {
                    const float angle = 2 * std::atan2(s, dq.w), w = std::min(angle / float(dt), 40.0f) / s;
                    spin = {dq.x * w, dq.y * w, dq.z * w};
                }
            }
            pr.lastAt = pr.prevAt = -1;
        }
        pr.xf = xf;
        pr.xf.scale = it->second.xf.scale;   // (moved, not resized)
        pr.holder = held ? p.id : 0;
        pr.vel = vel, pr.spin = spin;
        if (phys_) {   // (in hand: it goes where the hand has it, pushing what it meets; let go: as thrown)
            if (held && wasHeld) phys_->holdAt(id, pr.xf, now);
            else physicsProp(pr, vel, spin);
            if (letGo) phys_->thrownBy(id, p.id, now);
        }
        statesDue_.erase(id);
        Writer w;
        w.u32(id);
        writeTransform(w, pr.xf);
        w.u32(pr.holder);
        toAll(Msg::PropMoved, w, owner ? owner : nullptr, &p);
        break;
    }
    case Msg::PropRemove: {
        const uint32_t id = r.u32();
        auto it = props_.find(id);
        if (!r.ok || it == props_.end() || !abilitiesOf(p.uuid).interact) break;
        if (it->second.owner != p.id && p.uuid != adminUuid_) break;
        removeProp(id);
        break;
    }
    case Msg::AvatarParams: {
        std::vector<uint8_t> b = r.bytes(256);
        if (!r.ok) break;
        p.params = b;
        Writer w;
        w.u32(p.id);
        w.bytes(b);
        toAll(Msg::PeerParams, w, &p, &p);
        break;
    }
    case Msg::ScreenPlace: {
        const uint32_t req = r.u32();
        Screen sc;
        if (!readScreen(r, sc)) break;
        int mine = 0;
        for (const auto& [id, x] : screens_) mine += x.owner == p.id;
        std::string why;
        const Policy pol = policyFor(p.uuid);
        if (!pol.interact) why = "the host lets you only walk about here";
        else if (!cfg_.policy.screens) why = "this host doesn't allow screens for everyone";
        else if (sc.kind == ScreenKind::Mirror && !pol.mirrors) why = "the host doesn't let you put up mirrors";
        else if (sc.kind == ScreenKind::Browser && !pol.browsers) why = "the host doesn't let you put up browsers";
        else if (isStreamUrl(sc.url) && p.uuid != adminUuid_) why = "only the host can show what runs on the host's computer";
        else if (uint32_t(mine) >= cfg_.policy.maxScreensPerPlayer) why = "you have as many screens up as this host allows";
        if (!why.empty()) {
            Writer w;
            w.u32(req);
            w.str(why);
            p.conn->send(Msg::ScreenRejected, w);
            break;
        }
        sc.id = nextScreen_++;
        sc.owner = p.id;
        sc.shared = true;
        screens_[sc.id] = sc;
        for (auto& q : peers_)
            if (q->stage == Peer::Joined && !q->closing && sees(*q, p)) sendScreen(*q, sc);
        break;
    }
    case Msg::ScreenUpdate: {
        const uint32_t id = r.u32();
        Screen sc;
        auto it = screens_.find(id);
        if (!readScreen(r, sc) || it == screens_.end()) break;
        if (!abilitiesOf(p.uuid).interact) {   // (only walking: their copy put back as it is)
            Writer w;
            w.u32(id);
            writeScreen(w, it->second);
            p.conn->send(Msg::ScreenMoved, w);
            break;
        }
        const bool mine = it->second.owner == p.id || p.uuid == adminUuid_;
        // anyone may take a browser to another page (its address bar is everyone's) unless it is locked; only its owner
        // moves or sizes it, pins or locks it
        // (the host's own computer: only its admin shows what runs there)
        const bool stream = isStreamUrl(sc.url) && sc.url != it->second.url && p.uuid != adminUuid_;
        if (stream || (!mine && (it->second.kind != ScreenKind::Browser || sc.url == it->second.url || it->second.locked))) {
            if (it->second.locked && log && sc.url != it->second.url) log(p.name + " tried a locked screen's address");
            Writer w;   // (back to its sender as it is: its own copy put back)
            w.u32(id);
            writeScreen(w, it->second);
            p.conn->send(Msg::ScreenMoved, w);
            break;
        }
        if (mine) sc.id = id, sc.owner = it->second.owner, sc.shared = true, sc.kind = it->second.kind, it->second = sc;   // (a mirror stays one)
        else {
            it->second.url = sc.url;
            if (log) log(p.name + " took a screen to " + sc.url);
        }
        const Peer* owner = find(it->second.owner);
        Writer w;
        w.u32(id);
        writeScreen(w, it->second);
        toAll(Msg::ScreenMoved, w, owner, mine ? &p : nullptr);   // (not mine: back to its sender too, as it is now)
        break;
    }
    case Msg::ScreenRemove: {
        const uint32_t id = r.u32();
        auto it = screens_.find(id);
        if (!r.ok || it == screens_.end() || !abilitiesOf(p.uuid).interact) break;
        if (it->second.owner != p.id && p.uuid != adminUuid_) break;
        removeScreen(id);
        break;
    }
    case Msg::AvatarHeight: {
        const float cm = r.f32();
        if (!r.ok || !std::isfinite(cm)) break;
        p.wantCm = std::clamp(cm, 0.0f, 2000.0f);
        sizeAvatar(p, false);
        break;
    }
    case Msg::PropUse: {   // a .prop's button pressed
        const uint32_t id = r.u32(), e = r.u32();
        auto it = props_.find(id);
        if (!r.ok || it == props_.end() || !it->second.scripts || !abilitiesOf(p.uuid).interact) break;
        const Peer* owner = find(it->second.owner);
        if (owner && !sees(p, *owner)) break;
        if (int(e) < it->second.scripts->count()) it->second.scripts->use(int(e));
        break;
    }
    case Msg::WorldUse: {
        const uint32_t i = r.u32();
        if (r.ok && world_ && abilitiesOf(p.uuid).interact) world_->use(int(i));
        break;
    }
    case Msg::WorldTouch: {
        const uint32_t i = r.u32();
        const bool on = r.u8() != 0;
        if (!r.ok || !world_ || int(i) >= world_->count()) break;
        if (on != bool(p.touching.count(int(i)))) {
            if (on) p.touching.insert(int(i));
            else p.touching.erase(int(i));
            world_->touch(int(i), on);
        }
        break;
    }
    case Msg::Block: {
        const std::string uuid = r.str(64);
        const bool on = r.u8() != 0;
        if (!r.ok || uuid.empty() || uuid == p.uuid) break;
        if (on == bool(p.blocks.count(uuid))) break;
        Peer* other = findUuid(uuid);
        const bool sawBefore = other && sees(p, *other);
        if (on) p.blocks.insert(uuid);
        else p.blocks.erase(uuid);
        if (other) {
            const bool seesNow = sees(p, *other);
            if (sawBefore && !seesNow) hideFrom(p, *other), hideFrom(*other, p);
            if (!sawBefore && seesNow) introduce(p, *other), introduce(*other, p);
        }
        if (log) log(p.name + (on ? " blocked " : " unblocked ") + uuid);
        break;
    }
    default: break;
    }
}

void Host::onHello(Peer& p, Reader& r) {
    const uint32_t version = r.u32();
    std::string name = r.str(256);
    PublicKey key{};
    r.fixed(key.data(), key.size());
    if (!r.ok) return refuse(p, "a garbled hello");
    if (version != PROTOCOL_VERSION)
        return refuse(p, "this host runs Spatia protocol " + std::to_string(PROTOCOL_VERSION) + ", you " + std::to_string(version));
    name = characters::cleanName(name);
    if (name.empty()) return refuse(p, "a player needs a name");
    p.name = name;
    p.key = key;
    p.uuid = uuidFromKey(key);
    if (bans_.banned(p.uuid)) return refuse(p, "you are banned from this host");
    p.nonce = randomBytes(32);
    Writer w;
    w.fixed(p.nonce.data(), p.nonce.size());
    w.str(serverId_);
    w.u8(!cfg_.password.empty());
    p.conn->send(Msg::Challenge, w);
    p.stage = Peer::Challenged;
}

void Host::onAuth(Peer& p, Reader& r, double now) {
    Signature sig{};
    std::array<uint8_t, 32> proof{};
    r.fixed(sig.data(), sig.size());
    r.fixed(proof.data(), proof.size());
    if (!r.ok) return refuse(p, "a garbled signature");
    if (!verifySignature(p.key, authMessage(serverId_, p.nonce, p.name, p.key), sig)) return refuse(p, "the signature does not match");
    if (!cfg_.password.empty()) {
        const auto want = passwordProof(p.nonce, cfg_.password);
        uint8_t diff = 0;
        for (size_t i = 0; i < want.size(); ++i) diff |= uint8_t(want[i] ^ proof[i]);
        if (diff) return refuse(p, "wrong password");
    }
    if (Peer* same = findUuid(p.uuid)) drop(*same, Msg::Kicked, "you joined again from elsewhere");
    int joined = 0;
    for (auto& q : peers_) joined += q->stage == Peer::Joined && !q->closing;
    if (uint32_t(joined) >= cfg_.policy.maxPlayers) return refuse(p, "the host is full");
    p.stage = Peer::Joined;
    p.since = now;
    Writer w;
    w.u32(p.id);
    w.str(cfg_.policy.serverName);
    policyFor(p.uuid).write(w);
    w.str(levelHash_);
    w.u64(levelSize_);
    p.conn->send(Msg::Welcome, w);
    p.streamToken = randomBytes(32);
    Writer tw;
    tw.bytes(p.streamToken);
    p.conn->send(Msg::StreamToken, tw);
    // who is here already, and them to everyone (blocks come after: the client sends its own straight away)
    for (auto& q : peers_)
        if (q.get() != &p && q->stage == Peer::Joined && !q->closing && sees(p, *q)) introduce(p, *q), introduce(*q, p);
    for (const auto& [id, pr] : props_)
        if (pr.owner == 0) sendProp(p, pr);
    for (const auto& [id, sc] : screens_)
        if (sc.owner == 0) sendScreen(p, sc);
    for (const auto& [id, s] : strokes_)   // (the world's own pens' lines)
        if (auto pr = props_.find(s.pen); pr != props_.end() && pr->second.owner == 0)
            if (const Peer* author = find(s.author); !author || author == &p || sees(p, *author)) sendStroke(&p, s, 0);
    if (world_) {   // where the world's entities are now
        std::set<int> all;
        for (int i = 0; i < world_->count(); ++i) all.insert(i);
        sendWorldPoses(&p, all);
    }
    sizeAvatar(p, true);   // (their height, to them and everyone)
    if (!adminUuid_.empty() && p.uuid == adminUuid_) bringKept(p);
    if (log) log(p.name + " joined from " + p.address + " (" + p.uuid + ")");
}

void Host::introduce(Peer& to, const Peer& who) {
    Writer j;
    j.u32(who.id);
    j.str(who.name);
    j.str(who.uuid);
    j.fixed(who.key.data(), who.key.size());
    to.conn->send(Msg::PeerJoin, j);
    Writer a;
    a.u32(who.id);
    a.str(who.avatarHash);
    a.u64(who.avatarStats.bytes);
    writeStats(a, who.avatarStats);
    a.u8(who.avatarSealed);
    sendBox(to, who);
    to.conn->send(Msg::AvatarSet, a);
    {
        Writer hw;
        hw.u32(who.id);
        hw.f32(who.heightCm > 0 ? who.heightCm : avatarHeightCm(cfg_.policy, madeCm(who), who.wantCm));
        to.conn->send(Msg::PeerHeight, hw);
    }
    if (who.posed) {
        Writer w;
        w.u32(who.id);
        writePose(w, who.pose);
        to.conn->send(Msg::PeerPose, w);
    }
    if (!who.params.empty()) {
        Writer w;
        w.u32(who.id);
        w.bytes(who.params);
        to.conn->send(Msg::PeerParams, w);
    }
    for (const auto& [id, pr] : props_)
        if (pr.owner == who.id) sendProp(to, pr);
    for (const auto& [id, sc] : screens_)
        if (sc.owner == who.id) sendScreen(to, sc);
    for (const auto& [id, s] : strokes_)   // (the strokes of their pens: those whose author they see too)
        if (auto pr = props_.find(s.pen); pr != props_.end() && pr->second.owner == who.id) {
            const Peer* author = find(s.author);
            if (!author || author == &to || sees(to, *author)) sendStroke(&to, s, 0);
        }
}

void Host::sendStroke(Peer* to, const Stroke& s, uint32_t first) {
    const Peer* owner = nullptr;
    if (auto pr = props_.find(s.pen); pr != props_.end()) owner = find(pr->second.owner);
    const Peer* author = find(s.author);
    for (uint32_t at = first; at < s.pts.size() || (at == 0 && s.pts.empty());) {   // (in pieces of 1000 points at most)
        const uint32_t n = uint32_t(std::min<size_t>(1000, s.pts.size() - at));
        Writer w;
        w.u32(s.id), w.u32(s.pen), w.u32(s.author), w.u32(s.key), w.u32(s.rgba), w.f32(s.width), w.u8(s.wall), w.u32(at), w.u16(uint16_t(n));
        for (uint32_t i = at; i < at + n; ++i) {
            writeV3(w, s.pts[i]);
            if (s.wall) writeV3(w, s.normals[i]);
        }
        if (to) to->conn->send(Msg::StrokeGrow, w);
        else
            for (auto& q : peers_) {
                if (q->stage != Peer::Joined || q->closing) continue;
                if ((owner && owner != q.get() && !sees(*q, *owner)) || (author && author != q.get() && !sees(*q, *author))) continue;
                q->conn->send(Msg::StrokeGrow, w);
            }
        if (n == 0) break;
        at += n;
    }
}

void Host::onStrokeDraw(Peer& p, Reader& r) {
    const uint32_t pen = r.u32(), key = r.u32(), rgba = r.u32();
    const float width = r.f32();
    const bool wall = r.u8() != 0;
    const uint16_t n = r.u16();
    if (!r.ok || n == 0 || n > 512) return;
    auto pr = props_.find(pen);
    if (pr == props_.end() || !pr->second.cfg.pen || pr->second.holder != p.id || !policyFor(p.uuid).pens) return;   // (only with a pen in hand)
    const V3 at = pr->second.xf.pos;
    std::vector<V3> pts, normals;
    pts.reserve(n);
    for (int i = 0; i < n; ++i) {
        const V3 q = readV3(r);
        const float dx = q.x - at.x, dy = q.y - at.y, dz = q.z - at.z;
        if (wall) {   // (the wall's way out there, one long)
            const V3 k = readV3(r);
            const float len = std::sqrt(k.x * k.x + k.y * k.y + k.z * k.z);
            if (!(len > 1e-3f) || !std::isfinite(len) || !(dx * dx + dy * dy + dz * dz < 9)) continue;
            normals.push_back({k.x / len, k.y / len, k.z / len});
            pts.push_back(q);
        } else if (std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && dx * dx + dy * dy + dz * dz < 9) pts.push_back(q);   // (near the pen)
    }
    if (!r.ok || pts.empty()) return;
    size_t onPen = 0;
    for (const auto& [id, s] : strokes_) onPen += s.pen == pen ? s.pts.size() : 0;
    auto [it, fresh] = strokeOf_.try_emplace({pen, p.id, key}, 0);
    if (fresh) {
        Stroke s;
        s.id = nextStroke_++, s.pen = pen, s.author = p.id, s.key = key;
        s.rgba = rgba, s.width = std::clamp(std::isfinite(width) ? width : 0.006f, 0.001f, 0.05f);
        s.wall = wall;
        it->second = s.id;
        strokes_[s.id] = s;
    }
    Stroke& s = strokes_[it->second];
    if (s.wall != wall) return;   // (a line is in the air or on a wall: never both)
    const size_t room = std::min({MAX_STROKE_POINTS - std::min(MAX_STROKE_POINTS, s.pts.size()), MAX_PEN_POINTS - std::min(MAX_PEN_POINTS, onPen),
                                  MAX_ALL_POINTS - std::min(MAX_ALL_POINTS, strokePoints_)});
    if (pts.size() > room) pts.resize(room), normals.resize(wall ? room : 0);
    if (pts.empty()) return;
    const uint32_t first = uint32_t(s.pts.size());
    s.pts.insert(s.pts.end(), pts.begin(), pts.end());
    s.normals.insert(s.normals.end(), normals.begin(), normals.end());
    strokePoints_ += pts.size();
    sendStroke(nullptr, s, first);
}

void Host::onStrokeErase(Peer& p, Reader& r) {
    const uint32_t pen = r.u32();
    const bool all = r.u8() != 0;
    const uint16_t n = r.u16();
    if (!r.ok || n > 4096) return;
    auto pr = props_.find(pen);
    if (pr == props_.end() || pr->second.holder != p.id || !abilitiesOf(p.uuid).interact) return;
    std::vector<uint32_t> gone;
    if (pr->second.cfg.mop) {   // a mop: their own lines, whatever pen drew them (the admin: anyone's), within its reach
        const V3 at = p.pose.headPos;
        for (int i = 0; i < n && r.ok && !all; ++i) {
            const uint32_t id = r.u32();
            auto it = strokes_.find(id);
            if (!r.ok || it == strokes_.end() || (it->second.author != p.id && p.uuid != adminUuid_)) continue;
            for (const V3& q : it->second.pts) {
                const float dx = q.x - at.x, dy = q.y - at.y, dz = q.z - at.z;
                if (dx * dx + dy * dy + dz * dz < (MOP_REACH + 3) * (MOP_REACH + 3)) { gone.push_back(id); break; }
            }
        }
        return eraseStrokes(gone);
    }
    if (!pr->second.cfg.pen) return;
    if (all) {   // every stroke drawn with this pen (the admin's: every stroke there is)
        for (const auto& [id, s] : strokes_)
            if (s.pen == pen || p.uuid == adminUuid_) gone.push_back(id);
    } else {     // those its back touched: a stroke near the pen (as the host last had it)
        const V3 at = pr->second.xf.pos;
        for (int i = 0; i < n; ++i) {
            const uint32_t id = r.u32();
            auto it = strokes_.find(id);
            if (!r.ok || it == strokes_.end()) break;
            const float reach = it->second.wall ? 3.0f : 0.5f;   // (a wall: as far off as it is painted from)
            bool near = false;
            for (const V3& q : it->second.pts) {
                const float dx = q.x - at.x, dy = q.y - at.y, dz = q.z - at.z;
                if (dx * dx + dy * dy + dz * dz < reach * reach) { near = true; break; }
            }
            if (near) gone.push_back(id);
        }
    }
    eraseStrokes(gone);
}

void Host::eraseStrokes(const std::vector<uint32_t>& ids) {
    std::vector<uint32_t> done;
    for (uint32_t id : ids) {
        auto it = strokes_.find(id);
        if (it == strokes_.end()) continue;
        strokePoints_ -= std::min(strokePoints_, it->second.pts.size());
        strokeOf_.erase({it->second.pen, it->second.author, it->second.key});
        strokes_.erase(it);
        done.push_back(id);
    }
    for (size_t at = 0; at < done.size(); at += 4096) {
        const size_t n = std::min<size_t>(4096, done.size() - at);
        Writer w;
        w.u16(uint16_t(n));
        for (size_t i = at; i < at + n; ++i) w.u32(done[i]);
        toAll(Msg::StrokeGone, w);
    }
}

void Host::sendScreen(Peer& to, const Screen& sc) {
    Writer w;
    w.u32(sc.id);
    w.u32(sc.owner);
    writeScreen(w, sc);
    to.conn->send(Msg::ScreenSpawn, w);
}

void Host::sendWorldPoses(Peer* to, const std::set<int>& which) {
    if (!world_ || which.empty()) return;
    Writer w;
    w.u32(uint32_t(which.size()));
    for (int i : which) {
        const EntityPose& e = world_->poses()[size_t(i)];
        w.u32(uint32_t(i));
        w.u16(uint16_t(e.a));
        w.u16(uint16_t(e.b));
        w.f32(e.t);
    }
    if (to) to->conn->send(Msg::WorldPoses, w);
    else toAll(Msg::WorldPoses, w);
}

bool Host::removeScreen(uint32_t id) {
    auto it = screens_.find(id);
    if (it == screens_.end()) return false;
    const Peer* owner = find(it->second.owner);
    Writer w;
    w.u32(id);
    toAll(Msg::ScreenGone, w, owner);
    screens_.erase(it);
    return true;
}

std::vector<Screen> Host::screens() const {
    std::vector<Screen> out;
    for (const auto& [id, sc] : screens_) out.push_back(sc);
    return out;
}

void Host::hideFrom(Peer& to, const Peer& who) {
    for (const auto& [id, sc] : screens_)
        if (sc.owner == who.id) {
            Writer g;
            g.u32(id);
            to.conn->send(Msg::ScreenGone, g);
        }
    for (const auto& [id, pr] : props_)
        if (pr.owner == who.id) {
            Writer g;
            g.u32(id);
            to.conn->send(Msg::PropGone, g);
        }
    Writer w;
    w.u32(who.id);
    to.conn->send(Msg::PeerLeave, w);
}

void Host::sendProp(Peer& to, const Prop& pr) {
    Writer w;
    w.u32(pr.id);
    w.u32(pr.owner);
    w.str(pr.hash);
    w.u64(pr.size);
    writeTransform(w, pr.xf);
    writeStats(w, pr.stats);
    to.conn->send(Msg::PropSpawn, w);
    sendPhysics(&to, pr);
    if (pr.scripts && pr.scripts->count()) {   // (where its entities are now)
        std::set<int> all;
        for (int i = 0; i < pr.scripts->count(); ++i) all.insert(i);
        sendPropPoses(&to, pr, all);
    }
    if (pr.holder) {
        Writer m;
        m.u32(pr.id);
        writeTransform(m, pr.xf);
        m.u32(pr.holder);
        to.conn->send(Msg::PropMoved, m);
    }
}

bool Host::statsOf(const std::string& hash, ModelStats& out, std::string& error) {
    if (auto it = statsCache_.find(hash); it != statsCache_.end()) return out = it->second, true;
    std::vector<uint8_t> bytes;
    if (!assets::get(hash, bytes)) return error = "the model is not on the host", false;
    if (!modelStats(bytes, out, error)) return false;
    statsCache_[hash] = out;
    return true;
}

void Host::setAvatar(Peer& p, const std::string& hash, const ModelStats& s, bool sealed) {
    p.avatarHash = hash;
    p.avatarSealed = sealed;
    forgetSealed();   // (the one worn before)
    p.avatarStats = s;
    Writer w;
    w.u32(p.id);
    w.str(hash);
    w.u64(s.bytes);
    writeStats(w, s);
    w.u8(sealed);
    toAll(Msg::AvatarSet, w, &p);
    sizeAvatar(p, true);
}

float Host::madeCm(const Peer& p) const { return p.avatarHash.empty() ? defaultMadeCm_ : p.avatarStats.size.y * 100; }

void Host::sizeAvatar(Peer& p, bool tell) {
    const float h = avatarHeightCm(cfg_.policy, madeCm(p), p.wantCm);
    if (!tell && std::fabs(h - p.heightCm) < 0.05f) return;
    p.heightCm = h;
    Writer w;
    w.u32(p.id);
    w.f32(h);
    toAll(Msg::PeerHeight, w, &p);
}

void Host::onAvatarOffer(Peer& p, Reader& r) {
    const std::string hash = r.str(64);
    const uint64_t size = r.u64();
    const bool sealed = r.u8() != 0;
    const float madeCm = r.f32();
    if (!r.ok) return;
    auto reject = [&](const std::string& why) {
        Writer w;
        w.str(why);
        p.conn->send(Msg::AvatarRejected, w);
        p.wantedAvatar.clear();
        if (!p.avatarHash.empty()) setAvatar(p, "", {});
    };
    if (hash.empty()) {
        p.wantedAvatar.clear();
        return setAvatar(p, "", {});
    }
    if (!assets::validHash(hash)) return reject("not a model's name");
    ModelStats claimed;
    claimed.bytes = sealed && size > seal::OVERHEAD ? size - seal::OVERHEAD : size;
    if (sealed && cfg_.policy.customAvatars && !cfg_.policy.protectedAvatars) return reject(NO_PROTECTED);
    if (const std::string why = checkAvatar(cfg_.policy, claimed); !why.empty()) return reject(why);
    p.wantedAvatar = hash, p.wantedSealed = sealed;
    p.wantedMadeCm = std::clamp(madeCm, 1.0f, 10000.0f);
    if (sealed ? sealed_.count(hash) != 0 : assets::has(hash)) return sealed ? sealedArrived(p, hash) : assetArrived(p, hash);
    if (p.uploads.size() >= MAX_UPLOADS && !p.uploads.count(hash)) return reject("too many models on their way at once");
    p.uploads[hash].total = size, p.uploads[hash].sealed = sealed;
    Writer w;
    w.str(hash);
    p.conn->send(Msg::AssetWanted, w);
}

// a protected avatar is here: what the host can tell of it is its size; the rest each player's game checks as it opens it
void Host::sealedArrived(Peer& p, const std::string& hash) {
    if (p.wantedAvatar != hash || !p.wantedSealed) return forgetSealed();
    p.wantedAvatar.clear();
    ModelStats s;
    s.bytes = sealed_[hash].size() - seal::OVERHEAD;
    s.size.y = p.wantedMadeCm / 100;
    std::string why = checkAvatar(cfg_.policy, s);
    if (why.empty() && !cfg_.policy.protectedAvatars) why = NO_PROTECTED;
    if (why.empty()) return setAvatar(p, hash, s, true);
    Writer w;
    w.str(why);
    p.conn->send(Msg::AvatarRejected, w);
    if (!p.avatarHash.empty()) setAvatar(p, "", {});
    forgetSealed();
}

void Host::forgetSealed() {
    std::erase_if(sealed_, [&](const auto& s) {
        return std::none_of(peers_.begin(), peers_.end(), [&](const auto& p) { return !p->closing && p->avatarSealed && p->avatarHash == s.first; });
    });
}

void Host::onBoxKey(Peer& p, Reader& r) {
    PublicKey box{};
    Signature sig{};
    r.fixed(box.data(), box.size());
    r.fixed(sig.data(), sig.size());
    if (!r.ok || !p.box.empty() || !verifySignature(p.key, seal::boxMessage(serverId_, box), sig)) return;
    p.box.assign(box.begin(), box.end());
    p.box.insert(p.box.end(), sig.begin(), sig.end());
    for (auto& q : peers_)
        if (q.get() != &p && q->stage == Peer::Joined && !q->closing && sees(*q, p)) sendBox(*q, p);
}

void Host::sendBox(Peer& to, const Peer& who) {
    if (who.box.empty()) return;
    Writer w;
    w.u32(who.id);
    w.fixed(who.box.data(), who.box.size());
    to.conn->send(Msg::PeerBox, w);
}

void Host::onAvatarKey(Peer& p, Reader& r) {   // (passed on, to one who sees them)
    const uint32_t id = r.u32();
    const std::string hash = r.str(64);
    const std::vector<uint8_t> key = r.bytes(seal::WRAPPED);
    Peer* to = r.ok ? find(id) : nullptr;
    if (!to || to == &p || to->stage != Peer::Joined || !sees(p, *to) || (!hash.empty() && !assets::validHash(hash)) || key.size() != seal::WRAPPED) return;
    Writer w;
    w.u32(p.id);
    w.str(hash);
    w.bytes(key);
    to->conn->send(Msg::AvatarKey, w);
}

// (sealed: passed on unread. Only from one whose protected avatar the host took: what it refused isn't shown this way)
void Host::onAvatarStream(Peer& p, Reader& r, double now) {
    std::vector<uint32_t> to(r.u8());
    for (uint32_t& id : to) id = r.u32();
    const bool whole = r.u8() != 0;
    const std::vector<uint8_t> data = r.bytes(1000 * 1024);
    if (!r.ok || data.empty() || !p.avatarSealed) return;
    p.streamBudget = std::min(STREAM_RATE, p.streamBudget + (now - p.streamAt) * STREAM_RATE), p.streamAt = now;
    Writer w;
    w.u32(p.id);
    w.bytes(data);
    std::sort(to.begin(), to.end());
    to.erase(std::unique(to.begin(), to.end()), to.end());
    for (uint32_t id : to) {
        Peer* q = find(id);
        if (!q || q == &p || q->stage != Peer::Joined || !sees(p, *q)) continue;
        if (q->conn->queuedBytes() > (whole ? STREAM_WAIT_WHOLE : STREAM_WAIT) || p.streamBudget < double(data.size())) continue;
        p.streamBudget -= double(data.size());
        q->conn->send(Msg::AvatarStream, w);
    }
}

void Host::onAvatarStreamAsk(Peer& p, Reader& r) {
    Peer* q = find(r.u32());
    if (!r.ok || !q || q == &p || q->stage != Peer::Joined || !q->avatarSealed || !sees(p, *q)) return;
    Writer w;
    w.u32(p.id);
    q->conn->send(Msg::AvatarStreamAsk, w);
}

void Host::onPropPlace(Peer& p, Reader& r) {
    PendingProp pp;
    pp.request = r.u32();
    pp.hash = r.str(64);
    pp.size = r.u64();
    pp.xf = readTransform(r);
    if (!r.ok) return;
    auto reject = [&](const std::string& why) {
        Writer w;
        w.u32(pp.request);
        w.str(why);
        p.conn->send(Msg::PropRejected, w);
    };
    if (!assets::validHash(pp.hash)) return reject("not a model's name");
    const Policy pol = policyFor(p.uuid);
    if (!pol.interact) return reject("the host lets you only walk about here");
    ModelStats claimed;
    claimed.bytes = pp.size;
    if (const std::string why = checkProp(pol, claimed, 0); !why.empty()) return reject(why);
    int mine = 0;
    for (const auto& [id, pr] : props_) mine += pr.owner == p.id;
    if (uint32_t(mine) + uint32_t(p.pendingProps.size()) >= pol.maxPropsPerPlayer)
        return reject("you have placed as many models as the host allows you (" + std::to_string(pol.maxPropsPerPlayer) + ")");
    if (assets::has(pp.hash)) {
        p.pendingProps.push_back(pp);
        return assetArrived(p, pp.hash);
    }
    if (p.uploads.size() >= MAX_UPLOADS && !p.uploads.count(pp.hash)) return reject("too many models on their way at once");
    const bool asked = p.uploads.count(pp.hash) > 0;
    p.uploads[pp.hash].total = pp.size;
    p.pendingProps.push_back(pp);
    if (!asked) {
        Writer w;
        w.str(pp.hash);
        p.conn->send(Msg::AssetWanted, w);
    }
}

void Host::onAssetChunk(Peer& p, Reader& r) {
    const std::string hash = r.str(64);
    const uint64_t total = r.u64(), offset = r.u64();
    const std::vector<uint8_t> data = r.bytes(ASSET_CHUNK);
    if (!r.ok) return;
    auto it = p.uploads.find(hash);
    if (it == p.uploads.end()) return;   // (not asked for)
    Upload& u = it->second;
    const uint64_t most = std::max(cfg_.policy.maxAvatarBytes, cfg_.policy.maxPropBytes);
    if (total != u.total || offset != u.data.size() || u.data.size() + data.size() > total || total > most) {
        p.uploads.erase(it);   // (not what was offered: forget it; what waited on it is turned down below)
        std::erase_if(p.pendingProps, [&](const PendingProp& pp) {
            if (pp.hash != hash) return false;
            Writer w;
            w.u32(pp.request);
            w.str("the model came broken");
            p.conn->send(Msg::PropRejected, w);
            return true;
        });
        if (p.wantedAvatar == hash) {
            Writer w;
            w.str("the avatar came broken");
            p.conn->send(Msg::AvatarRejected, w);
            p.wantedAvatar.clear();
        }
        return;
    }
    u.data.insert(u.data.end(), data.begin(), data.end());
    if (u.data.size() < total) return;
    std::vector<uint8_t> bytes = std::move(u.data);
    const bool sealed = u.sealed;
    p.uploads.erase(it);
    if (sha256Hex(bytes) != hash || (sealed && !seal::isSealed(bytes))) {
        Writer w;
        w.str("the model is not what it was said to be");
        p.conn->send(Msg::AvatarRejected, w);
        p.wantedAvatar.clear();
        std::erase_if(p.pendingProps, [&](const PendingProp& pp) { return pp.hash == hash; });
        return;
    }
    if (sealed) {   // (never written to the disk; it is no prop: one waiting on it is turned down as unreadable)
        sealed_[hash] = std::move(bytes);
        sealedArrived(p, hash);
        if (std::any_of(p.pendingProps.begin(), p.pendingProps.end(), [&](const PendingProp& pp) { return pp.hash == hash; })) assetArrived(p, hash);
        return;
    }
    assets::put(bytes);
    assetArrived(p, hash);
}

void Host::assetArrived(Peer& p, const std::string& hash) {
    ModelStats s;
    std::string err;
    const bool ok = statsOf(hash, s, err);
    if (p.wantedAvatar == hash && !p.wantedSealed) {
        p.wantedAvatar.clear();
        const std::string why = ok ? checkAvatar(cfg_.policy, s) : "the avatar can't be read: " + err;
        if (!why.empty()) {
            Writer w;
            w.str(why);
            p.conn->send(Msg::AvatarRejected, w);
            if (!p.avatarHash.empty()) setAvatar(p, "", {});
        } else {
            setAvatar(p, hash, s);
        }
    }
    std::vector<PendingProp> ready;
    std::erase_if(p.pendingProps, [&](const PendingProp& pp) {
        if (pp.hash != hash) return false;
        ready.push_back(pp);
        return true;
    });
    const Policy pol = policyFor(p.uuid);
    for (const PendingProp& pp : ready) {
        std::string why = ok ? checkProp(pol, s, pp.xf.scale) : "the model can't be read: " + err;
        if (why.empty() && (!pol.pens || !pol.physWand || !pol.magnet)) {   // (a pen, a wand, a magnet: not theirs here)
            std::vector<uint8_t> bytes, forma;
            std::vector<std::pair<std::string, std::string>> scripts;
            PropConfig pc;
            if (assets::get(hash, bytes) && readProp(bytes, pc, forma, scripts)) {
                if (pc.pen && !pol.pens) why = "the host doesn't let you use pens";
                if (pc.wand && !pol.physWand) why = "the host doesn't let you use the phys wand";
                if (pc.magnet && !pol.magnet) why = "the host doesn't let you use the Magnet";
            }
        }
        if (!why.empty()) {
            Writer w;
            w.u32(pp.request);
            w.str(why);
            p.conn->send(Msg::PropRejected, w);
            continue;
        }
        spawnProp(p, pp, s);
    }
}

void Host::spawnProp(Peer& p, const PendingProp& pp, const ModelStats& s) {
    Prop pr;
    pr.id = nextProp_++;
    pr.owner = p.id;
    pr.hash = pp.hash;
    pr.size = s.bytes;
    pr.xf = pp.xf;
    pr.stats = s;
    std::vector<uint8_t> bytes, forma;
    std::vector<std::pair<std::string, std::string>> scripts;
    if (assets::get(pp.hash, bytes) && readProp(bytes, pr.cfg, forma, scripts)) {
        if (cfg_.policy.propScripts && (!forma.empty() || !scripts.empty())) {
            auto ws = std::make_shared<WorldScripts>();
            std::string err;
            if (ws->load(forma, scripts, err)) {
                pr.scripts = ws;
                for (const std::string& e : ws->errors)
                    if (log) log("prop script error: " + e);
            } else if (!err.empty() && log) log("a prop's scripts: " + err);
        }
    }
    props_[pr.id] = pr;
    physicsProp(pr);
    for (auto& q : peers_)
        if (q->stage == Peer::Joined && !q->closing && sees(*q, p)) sendProp(*q, pr);
}

bool Host::inUse(const std::string& hash) const {
    if (hash == levelHash_) return true;
    for (auto& p : peers_)
        if (p->avatarHash == hash) return true;
    for (const auto& [id, pr] : props_)
        if (pr.hash == hash) return true;
    return false;
}

void Host::recheck() {
    for (auto& pp : peers_)   // (heights: within the limits as they are now)
        if (pp->stage == Peer::Joined && !pp->closing) sizeAvatar(*pp, false);
    for (auto& pp : peers_) {
        Peer& p = *pp;
        if (p.stage != Peer::Joined || p.closing || p.avatarHash.empty()) continue;
        std::string why = checkAvatar(cfg_.policy, p.avatarStats);
        if (why.empty() && p.avatarSealed && !cfg_.policy.protectedAvatars) why = NO_PROTECTED;
        if (why.empty()) continue;
        Writer w;
        w.str(why);
        p.conn->send(Msg::AvatarRejected, w);
        setAvatar(p, "", {});
    }
    // each player's props by what they may have now (the world's limits, their own): too big, a pen or a wand no
    // longer theirs, more than they may have (their newest go)
    std::vector<uint32_t> gone;
    std::map<uint32_t, Policy> polOf;
    auto policyOfOwner = [&](uint32_t owner) -> const Policy& {
        auto it = polOf.find(owner);
        if (it == polOf.end()) {
            Policy pol = cfg_.policy;
            ownerAbilities(owner).applyTo(pol);
            it = polOf.emplace(owner, pol).first;
        }
        return it->second;
    };
    for (const auto& [id, pr] : props_) {
        const Policy& pol = policyOfOwner(pr.owner);
        if (!checkProp(pol, pr.stats, pr.xf.scale).empty() || (pr.cfg.pen && !pol.pens) || (pr.cfg.wand && !pol.physWand) || (pr.cfg.magnet && !pol.magnet)) gone.push_back(id);
    }
    for (uint32_t id : gone) removeProp(id);
    std::map<uint32_t, std::vector<uint32_t>> byOwner;
    for (const auto& [id, pr] : props_)
        if (pr.owner) byOwner[pr.owner].push_back(id);
    for (auto& [owner, ids] : byOwner)
        while (ids.size() > policyOfOwner(owner).maxPropsPerPlayer) removeProp(ids.back()), ids.pop_back();
    std::map<uint32_t, std::vector<uint32_t>> screensOf;
    std::vector<uint32_t> offKinds;   // (mirrors or browsers no longer allowed)
    for (const auto& [id, sc] : screens_) {
        const Policy& pol = policyOfOwner(sc.owner);
        if ((sc.kind == ScreenKind::Mirror && !pol.mirrors) || (sc.kind == ScreenKind::Browser && !pol.browsers)) offKinds.push_back(id);
    }
    for (uint32_t id : offKinds) removeScreen(id);
    for (const auto& [id, sc] : screens_) screensOf[sc.owner].push_back(id);
    for (auto& [owner, ids] : screensOf)
        while (owner != 0 && !ids.empty() && (!cfg_.policy.screens || ids.size() > cfg_.policy.maxScreensPerPlayer)) removeScreen(ids.back()), ids.pop_back();
}

void Host::setPolicy(const Policy& pol) {
    cfg_.policy = pol;
    for (auto& q : peers_)
        if (q->stage == Peer::Joined && !q->closing) sendPolicy(*q);
    recheck();
}

void Host::setPassword(const std::string& pw) { cfg_.password = pw; }

void Host::setRules(const GameRules& confirmed, const GameRules& asked) {
    applyGameRules(cfg_, confirmed, asked);
    setPolicy(cfg_.policy);
}

bool Host::kick(uint32_t id, const std::string& reason) {
    Peer* p = find(id);
    if (!p || p->stage != Peer::Joined) return false;
    if (log) log("kicked " + p->name + (reason.empty() ? "" : ": " + reason));
    drop(*p, Msg::Kicked, reason.empty() ? "kicked by the host" : "kicked: " + reason);
    return true;
}

bool Host::ban(uint32_t id, const std::string& reason) {
    Peer* p = find(id);
    if (!p || p->stage != Peer::Joined) return false;
    bans_.add({p->uuid, p->name, reason, nowText()});
    if (log) log("banned " + p->name + " (" + p->uuid + ")" + (reason.empty() ? "" : ": " + reason));
    drop(*p, Msg::Kicked, reason.empty() ? "banned by the host" : "banned: " + reason);
    return true;
}

bool Host::unban(const std::string& uuid) { return bans_.remove(uuid); }

bool Host::removeProp(uint32_t id) {
    auto it = props_.find(id);
    if (it == props_.end()) return false;
    const Peer* owner = find(it->second.owner);
    Writer w;
    w.u32(id);
    toAll(Msg::PropGone, w, owner);
    props_.erase(it);
    if (phys_) phys_->removeProp(id);
    statesDue_.erase(id);
    std::vector<uint32_t> drawn;   // (a pen's lines go with it)
    for (const auto& [sid, s] : strokes_)
        if (s.pen == id) drawn.push_back(sid);
    eraseStrokes(drawn);
    return true;
}

void Host::clearProps(uint32_t owner) {
    std::vector<uint32_t> ids;
    for (const auto& [id, pr] : props_)
        if (!owner || pr.owner == owner) ids.push_back(id);
    for (uint32_t id : ids) removeProp(id);
}

Abilities Host::abilitiesOf(const std::string& uuid) const {
    if (!adminUuid_.empty() && uuid == adminUuid_) return Abilities::unlimited();
    return cfg_.abilitiesOf(uuid);
}

Abilities Host::ownerAbilities(uint32_t owner) const {
    const Peer* p = find(owner);
    return p ? abilitiesOf(p->uuid) : owner == 0 ? Abilities::unlimited() : cfg_.defaults;
}

Policy Host::policyFor(const std::string& uuid) const {
    Policy p = cfg_.policy;
    abilitiesOf(uuid).applyTo(p);
    return p;
}

void Host::sendPolicy(Peer& p) {
    Writer w;
    policyFor(p.uuid).write(w);
    p.conn->send(Msg::PolicyUpdate, w);
}

void Host::setDefaultAbilities(const Abilities& a) {
    cfg_.defaults = a;
    for (auto& q : peers_)
        if (q->stage == Peer::Joined && !q->closing) sendPolicy(*q);
    recheck();
}

void Host::setAbilities(const std::string& uuid, const std::string& name, const Abilities& a) {
    if (uuid.empty()) return;
    HostConfig::Known& k = cfg_.players[uuid];
    k.abilities = a;
    if (!name.empty()) k.name = name;
    if (Peer* p = findUuid(uuid); p && p->stage == Peer::Joined && !p->closing) sendPolicy(*p);
    recheck();
}

void Host::forgetAbilities(const std::string& uuid) {
    cfg_.players.erase(uuid);
    if (Peer* p = findUuid(uuid); p && p->stage == Peer::Joined && !p->closing) sendPolicy(*p);
    recheck();
}

void Host::sendPhysics(Peer* to, const Prop& pr) {
    Writer w;
    w.u32(pr.id);
    w.f32(pr.cfg.mass);
    w.u8(uint8_t((pr.cfg.gravity ? 1 : 0) | (pr.cfg.collide ? 2 : 0)));
    w.f32(pr.cfg.friction);
    w.f32(pr.cfg.bounce);
    if (to) to->conn->send(Msg::PropPhysics, w);
    else toAll(Msg::PropPhysics, w, find(pr.owner));
}

void Host::say(const std::string& text) {
    Writer w;
    w.u32(0);
    w.str(text);
    toAll(Msg::PeerChat, w);
}

std::vector<Host::PeerInfo> Host::peers() const {
    std::vector<PeerInfo> out;
    for (auto& p : peers_) {
        if (p->stage != Peer::Joined || p->closing) continue;
        PeerInfo i{p->id, p->name, p->uuid, p->address, p->avatarHash, p->avatarStats, p->avatarSealed, 0, p->uuid == adminUuid_, abilitiesOf(p->uuid)};
        for (const auto& [id, pr] : props_) i.props += pr.owner == p->id;
        out.push_back(i);
    }
    return out;
}

std::vector<Host::PropInfo> Host::props() const {
    std::vector<PropInfo> out;
    for (const auto& [id, pr] : props_) out.push_back({id, pr.owner, pr.hash, pr.stats, pr.xf});
    return out;
}

} // namespace spatia

namespace spatia {

void Host::sendPropPoses(Peer* to, const Prop& pr, const std::set<int>& which) {
    if (!pr.scripts || which.empty()) return;
    Writer w;
    w.u32(pr.id);
    w.u32(uint32_t(which.size()));
    for (int i : which) {
        const EntityPose& e = pr.scripts->poses()[size_t(i)];
        w.u32(uint32_t(i));
        w.u16(uint16_t(e.a));
        w.u16(uint16_t(e.b));
        w.f32(e.t);
    }
    if (to) to->conn->send(Msg::PropPoses, w);
    else toAll(Msg::PropPoses, w, find(pr.owner));
}

void Host::sendPropMoved(const Prop& pr) {
    Writer w;
    w.u32(pr.id);
    writeTransform(w, pr.xf);
    w.u32(pr.holder);
    toAll(Msg::PropMoved, w, find(pr.owner));
}

void Host::stepProps(double now, double dt) {
    for (auto& [id, pr] : props_) {
        if (pr.scripts) {
            const size_t errs = pr.scripts->errors.size();
            pr.scripts->update(dt);
            for (size_t k = errs; k < pr.scripts->errors.size(); ++k)
                if (log) log("prop script error: " + pr.scripts->errors[k]);
            const std::set<int> moved = pr.scripts->takeChanged();
            if (!moved.empty()) sendPropPoses(nullptr, pr, moved);
        }
    }
    // the physics: a step (or a few), what moved on its own kept, and sent 30 times a second
    if (!phys_) return;
    phys_->step(dt, now);
    std::vector<Physics::Moved> moved;
    phys_->takeMoved(moved);
    for (const Physics::Moved& m : moved) {
        auto it = props_.find(m.id);
        if (it == props_.end() || it->second.holder) continue;
        Prop& pr = it->second;
        pr.xf.pos = m.xf.pos, pr.xf.rot = m.xf.rot, pr.vel = m.vel, pr.spin = m.spin;
        statesDue_[m.id] = m.resting;
    }
    if (!statesDue_.empty() && now - statesAt_ >= 1.0 / 30) statesAt_ = now, sendStates();
}

} // namespace spatia

namespace spatia {

// ---- what a world brings besides its level: screens and pens, everyone's ----
void Host::placeWorldThings() {
    std::vector<uint8_t> bytes;
    WorldExtras ex;
    if (levelHash_.empty() || !assets::get(levelHash_, bytes) || !readWorldExtras(bytes, ex)) return;
    for (Screen sc : ex.screens) {
        sc.id = nextScreen_++, sc.owner = 0, sc.shared = true;
        screens_[sc.id] = sc;
        worldScreens_.insert(sc.id);
        for (auto& q : peers_)
            if (q->stage == Peer::Joined && !q->closing) sendScreen(*q, sc);
    }
    if (ex.pens.empty()) return;
    const std::vector<uint8_t> pen = penProp();
    ModelStats st;
    std::string err;
    const std::string hash = assets::put(pen);
    if (!statsOf(hash, st, err)) return;
    for (const Transform& xf : ex.pens) {
        Prop pr;
        pr.id = nextProp_++, pr.owner = 0, pr.hash = hash, pr.size = pen.size(), pr.xf = xf, pr.stats = st;
        std::vector<uint8_t> forma;
        std::vector<std::pair<std::string, std::string>> scripts;
        if (!readProp(pen, pr.cfg, forma, scripts)) return;
        props_[pr.id] = pr;
        worldProps_.insert(pr.id);
        physicsProp(pr);
        for (auto& q : peers_)
            if (q->stage == Peer::Joined && !q->closing) sendProp(*q, pr);
    }
}

void Host::clearWorldThings() {
    for (uint32_t id : worldScreens_) removeScreen(id);
    for (uint32_t id : worldProps_) removeProp(id);
    worldScreens_.clear(), worldProps_.clear();
}

bool Host::setScreenUrl(uint32_t id, const std::string& url) {
    auto it = screens_.find(id);
    if (it == screens_.end() || it->second.kind != ScreenKind::Browser) return false;
    it->second.url = url.substr(0, 2000);
    Writer w;
    w.u32(id);
    writeScreen(w, it->second);
    toAll(Msg::ScreenMoved, w, find(it->second.owner));
    return true;
}

// ---- streams from this computer ----
bool Host::streamPort(uint16_t port) const {
    if (!port || port == listener_.port()) return false;
    for (const auto& [id, sc] : screens_) {
        uint16_t at = 0;
        std::string path;
        if (sc.kind == ScreenKind::Browser && parseStreamUrl(sc.url, at, path) && at == port) return true;
    }
    return false;
}

void Host::onStreamOpen(Peer& p, Reader& r) {
    const uint32_t version = r.u32();
    const std::vector<uint8_t> token = r.bytes(32);
    const uint16_t port = r.u16();
    if (!r.ok || version != PROTOCOL_VERSION || token.size() != 32) return refuse(p, "a garbled stream");
    const Peer* who = nullptr;
    for (const auto& q : peers_) {
        if (q->stage != Peer::Joined || q->closing || q->streamToken.size() != 32) continue;
        uint8_t diff = 0;
        for (size_t i = 0; i < 32; ++i) diff |= uint8_t(q->streamToken[i] ^ token[i]);
        if (!diff) who = q.get();
    }
    if (!who || !streamPort(port) || relay_.countOf(who->id) >= 32) return refuse(p, "no such stream");
    const uint32_t id = who->id;
    p.conn->send(Msg::StreamReady, Writer());
    if (!p.conn->flush() || p.conn->queuedBytes()) return refuse(p, "no such stream");
    p.closing = true;   // (no player: its socket is the relay's now)
    relay_.add(p.conn->release(), beginConnect(htonl(INADDR_LOOPBACK), port), id, port);
}

void Host::checkStreams() {
    if (!relay_.count()) return;
    std::set<uint32_t> here;
    for (const auto& q : peers_)
        if (q->stage == Peer::Joined && !q->closing) here.insert(q->id);
    relay_.closeWhere([&](uint32_t who, uint16_t port) { return !here.count(who) || !streamPort(port); });
}

} // namespace spatia
