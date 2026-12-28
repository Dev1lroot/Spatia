// The Magnet: a tool (a prop with "magnet": true, common/prop.hpp: magnetProp) that takes what lies out of reach: what
// it points at (held by nobody, and ours to move) flies to it while the trigger (the desktop: the left button) is held,
// and hangs before it, the stick or the wheel moving it farther or nearer; let go, it drops, or flies on as it was
// swung. The other hand may take it off it. The host allows it or not (Abilities::magnet) and checks what is taken from
// afar has a magnet behind it (Host: Msg::PropMove).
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
vec3 middleOf(const Model& m) { return (v(m.min) + v(m.max)) * 0.5f; }
float sizeOf(const Model& m, float scale) { return length(v(m.max) - v(m.min)) * 0.5f * scale; }
} // namespace

const App::PropTraits& App::propTraits(const std::string& hash) {
    static const PropTraits unknown;
    if (auto it = propTraits_.find(hash); it != propTraits_.end()) return it->second;
    std::vector<uint8_t> bytes;
    if (!assets::get(hash, bytes)) return unknown;   // (not here yet: asked again)
    PropConfig cfg;
    std::vector<uint8_t> forma;
    std::vector<std::pair<std::string, std::string>> scripts;
    PropTraits t;
    if (readProp(bytes, cfg, forma, scripts)) t = {cfg.grab, cfg.magnet, cfg.wand, cfg.mop};
    return propTraits_[hash] = t;
}

int App::magnetHand() {
    for (int h : {1, 0})
        if (held_[h])
            if (auto it = session.props.find(held_[h]); it != session.props.end() && propTraits(it->second.hash).magnet) return h;
    return -1;
}

// a tool in that hand with a beam of its own (its hand's laser gives way to it, but over a window)
bool App::ownBeam(int hand) {
    if (hand == 1 && editorPoints()) return true;
    if (!held_[hand]) return false;
    auto it = session.props.find(held_[hand]);
    if (it == session.props.end()) return false;
    const PropTraits& t = propTraits(it->second.hash);
    return t.magnet || t.wand || t.mop;
}

// where a magnet pulls from and to: VR its poles, along it; the desktop the eye, and where it looks
void App::magnetRay(int h, vec3& o, vec3& d) {
    const Pose p = localPose();
    if (inVr()) {
        const mat4 m = transformMat(session.props[held_[h]].xf);
        o = m.transformPoint({0, 0, MAGNET_TIP_Z});
        d = normalize(m.transformPoint({0, 0, MAGNET_TIP_Z - 1}) - o);
    } else o = v(p.headPos), d = quatMat(p.headRot).transformPoint({0, 0, -1});   // (where the crosshair is)
}

// what it would take: the nearest to where it points (a little aside will do: a pen on the floor is small), in sight
uint32_t App::magnetTarget(vec3 o, vec3 d) {
    uint32_t best = 0;
    float bestMiss = 1;
    for (const auto& [id, pr] : session.props) {
        if (id == held_[0] || id == held_[1] || (pr.holder && pr.holder != session.myId)) continue;
        if (pr.owner != session.myId && !host && !propTraits(pr.hash).grab) continue;
        auto g = modelFor(pr.hash);
        if (!g) continue;
        const mat4 xf = transformMat(pr.xf), inv = inverseMat(xf);
        const vec3 c = xf.transformPoint(middleOf(g->model)), lo = inv.transformPoint(o), ld = inv.transformPoint(o + d) - lo;
        const float t = dot(c - o, d), r = sizeOf(g->model, pr.xf.scale);
        const float met = pick::rayBox(lo, ld, v(g->model.min), v(g->model.max));
        const bool hit = met >= 0 && met <= MAGNET_REACH;
        if (!hit && (t < 0.1f || t > MAGNET_REACH)) continue;
        const float miss = hit ? 0.001f * met : 0.1f + (length(o + d * t - c) - 0.5f * r) / (0.02f + 0.06f * t);
        if (miss >= bestMiss) continue;
        // (a wall before it: the world's, not other props')
        const vec3 to = hit ? d * met : c - o;
        const float far = length(to);
        if (far > 0.05f && world_.rayHit(o, to * (1 / far), far) >= 0 && world_.rayHit(o, to * (1 / far), far) < far - (hit ? 0.03f : r + 0.03f)) continue;
        bestMiss = miss, best = id;
    }
    return best;
}

