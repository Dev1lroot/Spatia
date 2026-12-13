// The host's physics on Jolt Physics (Jorrit Rouwe and contributors, MIT licence: github.com/jrouwe/JoltPhysics).
#include "server/physics.hpp"
#include "common/level_shape.hpp"

#include <Jolt/Jolt.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace spatia {

namespace {

using namespace JPH;

// ---- layers: only what moves on its own (a falling prop) meets anything; the level and fixed props, what is held,
// the level's moving parts and the players meet only those ----
namespace Layer {
constexpr ObjectLayer FIXED = 0, DYNAMIC = 1, KINEMATIC = 2, PLAYER = 3;
}
namespace BroadLayer {
constexpr BroadPhaseLayer NON_MOVING(0), MOVING(1);
constexpr uint COUNT = 2;
}

class PairFilter final : public ObjectLayerPairFilter {
public:
    bool ShouldCollide(ObjectLayer a, ObjectLayer b) const override { return a == Layer::DYNAMIC || b == Layer::DYNAMIC; }
};

class BroadLayers final : public BroadPhaseLayerInterface {
public:
    uint GetNumBroadPhaseLayers() const override { return BroadLayer::COUNT; }
    BroadPhaseLayer GetBroadPhaseLayer(ObjectLayer l) const override { return l == Layer::FIXED ? BroadLayer::NON_MOVING : BroadLayer::MOVING; }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(BroadPhaseLayer l) const override { return l == BroadLayer::NON_MOVING ? "NON_MOVING" : "MOVING"; }
#endif
};

class BroadFilter final : public ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(ObjectLayer l, BroadPhaseLayer b) const override { return l == Layer::DYNAMIC || b == BroadLayer::MOVING; }
};

// what a body is, in its user data: its kind (high word) and its number (a prop's, a peer's, a part's)
enum Tag : uint64 { T_LEVEL = 0, T_PROP = 1, T_BODY = 2, T_PART = 3, T_HAND_L = 4, T_HAND_R = 5 };
uint64 tag(Tag t, uint32_t n) { return (uint64(t) << 32) | n; }
Tag tagOf(uint64 u) { return Tag(u >> 32); }
uint32_t numberOf(uint64 u) { return uint32_t(u & 0xffffffffu); }

