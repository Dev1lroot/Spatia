#include "client/session.hpp"
#include "common/model.hpp"
#include "engine/sockets.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>

namespace spatia {

namespace {
constexpr size_t SEND_WINDOW = 1u << 20;
constexpr double KEEPALIVE = 5;   // a pose at least this often (the host drops the silent)
}

Session::Session() = default;
Session::~Session() { close(); }

bool Session::connect(const std::string& host, uint16_t port, const std::string& name, const std::string& keyPath,
                      const std::string& password, std::string& error) {
    close();
    if (!id_.loadOrCreate(keyPath, error)) return false;
    conn_ = std::make_unique<Connection>();
    if (!conn_->connectTo(host, port, error)) {
        conn_.reset();
        return false;
    }
    name_ = name;
    password_ = password;
    myUuid = uuidFromKey(id_.publicKey());
    Writer w;
    w.u32(PROTOCOL_VERSION);
    w.str(name);
    w.fixed(id_.publicKey().data(), id_.publicKey().size());
    conn_->send(Msg::Hello, w);
    conn_->flush();
    state_ = State::Connecting;
    closedWhy.clear();
    peers.clear(), props.clear(), theirs_.clear();
    box_.make();
    return true;
}

void Session::close() {
    if (conn_) conn_->flush(), conn_->close();
    conn_.reset();
    if (state_ != State::Idle) state_ = State::Closed;
    uploads_.clear();
    downloads_.clear();
    doors_.clear(), streamToken_.clear();
}

void Session::reset() {
    close();
    state_ = State::Idle;
    closedWhy.clear();
    myId = 0;
    serverName.clear();
    policy = Policy();
    levelHash.clear();
    levelSize = 0;
    peers.clear();
    props.clear();
    screens.clear();
    strokes.clear();
    ++strokesRevision;
    worldPoses.clear();
    events.clear();
    myAvatarHash.clear();
    avatarProblem.clear();
    mine_.clear(), placed_.clear(), theirs_.clear();
    mySealed_ = false, serverId_.clear();
    missing_.clear();
    pendingProps_.clear();
}

void Session::tick(double now) {
    now_ = now;
    if (!conn_) return;
    std::vector<Packet> in;
    const bool alive = conn_->receive(in);
    if (!in.empty()) lastHeard_ = now;
    for (const Packet& p : in) {
        handle(p, now);
        if (!conn_) return;
    }
    if (!alive) {
        if (closedWhy.empty()) closedWhy = "the connection to the host was lost";
        conn_.reset();
        state_ = State::Closed;
        return;
    }
    pollDownloads();
    pollSealed();
    // our models, a piece at a time
    while (!uploads_.empty() && conn_->queuedBytes() < SEND_WINDOW) {
        Upload& u = uploads_.front();
        auto it = mine_.find(u.hash);
        if (it == mine_.end()) {
            uploads_.pop_front();
            continue;
        }
        const std::vector<uint8_t>& b = it->second;
        const size_t n = std::min<size_t>(ASSET_CHUNK, b.size() - size_t(u.offset));
        Writer w;
        w.str(u.hash);
        w.u64(b.size());
        w.u64(u.offset);
        w.bytes(b.data() + u.offset, n);
        conn_->send(Msg::AssetChunk, w);
        u.offset += n;
        if (u.offset >= b.size()) uploads_.pop_front();
    }
    now_ = now;
    if (state_ == State::Joined && now - lastSent_ > KEEPALIVE) sendPose(lastPose_);   // (keeps us in when standing still)
    // poses eased: drawn a little behind, smoothly
    for (auto& [id, p] : peers) {
        if (!p.posed) continue;
        const float k = 0.35f;
        auto lerp = [&](V3& a, const V3& b) { a.x += (b.x - a.x) * k, a.y += (b.y - a.y) * k, a.z += (b.z - a.z) * k; };
        auto slerp = [&](Quat& a, Quat b) {   // (nlerp: near enough between frames)
            if (a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0) b = {-b.x, -b.y, -b.z, -b.w};
            a = {a.x + (b.x - a.x) * k, a.y + (b.y - a.y) * k, a.z + (b.z - a.z) * k, a.w + (b.w - a.w) * k};
            const float l = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z + a.w * a.w);
            if (l > 1e-6f) a = {a.x / l, a.y / l, a.z / l, a.w / l};
        };
        lerp(p.shown.root, p.pose.root);
        float dy = p.pose.yaw - p.shown.yaw;
        while (dy > 3.14159265f) dy -= 6.2831853f;
        while (dy < -3.14159265f) dy += 6.2831853f;
        p.shown.yaw += dy * k;
        lerp(p.shown.headPos, p.pose.headPos);
        slerp(p.shown.headRot, p.pose.headRot);
        for (int h = 0; h < 2; ++h) lerp(p.shown.handPos[h], p.pose.handPos[h]), slerp(p.shown.handRot[h], p.pose.handRot[h]);
        p.shown.flags = p.pose.flags, p.shown.posture = p.pose.posture, p.shown.bodyHips = p.pose.bodyHips;
        {   // body trackers: each bone eased to its latest turn (a bone new to the pose: as it is; one gone: dropped)
            std::vector<std::pair<uint16_t, Quat>> body = p.pose.body;
            for (auto& [bone, q] : body)
                for (const auto& [was, wq] : p.shown.body)
                    if (was == bone) {
                        Quat e = wq;
                        slerp(e, q);
                        q = e;
                        break;
                    }
            p.shown.body = std::move(body);
        }
        // the mouth and the fingers: as the latest pose has them (tracked fingers eased there, as the hands are)
        std::copy(p.pose.visemes, p.pose.visemes + 15, p.shown.visemes);
        std::copy(&p.pose.fingers[0][0], &p.pose.fingers[0][0] + 4, &p.shown.fingers[0][0]);
        for (int i = 0; i < 40; ++i) {
            uint8_t& d = (&p.shown.digits[0][0][0])[i];
            const uint8_t to = (&p.pose.digits[0][0][0])[i];
            d = std::abs(int(to) - int(d)) <= 2 ? to : uint8_t(std::lround(float(d) + (float(to) - float(d)) * k));   // (the last step: there)
        }
    }
    if (!conn_->flush()) {
        if (closedWhy.empty()) closedWhy = "the connection to the host was lost";
        conn_.reset();
        state_ = State::Closed;
    }
}

