// The host's physics: Spatia's props, players and level on Animus' physics engine (../Animus: physics/PhysicsEngine,
// the one Forma's Game Mode runs on; Jolt Physics underneath, Jorrit Rouwe and contributors, MIT licence).
#include "server/physics.hpp"
#include "common/level_shape.hpp"

#include "physics/PhysicsEngine.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_map>

namespace spatia {

namespace {

using animus::PhysicsEngine;
using Key = PhysicsEngine::Key;

// what a body is, in its key: its kind (high word) and its number (a prop's, a peer's, a part's)
enum Tag : Key { T_PROP = 1, T_BODY = 2, T_PART = 3, T_HAND_L = 4, T_HAND_R = 5 };
Key tag(Tag t, uint32_t n) { return (Key(t) << 32) | n; }
uint32_t groupOf(uint32_t peer) { return peer + 1; }   // (a player's body and hands: their group, never 0)

animus::PVec P(V3 v) { return {v.x, v.y, v.z}; }
animus::PQuat P(const Quat& q) { return {q.x, q.y, q.z, q.w}; }
V3 S(animus::PVec v) { return {v.x, v.y, v.z}; }
Quat S(const animus::PQuat& q) { return {q.x, q.y, q.z, q.w}; }
bool finite(V3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

PhysicsEngine::Settings settingsFor(int threads) {
    PhysicsEngine::Settings s;   // (Y up, 60 steps a second, at most 6 a call)
    s.gravity = {0, -9.81f, 0};
    s.step = Physics::STEP;
    s.threads = threads;
    return s;
}

// a column-major 4 x 4 as its place, its turn (its columns made unit length) and its scale along each of its axes
void partXf(const float m[16], animus::PPose& pose, V3& scale) {
    V3 x{m[0], m[1], m[2]}, y{m[4], m[5], m[6]};
    const float sx = std::sqrt(x.x * x.x + x.y * x.y + x.z * x.z), sy = std::sqrt(y.x * y.x + y.y * y.y + y.z * y.z);
    const float sz = std::sqrt(m[8] * m[8] + m[9] * m[9] + m[10] * m[10]);
    scale = {sx, sy, sz};
    auto unit = [](V3 v, V3 or_) {
        const float l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
        return l > 1e-8f ? V3{v.x / l, v.y / l, v.z / l} : or_;
    };
    auto cross = [](V3 a, V3 b) { return V3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; };
    x = unit(x, {1, 0, 0});
    const V3 z = unit(cross(x, unit(y, {0, 1, 0})), {0, 0, 1});
    y = cross(z, x);
    // (a rotation matrix's quaternion)
    const float tr = x.x + y.y + z.z;
    Quat q;
    if (tr > 0) {
        const float s = std::sqrt(tr + 1) * 2;
        q = {(y.z - z.y) / s, (z.x - x.z) / s, (x.y - y.x) / s, s / 4};
    } else if (x.x > y.y && x.x > z.z) {
        const float s = std::sqrt(1 + x.x - y.y - z.z) * 2;
        q = {s / 4, (y.x + x.y) / s, (z.x + x.z) / s, (y.z - z.y) / s};
    } else if (y.y > z.z) {
        const float s = std::sqrt(1 + y.y - x.x - z.z) * 2;
        q = {(y.x + x.y) / s, s / 4, (z.y + y.z) / s, (z.x - x.z) / s};
    } else {
        const float s = std::sqrt(1 + z.z - x.x - y.y) * 2;
        q = {(z.x + x.z) / s, (z.y + y.z) / s, s / 4, (x.y - y.x) / s};
    }
    pose.pos = {m[12], m[13], m[14]};
    pose.rot = P(q);
}

} // namespace

struct Physics::Impl {
    PhysicsEngine engine;
    explicit Impl(int threads) : engine(settingsFor(threads)) {}

