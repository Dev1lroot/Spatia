#include "client/avatar_streams.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>

namespace spatia {

namespace {
constexpr double SHOWN_FOR = 10;   // seconds without anything new (a bad line: it stands still): the default avatar again
double msSince(std::chrono::steady_clock::time_point t) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); }
}

AvatarStreams::AvatarStreams() {
    sender_ = std::thread([this] {
        for (;;) {
            std::function<std::vector<Ready>()> f;
            {
                std::unique_lock<std::mutex> l(m_);
                cv_.wait(l, [&] { return quit_ || !jobs_.empty(); });
                if (quit_) return;
                f = std::move(jobs_.front()), jobs_.pop_front();
            }
            std::vector<Ready> out = f();
            std::lock_guard<std::mutex> l(m_);
            for (Ready& x : out) ready_.push_back(std::move(x));
        }
    });
    reader_ = std::thread([this] {
        for (;;) {
            In in;
            {
                std::unique_lock<std::mutex> l(m_);
                cv_.wait(l, [&] { return quit_ || !in_.empty(); });
                if (quit_) return;
                if (forgetAll_) reading_.clear(), forgetAll_ = false;
                for (uint32_t id : forget_) reading_.erase(id);
                forget_.clear();
                in = std::move(in_.front()), in_.pop_front();
            }
            std::vector<uint8_t> packet;
            Out o;
            o.from = in.from;
            if (!seal::open(in.sealed, in.key, in.owner, packet)) continue;
            Reading& rd = reading_[in.from];
            bool told = false;
            switch (stream::kindOf(packet)) {
            case stream::PICTURE:
                o.picture = std::make_unique<stream::Picture>();
                told = stream::readPicture(packet, *o.picture);
                break;
            case stream::LOOK: {
                stream::Piece p;
                if (!stream::readPiece(packet, p)) break;
                if (p.offset == 0) rd.id = p.id, rd.bytes.clear(), rd.skin.reset();
                if (p.id != rd.id || p.offset != rd.bytes.size() || rd.skin) break;   // (a piece missing: all asked for again, by the first frame)
                rd.bytes.insert(rd.bytes.end(), p.data.begin(), p.data.end());
                if (rd.bytes.size() < p.total) break;
                rd.skin = std::make_unique<stream::Skin>();
                if (rd.skin->readLook(rd.bytes, p.id)) {
                    o.look = std::make_unique<Model>();
                    o.look->materials = rd.skin->materials, o.hues = rd.skin->hues;
                    told = true;
                } else rd.skin.reset();
                rd.bytes = {};
                break;
            }
            case stream::PATCH:
                // (the host can't count it: we do, by its rules)
                if (!rd.skin || !rd.skin->readPatch(packet)) break;
                if (ModelStats st = rd.skin->model.stats; !checkAvatar(in.policy, st).empty()) {
                    rd.skin.reset();
                    break;
                }
                o.patch = std::make_unique<Model>(rd.skin->model);
                told = true;
                break;
            case stream::FRAME: {
                double at = 0;
                const auto got = rd.skin ? rd.skin->pose(packet, at) : stream::Skin::Lost;
                if (got == stream::Skin::Lost) o.ask = told = rd.bytes.empty();   // (not while its look is on its way)
                if (got != stream::Skin::Moved) break;
                for (const ModelBatch& b : rd.skin->model.batches) o.verts.push_back(b.verts);
                o.stand = rd.skin->stand;
                told = true;
                break;
            }
            }
            if (!told) continue;
            std::lock_guard<std::mutex> l(m_);
            if (!forget_.count(in.from) && !forgetAll_) out_.push_back(std::move(o));
        }
    });
}

AvatarStreams::~AvatarStreams() {
    {
        std::lock_guard<std::mutex> l(m_);
        quit_ = true;
    }
    cv_.notify_all();
    sender_.join(), reader_.join();
}

void AvatarStreams::job(std::function<std::vector<Ready>()> f) {
    {
        std::lock_guard<std::mutex> l(m_);
        jobs_.push_back(std::move(f));
    }
    cv_.notify_all();
}