Vec3 J(V3 v) { return Vec3(v.x, v.y, v.z); }
JPH::Quat J(const spatia::Quat& q) {
    JPH::Quat r(q.x, q.y, q.z, q.w);
    const float n = r.Length();
    return n > 1e-6f && std::isfinite(n) ? r / n : JPH::Quat::sIdentity();
}
V3 S(Vec3 v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
spatia::Quat S(JPH::Quat q) { return {q.GetX(), q.GetY(), q.GetZ(), q.GetW()}; }
bool finite(V3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

void once() {   // (Jolt's own: its allocator, its factory, its shapes' collision functions; once a process)
    static std::once_flag f;
    std::call_once(f, [] {
        RegisterDefaultAllocator();
        Factory::sInstance = new Factory();
        RegisterTypes();
    });
}

// ---- a model's shapes: one to move (a sphere, a box, or a hull of its points), one fixed (its triangles) ----
struct ShapeSet {
    RefConst<Shape> moving, fixed;
};

constexpr size_t MAX_MESH_TRIS = 250000;   // (more, and a fixed prop is its hull too)

RefConst<Shape> made(const ShapeSettings& s) {
    ShapeSettings::ShapeResult r = s.Create();
    return r.HasError() ? nullptr : r.Get();
}

// at most this many points, each the farthest along one of as many ways round (a hull can have 256 at most)
std::vector<Vec3> extremes(const std::vector<Vec3>& pts, int ways) {
    std::vector<Vec3> dirs;
    for (Vec3 a : {Vec3::sAxisX(), Vec3::sAxisY(), Vec3::sAxisZ()}) dirs.push_back(a), dirs.push_back(-a);
    const float golden = 3.14159265f * (3 - std::sqrt(5.0f));
    for (int i = 0; i < ways; ++i) {   // (a Fibonacci sphere: evenly round)
        const float y = 1 - 2 * (float(i) + 0.5f) / float(ways), r = std::sqrt(std::max(0.0f, 1 - y * y)), t = golden * float(i);
        dirs.push_back(Vec3(r * std::cos(t), y, r * std::sin(t)));
    }
    std::vector<size_t> best(dirs.size(), 0);
    std::vector<float> far(dirs.size(), -1e30f);
    for (size_t i = 0; i < pts.size(); ++i)
        for (size_t k = 0; k < dirs.size(); ++k)
            if (const float d = pts[i].Dot(dirs[k]); d > far[k]) far[k] = d, best[k] = i;
    std::sort(best.begin(), best.end());
    best.erase(std::unique(best.begin(), best.end()), best.end());
    std::vector<Vec3> out;
    for (size_t i : best) out.push_back(pts[i]);
    return out;
}

ShapeSet buildShapes(const Model& m) {
    std::vector<float> tris;
    solidTriangles(m, tris);
    if (tris.empty()) {   // (nothing said to collide: all of it, else it would fall through the world)
        Model all = m;
        for (ModelBatch& b : all.batches) b.solid = true;
        solidTriangles(all, tris);
    }
    ShapeSet out;
    std::vector<Vec3> pts;
    pts.reserve(tris.size() / 3);
    for (size_t i = 0; i + 2 < tris.size(); i += 3)
        if (std::isfinite(tris[i]) && std::isfinite(tris[i + 1]) && std::isfinite(tris[i + 2])) pts.push_back(Vec3(tris[i], tris[i + 1], tris[i + 2]));
    Vec3 lo = Vec3::sReplicate(1e30f), hi = Vec3::sReplicate(-1e30f);
    for (Vec3 p : pts) lo = Vec3::sMin(lo, p), hi = Vec3::sMax(hi, p);
    if (pts.empty()) lo = Vec3::sReplicate(-0.05f), hi = Vec3::sReplicate(0.05f);
    const Vec3 c = (lo + hi) * 0.5f, ext = hi - lo;
    const float minExt = ext.ReduceMin(), maxExt = ext.ReduceMax();
    const Vec3 halfBox = Vec3::sMax(ext * 0.5f, Vec3::sReplicate(0.005f));
    auto box = [&] { return RefConst<Shape>(new RotatedTranslatedShape(c, JPH::Quat::sIdentity(), new BoxShape(halfBox, std::min(0.05f, 0.1f * halfBox.ReduceMin())))); };
    RefConst<Shape> hull;
    if (minExt > 0.002f && pts.size() >= 4) {
        std::vector<Vec3> use = pts.size() <= 256 ? pts : extremes(pts, 240);
        ConvexHullShapeSettings hs(use.data(), int(use.size()), std::min(0.02f, 0.1f * minExt));
        hs.SetEmbedded();
        hull = made(hs);
        if (!hull && use.size() > 120) {   // (too many on the hull: fewer)
            use = extremes(pts, 120);
            ConvexHullShapeSettings hs2(use.data(), int(use.size()), std::min(0.02f, 0.1f * minExt));
            hs2.SetEmbedded();
            hull = made(hs2);
        }
    }
    // a sphere where it is one (a ball rolls true): its points round about its middle, as wide every way, and its
    // hull as full as a ball (a cube's corners are round about its middle too, but its hull is a third of the ball's)
    if (hull && minExt > 0.95f * maxExt) {
        float mean = 0;
        for (Vec3 p : pts) mean += (p - c).Length();
        mean /= float(pts.size());
        bool round = mean > 1e-3f;
        for (size_t i = 0; i < pts.size() && round; ++i) round = std::fabs((pts[i] - c).Length() - mean) < 0.04f * mean;
        if (round && hull->GetVolume() > 0.85f * 4.18879f * mean * mean * mean)
            out.moving = new RotatedTranslatedShape(c, JPH::Quat::sIdentity(), new SphereShape(mean));
    }
    // a box where it is one (its hull fills its box): a box's faces are flatter to rest on; else the hull
    if (!out.moving && hull && hull->GetVolume() < 0.985f * ext.GetX() * ext.GetY() * ext.GetZ()) out.moving = hull;
    if (!out.moving) out.moving = box();   // (a box, or flat: a board)
    if (tris.size() / 9 <= MAX_MESH_TRIS && !tris.empty()) {
        TriangleList tl;
        tl.reserve(tris.size() / 9);
        for (size_t i = 0; i + 8 < tris.size(); i += 9)
            tl.push_back(Triangle(Float3(tris[i], tris[i + 1], tris[i + 2]), Float3(tris[i + 3], tris[i + 4], tris[i + 5]), Float3(tris[i + 6], tris[i + 7], tris[i + 8])));
        MeshShapeSettings ms(tl);
        ms.SetEmbedded();
        out.fixed = made(ms);
    }
    if (!out.fixed) out.fixed = out.moving;
    return out;
}

} // namespace

// ---- the world ----
struct Physics::Impl : ContactListener {
    std::unique_ptr<TempAllocatorImpl> temp;
    std::unique_ptr<JobSystemThreadPool> jobs;
    BroadLayers broadLayers;
    BroadFilter broadFilter;
    PairFilter pairFilter;
    PhysicsSystem system;
    double acc = 0, stepNow = 0;

    BodyInterface& bi() { return system.GetBodyInterface(); }

    std::vector<BodyID> level;
    std::vector<ModelWater> water;
    std::map<std::string, ShapeSet> shapes;

    // what is moved by something outside (a hand, a script, a player): it goes where it was put over the time that took
    struct Kin {
        BodyID id;
        RVec3 target;
        JPH::Quat rot = JPH::Quat::sIdentity();
        double lastAt = -1, interval = STEP;
        bool still = false;
    };
    std::unordered_map<uint64, Kin> kin;
    void setTarget(uint64 key, BodyID id, RVec3 p, JPH::Quat q, double now) {
        Kin& k = kin[key];
        if (k.id != id) k = Kin(), k.id = id;
        // (after a pause, or the first time: there in a step; else over the time since it was last put)
        k.interval = k.lastAt < 0 || now - k.lastAt > 0.25 ? STEP : std::max(now - k.lastAt, STEP);
        k.lastAt = now, k.target = p, k.rot = q, k.still = false;
    }
    void dropKin(uint64 key) { kin.erase(key); }

    struct PropRec {
        BodyID id;
        std::string hash;
        PropBody b;
        enum Kind { None, Fixed, Dynamic, Held } kind = None;
        float buoyancy = 1;
        float roll = 1;   // (how fast its spin goes while it touches something: rolling resistance, radians/s^2)
        bool wasActive = false;
        Transform home;   // (where it was put: one that falls out of the world comes back there)
        uint32_t thrower = 0;
        double throwUntil = 0;
    };
    std::unordered_map<uint32_t, PropRec> props;
    std::unordered_map<uint32_t, Moved> moved;

    struct PlayerRec {
        BodyID body, hand[2];
        float height = 0;
    };
    std::unordered_map<uint32_t, PlayerRec> players;
    std::map<int, BodyID> parts;
    // the step each body last touched something in (by its index; written from the physics' threads)
    std::unique_ptr<std::atomic<uint32_t>[]> touched{new std::atomic<uint32_t>[65536]()};
    uint32_t stepNo = 1;
    void touch(const Body& a, const Body& b) {
        for (const Body* x : {&a, &b})
            if (x->IsDynamic()) touched[x->GetID().GetIndex() & 0xffff].store(stepNo, std::memory_order_relaxed);
    }
    void OnContactAdded(const Body& a, const Body& b, const ContactManifold&, ContactSettings&) override { touch(a, b); }
    void OnContactPersisted(const Body& a, const Body& b, const ContactManifold&, ContactSettings&) override { touch(a, b); }

    void remove(BodyID& id) {
        if (id.IsInvalid()) return;
        bi().RemoveBody(id);
        bi().DestroyBody(id);
        id = BodyID();
    }

    // a thrown prop and its thrower's body and hands: no contact for a moment
    ValidateResult OnContactValidate(const Body& a, const Body& b, RVec3Arg, const CollideShapeResult&) override {
        auto thrown = [&](uint64 p, uint64 q) {
            if (tagOf(p) != T_PROP) return false;
            const Tag t = tagOf(q);
            if (t != T_BODY && t != T_HAND_L && t != T_HAND_R) return false;
            auto it = props.find(numberOf(p));   // (read only while the world steps: changed only between steps)
            return it != props.end() && it->second.thrower == numberOf(q) && stepNow < it->second.throwUntil;
        };
        return thrown(a.GetUserData(), b.GetUserData()) || thrown(b.GetUserData(), a.GetUserData()) ? ValidateResult::RejectAllContactsForThisBodyPair
                                                                                                    : ValidateResult::AcceptAllContactsForThisBodyPair;
    }

    // a kinematic body (mass and turning given: a mesh has none of its own)
    static void kinematic(BodyCreationSettings& s) {
        s.mOverrideMassProperties = EOverrideMassProperties::MassAndInertiaProvided;
        s.mMassPropertiesOverride.mMass = 1;
        s.mMassPropertiesOverride.mInertia = Mat44::sIdentity();
    }
};

Physics::Physics(int threads) : d_(std::make_unique<Impl>()) {
    once();
    if (threads < 0) threads = int(std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u));
    d_->temp = std::make_unique<TempAllocatorImpl>(16u << 20);
    d_->jobs = std::make_unique<JobSystemThreadPool>(cMaxPhysicsJobs, cMaxPhysicsBarriers, threads);
    d_->system.Init(65536, 0, 65536, 20480, d_->broadLayers, d_->broadFilter, d_->pairFilter);
    d_->system.SetContactListener(d_.get());
    d_->system.SetGravity(Vec3(0, -9.81f, 0));
    PhysicsSettings ps;
    ps.mPenetrationSlop = 0.005f;   // (resting where it rests: a ball on a green, not sunk into it)
    d_->system.SetPhysicsSettings(ps);
    setLevel({}, {});
}