    struct PropRec {
        std::string hash;
        PropBody b;
        bool inWorld = false;
    };
    std::unordered_map<uint32_t, PropRec> props;
    struct PlayerRec {
        float height = 0;
        bool body = false, hand[2] = {false, false};
    };
    std::unordered_map<uint32_t, PlayerRec> players;
    std::map<int, bool> parts;
    std::vector<PhysicsEngine::Moved> moved;
};

Physics::Physics(int threads) : d_(std::make_unique<Impl>(threads)) { setLevel({}, {}); }

Physics::~Physics() = default;

void Physics::setLevel(const std::vector<float>& tris, const std::vector<ModelWater>& water) {
    d_->engine.setStatic(tris);
    d_->engine.setFloor(tris.empty(), 0);   // (the flat world: a floor without end, its top at y = 0)
    std::vector<PhysicsEngine::Water> ws;
    for (const ModelWater& w : water) {
        PhysicsEngine::Water e;
        e.min = P(w.min), e.max = P(w.max);
        e.surface = [w](animus::PVec p) { return w.flat ? w.level : w.surfaceAbove({p.x, p.y, p.z}); };
        ws.push_back(std::move(e));
    }
    d_->engine.setWater(std::move(ws));
}

void Physics::addPart(int part, const std::vector<float>& tris, const float m[16]) {
    if (tris.empty()) return;
    animus::PPose pose;
    V3 sc;
    partXf(m, pose, sc);
    // (scaled in its placement: the scale goes into its triangles, the turn and the place into its body)
    std::vector<float> scaled(tris);
    if (sc.x > 1e-4f && sc.y > 1e-4f && sc.z > 1e-4f)
        for (size_t i = 0; i + 2 < scaled.size(); i += 3) scaled[i] *= sc.x, scaled[i + 1] *= sc.y, scaled[i + 2] *= sc.z;
    const std::string shape = "part:" + std::to_string(part);
    d_->engine.addShape(shape, scaled);
    PhysicsEngine::Body b;
    b.shape = shape;
    b.pose = pose;
    b.motion = PhysicsEngine::Motion::Kinematic;
    b.friction = 0.6f;
    d_->engine.removeBody(tag(T_PART, uint32_t(part)));   // (made again: its shape is new)
    d_->engine.setBody(tag(T_PART, uint32_t(part)), b);
    d_->parts[part] = true;
}

void Physics::movePart(int part, const float m[16], double now) {
    if (!d_->parts.count(part)) return;
    animus::PPose pose;
    V3 sc;
    partXf(m, pose, sc);
    d_->engine.moveTo(tag(T_PART, uint32_t(part)), pose, now);
}

void Physics::clearParts() {
    for (auto& [n, on] : d_->parts) {
        d_->engine.removeBody(tag(T_PART, uint32_t(n)));
        d_->engine.removeShape("part:" + std::to_string(n));
    }
    d_->parts.clear();
}

bool Physics::hasShape(const std::string& hash) const { return d_->engine.hasShape(hash); }

void Physics::addShape(const std::string& hash, const Model& m) {
    std::vector<float> tris;
    solidTriangles(m, tris);
    if (tris.empty()) {   // (nothing said to collide: all of it, else it would fall through the world)
        Model all = m;
        for (ModelBatch& b : all.batches) b.solid = true;
        solidTriangles(all, tris);
    }
    d_->engine.addShape(hash, tris);
}

void Physics::setProp(uint32_t id, const std::string& hash, const PropBody& b, V3 vel, V3 spin) {
    if (!finite(b.xf.pos) || !finite(vel) || !finite(spin)) return;
    Impl::PropRec& r = d_->props[id];
    r.hash = hash, r.b = b;
    const Key key = tag(T_PROP, id);
    // neither falling nor colliding (or no shape): not in the world at all
    if (!(b.gravity || b.collide) || !d_->engine.hasShape(hash)) {
        d_->engine.removeBody(key);
        r.inWorld = false;
        return;
    }
    PhysicsEngine::Body e;
    e.shape = hash;
    e.pose.pos = P(b.xf.pos), e.pose.rot = P(b.xf.rot);
    e.scale = b.xf.scale;
    // held: moved by the hand (its triangles as they are, unless it falls when let go); falling: on its own; else fixed
    e.motion = b.holder ? PhysicsEngine::Motion::Kinematic : b.gravity ? PhysicsEngine::Motion::Dynamic : PhysicsEngine::Motion::Fixed;
    e.exact = !b.gravity;
    e.mass = b.mass;
    e.friction = std::clamp(b.friction, 0.0f, 1.0f);
    e.bounce = std::clamp(b.bounce, 0.0f, 1.0f);
    d_->engine.setBody(key, e, P(vel), P(spin));
    r.inWorld = d_->engine.hasBody(key);
}

void Physics::removeProp(uint32_t id) {
    d_->engine.removeBody(tag(T_PROP, id));
    d_->props.erase(id);
}

void Physics::holdAt(uint32_t id, const Transform& xf, double now) {
    auto it = d_->props.find(id);
    if (it == d_->props.end() || !it->second.b.holder || !it->second.inWorld || !finite(xf.pos)) return;
    it->second.b.xf = xf;
    animus::PPose p;
    p.pos = P(xf.pos), p.rot = P(xf.rot);
    d_->engine.moveTo(tag(T_PROP, id), p, now);
}

void Physics::thrownBy(uint32_t id, uint32_t peer, double now) { d_->engine.ignoreFor(tag(T_PROP, id), groupOf(peer), now + 0.35); }

void Physics::setPlayer(uint32_t peer, const Pose& pose, double now) {
    if (!finite(pose.root) || !finite(pose.headPos)) return;
    Impl::PlayerRec& p = d_->players[peer];
    constexpr float R = 0.22f;
    const float h = std::clamp(pose.headPos.y - pose.root.y + 0.12f, 0.5f, 2.6f);
    animus::PPose at;
    at.pos = {pose.root.x, pose.root.y + h / 2, pose.root.z};
    if (!p.body || std::fabs(h - p.height) > 0.05f) {   // (a new body, or another height: its capsule made again)
        PhysicsEngine::Body b;
        b.radius = R, b.half = std::max(0.01f, h / 2 - R);
        b.pose = at;
        b.motion = PhysicsEngine::Motion::Kinematic;
        b.layer = PhysicsEngine::Layer::Player;
        b.group = groupOf(peer);
        d_->engine.setBody(tag(T_BODY, peer), b);
        p.body = true, p.height = h;
    }
    d_->engine.moveTo(tag(T_BODY, peer), at, now);
    // the hands (in VR: they are where the player has them, and bat what they meet)
    for (int k = 0; k < 2; ++k) {
        const Key key = tag(k ? T_HAND_R : T_HAND_L, peer);
        const bool tracked = (pose.flags & POSE_VR) && (pose.flags & (k ? POSE_RIGHT_TRACKED : POSE_LEFT_TRACKED)) && finite(pose.handPos[k]);
        if (!tracked) {
            d_->engine.removeBody(key);
            p.hand[k] = false;
            continue;
        }
        animus::PPose hp;
        hp.pos = P(pose.handPos[k]);
        if (!p.hand[k]) {
            PhysicsEngine::Body b;
            b.radius = 0.05f;
            b.pose = hp;
            b.motion = PhysicsEngine::Motion::Kinematic;
            b.layer = PhysicsEngine::Layer::Player;
            b.group = groupOf(peer);
            d_->engine.setBody(key, b);
            p.hand[k] = true;
        }
        d_->engine.moveTo(key, hp, now);
    }
}

void Physics::removePlayer(uint32_t peer) {
    for (Tag t : {T_BODY, T_HAND_L, T_HAND_R}) d_->engine.removeBody(tag(t, peer));
    d_->players.erase(peer);
}

void Physics::step(double dt, double now) { d_->engine.step(dt, now); }

void Physics::takeMoved(std::vector<Moved>& out) {
    out.clear();
    d_->engine.takeMoved(d_->moved);
    for (const PhysicsEngine::Moved& m : d_->moved) {
        if ((m.key >> 32) != T_PROP) continue;
        const uint32_t id = uint32_t(m.key & 0xffffffffu);
        auto it = d_->props.find(id);
        if (it == d_->props.end()) continue;
        Moved o;
        o.id = id;
        o.xf.pos = S(m.pose.pos), o.xf.rot = S(m.pose.rot), o.xf.scale = it->second.b.xf.scale;
        o.vel = S(m.vel), o.spin = S(m.spin);
        o.resting = m.resting;
        it->second.b.xf = o.xf;
        out.push_back(o);
    }
}

bool Physics::inWorld(uint32_t prop) const { return d_->engine.hasBody(tag(T_PROP, prop)); }

size_t Physics::bodies() const { return d_->engine.bodies(); }

} // namespace spatia