void AvatarStreams::attach(Session& s) {
    s.onStream = [this, &s](uint32_t from, std::vector<uint8_t>&& sealed) {
        const Session::Peer& p = s.peers[from];
        {
            std::lock_guard<std::mutex> l(m_);
            if (in_.size() > 200) return;   // (far behind: a slow computer, or a flood)
            in_.push_back({from, p.streamKey, p.key, s.policy, std::move(sealed)});
        }
        cv_.notify_all();
    };
    s.onStreamAsk = [this](uint32_t from) { asks_.insert(from); };
}

void AvatarStreams::clear() {
    for (auto& [id, t] : theirs_)
        if (t.tex) glDeleteTextures(1, &t.tex);
    theirs_.clear();
    surface_.reset(), surfaceOf_.reset(), surfaceFor_.clear(), tos_.reset(), frameAt_.clear(), eyeWas_.clear(), eyeVel_.clear(), asks_.clear();
    pictureAt_.clear(), drawn_.clear();
    std::lock_guard<std::mutex> l(m_);
    in_.clear(), out_.clear(), jobs_.clear(), ready_.clear();
    forgetAll_ = true;
}

// ---- ours ----
void AvatarStreams::send(Session& s, Renderer& r, const Mine& me, double now, float time) {
    std::vector<uint32_t> to;
    if (s.state() == Session::State::Joined && s.avatarProtected() && me.avatar && me.avatar->gpu && me.bones && !me.bones->empty())
        for (const auto& [id, p] : s.peers)
            if (p.seesStream && p.posed) to.push_back(id);
    {   // what the thread has made: sent
        std::deque<Ready> go;
        {
            std::lock_guard<std::mutex> l(m_);
            go.swap(ready_);
        }
        while (!go.empty()) {
            const Ready& x = go.front();
            if (s.sendStream(x.to, x.sealed, x.whole)) cost.bytes += double(x.sealed.size()), ++cost.packets;
            else if (me.mode == 4 && !to.empty() && x.sealed.size() <= 1000 * 1024) break;   // (the line is full. What follows needs it: they wait)
            else ++cost.skipped;
            go.pop_front();
        }
        if (!go.empty()) {
            std::lock_guard<std::mutex> l(m_);
            ready_.insert(ready_.begin(), std::make_move_iterator(go.begin()), std::make_move_iterator(go.end()));
        }
    }
    if (me.mode == 3) sendPictures(s, r, me, to, now, time);
    else if (me.mode == 4 && !to.empty()) sendSurface(s, me, to, now);
}

