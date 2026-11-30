#include "common/ray_pick.hpp"
#include <algorithm>
#include <cmath>

namespace spatia::pick {

float rayTri(vec3 o, vec3 d, const float* A, const float* B, const float* C) {
    const vec3 a{A[0], A[1], A[2]}, e1 = vec3{B[0], B[1], B[2]} - a, e2 = vec3{C[0], C[1], C[2]} - a;
    const vec3 pv = cross(d, e2);
    const float det = dot(e1, pv);
    if (std::fabs(det) < 1e-12f) return -1;
    const float inv = 1 / det;
    const vec3 tv = o - a;
    const float u = dot(tv, pv) * inv;
    if (u < 0 || u > 1) return -1;
    const vec3 qv = cross(tv, e1);
    const float w = dot(d, qv) * inv;
    if (w < 0 || u + w > 1) return -1;
    return dot(e2, qv) * inv;
}

float rayBox(vec3 o, vec3 d, vec3 lo, vec3 hi) {
    float t0 = 0, t1 = 1e30f;
    const float oo[3] = {o.x, o.y, o.z}, dd[3] = {d.x, d.y, d.z}, a[3] = {lo.x, lo.y, lo.z}, b[3] = {hi.x, hi.y, hi.z};
    for (int i = 0; i < 3; ++i) {
        if (std::fabs(dd[i]) < 1e-12f) {
            if (oo[i] < a[i] || oo[i] > b[i]) return -1;
            continue;
        }
        float ta = (a[i] - oo[i]) / dd[i], tb = (b[i] - oo[i]) / dd[i];
        if (ta > tb) std::swap(ta, tb);
        t0 = std::max(t0, ta), t1 = std::min(t1, tb);
        if (t0 > t1) return -1;
    }
    return t0;
}

float rayPart(const std::vector<Tri>& tris, vec3 lo, vec3 hi, const mat4& inv, vec3 o, vec3 d, float reach) {
    // (in its own coordinates: lo + ld t is where o + d t is, so t stays the world's)
    const vec3 lo2 = inv.transformPoint(o), ld = inv.transformPoint(o + d) - lo2;
    constexpr float M = 0.001f;
    const float tb = rayBox(lo2, ld, lo - vec3(M, M, M), hi + vec3(M, M, M));
    if (tb < 0 || tb >= reach) return -1;   // (its box first: most parts are missed by far)
    float best = reach;
    for (const Tri& t : tris) {
        const float h = rayTri(lo2, ld, t.a, t.b, t.c);
        if (h >= 0 && h < best) best = h;
    }
    return best < reach ? best : -1;
}

int pressed(const std::vector<Met>& parts, float wall, float reach, float* at) {
    float solid = wall >= 0 ? std::min(wall, reach) : reach;
    for (const Met& m : parts)
        if (!m.usable && m.t >= 0) solid = std::min(solid, m.t);
    float best = std::min(reach, solid + PRESS_SLACK);
    int out = -1;
    for (const Met& m : parts)
        if (m.usable && m.t >= 0 && m.t <= best && (out < 0 || m.t < best)) best = m.t, out = m.entity;
    if (at) *at = out >= 0 ? best : -1;
    return out;
}

} // namespace spatia::pick
