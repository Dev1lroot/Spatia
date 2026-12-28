// The phys wand: a prop with "wand": true (common/prop.hpp: wandProp), held, gives what its tip points at the
// physics chosen in its window (a tool's, open while it is in hand): its mass, whether it falls (gravity), whether it
// collides (others land on it, players bump into it). VR: the hand's trigger; the desktop: a click, at what is looked
// at. The host does it only for those it lets (Abilities::physWand), and only to what they may move.
// Also here: players kept out of the props that collide, as they are kept out of walls.
#include "client/app.hpp"
#include "common/prop.hpp"
#include "common/ray_pick.hpp"
#include "engine/vr.hpp"

#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>

namespace spatia {

namespace {
vec3 v(const V3& a) { return {a.x, a.y, a.z}; }
vec3 qrot(const Quat& q, vec3 p) { return quatMat(q).transformPoint(p); }
constexpr float WAND_REACH = 8;
} // namespace

bool App::isWand(const std::string& hash) {
    if (auto it = wandHashes_.find(hash); it != wandHashes_.end()) return it->second;
    std::vector<uint8_t> bytes;
    if (!assets::get(hash, bytes)) return false;   // (not here yet: asked again)
    PropConfig cfg;
    std::vector<uint8_t> forma;
    std::vector<std::pair<std::string, std::string>> scripts;
    return wandHashes_[hash] = readProp(bytes, cfg, forma, scripts) && cfg.wand;
}

int App::wandHand() {
    for (int h : {1, 0})
        if (held_[h])
            if (auto it = session.props.find(held_[h]); it != session.props.end() && isWand(it->second.hash)) return h;
    return -1;
}

// the wand's ray: VR from its tip, along it; the desktop the eye's
static void wandRay(App& app, const Transform& wandXf, bool vr, const Pose& p, vec3& o, vec3& d) {
    (void)app;
    if (vr) {
        const mat4 m = transformMat(wandXf);
        o = m.transformPoint({0, 0, WAND_TIP_Z});
        d = normalize(m.transformPoint({0, 0, WAND_TIP_Z - 1}) - o);
    } else o = v(p.headPos), d = qrot(p.headRot, {0, 0, -1});
}

uint32_t App::wandTarget(vec3 o, vec3 d, float& t) {
    uint32_t best = 0;
    t = WAND_REACH;
    for (const auto& [id, pr] : session.props) {
        if (id == held_[0] || id == held_[1] || (pr.holder && pr.holder != session.myId)) continue;
        auto g = modelFor(pr.hash);
        if (!g) continue;
        const mat4 inv = inverseMat(transformMat(pr.xf));
        const vec3 lo = inv.transformPoint(o), ld = inv.transformPoint(o + d) - lo;
        const float h = pick::rayBox(lo, ld, v(g->model.min), v(g->model.max));
        if (h >= 0 && h < t) t = h, best = id;
    }
    return best;
}

void App::updateWand(double) {
    const int h = wandHand();
    // its window: open while it is in hand (a tool's: the game goes on beside it)
    if (h >= 0 && !isOpen("wand")) {
        Window& w = window("wand", "Phys Wand", 320, 430);
        w.tool = true;
        openWindow("wand");
    } else if (h < 0 && isOpen("wand")) closeWindow("wand");
    wandAim_ = 0;
    if (h < 0) {
        wandWas_ = false;
        return;
    }
    auto it = session.props.find(held_[h]);
    if (it == session.props.end()) return;
    const Pose p = localPose();
    vec3 o, d;
    wandRay(*this, it->second.xf, inVr(), p, o, d);
    float t = 0;
    wandAim_ = wandTarget(o, d, t);
    wandAimT_ = wandAim_ ? t : WAND_REACH;
    bool press = false;
    if (inVr() && vr_) {
        press = vr_->hands[h].trigger && (wandWas_ || vrLaserAt_[h] != Laser::Ui);   // (over a window: a click there)
        if (press) trigBlocked_[h] = true;   // (not a click on what its ray points at too)
    } else press = captured_ && !menusOpen() && glfwGetMouseButton(win_, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
    if (press && !wandWas_) {
        const Policy& pol = session.policy;
        if (!pol.physWand || !pol.interact) status = "the host doesn't let you use the phys wand";
        else if (!wandAim_) status = "the wand points at nothing it can change";
        else {
            session.setPropPhysics(wandAim_, wandMass_, wandGravity_, wandCollide_, wandFriction_, wandBounce_);
            status = std::string("the wand: ") + (wandGravity_ ? "it falls" : "it floats") + (wandCollide_ ? ", collides" : "") + ", " +
                     std::to_string(int(std::lround(wandMass_))) + " kg";
        }
    }
    wandWas_ = press;
}

void App::drawWand() {
    const int h = wandHand();
    if (h < 0 || cameraPass_ || (inVr() && vrLaserAt_[h] == Laser::Ui)) return;   // (over a window: the hand's laser)
    auto it = session.props.find(held_[h]);
    if (it == session.props.end()) return;
    vec3 o, d;
    wandRay(*this, it->second.xf, inVr(), localPose(), o, d);
    if (!inVr()) o = transformMat(it->second.xf).transformPoint({0, 0, WAND_TIP_Z});   // (the beam from its tip, to where we look)
    const vec3 end = inVr() ? o + d * wandAimT_ : v(localPose().headPos) + d * wandAimT_;
    const vec3 mid = (o + end) * 0.5f, dir = end - o;
    const float len = length(dir);
    if (len < 1e-3f) return;
    // (a thin bar from the tip, lit where it meets something it can change)
    const vec3 z = dir * (1 / len);
    vec3 x = cross({0, 1, 0}, z);
    x = length(x) < 1e-3f ? vec3(1, 0, 0) : normalize(x);
    const vec3 y = cross(z, x);
    mat4 m;
    m.m[0] = x.x, m.m[1] = x.y, m.m[2] = x.z, m.m[4] = y.x, m.m[5] = y.y, m.m[6] = y.z, m.m[8] = z.x, m.m[9] = z.y, m.m[10] = z.z;
    m.m[12] = mid.x, m.m[13] = mid.y, m.m[14] = mid.z;
    const float on[4] = {0.3f, 0.85f, 1, 0.9f}, off[4] = {0.5f, 0.6f, 0.7f, 0.5f};
    renderer_.box(m * mat4::scale(vec3(0.004f, 0.004f, len)), wandAim_ ? on : off, 0.8f);
    if (wandAim_) renderer_.box(mat4::translate(end) * mat4::scale(0.03f), on, 0.8f);
}

// a player kept out of the props that collide (by their boxes, as turned: walls, to walk against)
void App::keepOutOfProps() {
    const vec3 feet = v(feet_);
    std::vector<pick::Tri> tris;
    for (const auto& [id, pr] : session.props) {
        if (!pr.collide || pr.gravity || pr.holder) continue;   // (one that moves: the host's physics pushes it out of the way)
        auto g = modelFor(pr.hash);
        if (!g) continue;
        const mat4 xf = transformMat(pr.xf);
        const vec3 c = xf.transformPoint((v(g->model.min) + v(g->model.max)) * 0.5f);
        if (std::fabs(c.x - feet.x) > 6 || std::fabs(c.z - feet.z) > 6) continue;
        const vec3 lo = v(g->model.min), hi = v(g->model.max);
        vec3 k[8];
        for (int i = 0; i < 8; ++i) k[i] = xf.transformPoint({i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y, i & 4 ? hi.z : lo.z});
        static const int F[6][4] = {{0, 1, 3, 2}, {4, 6, 7, 5}, {0, 4, 5, 1}, {2, 3, 7, 6}, {0, 2, 6, 4}, {1, 5, 7, 3}};
        for (const auto& f : F)
            for (int s = 0; s < 2; ++s) {
                pick::Tri t;
                const vec3 a = k[f[0]], b = k[f[s ? 2 : 1]], cc = k[f[s ? 3 : 2]];
                std::copy_n(&a.x, 3, t.a), std::copy_n(&b.x, 3, t.b), std::copy_n(&cc.x, 3, t.c);
                tris.push_back(t);
            }
    }
    if (tris.empty()) return;
    std::vector<const pick::Tri*> near;
    for (const pick::Tri& t : tris) near.push_back(&t);
    const vec3 push = pick::wallPush(feet, 0.25f, bodyHeight(), near);
    feet_.x += push.x, feet_.z += push.z;
}

} // namespace spatia