void AvatarStreams::sendPictures(Session& s, Renderer& r, const Mine& me, const std::vector<uint32_t>& to, double now, float time) {
    if (to.empty() && drawn_.empty()) return;
    if (!fbo_) {
        glGenFramebuffers(1, &fbo_), glGenTextures(1, &tex_), glGenRenderbuffers(1, &depth_);
        glBindTexture(GL_TEXTURE_2D, tex_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, ATLAS, ATLAS, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glBindRenderbuffer(GL_RENDERBUFFER, depth_);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, ATLAS, ATLAS);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex_, 0);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth_);
    }
    if (!drawn_.empty()) {   // the last ones drawn, read back and handed to the thread
        const auto t = std::chrono::steady_clock::now();
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
        auto all = std::make_shared<Image>();
        all->w = ATLAS, all->h = drawnH_;
        all->rgba.resize(size_t(ATLAS) * size_t(drawnH_) * 4);
        glReadPixels(0, 0, ATLAS, drawnH_, GL_RGBA, GL_UNSIGNED_BYTE, all->rgba.data());
        cost.readMs += msSince(t);
        size_t waiting;
        {
            std::lock_guard<std::mutex> l(m_);
            waiting = jobs_.size();
        }
        if (waiting < 3)
            job([all, cells = std::move(drawn_), key = s.myStreamKey(), owner = s.myKey()]() mutable {
                std::vector<Ready> out;
                for (Cell& c : cells) {
                    c.p.img.w = c.p.img.h = c.n;
                    c.p.img.rgba.resize(size_t(c.n) * size_t(c.n) * 4);
                    for (int y = 0; y < c.n; ++y) std::copy(all->px(c.x, c.y + y), all->px(c.x, c.y + y) + size_t(c.n) * 4, c.p.img.px(0, y));
                    out.push_back({{c.to}, seal::close(stream::packPicture(c.p, 75), key, owner), false});
                }
                return out;
            });
        else ++cost.skipped;
        drawn_.clear();
    }
    // who is due: the nearest first
    const Avatar& a = *me.avatar;
    vec3 lo(1e30f, 1e30f, 1e30f), hi(-1e30f, -1e30f, -1e30f);
    const Model& m = a.gpu->model;
    for (size_t b = 0; b < m.bones.size() && b < me.bones->size(); ++b)
        for (const V3& e : {m.bones[b].head, m.bones[b].tail}) {
            const vec3 p = (*me.bones)[b].transformPoint({e.x, e.y, e.z});
            lo = vec3(std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)), hi = vec3(std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z));
        }
    if (!(hi.x >= lo.x)) return;
    const vec3 mid = (lo + hi) * 0.5f;
    const float R = std::clamp(length(hi - lo) * 0.5f + 0.22f, 0.3f, 10.0f);   // (its flesh round its bones)
    std::vector<std::pair<float, uint32_t>> due;
    for (uint32_t id : to) {
        const V3& h = s.peers[id].pose.headPos;
        const float d = length(vec3(h.x, h.y, h.z) - mid);
        const double every = d > FAR_OFF ? FAR_RATE : RATE;
        double& at = pictureAt_[id];
        if (now - at < every - 0.002) continue;
        due.push_back({d, id});
    }
    if (due.empty()) return;
    std::sort(due.begin(), due.end());
    if (due.size() > size_t(MAX_VIEWERS)) due.resize(size_t(MAX_VIEWERS));
    const auto t = std::chrono::steady_clock::now();
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, ATLAS, ATLAS);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    r.cover = true;
    int x = 0, y = 0, row = 0;
    for (const auto& [d, id] : due) {
        const V3& h = s.peers[id].pose.headPos;
        Cell c;
        c.to = id;
        vec3 from = vec3(h.x, h.y, h.z) - mid;
        if (length(from) < 0.01f) from = vec3(0, 0, 1);
        const float dist = std::max(length(from), R * 1.15f);   // (closer than that: seen from there)
        c.p.at = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        c.p.middle = mid, c.p.eye = mid + normalize(from) * dist;
        const float half = std::asin(std::min(0.9f, R / dist));
        c.p.half = dist * std::tan(half);
        // as many pixels as it takes on their screen, by steps of 32
        c.n = std::clamp((int(float(me.screenHeight) * std::tan(half) / std::tan(35 * 3.14159265f / 180)) + 31) / 32 * 32, 64, stream::MAX_PICTURE);
        if (x + c.n > ATLAS) x = 0, y += row, row = 0;
        if (y + c.n > ATLAS) break;
        c.x = x, c.y = y, x += c.n, row = std::max(row, c.n);
        View v;
        const vec3 fwd = normalize(mid - c.p.eye);
        v.eye = c.p.eye;
        v.view = mat4::lookDir(v.eye, fwd, std::fabs(fwd.y) > 0.99f ? vec3(0, 0, 1) : vec3(0, 1, 0));
        v.proj = mat4::perspective(half * 2, 1, std::max(0.02f, dist - R * 1.5f), dist + R * 2);
        v.width = v.height = c.n;
        glViewport(c.x, c.y, c.n, c.n);
        r.beginScene(v, time);
        DrawState st = me.state;
        st.bones = me.bones;
        r.draw(*a.gpu, me.root, st);
        pictureAt_[id] = now;
        drawn_.push_back(std::move(c));
    }
    drawnH_ = std::min(ATLAS, y + row);
    r.cover = false;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    cost.drawMs += msSince(t), ++cost.ticks;
}