void Session::handle(const Packet& pk, double now) {
    Reader r(pk.data);
    switch (pk.type) {
    case Msg::Challenge: {
        std::vector<uint8_t> nonce(32);
        r.fixed(nonce.data(), nonce.size());
        const std::string serverId = r.str(128);
        const bool needsPassword = r.u8() != 0;
        if (!r.ok) break;
        serverId_ = serverId;
        const Signature sig = id_.sign(authMessage(serverId, nonce, name_, id_.publicKey()));
        std::array<uint8_t, 32> proof{};
        if (needsPassword) proof = passwordProof(nonce, password_);
        Writer w;
        w.fixed(sig.data(), sig.size());
        w.fixed(proof.data(), proof.size());
        conn_->send(Msg::Auth, w);
        break;
    }
    case Msg::Welcome: {
        myId = r.u32();
        serverName = r.str(64);
        policy.read(r);
        levelHash = r.str(64);
        levelSize = r.u64();
        if (!r.ok) break;
        state_ = State::Joined;
        lastSent_ = now;
        sendBlocks();
        {
            const Signature sig = id_.sign(seal::boxMessage(serverId_, box_.pub));
            Writer b;
            b.fixed(box_.pub.data(), box_.pub.size());
            b.fixed(sig.data(), sig.size());
            conn_->send(Msg::BoxKey, b);
        }
        if (!myAvatarHash.empty()) sendOffer();   // (what we bring, now that we may)
        if (!levelHash.empty()) want(levelHash);
        events.push_back({Event::Info, "joined " + serverName, 0});
        break;
    }
    case Msg::Refused:
    case Msg::Kicked: {
        closedWhy = r.str(512);
        if (closedWhy.empty()) closedWhy = pk.type == Msg::Refused ? "refused by the host" : "kicked";
        conn_->close();
        conn_.reset();
        state_ = State::Closed;
        break;
    }
    case Msg::LevelChange: {
        std::string h = r.str(64);
        const uint64_t size = r.u64();
        if (!r.ok || (!h.empty() && !assets::validHash(h))) break;
        levelHash = h, levelSize = size;
        worldPoses.clear();
        if (!levelHash.empty()) want(levelHash);
        events.push_back({Event::Info, "the world changed", 0});
        break;
    }
    case Msg::PolicyUpdate: {
        if (policy.read(r)) events.push_back({Event::Info, "the host changed its rules", 0});
        break;
    }
    case Msg::PeerJoin: {
        Peer p;
        p.id = r.u32();
        p.name = r.str(64);
        p.uuid = r.str(64);
        PublicKey key{};
        r.fixed(key.data(), key.size());
        if (!r.ok || uuidFromKey(key) != p.uuid) break;   // (the uuid is the key's: never take one on its word)
        p.key = key;
        const bool fresh = !peers.count(p.id);
        peers[p.id] = p;
        if (fresh) events.push_back({Event::Info, p.name + " is here", p.id});
        break;
    }
    case Msg::PeerLeave: {
        const uint32_t id = r.u32();
        auto it = peers.find(id);
        if (it != peers.end()) {
            events.push_back({Event::Info, it->second.name + " left", id});
            peers.erase(it);
            theirs_.erase(id);
            if (std::erase_if(strokes, [&](const auto& s) { return s.second.author == id; })) ++strokesRevision;
        }
        break;
    }
    case Msg::AvatarSet: {
        const uint32_t id = r.u32();
        const std::string hash = r.str(64);
        r.u64();
        const ModelStats s = readStats(r);
        const bool sealed = r.u8() != 0;
        if (!r.ok) break;
        if (id == myId) {
            if (!hash.empty()) avatarProblem.clear();
            break;
        }
        auto it = peers.find(id);
        if (it == peers.end()) break;
        if (auto t = theirs_.find(id); t != theirs_.end() && it->second.avatarHash != hash) t->second.erase(it->second.avatarHash);
        it->second.avatarHash = hash;
        it->second.avatarStats = s;
        it->second.avatarSealed = sealed;
        if (sealed) fetchSealed(it->second);
        break;
    }
    case Msg::PeerBox: {
        const uint32_t id = r.u32();
        PublicKey box{};
        Signature sig{};
        r.fixed(box.data(), box.size());
        r.fixed(sig.data(), sig.size());
        auto it = peers.find(id);
        if (!r.ok || it == peers.end() || !verifySignature(it->second.key, seal::boxMessage(serverId_, box), sig)) break;   // (not theirs)
        it->second.box = box, it->second.hasBox = true, it->second.seesMine = it->second.seesStream = false;
        shareAvatar();
        break;
    }
    case Msg::AvatarKey: {
        const uint32_t id = r.u32();
        const std::string h = r.str(64);
        const std::vector<uint8_t> wrapped = r.bytes(seal::WRAPPED);
        auto it = peers.find(id);
        seal::Key key{};
        if (!r.ok || it == peers.end() || !it->second.hasBox || (!h.empty() && !assets::validHash(h)) || !seal::unwrap(wrapped, h, it->second.box, box_, key)) break;
        if (h.empty()) {
            it->second.streams = true, it->second.streamKey = key;
            break;
        }
        auto& all = theirs_[id];
        if (all.count(h)) break;
        if (all.size() >= 4)   // (the one shown, and those offered since: never many)
            if (auto old = std::find_if(all.begin(), all.end(), [&](const auto& t) { return t.first != it->second.avatarHash; }); old != all.end()) all.erase(old);
        all[h].key = key;
        fetchSealed(it->second);
        break;
    }
    case Msg::AvatarStream: {
        const uint32_t id = r.u32();
        std::vector<uint8_t> b = r.bytes(1000 * 1024);
        if (r.ok && peers.count(id) && peers[id].streams && peers[id].avatarSealed && onStream) onStream(id, std::move(b));
        break;
    }
    case Msg::AvatarStreamAsk: {
        const uint32_t id = r.u32();
        if (r.ok && peers.count(id) && peers[id].seesStream && onStreamAsk) onStreamAsk(id);
        break;
    }
    case Msg::AvatarRejected: {
        avatarProblem = r.str(512);
        events.push_back({Event::Error, "your avatar: " + avatarProblem, 0});
        break;
    }
    case Msg::AssetWanted: {
        const std::string h = r.str(64);
        if (!r.ok || !mine_.count(h)) break;
        if (std::none_of(uploads_.begin(), uploads_.end(), [&](const Upload& u) { return u.hash == h; })) uploads_.push_back({h, 0});
        break;
    }
    case Msg::AssetChunk: {
        const std::string h = r.str(64);
        const uint64_t total = r.u64(), offset = r.u64();
        const std::vector<uint8_t> data = r.bytes(ASSET_CHUNK);
        auto it = downloads_.find(h);
        if (!r.ok || it == downloads_.end()) break;
        Download& d = it->second;
        if (d.checking.valid()) break;
        if (offset != d.data.size() || total > (128u << 20) || offset + data.size() > total) {
            downloads_.erase(it);
            break;
        }
        d.total = total;
        d.data.insert(d.data.end(), data.begin(), data.end());
        if (d.data.size() < total) break;
        d.checking = std::async(std::launch::async, [h, bytes = std::move(d.data)]() mutable {
            Download::Checked c;
            if (sha256Hex(bytes) != h) return c;   // (not what it was named: never kept)
            c.ok = true, c.sealed = seal::isSealed(bytes);
            if (c.sealed) c.bytes = std::move(bytes);   // (a protected avatar: never on the disk, not even sealed)
            else assets::putAs(h, bytes);
            return c;
        });
        d.data.clear();
        break;
    }
    case Msg::AssetMissing: {
        const std::string h = r.str(64);
        downloads_.erase(h);
        missing_.insert(h);
        break;
    }
    case Msg::PeerPose: {
        const uint32_t id = r.u32();
        const Pose p = readPose(r);
        auto it = peers.find(id);
        if (!r.ok || it == peers.end()) break;
        if (!it->second.posed) it->second.shown = p;
        it->second.pose = p;
        it->second.posed = true;
        break;
    }
    case Msg::PeerVoice: {
        const uint32_t id = r.u32();
        const std::vector<uint8_t> b = r.bytes(1500);
        auto it = peers.find(id);
        if (!r.ok || it == peers.end()) break;
        it->second.heardAt = now;
        if (onVoice) onVoice(id, b);
        break;
    }
    case Msg::PeerChat: {
        const uint32_t id = r.u32();
        const std::string t = r.str(512);
        if (!r.ok) break;
        std::string who = id == 0 ? "host" : id == myId ? name_ : peers.count(id) ? peers[id].name : "?";
        events.push_back({Event::Chat, "<" + who + "> " + t, id});
        break;
    }
    case Msg::PropSpawn: {
        Prop p;
        p.id = r.u32();
        p.owner = r.u32();
        p.hash = r.str(64);
        r.u64();
        p.xf = readTransform(r);
        p.stats = readStats(r);
        if (!r.ok) break;
        props[p.id] = p;
        if (p.owner == myId) pendingProps_.erase(p.id);
        want(p.hash);
        break;
    }
    case Msg::PropPhysics: {
        const uint32_t id = r.u32();
        const float mass = r.f32();
        const uint8_t flags = r.u8();
        const float friction = r.f32(), bounce = r.f32();
        auto it = props.find(id);
        if (!r.ok || it == props.end()) break;
        Prop& pr = it->second;
        pr.mass = std::isfinite(mass) ? mass : 1, pr.gravity = flags & 1, pr.collide = (flags & 2) != 0;
        pr.friction = std::isfinite(friction) ? friction : 0.5f, pr.bounce = std::isfinite(bounce) ? bounce : 0.2f;
        break;
    }
    case Msg::PropRejected: {
        const uint32_t req = r.u32();
        const std::string why = r.str(512);
        pendingProps_.erase(req);
        events.push_back({Event::Error, "can't place that: " + why, 0});
        break;
    }
    case Msg::PropMoved: {
        const uint32_t id = r.u32();
        const Transform xf = readTransform(r);
        const uint32_t holder = r.u32();
        auto it = props.find(id);
        if (!r.ok || it == props.end()) break;
        Prop& pr = it->second;
        // (in someone's hand: how fast it goes, from where it was, so it is drawn going on between their moves)
        const double dt = now - pr.movedAt;
        if (holder && holder == pr.holder && dt > 0.01 && dt < 0.3)
            pr.vel = {float((xf.pos.x - pr.xf.pos.x) / dt), float((xf.pos.y - pr.xf.pos.y) / dt), float((xf.pos.z - pr.xf.pos.z) / dt)};
        else pr.vel = {};
        pr.spin = {}, pr.movedAt = now;
        pr.xf = xf;
        pr.refused = pr.holder == myId && myId && holder != myId;   // (our own moves aren't told back to us: this is a no)
        pr.holder = holder;
        break;
    }
    case Msg::PropStates: {
        const uint16_t n = r.u16();
        for (uint16_t k = 0; k < n && r.ok; ++k) {
            const uint32_t id = r.u32();
            const Transform xf = readTransform(r);
            const V3 vel = readV3(r), spin = readV3(r);
            auto it = props.find(id);
            if (!r.ok || it == props.end() || (it->second.holder == myId && myId)) continue;   // (ours in hand: ours)
            Prop& pr = it->second;
            pr.xf.pos = xf.pos, pr.xf.rot = xf.rot, pr.vel = vel, pr.spin = spin, pr.movedAt = now, pr.holder = 0;
        }
        break;
    }
    case Msg::PeerParams: {
        const uint32_t id = r.u32();
        std::vector<uint8_t> b = r.bytes(256);
        auto it = peers.find(id);
        if (r.ok && it != peers.end()) it->second.params = std::move(b);
        break;
    }
    case Msg::ScreenSpawn:
    case Msg::ScreenMoved: {
        Screen sc;
        sc.id = r.u32();
        if (pk.type == Msg::ScreenSpawn) sc.owner = r.u32();
        else if (auto it = screens.find(sc.id); it != screens.end()) sc.owner = it->second.owner;
        else break;
        if (!readScreen(r, sc)) break;
        sc.shared = true;
        screens[sc.id] = sc;
        break;
    }
    case Msg::ScreenRejected: {
        r.u32();
        events.push_back({Event::Error, "can't put that screen up: " + r.str(512), 0});
        break;
    }
    case Msg::WorldPoses: {
        const uint32_t n = r.u32();
        for (uint32_t k = 0; k < n && r.ok && k < 100000; ++k) {
            const uint32_t i = r.u32();
            EntityPose e;
            e.a = int16_t(r.u16()), e.b = int16_t(r.u16()), e.t = r.f32();
            if (r.ok) worldPoses.push_back({i, e});
        }
        break;
    }
    case Msg::PeerHeight: {
        const uint32_t id = r.u32();
        const float cm = r.f32();
        if (!r.ok || !std::isfinite(cm)) break;
        if (id == myId) myHeightCm = cm;
        else if (auto it = peers.find(id); it != peers.end()) it->second.heightCm = cm;
        break;
    }
    case Msg::PropPoses: {
        const uint32_t prop = r.u32(), n = r.u32();
        for (uint32_t k = 0; k < n && r.ok && k < 100000; ++k) {
            PropPose pp;
            pp.prop = prop, pp.entity = r.u32();
            pp.pose.a = int16_t(r.u16()), pp.pose.b = int16_t(r.u16()), pp.pose.t = r.f32();
            if (r.ok) propPoses.push_back(pp);
        }
        break;
    }
    case Msg::ScreenGone: {
        screens.erase(r.u32());
        break;
    }
    case Msg::PropGone: {
        const uint32_t id = r.u32();
        props.erase(id);
        if (std::erase_if(strokes, [&](const auto& s) { return s.second.pen == id; })) ++strokesRevision;
        break;
    }
    case Msg::StreamToken: {
        streamToken_ = r.bytes(32);
        break;
    }
    case Msg::StrokeGrow: {
        const uint32_t id = r.u32(), pen = r.u32(), author = r.u32(), key = r.u32(), rgba = r.u32();
        const float width = r.f32();
        const bool wall = r.u8() != 0;
        const uint32_t first = r.u32();
        const uint16_t n = r.u16();
        if (!r.ok || n > 1000) break;
        std::vector<V3> pts(n), normals(wall ? n : 0);
        for (size_t i = 0; i < n; ++i) {
            pts[i] = readV3(r);
            if (wall) normals[i] = readV3(r);
        }
        if (!r.ok) break;
        Stroke& s = strokes[id];
        s.pen = pen, s.author = author, s.key = key, s.rgba = rgba, s.width = std::clamp(width, 0.001f, 0.05f);
        if (first > s.pts.size() || s.pts.size() + n > 65536) break;   // (a gap, or too long: as it is)
        if (first && s.wall != wall) break;
        s.wall = wall;
        s.pts.resize(first), s.normals.resize(wall ? first : 0);
        s.pts.insert(s.pts.end(), pts.begin(), pts.end());
        s.normals.insert(s.normals.end(), normals.begin(), normals.end());
        ++strokesRevision;
        break;
    }
    case Msg::StrokeGone: {
        const uint16_t n = r.u16();
        for (int i = 0; i < n && r.ok; ++i) strokes.erase(r.u32());
        ++strokesRevision;
        break;
    }
    default: break;
    }
}