void App::dropMagnet() {
    if (!magnetProp_) return;
    auto it = session.props.find(magnetProp_);
    if (it != session.props.end() && magnetProp_ != held_[0] && magnetProp_ != held_[1]) session.moveProp(magnetProp_, it->second.xf, 0);
    magnetProp_ = 0;
}

void App::updateMagnet(double dt) {
    const int h = magnetHand();
    magnetAim_ = 0;
    if (h < 0 || session.state() != Session::State::Joined) {
        dropMagnet();
        magnetWas_ = false;
        return;
    }
    bool pull = false;
    if (inVr() && vr_) {
        pull = vr_->hands[h].trigger && (magnetWas_ || vrLaserAt_[h] != Laser::Ui);   // (over a window: a click there)
        if (pull) trigBlocked_[h] = true;
    } else pull = magnetShot_ || (captured_ && !menusOpen() && glfwGetMouseButton(win_, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS);
    vec3 o, d;
    magnetRay(h, o, d);
    if (magnetProp_) {   // (gone, taken off it by a hand, or by someone)
        auto it = session.props.find(magnetProp_);
        if (it == session.props.end() || magnetProp_ == held_[0] || magnetProp_ == held_[1] || it->second.refused || (it->second.holder && it->second.holder != session.myId)) {
            if (it != session.props.end() && it->second.refused) it->second.refused = false, status = "the host doesn't let you take that";
            magnetProp_ = 0;
        }
    }
    if (!pull) dropMagnet();
    if (!magnetProp_) magnetAim_ = magnetTarget(o, d);
    const Policy& pol = session.policy;
    if (pull && !magnetWas_) {
        if (!pol.magnet || !pol.interact) status = "the host doesn't let you use the Magnet";
        else if (!magnetAim_) status = "the Magnet points at nothing it can take";
    }
    if (!pull) magnetSpent_ = false;
    if (pull && !magnetSpent_ && !magnetProp_ && magnetAim_ && pol.magnet && pol.interact) {
        const Session::Prop& pr = session.props[magnetAim_];
        if (auto g = modelFor(pr.hash)) {
            const vec3 c = transformMat(pr.xf).transformPoint(middleOf(g->model));
            const float r = sizeOf(g->model, pr.xf.scale);
            magnetProp_ = magnetAim_, magnetAim_ = 0;
            magnetSpent_ = true;
            magnetDist_ = length(c - o), magnetAt_ = c, magnetPulled_ = 0;
            magnetKeep_ = std::min(magnetDist_, r + (inVr() ? 0.12f : 0.9f));
            const Pose p = localPose();
            magnetTurn_ = rigidInverse(quatMat(inVr() ? p.handRot[h] : p.headRot)) * quatMat(pr.xf.rot);
        }
    }
    magnetWas_ = pull;
    if (!magnetProp_) return;
    Session::Prop& pr = session.props[magnetProp_];
    auto g = modelFor(pr.hash);
    if (!g) return;
    const float t = float(std::min(dt, 0.1));
    const float push = inVr() ? (std::fabs(vr_->hands[h].stick[1]) < 0.2f ? 0.0f : vr_->hands[h].stick[1] * 2.5f * t) : wheel_ * 0.15f;
    if (!inVr()) wheel_ = 0;
    magnetKeep_ = std::clamp(magnetKeep_ + push * std::max(1.0f, magnetKeep_), std::min(magnetKeep_, sizeOf(g->model, pr.xf.scale) + 0.08f), MAGNET_REACH);
    // it comes slowly at first, then fast, and settles: never more than 9 m/s
    magnetPulled_ += t;
    const float ease = std::min(1.0f, magnetPulled_ / 0.35f);
    const float step = std::clamp((magnetKeep_ - magnetDist_) * (1 - std::exp(-6 * t)), -9 * t, 9 * t) * ease;
    magnetDist_ += step;
    const vec3 want = o + d * magnetDist_;
    magnetAt_ = magnetAt_ + (want - magnetAt_) * (1 - std::exp(-18 * t));
    const Pose p = localPose();
    const mat4 turn = quatMat(inVr() ? p.handRot[h] : p.headRot) * magnetTurn_;
    pr.xf.rot = quatFromMat(turn);
    const vec3 off = quatMat(pr.xf.rot).transformPoint(middleOf(g->model) * pr.xf.scale), at = magnetAt_ - off;
    pr.xf.pos = {at.x, at.y, at.z};
    pr.holder = session.myId;
    if (now - magnetSent_ > 1.0 / 30) magnetSent_ = now, session.moveProp(magnetProp_, pr.xf, h + 1);
}

void App::drawMagnet() {
    const int h = magnetHand();
    if (h < 0 || cameraPass_ || (inVr() && !magnetProp_ && vrLaserAt_[h] == Laser::Ui)) return;
    vec3 o, d;
    magnetRay(h, o, d);
    if (!inVr()) o = transformMat(session.props[held_[h]].xf).transformPoint({0, 0, MAGNET_TIP_Z});
    const uint32_t at = magnetProp_ ? magnetProp_ : magnetAim_;
    vec3 end = o + d * 2.5f;
    if (auto it = session.props.find(at); at && it != session.props.end())
        if (auto g = modelFor(it->second.hash)) {
            end = transformMat(it->second.xf).transformPoint(middleOf(g->model));
            // what it takes, or would: its box's corners lit
            const mat4 xf = transformMat(it->second.xf);
            const float c[4] = {1, 0.45f, 0.35f, 0.9f}, s = 0.008f + 0.004f * std::min(3.0f, length(end - o));
            for (int k = 0; k < 8; ++k)
                renderer_.box(mat4::translate(xf.transformPoint({k & 1 ? g->model.max.x : g->model.min.x, k & 2 ? g->model.max.y : g->model.min.y, k & 4 ? g->model.max.z : g->model.min.z})) * mat4::scale(s), c, 1);
        }
    // the beam: leaves along the magnet, bends to what it holds; waves run down it while it pulls
    const vec3 bend = o + d * (length(end - o) * 0.5f);
    constexpr int PARTS = 14;
    vec3 a = o;
    for (int k = 1; k <= PARTS; ++k) {
        const float s = float(k) / PARTS, u = 1 - s;
        const vec3 b = o * (u * u) + bend * (2 * u * s) + end * (s * s), ab = b - a;
        const float len = length(ab);
        if (len > 1e-4f) {
            const vec3 z = ab * (1 / len);
            vec3 x = cross({0, 1, 0}, z);
            x = length(x) < 1e-3f ? vec3(1, 0, 0) : normalize(x);
            const vec3 y = cross(z, x), mid = (a + b) * 0.5f;
            mat4 m;
            m.m[0] = x.x, m.m[1] = x.y, m.m[2] = x.z, m.m[4] = y.x, m.m[5] = y.y, m.m[6] = y.z, m.m[8] = z.x, m.m[9] = z.y, m.m[10] = z.z;
            m.m[12] = mid.x, m.m[13] = mid.y, m.m[14] = mid.z;
            const float wave = magnetProp_ ? 0.5f + 0.5f * std::sin(s * 16 + float(std::fmod(now * 14, 6.2831853))) : 0.0f;
            const float c[4] = {1, 0.35f + 0.4f * wave, 0.3f + 0.3f * wave, magnetProp_ ? 0.9f : at ? 0.8f : 0.35f};
            const float thick = magnetProp_ ? 0.004f + 0.006f * wave : 0.004f;
            renderer_.box(m * mat4::scale(vec3(thick, thick, len)), c, 0.9f);
        }
        a = b;
    }
}

} // namespace spatia