void AvatarStreams::sendSurface(Session& s, const Mine& me, const std::vector<uint32_t>& to, double now) {
    if (now - sentAt_ < RATE - 0.002 || !me.model) return;
    sentAt_ = now;
    const auto t = std::chrono::steady_clock::now();
    auto same = [](const auto* a, const auto& b) { return a ? *a == b : b.empty(); };
    if (surfaceOf_ != me.model || surfaceFor_ != s.myAvatarHash || !same(me.state.parts, wornParts_) || !same(me.state.textures, wornTextures_) || !same(me.state.hues, wornHues_)) {
        // worn otherwise: another surface (made by the thread)
        surfaceOf_ = me.model, surfaceFor_ = s.myAvatarHash;
        wornParts_ = me.state.parts ? *me.state.parts : std::vector<uint8_t>{};
        wornTextures_ = me.state.textures ? *me.state.textures : std::vector<int>{};
        wornHues_ = me.state.hues ? *me.state.hues : std::vector<float>{};
        uint32_t id = 0;
        const std::vector<uint8_t> rnd = randomBytes(4);
        std::copy(rnd.begin(), rnd.end(), reinterpret_cast<uint8_t*>(&id));
        surface_ = std::make_shared<stream::Surface>();
        tos_ = std::make_shared<Tos>();
        job([sf = surface_, model = me.model, id, parts = wornParts_, tex = wornTextures_, hues = wornHues_] {
            std::string err;
            if (!sf->make(model, id, parts.empty() ? nullptr : &parts, tex.empty() ? nullptr : &tex, hues.empty() ? nullptr : &hues, err)) sf->look.clear();
            return std::vector<Ready>{};
        });
    }
    size_t waiting;
    {
        std::lock_guard<std::mutex> l(m_);
        waiting = jobs_.size() + (ready_.empty() ? 0 : 2);
    }
    if (waiting > 1 || s.queued() > 256 * 1024) {   // (the thread or the line is behind: this one left out, not queued)
        ++cost.skipped;
        return;
    }
    struct Who {
        uint32_t id;
        vec3 eye;
        float dist;
        bool ask;
    };
    std::vector<Who> due;
    const vec3 stand(me.stand.pos.x, me.stand.pos.y, me.stand.pos.z);
    for (uint32_t id : to) {
        const Session::Peer& p = s.peers[id];
        const vec3 eye(p.pose.headPos.x, p.pose.headPos.y, p.pose.headPos.z);
        // where they will be when this comes to them, as they move now
        auto& [was, wasAt] = eyeWas_[id];
        vec3& vel = eyeVel_[id];
        if (length(eye - was) > 1e-4f || now - wasAt > 0.25) {
            const double dt = now - wasAt;
            const vec3 v2 = dt > 0.01 && dt < 1 ? (eye - was) * float(1 / dt) : vec3(0, 0, 0);
            vel = length(v2) < 12 ? vel * 0.6f + v2 * 0.4f : vec3(0, 0, 0);
            was = eye, wasAt = now;
        }
        const vec3 off = stand + vec3(0, 1, 0) - eye;
        const float dist = length(off);
        // fewer for those far off, and for those looking elsewhere
        const Quat& q = p.pose.headRot;
        const vec3 look(-2 * (q.x * q.z + q.w * q.y), -2 * (q.y * q.z - q.w * q.x), -(1 - 2 * (q.x * q.x + q.y * q.y)));
        const bool away = dist > 1.5f && dot(look, off) < 0.2f * dist;
        const double every = away || dist > 12 ? 1.0 / 10 : dist > 5 ? 1.0 / 15 : RATE;
        const bool ask = asks_.erase(id) > 0;
        if (!ask && now - frameAt_[id] < every - 0.002) continue;
        frameAt_[id] = now;
        due.push_back({id, eye + vel * 0.15f, dist, ask});
    }
    if (due.empty()) return;
    job([this, sf = surface_, tos = tos_, due, here = std::set<uint32_t>(to.begin(), to.end()), bones = *me.bones, morphs = me.state.morphs ? *me.state.morphs : std::vector<float>{},
         root = me.root, st = me.stand, now, key = s.myStreamKey(), owner = s.myKey()] {
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<Ready> out;
        std::erase_if(*tos, [&](const auto& x) { return !here.count(x.first); });
        if (sf->look.empty()) return out;
        const double at = std::chrono::duration<double>(t0.time_since_epoch()).count();
        const std::vector<vec3> pts = sf->pose(bones, morphs, root);
        auto one = [&](const Who& w, To& v, std::vector<Ready>& out) {
            auto give = [&](uint32_t id, const std::vector<uint8_t>& packet, bool whole) { out.push_back({{id}, seal::close(packet, key, owner), whole}); };
            if (w.ask) {   // (a frame missed: all their points anew; still not right soon after: everything)
                if (now - v.askedAt < 2) v = To();
                v.v.was.clear(), v.askedAt = now;
            }
            const size_t pieces = (sf->look.size() + stream::LOOK_PIECE - 1) / stream::LOOK_PIECE;
            if (v.looked < pieces) {   // (what it is made of, first; a piece a time)
                give(w.id, sf->piece(v.looked * stream::LOOK_PIECE), true);
                if (++v.looked < pieces) return;
            }
            const float step = std::clamp(w.dist * 0.0004f, 0.0005f, 0.004f);   // (finer than they can see from there)
            {   // how fast they go round it (or it turns before them): the faster, the more of what is round the edges
                const float c = std::cos(-st.yaw), sn = std::sin(-st.yaw);
                const vec3 d = w.eye - (st.pos + vec3(0, 1, 0)), way = normalize(vec3(d.x * c + d.z * sn, d.y, -d.x * sn + d.z * c));
                if (const double dt = now - v.wayAt; dt < 1) {
                    const float r = std::acos(std::clamp(dot(way, v.way), -1.0f, 1.0f)) / float(std::max(0.01, dt));
                    v.turning = r > v.turning ? r : v.turning + (r - v.turning) * 0.05f;   // (up at once, down slowly)
                }
                v.way = way, v.wayAt = now;
            }
            const float margin = std::min(ROUND_MOST, ROUND + v.turning * ROUND_AHEAD);
            bool fresh = v.v.order.empty() || now - v.patchAt > PATCH_LIFE;
            // (less often with many viewers, and for those who stand still)
            const double check = CHECK * std::max(1.0, double(tos->size()) / 4) * (v.turning < 0.15f ? 2.5 : 1);
            if (fresh || now - v.checkedAt > check) {
                v.checkedAt = now;
                // what they see now must be among what they have (and a little of what is round it, by then half used up)
                if (!fresh) {
                    const std::vector<uint8_t> need = sf->seenRound(pts, w.eye, margin * 0.5f, true);
                    size_t missing = 0, all = 0;
                    for (size_t i = 0; i < need.size(); ++i) all += need[i], missing += need[i] && !v.v.given[i];
                    fresh = missing * 100 > all;
                }
                if (fresh) {
                    give(w.id, sf->patch(sf->seenRound(pts, w.eye, margin), v.v, step), true);
                    v.patchAt = v.wholeAt = now, ++cost.patches;
                }
            }
            const bool whole = now - v.wholeAt > 2;   // (now and then all anew: a lost one mends itself)
            if (whole) v.wholeAt = now;
            const bool first = v.v.was.empty();   // (the ones after it need it: not to be left out)
            give(w.id, sf->frame(pts, st, at, v.v, whole), first);
        };
        // several viewers: on a few threads, a quarter of the cores at most (the game needs the rest)
        std::vector<To*> their;
        for (const Who& w : due) their.push_back(&(*tos)[w.id]);
        const size_t threads = std::min(due.size(), size_t(std::clamp(std::thread::hardware_concurrency() / 4, 1u, 4u)));
        std::vector<std::vector<Ready>> made(due.size());
        std::atomic<size_t> next{0};
        auto work = [&] {
            for (size_t i; (i = next++) < due.size();) one(due[i], *their[i], made[i]);
        };
        std::vector<std::future<void>> more;
        for (size_t i = 1; i < threads; ++i) more.push_back(std::async(std::launch::async, work));
        work();
        for (auto& f : more) f.get();
        for (auto& m : made)
            for (Ready& x : m) out.push_back(std::move(x));
        cost.threadUs += int(msSince(t0) * 1000);
        return out;
    });
    cost.drawMs += msSince(t), ++cost.ticks;
}