std::string Session::streamAddress(const std::string& url) {
    uint16_t port = 0;
    std::string path;
    if (!parseStreamUrl(url, port, path) || !conn_ || state_ != State::Joined || streamToken_.size() != 32) return "";
    auto& d = doors_[port];
    if (!d) {
        sockaddr_in a{};
        socklen_t n = sizeof a;
        if (getpeername(conn_->fd(), (sockaddr*)&a, &n) != 0 || a.sin_family != AF_INET) return "";
        d = std::make_unique<StreamDoor>(a.sin_addr.s_addr, ntohs(a.sin_port), port, streamToken_);
    }
    return d->port() ? "http://127.0.0.1:" + std::to_string(d->port()) + path : "";
}

std::string Session::streamOrigin(const std::string& url) const {
    uint16_t port = 0;
    std::string path;
    if (!parseStreamUrl(url, port, path)) return "";
    auto it = doors_.find(port);
    return it == doors_.end() || !it->second->port() ? "" : "http://127.0.0.1:" + std::to_string(it->second->port());
}

void Session::sendBlocks() {
    for (const std::string& u : blockList) {
        Writer w;
        w.str(u);
        w.u8(1);
        conn_->send(Msg::Block, w);
    }
}

void Session::offerAvatar(const std::vector<uint8_t>& forma, bool protect, bool stream) {
    if (!placed_.count(myAvatarHash)) mine_.erase(myAvatarHash);   // (the one before: no longer given to anyone who asks)
    avatarProblem.clear();
    myAvatarHash.clear();
    mySealed_ = myStreams_ = false, myMadeCm_ = 0;
    for (auto& [id, p] : peers) p.seesMine = p.seesStream = false;
    if (!forma.empty() && protect) {
        ModelStats s;
        std::string err;
        if (modelStats(forma, s, err)) {
            myKey_ = seal::newKey();
            std::vector<uint8_t> sealed = seal::close(forma, myKey_, id_.publicKey());
            myAvatarHash = sha256Hex(sealed);
            mine_[myAvatarHash] = std::move(sealed);
            myStreams_ = stream, myStreamKey_ = seal::newKey();
            mySealed_ = true, myMadeCm_ = s.size.y * 100;
        } else {
            avatarProblem = "the avatar can't be read: " + err;
            events.push_back({Event::Error, "your avatar: " + avatarProblem, 0});
        }
    } else if (!forma.empty()) {
        myAvatarHash = sha256Hex(forma);
        mine_[myAvatarHash] = forma;
    }
    if (conn_ && state_ == State::Joined) sendOffer();   // (else offered when the host has let us in: Welcome)
}