Physics::~Physics() {
    if (!d_) return;
    for (auto& [id, p] : d_->props) d_->remove(p.id);
    for (auto& [id, p] : d_->players) d_->remove(p.body), d_->remove(p.hand[0]), d_->remove(p.hand[1]);
    for (auto& [n, id] : d_->parts) d_->remove(id);
    for (BodyID& id : d_->level) d_->remove(id);
}

void Physics::setLevel(const std::vector<float>& tris, const std::vector<ModelWater>& water) {
    for (BodyID& id : d_->level) d_->remove(id);
    d_->level.clear();
    d_->water = water;
    RefConst<Shape> shape;
    if (!tris.empty()) {
        TriangleList tl;
        tl.reserve(tris.size() / 9);
        for (size_t i = 0; i + 8 < tris.size(); i += 9)
            tl.push_back(Triangle(Float3(tris[i], tris[i + 1], tris[i + 2]), Float3(tris[i + 3], tris[i + 4], tris[i + 5]), Float3(tris[i + 6], tris[i + 7], tris[i + 8])));
        MeshShapeSettings ms(tl);
        ms.SetEmbedded();
        shape = made(ms);
    }
    if (shape) {
        BodyCreationSettings s(shape, RVec3::sZero(), JPH::Quat::sIdentity(), EMotionType::Static, Layer::FIXED);
        s.mFriction = 0.6f, s.mUserData = tag(T_LEVEL, 0);
        const BodyID id = d_->bi().CreateAndAddBody(s, EActivation::DontActivate);
        if (!id.IsInvalid()) d_->level.push_back(id);
    } else {   // the flat world: a floor without end (as good as: 4 km each way), its top at y = 0
        BodyCreationSettings s(new BoxShape(Vec3(2000, 1, 2000)), RVec3(0, -1, 0), JPH::Quat::sIdentity(), EMotionType::Static, Layer::FIXED);
        s.mFriction = 0.6f, s.mUserData = tag(T_LEVEL, 0);
        const BodyID id = d_->bi().CreateAndAddBody(s, EActivation::DontActivate);
        if (!id.IsInvalid()) d_->level.push_back(id);
    }
    d_->system.OptimizeBroadPhase();
    for (auto& [id, p] : d_->props)   // (onto the new floors)
        if (p.kind == Impl::PropRec::Dynamic) d_->bi().ActivateBody(p.id);
}