// ---- others' ----
void AvatarStreams::update(Session& s, Renderer& r, double now) {
    for (auto it = theirs_.begin(); it != theirs_.end();) {
        auto p = s.peers.find(it->first);
        if (p != s.peers.end() && p->second.streams && p->second.avatarSealed && (now - it->second.heardAt < SHOWN_FOR + 5)) {
            ++it;
            continue;
        }
        if (it->second.tex) glDeleteTextures(1, &it->second.tex);
        {
            std::lock_guard<std::mutex> l(m_);
            forget_.insert(it->first);
        }
        it = theirs_.erase(it);
    }
    for (auto it = eyeWas_.begin(); it != eyeWas_.end();) it = s.peers.count(it->first) ? std::next(it) : (frameAt_.erase(it->first), eyeVel_.erase(it->first), eyeWas_.erase(it));
    for (auto it = pictureAt_.begin(); it != pictureAt_.end();) it = s.peers.count(it->first) ? std::next(it) : pictureAt_.erase(it);
    std::deque<Out> got;
    {
        std::lock_guard<std::mutex> l(m_);
        got.swap(out_);
    }
    // (of each player's only the latest goes to the card)
    std::map<uint32_t, size_t> last;
    std::map<uint32_t, std::unique_ptr<Model>> pending;   // (a patch goes to the card with the first frame of it)
    for (size_t i = 0; i < got.size(); ++i)
        if (got[i].picture || !got[i].verts.empty()) last[got[i].from] = i;
    for (auto& [id, t] : theirs_)
        if (t.next) pending[id] = std::move(t.next);
    for (size_t i = 0; i < got.size(); ++i) {
        Out& o = got[i];
        if (!s.peers.count(o.from)) continue;
        Theirs& t = theirs_[o.from];
        if (o.ask) {
            if (now - t.askedAt > 0.3) s.askStream(o.from), t.askedAt = now;
            t.heardAt = std::max(t.heardAt, now - SHOWN_FOR);
            continue;
        }
        if (o.look) {
            t.look = r.upload(std::move(*o.look)), t.hues = std::move(o.hues);
            continue;
        }
        if (o.patch) {
            pending[o.from] = std::move(o.patch);
            continue;
        }
        if (last[o.from] != i) continue;
        if (o.picture) {
            const bool fresh = !t.tex;
            if (fresh) glGenTextures(1, &t.tex);
            glBindTexture(GL_TEXTURE_2D, t.tex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, o.picture->img.w, o.picture->img.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, o.picture->img.rgba.data());
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            t.shown = std::move(*o.picture), t.shown.img = Image();
            t.picture = true, t.gpu.reset();
        } else if (auto f = pending.find(o.from); f != pending.end() && t.look && f->second->batches.size() == o.verts.size()) {
            for (size_t b = 0; b < o.verts.size(); ++b)
                if (f->second->batches[b].verts.size() == o.verts[b].size()) f->second->batches[b].verts = std::move(o.verts[b]);
            t.gpu = r.upload(std::move(*f->second), t.look);
            for (GpuModel::Batch& b : t.gpu->batches) b.still = false;
            pending.erase(f);
            t.stand = o.stand, t.picture = false;
        } else if (t.gpu && o.verts.size() == t.gpu->batches.size()) {
            for (size_t b = 0; b < o.verts.size(); ++b) r.reshape(*t.gpu, b, o.verts[b]);
            t.stand = o.stand, t.picture = false;
        } else continue;
        t.heardAt = now;
    }
    for (auto& [id, m] : pending) theirs_[id].next = std::move(m);
}