void Session::sendOffer() {
    Writer w;
    w.str(myAvatarHash);
    w.u64(myAvatarHash.empty() ? 0 : mine_[myAvatarHash].size());
    w.u8(mySealed_);
    w.f32(myMadeCm_);
    conn_->send(Msg::AvatarOffer, w);
    shareAvatar();
}

bool Session::sendStream(const std::vector<uint32_t>& to, const std::vector<uint8_t>& sealed, bool whole) {
    if (!conn_ || state_ != State::Joined || !mySealed_ || to.empty() || to.size() > 255) return false;
    if (sealed.empty() || sealed.size() > 1000 * 1024 || conn_->queuedBytes() > (whole ? 1024u : 256u) * 1024u) return false;   // (voice and poses wait behind it)
    Writer w;
    w.u8(uint8_t(to.size()));
    for (uint32_t id : to) w.u32(id);
    w.u8(whole);
    w.bytes(sealed);
    conn_->send(Msg::AvatarStream, w);
    return true;
}

void Session::askStream(uint32_t of) {
    if (!conn_ || state_ != State::Joined) return;
    Writer w;
    w.u32(of);
    conn_->send(Msg::AvatarStreamAsk, w);
}

void Session::shareAvatar() {
    if (!conn_ || state_ != State::Joined || !mySealed_) return;
    for (auto& [id, p] : peers) {
        if (!p.hasBox || p.seesMine) continue;
        const bool all = !mayShow || mayShow(p.uuid);
        if (!all && (!myStreams_ || p.seesStream)) continue;
        const std::string what = all ? myAvatarHash : "";
        const std::vector<uint8_t> key = seal::wrap(all ? myKey_ : myStreamKey_, what, box_, p.box);
        if (key.empty()) continue;
        Writer w;
        w.u32(id);
        w.str(what);
        w.bytes(key);
        conn_->send(Msg::AvatarKey, w);
        p.seesMine = all, p.seesStream = !all;
    }
}