static void partXf(const float m[16], RVec3& pos, JPH::Quat& rot) {
    Mat44 mm(Vec4(m[0], m[1], m[2], m[3]), Vec4(m[4], m[5], m[6], m[7]), Vec4(m[8], m[9], m[10], m[11]), Vec4(m[12], m[13], m[14], m[15]));
    pos = RVec3(mm.GetTranslation());
    // (its turn without its scale: its columns made unit length)
    const Vec3 x = mm.GetAxisX().NormalizedOr(Vec3::sAxisX()), y = mm.GetAxisY().NormalizedOr(Vec3::sAxisY());
    const Vec3 z = x.Cross(y).NormalizedOr(Vec3::sAxisZ());
    rot = Mat44(Vec4(x, 0), Vec4(z.Cross(x), 0), Vec4(z, 0), Vec4(0, 0, 0, 1)).GetQuaternion().Normalized();
}

void Physics::addPart(int part, const std::vector<float>& tris, const float m[16]) {
    if (tris.empty()) return;
    TriangleList tl;
    for (size_t i = 0; i + 8 < tris.size(); i += 9)
        tl.push_back(Triangle(Float3(tris[i], tris[i + 1], tris[i + 2]), Float3(tris[i + 3], tris[i + 4], tris[i + 5]), Float3(tris[i + 6], tris[i + 7], tris[i + 8])));
    MeshShapeSettings ms(tl);
    ms.SetEmbedded();
    RefConst<Shape> shape = made(ms);
    if (!shape) return;
    // (scaled in its placement: the scale goes into its shape, the turn and the place into its body)
    Mat44 mm(Vec4(m[0], m[1], m[2], m[3]), Vec4(m[4], m[5], m[6], m[7]), Vec4(m[8], m[9], m[10], m[11]), Vec4(m[12], m[13], m[14], m[15]));
    const Vec3 sc(mm.GetAxisX().Length(), mm.GetAxisY().Length(), mm.GetAxisZ().Length());
    if (!sc.IsClose(Vec3::sReplicate(1), 1e-6f) && sc.ReduceMin() > 1e-4f) shape = new ScaledShape(shape, sc);
    RVec3 pos;
    JPH::Quat rot;
    partXf(m, pos, rot);
    BodyCreationSettings s(shape, pos, rot, EMotionType::Kinematic, Layer::KINEMATIC);
    Impl::kinematic(s);
    s.mUserData = tag(T_PART, uint32_t(part)), s.mFriction = 0.6f;
    const BodyID id = d_->bi().CreateAndAddBody(s, EActivation::DontActivate);
    if (id.IsInvalid()) return;
    d_->remove(d_->parts[part]);
    d_->parts[part] = id;
}