bool AvatarStreams::has(uint32_t peer, double now) const {
    auto it = theirs_.find(peer);
    return it != theirs_.end() && now - it->second.heardAt < SHOWN_FOR && (it->second.picture || it->second.gpu);
}

bool AvatarStreams::draw(uint32_t peer, Renderer& r, double now, const stream::Stand& stand) const {
    if (!has(peer, now)) return false;
    const Theirs& t = theirs_.at(peer);
    if (!t.picture) {
        DrawState st;
        st.hues = &t.hues;
        const vec3 d = stand.pos - t.stand.pos;   // (gone elsewhere since: where the frame says)
        r.draw(*t.gpu, stream::standMat(length(d) < 1.5f ? stand : t.stand), st);
        return true;
    }
    // the picture, standing where the avatar was, square to where it was seen from
    const vec3 z = normalize(t.shown.eye - t.shown.middle);
    const vec3 x = normalize(cross(std::fabs(z.y) > 0.99f ? vec3(0, 0, 1) : vec3(0, 1, 0), z)), y = cross(z, x);
    const float k = t.shown.half * 2;
    mat4 m;
    m.m[0] = x.x * k, m.m[1] = x.y * k, m.m[2] = x.z * k;
    m.m[4] = y.x * k, m.m[5] = y.y * k, m.m[6] = y.z * k;
    m.m[8] = z.x, m.m[9] = z.y, m.m[10] = z.z;
    m.m[12] = t.shown.middle.x, m.m[13] = t.shown.middle.y, m.m[14] = t.shown.middle.z;
    r.panel(t.tex, m);
    return true;
}

} // namespace spatia