const Session::Theirs* Session::theirsOf(const Peer& p) const {
    auto it = theirs_.find(p.id);
    if (it == theirs_.end()) return nullptr;
    auto t = it->second.find(p.avatarHash);
    return t == it->second.end() ? nullptr : &t->second;
}

std::string Session::avatarWhyNot(const Peer& p) const {
    if (!p.avatarSealed || p.avatarHash.empty()) return "";
    const Theirs* t = theirsOf(p);
    if (!t) return "protected: they haven't shown it to you";
    if (!t->done) return "protected: on its way";
    if (!t->avatar.ok) return "protected: " + t->avatar.error;
    return checkAvatar(policy, t->avatar.stats);   // (the host couldn't count it: each of us does, by the host's rules)
}

std::string Session::avatarKey(const Peer& p) const {
    if (!p.avatarSealed) return p.avatarHash;
    return p.avatarHash.empty() || !avatarWhyNot(p).empty() ? "" : p.uuid + "/" + p.avatarHash;   // (theirs alone)
}

bool Session::avatarBytes(const Peer& p, std::vector<uint8_t>& out) const {
    if (!p.avatarSealed) return assets::get(p.avatarHash, out);
    const Theirs* t = theirsOf(p);
    if (!t || !t->done || !t->avatar.ok) return false;
    out = t->avatar.bytes;
    return true;
}