void Physics::movePart(int part, const float m[16], double now) {
    auto it = d_->parts.find(part);
    if (it == d_->parts.end()) return;
    RVec3 pos;
    JPH::Quat rot;
    partXf(m, pos, rot);
    d_->setTarget(tag(T_PART, uint32_t(part)), it->second, pos, rot, now);
}

void Physics::clearParts() {
    for (auto& [n, id] : d_->parts) d_->dropKin(tag(T_PART, uint32_t(n))), d_->remove(id);
    d_->parts.clear();
}

bool Physics::hasShape(const std::string& hash) const { return d_->shapes.count(hash) != 0; }

void Physics::addShape(const std::string& hash, const Model& m) { d_->shapes[hash] = buildShapes(m); }

void Physics::setProp(uint32_t id, const std::string& hash, const PropBody& b, V3 vel, V3 spin) {
    using Rec = Impl::PropRec;
    Rec& r = d_->props[id];
    const Rec::Kind kind = !(b.gravity || b.collide) ? Rec::None : b.holder ? Rec::Held : b.gravity ? Rec::Dynamic : Rec::Fixed;
    auto sh = d_->shapes.find(hash);
    const bool same = !r.id.IsInvalid() && r.kind == kind && r.hash == hash && r.b.xf.scale == b.xf.scale && r.b.mass == b.mass &&
                      r.b.friction == b.friction && r.b.bounce == b.bounce;
    if (!finite(b.xf.pos) || !finite(vel) || !finite(spin)) return;
    const RVec3 pos = RVec3(J(b.xf.pos));
    const JPH::Quat rot = J(b.xf.rot);
    if (r.kind != Rec::Held || kind != Rec::Held) d_->dropKin(tag(T_PROP, id));
    if (b.holder == 0) r.home = b.xf;
    if (same) {   // (only moved: where it is now, how fast)
        r.b = b;
        if (kind == Rec::Dynamic) {
            d_->bi().SetPositionAndRotation(r.id, pos, rot, EActivation::Activate);
            d_->bi().SetLinearAndAngularVelocity(r.id, J(vel), J(spin));
        } else if (kind == Rec::Fixed) d_->bi().SetPositionAndRotation(r.id, pos, rot, EActivation::DontActivate);
        else d_->bi().SetPositionAndRotation(r.id, pos, rot, EActivation::Activate);
        return;
    }
    d_->remove(r.id);
    r.hash = hash, r.b = b, r.kind = kind, r.wasActive = false;
    if (kind == Rec::None || sh == d_->shapes.end()) return;
    RefConst<Shape> shape = kind == Rec::Fixed || (kind == Rec::Held && !b.gravity) ? sh->second.fixed : sh->second.moving;
    const float scale = std::clamp(b.xf.scale, 0.01f, 100.0f);
    if (std::fabs(scale - 1) > 1e-5f) shape = new ScaledShape(shape, Vec3::sReplicate(scale));
    const EMotionType motion = kind == Rec::Fixed ? EMotionType::Static : kind == Rec::Held ? EMotionType::Kinematic : EMotionType::Dynamic;
    const ObjectLayer layer = kind == Rec::Fixed ? Layer::FIXED : kind == Rec::Held ? Layer::KINEMATIC : Layer::DYNAMIC;
    BodyCreationSettings s(shape, pos, rot, motion, layer);
    s.mUserData = tag(T_PROP, id);
    s.mFriction = std::clamp(b.friction, 0.0f, 1.0f);
    s.mRestitution = std::clamp(b.bounce, 0.0f, 1.0f);
    s.mMotionQuality = EMotionQuality::LinearCast;   // (a fast small one, a golf ball, doesn't pass through what it meets)
    if (kind == Rec::Dynamic) {
        s.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
        s.mMassPropertiesOverride.mMass = std::clamp(b.mass, 0.01f, 10000.0f);
        s.mLinearVelocity = J(vel), s.mAngularVelocity = J(spin);
        s.mLinearDamping = 0.05f, s.mAngularDamping = 0.1f;
        s.mMaxLinearVelocity = 100;
        // (as heavy as water for its size floats level, lighter floats higher, heavier sinks)
        r.buoyancy = std::clamp(1000 * std::max(shape->GetVolume(), 1e-6f) / s.mMassPropertiesOverride.mMass, 0.0f, 2.0f);
        // rolling resistance: rolled across a floor it slows by about 0.4 + 1.2 x its friction m/s^2 (a ball on
        // a green, 1 m/s^2), whatever its size
        const float radius = std::max(0.01f, shape->GetLocalBounds().GetExtent().ReduceMax());
        r.roll = (0.4f + 1.2f * s.mFriction) / radius;
    } else if (kind == Rec::Held) Impl::kinematic(s);
    r.id = d_->bi().CreateAndAddBody(s, kind == Rec::Fixed ? EActivation::DontActivate : EActivation::Activate);
    if (kind == Rec::Held && !r.id.IsInvalid()) d_->setTarget(tag(T_PROP, id), r.id, pos, rot, d_->stepNow);
}

