// The Mop: a tool (a prop with "mop": true, common/prop.hpp: mopProp) that takes away what its holder has put in the
// world: models, mirrors and browsers, painted lines. For the host, anyone's. What it points at shows red; the trigger
// (the desktop: the left button) takes it away, and held, wipes the lines it is swept over. What the world itself
// brought (owned by no one) stays. The host checks whose each thing is.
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
} // namespace

int App::mopHand() {
    for (int h : {1, 0})
        if (held_[h])
            if (auto it = session.props.find(held_[h]); it != session.props.end() && propTraits(it->second.hash).mop) return h;
    return -1;
}

// where it points from and to: VR its head, along it; the desktop the eye, and where it looks
void App::mopRay(int h, vec3& o, vec3& d) {
    const Pose p = localPose();
    if (inVr()) {
        const mat4 m = transformMat(session.props[held_[h]].xf);
        o = m.transformPoint({0, 0, MOP_TIP_Z});
        d = normalize(m.transformPoint({0, 0, MOP_TIP_Z - 1}) - o);
    } else o = v(p.headPos), d = quatMat(p.headRot).transformPoint({0, 0, -1});
}

void App::updateMop() {
    mopAim_ = {};
    const int h = mopHand();
    if (h < 0 || session.state() != Session::State::Joined) {
        mopWas_ = false;
        return;
    }
    bool down = false;
    if (inVr() && vr_) {
        down = vr_->hands[h].trigger && (mopWas_ || vrLaserAt_[h] != Laser::Ui);
        if (down) trigBlocked_[h] = true;
    } else down = mopShot_ || (captured_ && !menusOpen() && glfwGetMouseButton(win_, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS);
    vec3 o, d;
    mopRay(h, o, d);
    MopAim& A = mopAim_;
    A.o = o, A.d = d, A.t = MOP_REACH;
    if (const float t = world_.rayHit(o, d, MOP_REACH); t >= 0) A.t = t;
    const float wall = A.t;
    auto mine = [&](uint32_t owner) { return owner && (owner == session.myId || host); };
    // the nearest thing before the wall; whoever's it is: one that isn't ours to take stands before what is behind it
    for (const auto& [id, pr] : session.props) {
        if (id == held_[0] || id == held_[1]) continue;
        float t = -1;
        mat4 sxf;
        if (World* w = propScene(id, pr.hash, &sxf)) {
            const mat4 inv = inverseMat(sxf);
            const vec3 lo = inv.transformPoint(o);
            t = w->rayHit(lo, inv.transformPoint(o + d) - lo, A.t);
        } else if (auto g = modelFor(pr.hash)) {
            const mat4 inv = inverseMat(transformMat(pr.xf));
            const vec3 lo = inv.transformPoint(o);
            t = pick::rayBox(lo, inv.transformPoint(o + d) - lo, v(g->model.min), v(g->model.max));
        }
        if (t >= 0 && t < A.t) A.t = t, A.prop = id, A.screen = 0, A.ours = mine(pr.owner);
    }
    for (const Screen& sc : allScreens()) {
        const mat4 inv = inverseMat(transformMat(sc.xf));
        const vec3 lo = inv.transformPoint(o);
        const float t = pick::rayBox(lo, inv.transformPoint(o + d) - lo, {-sc.w / 2, -sc.h / 2, -0.03f}, {sc.w / 2, sc.h / 2, 0.03f});
        if (t >= 0 && t < A.t) A.t = t, A.screen = sc.id, A.prop = 0, A.ours = !sc.shared || mine(sc.owner);
    }
    // the lines it is on (paint on the wall it points at too)
    for (const auto& [id, s] : session.strokes) {
        if (s.author != session.myId && !host) continue;
        for (const V3& q : s.pts) {
            const vec3 w = v(q) - o;
            const float along = dot(w, d);
            if (along < 0 || along > std::min(wall, A.t) + 0.04f) continue;
            if (length(w - d * along) < s.width / 2 + 0.03f + 0.012f * along) {
                A.lines.push_back(id);
                break;
            }
        }
        if (A.lines.size() >= 256) break;
    }
    if (down && !A.lines.empty() && now - mopSentAt_ > 0.08) session.eraseStrokes(held_[h], A.lines, false), mopSentAt_ = now;
    if (down && !mopWas_ && A.lines.empty()) {
        if (A.prop && A.ours) session.removeProp(A.prop);
        else if (A.screen && A.ours) {
            for (const Screen& sc : allScreens())
                if (sc.id == A.screen) {
                    removeScreen(sc);
                    break;
                }
        } else if (A.prop || A.screen) {
            const auto it = session.props.find(A.prop);
            uint32_t owner = it != session.props.end() ? it->second.owner : 0;
            if (const auto sc = session.screens.find(A.screen); A.screen && sc != session.screens.end()) owner = sc->second.owner;
            status = owner ? "that is someone else's: only they or the host can take it away" : "that belongs to the world";
            chatLog.push_back("* " + status);
        }
    }
    mopWas_ = down;
}

void App::drawMop() {
    const int h = mopHand();
    if (h < 0 || cameraPass_ || (inVr() && vrLaserAt_[h] == Laser::Ui)) return;
    const MopAim& A = mopAim_;
    const bool takes = !A.lines.empty() || ((A.prop || A.screen) && A.ours);
    const vec3 from = transformMat(session.props[held_[h]].xf).transformPoint({0, 0, MOP_TIP_Z}), end = A.o + A.d * A.t, ab = end - from;
    const float len = length(ab);
    if (len > 0.02f) {
        const vec3 z = ab * (1 / len);
        vec3 x = cross({0, 1, 0}, z);
        x = length(x) < 1e-3f ? vec3(1, 0, 0) : normalize(x);
        const vec3 y = cross(z, x), mid = (from + end) * 0.5f;
        mat4 m;
        m.m[0] = x.x, m.m[1] = x.y, m.m[2] = x.z, m.m[4] = y.x, m.m[5] = y.y, m.m[6] = y.z, m.m[8] = z.x, m.m[9] = z.y, m.m[10] = z.z;
        m.m[12] = mid.x, m.m[13] = mid.y, m.m[14] = mid.z;
        const float c[4] = {takes ? 1.0f : 0.5f, takes ? 0.2f : 0.7f, takes ? 0.15f : 0.8f, takes ? 0.85f : 0.3f};
        renderer_.box(m * mat4::scale(vec3(0.004f, 0.004f, len)), c, 0.9f);
    }
    if (!takes) return;
    const float red[4] = {1, 0.15f, 0.1f, 0.95f};
    auto corners = [&](const mat4& xf, vec3 lo, vec3 hi) {   // (its box's edges)
        const float t = 0.006f;
        for (int axis = 0; axis < 3; ++axis)
            for (int k = 0; k < 4; ++k) {
                const int u = (axis + 1) % 3, w = (axis + 2) % 3;
                const float l[3] = {lo.x, lo.y, lo.z}, g[3] = {hi.x, hi.y, hi.z};
                float a[3], b[3];
                a[axis] = l[axis], b[axis] = g[axis];
                a[u] = b[u] = k & 1 ? g[u] : l[u], a[w] = b[w] = k & 2 ? g[w] : l[w];
                const vec3 p = xf.transformPoint({a[0], a[1], a[2]}), q = xf.transformPoint({b[0], b[1], b[2]}), e = q - p;
                const float n = length(e);
                if (n < 1e-4f) continue;
                const vec3 z = e * (1 / n);
                vec3 x = cross(std::fabs(z.y) > 0.9f ? vec3(1, 0, 0) : vec3(0, 1, 0), z);
                x = normalize(x);
                const vec3 y = cross(z, x), mid = (p + q) * 0.5f;
                mat4 m;
                m.m[0] = x.x, m.m[1] = x.y, m.m[2] = x.z, m.m[4] = y.x, m.m[5] = y.y, m.m[6] = y.z, m.m[8] = z.x, m.m[9] = z.y, m.m[10] = z.z;
                m.m[12] = mid.x, m.m[13] = mid.y, m.m[14] = mid.z;
                renderer_.box(m * mat4::scale(vec3(t, t, n + t)), red, 0.9f);
            }
    };
    if (!A.lines.empty()) {
        for (uint32_t id : A.lines)
            if (auto it = session.strokes.find(id); it != session.strokes.end())
                for (size_t i = 0; i < it->second.pts.size(); i += std::max<size_t>(1, it->second.pts.size() / 24))
                    renderer_.box(mat4::translate(v(it->second.pts[i])) * mat4::scale(it->second.width * 0.8f + 0.004f), red, 0.9f);
    } else if (A.prop) {
        if (auto it = session.props.find(A.prop); it != session.props.end())
            if (auto g = modelFor(it->second.hash)) corners(transformMat(it->second.xf), v(g->model.min), v(g->model.max));
    } else
        for (const Screen& sc : allScreens())
            if (sc.id == A.screen) corners(transformMat(sc.xf), {-sc.w / 2, -sc.h / 2, -0.01f}, {sc.w / 2, sc.h / 2, 0.01f});
}

} // namespace spatia