float Session::avatarProgress(const Peer& p) const {
    if (!p.avatarSealed) return progress(p.avatarHash);
    const Theirs* t = theirsOf(p);
    if (!t || t->done) return 1;   // (not shown to us: nothing to wait for)
    return std::min(progress(p.avatarHash), 0.99f);
}

void Session::fetchSealed(const Peer& p) {
    const Theirs* t = p.avatarSealed ? theirsOf(p) : nullptr;
    if (t && !t->begun) want(p.avatarHash);
}

void Session::openSealed(const std::string& hash, const std::vector<uint8_t>& sealed) {
    for (const auto& [id, p] : peers) {
        auto all = theirs_.find(id);
        if (!p.avatarSealed || p.avatarHash != hash || all == theirs_.end()) continue;
        auto it = all->second.find(hash);
        if (it == all->second.end() || it->second.begun) continue;
        it->second.begun = true;
        it->second.opening = std::async(std::launch::async, [sealed, key = it->second.key, owner = p.key] {
            Opened o;
            if (!seal::open(sealed, key, owner, o.bytes)) o.error = "it doesn't open with the key they gave";
            else o.ok = modelStats(o.bytes, o.stats, o.error);
            if (!o.ok) o.bytes.clear();
            return o;
        });
    }
}

void Session::pollSealed() {
    for (auto& [id, all] : theirs_)
        for (auto& [hash, t] : all) {
            if (!t.begun || t.done || t.opening.wait_for(std::chrono::seconds(0)) != std::future_status::ready) continue;
            t.avatar = t.opening.get();
            t.done = true;
            if (auto p = peers.find(id); p != peers.end() && p->second.avatarHash == hash && t.avatar.ok) p->second.avatarStats = t.avatar.stats;
        }
}