void Physics::removeProp(uint32_t id) {
    auto it = d_->props.find(id);
    if (it == d_->props.end()) return;
    d_->dropKin(tag(T_PROP, id));
    d_->remove(it->second.id);
    d_->props.erase(it);
    d_->moved.erase(id);
}

void Physics::holdAt(uint32_t id, const Transform& xf, double now) {
    auto it = d_->props.find(id);
    if (it == d_->props.end() || it->second.kind != Impl::PropRec::Held || it->second.id.IsInvalid() || !finite(xf.pos)) return;
    it->second.b.xf = xf;
    d_->setTarget(tag(T_PROP, id), it->second.id, RVec3(J(xf.pos)), J(xf.rot), now);
}

void Physics::thrownBy(uint32_t id, uint32_t peer, double now) {
    auto it = d_->props.find(id);
    if (it == d_->props.end()) return;
    it->second.thrower = peer, it->second.throwUntil = now + 0.35;
}

void Physics::setPlayer(uint32_t peer, const Pose& pose, double now) {
    if (!finite(pose.root) || !finite(pose.headPos)) return;
    Impl::PlayerRec& p = d_->players[peer];
    constexpr float R = 0.22f;
    const float h = std::clamp(pose.headPos.y - pose.root.y + 0.12f, 0.5f, 2.6f);
    if (p.body.IsInvalid() || std::fabs(h - p.height) > 0.05f) {   // (a new body, or another height: its capsule made again)
        d_->remove(p.body);
        d_->dropKin(tag(T_BODY, peer));
        BodyCreationSettings s(new CapsuleShape(std::max(0.01f, h / 2 - R), R), RVec3(pose.root.x, pose.root.y + h / 2, pose.root.z),
                               JPH::Quat::sIdentity(), EMotionType::Kinematic, Layer::PLAYER);
        Impl::kinematic(s);
        s.mUserData = tag(T_BODY, peer), s.mFriction = 0.5f;
        p.body = d_->bi().CreateAndAddBody(s, EActivation::Activate);
        p.height = h;
    }
    if (!p.body.IsInvalid()) d_->setTarget(tag(T_BODY, peer), p.body, RVec3(pose.root.x, pose.root.y + h / 2, pose.root.z), JPH::Quat::sIdentity(), now);
    // the hands (in VR: they are where the player has them, and bat what they meet)
    for (int k = 0; k < 2; ++k) {
        const Tag t = k ? T_HAND_R : T_HAND_L;
        const bool tracked = (pose.flags & POSE_VR) && (pose.flags & (k ? POSE_RIGHT_TRACKED : POSE_LEFT_TRACKED)) && finite(pose.handPos[k]);
        if (!tracked) {
            d_->dropKin(tag(t, peer));
            d_->remove(p.hand[k]);
            continue;
        }
        if (p.hand[k].IsInvalid()) {
            BodyCreationSettings s(new SphereShape(0.05f), RVec3(J(pose.handPos[k])), JPH::Quat::sIdentity(), EMotionType::Kinematic, Layer::PLAYER);
            Impl::kinematic(s);
            s.mUserData = tag(t, peer), s.mMotionQuality = EMotionQuality::LinearCast;
            p.hand[k] = d_->bi().CreateAndAddBody(s, EActivation::Activate);
        }
        if (!p.hand[k].IsInvalid()) d_->setTarget(tag(t, peer), p.hand[k], RVec3(J(pose.handPos[k])), JPH::Quat::sIdentity(), now);
    }
}