uint32_t Session::placeProp(const std::vector<uint8_t>& forma, const Transform& xf) {
    const std::string h = sha256Hex(forma);
    mine_[h] = forma, placed_.insert(h);
    const uint32_t req = nextRequest_++;
    pendingProps_[req] = xf;
    if (!conn_) return req;
    Writer w;
    w.u32(req);
    w.str(h);
    w.u64(forma.size());
    writeTransform(w, xf);
    conn_->send(Msg::PropPlace, w);
    return req;
}

void Session::setPropPhysics(uint32_t id, float mass, bool gravity, bool collide, float friction, float bounce) {
    if (!conn_) return;
    Writer w;
    w.u32(id);
    w.f32(mass);
    w.u8(uint8_t((gravity ? 1 : 0) | (collide ? 2 : 0)));
    w.f32(friction);
    w.f32(bounce);
    conn_->send(Msg::PropPhysics, w);
}

void Session::smooth(double now, double dt) {
    const float k = 1 - std::exp(-float(std::clamp(dt, 0.0, 0.1)) * 20);   // (most of the way in a twentieth of a second)
    for (auto& [id, pr] : props) {
        if (!pr.shownSet || (pr.holder && pr.holder == myId)) {   // (ours in hand: where our hand has it, as it is)
            pr.shown = pr.xf, pr.shownSet = true;
            continue;
        }
        // where it is now: where it was told, gone on by its speed and spin for as long as since (at most a tenth)
        const float age = float(std::clamp(now - pr.movedAt, 0.0, 0.1));
        const V3 at{pr.xf.pos.x + pr.vel.x * age, pr.xf.pos.y + pr.vel.y * age, pr.xf.pos.z + pr.vel.z * age};
        Quat to = pr.xf.rot;
        if (const float w = std::sqrt(pr.spin.x * pr.spin.x + pr.spin.y * pr.spin.y + pr.spin.z * pr.spin.z) * age; w > 1e-5f) {
            const float s = std::sin(w / 2) / (w / age), c = std::cos(w / 2);   // (the turn: about spin's axis, w radians)
            const Quat d{pr.spin.x * s, pr.spin.y * s, pr.spin.z * s, c}, q = to;
            to = {d.w * q.x + d.x * q.w + d.y * q.z - d.z * q.y, d.w * q.y - d.x * q.z + d.y * q.w + d.z * q.x,
                  d.w * q.z + d.x * q.y - d.y * q.x + d.z * q.w, d.w * q.w - d.x * q.x - d.y * q.y - d.z * q.z};
        }
        Transform& sh = pr.shown;
        const float dx = at.x - sh.pos.x, dy = at.y - sh.pos.y, dz = at.z - sh.pos.z;
        if (dx * dx + dy * dy + dz * dz > 4) sh.pos = at;   // (far off: there at once)
        else sh.pos = {sh.pos.x + dx * k, sh.pos.y + dy * k, sh.pos.z + dz * k};
        // (the turn: the nearer way, by as much, made unit again)
        const float dot = sh.rot.x * to.x + sh.rot.y * to.y + sh.rot.z * to.z + sh.rot.w * to.w;
        if (dot < 0) to = {-to.x, -to.y, -to.z, -to.w};
        Quat q{sh.rot.x + (to.x - sh.rot.x) * k, sh.rot.y + (to.y - sh.rot.y) * k, sh.rot.z + (to.z - sh.rot.z) * k, sh.rot.w + (to.w - sh.rot.w) * k};
        const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
        sh.rot = n > 1e-6f ? Quat{q.x / n, q.y / n, q.z / n, q.w / n} : to;
        sh.scale = pr.xf.scale;
    }
}

void Session::moveProp(uint32_t id, const Transform& xf, int hand) {
    auto it = props.find(id);
    if (it == props.end() || !conn_) return;
    it->second.xf.pos = xf.pos, it->second.xf.rot = xf.rot;
    it->second.holder = hand ? myId : 0;
    Writer w;
    w.u32(id);
    writeTransform(w, it->second.xf);
    w.u32(uint32_t(hand));
    conn_->send(Msg::PropMove, w);
}

void Session::drawStroke(uint32_t pen, uint32_t key, uint32_t rgba, float width, const std::vector<V3>& pts, const std::vector<V3>& normals) {
    if (!conn_ || state_ != State::Joined || pts.empty()) return;
    const bool wall = normals.size() == pts.size();
    for (size_t at = 0; at < pts.size(); at += 512) {
        const size_t n = std::min<size_t>(512, pts.size() - at);
        Writer w;
        w.u32(pen), w.u32(key), w.u32(rgba), w.f32(width), w.u8(wall), w.u16(uint16_t(n));
        for (size_t i = at; i < at + n; ++i) {
            writeV3(w, pts[i]);
            if (wall) writeV3(w, normals[i]);
        }
        conn_->send(Msg::StrokeDraw, w);
    }
}

void Session::eraseStrokes(uint32_t pen, const std::vector<uint32_t>& ids, bool all) {
    if (!conn_ || state_ != State::Joined) return;
    Writer w;
    w.u32(pen), w.u8(all ? 1 : 0);
    const size_t n = all ? 0 : std::min<size_t>(ids.size(), 4096);
    w.u16(uint16_t(n));
    for (size_t i = 0; i < n; ++i) w.u32(ids[i]);
    conn_->send(Msg::StrokeErase, w);
}

void Session::removeProp(uint32_t id) {
    if (!conn_) return;
    Writer w;
    w.u32(id);
    conn_->send(Msg::PropRemove, w);
}

void Session::sendPose(const Pose& p) {
    if (!conn_ || state_ != State::Joined) return;
    Writer w;
    writePose(w, p);
    conn_->send(Msg::Pose, w);
    lastPose_ = p;
    lastSent_ = now_;
}

void Session::sendVoice(const std::vector<uint8_t>& opus) {
    if (!conn_ || state_ != State::Joined || opus.empty()) return;
    Writer w;
    w.bytes(opus);
    conn_->send(Msg::Voice, w);
}

void Session::chat(const std::string& text) {
    if (!conn_ || state_ != State::Joined || text.empty()) return;
    Writer w;
    w.str(text.substr(0, 500));
    conn_->send(Msg::Chat, w);
}

void Session::block(const std::string& uuid, bool on) {
    std::erase(blockList, uuid);
    if (on) blockList.push_back(uuid);
    if (!conn_ || state_ != State::Joined) return;
    Writer w;
    w.str(uuid);
    w.u8(on);
    conn_->send(Msg::Block, w);
}

void Session::sendParams(const std::vector<uint8_t>& params) {
    if (!conn_ || state_ != State::Joined) return;
    Writer w;
    w.bytes(params.data(), std::min<size_t>(params.size(), 256));
    conn_->send(Msg::AvatarParams, w);
}

void Session::placeScreen(const Screen& sc) {
    if (!conn_ || state_ != State::Joined) return;
    Writer w;
    w.u32(nextRequest_++);
    writeScreen(w, sc);
    conn_->send(Msg::ScreenPlace, w);
}

void Session::updateScreen(const Screen& sc) {
    if (!conn_ || state_ != State::Joined) return;
    if (auto it = screens.find(sc.id); it != screens.end()) it->second = sc;
    Writer w;
    w.u32(sc.id);
    writeScreen(w, sc);
    conn_->send(Msg::ScreenUpdate, w);
}

void Session::removeScreen(uint32_t id) {
    if (!conn_) return;
    Writer w;
    w.u32(id);
    conn_->send(Msg::ScreenRemove, w);
}

void Session::worldUse(int entity) {
    if (!conn_ || state_ != State::Joined || entity < 0) return;
    Writer w;
    w.u32(uint32_t(entity));
    conn_->send(Msg::WorldUse, w);
}

void Session::setHeight(float cm) {
    if (!conn_ || state_ != State::Joined) return;
    Writer w;
    w.f32(cm);
    conn_->send(Msg::AvatarHeight, w);
}

void Session::propUse(uint32_t prop, int entity) {
    if (!conn_ || state_ != State::Joined || entity < 0) return;
    Writer w;
    w.u32(prop);
    w.u32(uint32_t(entity));
    conn_->send(Msg::PropUse, w);
}

void Session::worldTouch(int entity, bool on) {
    if (!conn_ || state_ != State::Joined || entity < 0) return;
    Writer w;
    w.u32(uint32_t(entity));
    w.u8(on);
    conn_->send(Msg::WorldTouch, w);
}

void Session::pollDownloads() {
    for (auto it = downloads_.begin(); it != downloads_.end();) {
        std::future<Download::Checked>& f = it->second.checking;
        if (!f.valid() || f.wait_for(std::chrono::seconds(0)) != std::future_status::ready) { ++it; continue; }
        const std::string h = it->first;
        const Download::Checked c = f.get();
        it = downloads_.erase(it);
        if (c.sealed) openSealed(h, c.bytes);
        else if (c.ok && onAsset) onAsset(h);
    }
}

bool Session::want(const std::string& hash) {
    if (hash.empty() || assets::has(hash)) return true;
    if (!assets::validHash(hash) || missing_.count(hash) || !conn_) return false;
    Download& d = downloads_[hash];
    if (!d.asked) {
        d.asked = true;
        Writer w;
        w.str(hash);
        conn_->send(Msg::AssetRequest, w);
    }
    return false;
}

float Session::progress(const std::string& hash) const {
    if (hash.empty() || assets::has(hash)) return 1;
    auto it = downloads_.find(hash);
    if (it == downloads_.end() || it->second.total == 0) return 0;
    if (it->second.checking.valid()) return 0.99f;
    return float(it->second.data.size()) / float(it->second.total);
}

} // namespace spatia