void Physics::removePlayer(uint32_t peer) {
    auto it = d_->players.find(peer);
    if (it == d_->players.end()) return;
    for (Tag t : {T_BODY, T_HAND_L, T_HAND_R}) d_->dropKin(tag(t, peer));
    d_->remove(it->second.body), d_->remove(it->second.hand[0]), d_->remove(it->second.hand[1]);
    d_->players.erase(it);
}

void Physics::step(double dt, double now) {
    if (!(dt > 0)) return;
    d_->acc += std::min(dt, 0.25);
    int n = 0;
    BodyInterface& bi = d_->bi();
    while (d_->acc >= STEP && n < 6) {
        d_->acc -= STEP, ++n;
        d_->stepNow = now;
        // what is moved from outside: towards where it was put, over the time that took
        for (auto& [key, k] : d_->kin) {
            if (k.still) continue;
            RVec3 p;
            JPH::Quat q;
            bi.GetPositionAndRotation(k.id, p, q);
            const float f = float(std::min(1.0, STEP / k.interval));
            const RVec3 to = p + (k.target - p) * f;
            JPH::Quat turn = q.Dot(k.rot) < 0 ? -k.rot : k.rot;
            turn = q.SLERP(turn, f).Normalized();
            bi.MoveKinematic(k.id, to, turn, float(STEP));
            if ((k.target - to).LengthSq() < 1e-10f && std::fabs(std::fabs(turn.Dot(k.rot)) - 1) < 1e-7f && (to - p).LengthSq() < 1e-10f) k.still = true;
        }
        // props in water float (or sink), slowed; those fallen out of the world come back where they were put; those
        // touching something lose their spin steadily (rolling resistance: a rolled ball stops)
        for (auto& [id, r] : d_->props) {
            if (r.kind != Impl::PropRec::Dynamic || r.id.IsInvalid() || !bi.IsActive(r.id)) continue;
            BodyLockWrite lock(d_->system.GetBodyLockInterface(), r.id);
            if (!lock.Succeeded()) continue;
            Body& b = lock.GetBody();
            if (d_->touched[r.id.GetIndex() & 0xffff].load(std::memory_order_relaxed) + 1 >= d_->stepNo) {
                const Vec3 w = b.GetAngularVelocity();
                const float len = w.Length(), less = r.roll * float(STEP);
                b.SetAngularVelocity(len > less ? w * ((len - less) / len) : Vec3::sZero());
            }
            const AABox bb = b.GetWorldSpaceBounds();
            if (bb.mMax.GetY() < -200) {
                b.SetLinearVelocity(Vec3::sZero()), b.SetAngularVelocity(Vec3::sZero());
                d_->system.GetBodyInterfaceNoLock().SetPositionAndRotation(r.id, RVec3(J(r.home.pos)), J(r.home.rot), EActivation::Activate);
                continue;
            }
            for (const ModelWater& w : d_->water) {
                if (bb.mMax.GetX() < w.min.x || bb.mMin.GetX() > w.max.x || bb.mMax.GetZ() < w.min.z || bb.mMin.GetZ() > w.max.z || bb.mMin.GetY() > w.max.y) continue;
                const Vec3 c = bb.GetCenter();
                const float top = w.flat ? w.level : w.surfaceAbove({c.GetX(), bb.mMin.GetY(), c.GetZ()});
                if (!std::isfinite(top) || bb.mMin.GetY() > top) continue;
                b.ApplyBuoyancyImpulse(RVec3(c.GetX(), top, c.GetZ()), Vec3::sAxisY(), r.buoyancy, 0.6f, 0.15f, Vec3::sZero(), d_->system.GetGravity(), float(STEP));
                break;
            }
        }
        d_->system.Update(float(STEP), 1, d_->temp.get(), d_->jobs.get());
        ++d_->stepNo;
        for (auto& [key, k] : d_->kin)   // (where it was put: reached; from now on it stands, until put again)
            if (!k.still && now - k.lastAt > k.interval + STEP) k.target = RVec3(bi.GetPosition(k.id)), k.rot = bi.GetRotation(k.id);
    }
    if (n == 6) d_->acc = 0;   // (behind: the rest let go)
    if (n == 0) return;
    // what moved: each falling, rolling, knocked prop as it is; those that came to rest, once more
    for (auto& [id, r] : d_->props) {
        if (r.kind != Impl::PropRec::Dynamic || r.id.IsInvalid()) continue;
        const bool active = bi.IsActive(r.id);
        if (!active && !r.wasActive) continue;
        r.wasActive = active;
        Moved m;
        m.id = id;
        RVec3 p;
        JPH::Quat q;
        bi.GetPositionAndRotation(r.id, p, q);
        m.xf.pos = S(Vec3(p)), m.xf.rot = S(q), m.xf.scale = r.b.xf.scale;
        if (active) m.vel = S(bi.GetLinearVelocity(r.id)), m.spin = S(bi.GetAngularVelocity(r.id));
        m.resting = !active;
        r.b.xf = m.xf;
        d_->moved[id] = m;
    }
}

void Physics::takeMoved(std::vector<Moved>& out) {
    out.clear();
    for (auto& [id, m] : d_->moved) out.push_back(m);
    d_->moved.clear();
}

bool Physics::inWorld(uint32_t prop) const {
    auto it = d_->props.find(prop);
    return it != d_->props.end() && !it->second.id.IsInvalid();
}

size_t Physics::bodies() const { return d_->system.GetNumBodies(); }

} // namespace spatia
