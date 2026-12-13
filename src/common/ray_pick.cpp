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

vec3 closestOnTri(vec3 p, const Tri& t) {   // (Ericson, Real-Time Collision Detection 5.1.5)
    const vec3 a{t.a[0], t.a[1], t.a[2]}, b{t.b[0], t.b[1], t.b[2]}, c{t.c[0], t.c[1], t.c[2]};
    const vec3 ab = b - a, ac = c - a, ap = p - a;
    const float d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) return a;
    const vec3 bp = p - b;
    const float d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) return b;
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) return a + ab * (d1 / (d1 - d3));
    const vec3 cp = p - c;
    const float d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) return c;
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) return a + ac * (d2 / (d2 - d6));
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
    const float den = 1 / (va + vb + vc);
    return a + ab * (vb * den) + ac * (vc * den);
}

vec3 wallPush(vec3 feet, float radius, float height, const std::vector<const Tri*>& near) {
    // what is within the body's height, above a step (climbed, never a wall: as the walker's step up), and nearer
    // its middle than its radius sideways, pushes it out; any triangle, either side, open or closed. The body is
    // looked at every half radius up it, so nothing taller than a step slips between (a rock, a kerb, a bench).
    vec3 total;
    const float lo = WALL_STEP + 0.01f, hi = std::max(lo, height - 0.01f);
    const int n = std::max(2, int(std::ceil((hi - lo) / (radius * 0.5f))) + 1);
    for (int iter = 0; iter < 4; ++iter) {
        vec3 push;
        float most = 0;
        for (int k = 0; k < n; ++k) {
            const vec3 c = feet + total + vec3(0, lo + (hi - lo) * float(k) / float(n - 1), 0);
            for (const Tri* t : near) {
                const vec3 q = closestOnTri(c, *t);
                if (q.y <= feet.y + WALL_STEP || q.y > feet.y + height) continue;   // (a floor, what is stepped onto, a ceiling)
                vec3 d = c - q;
                d.y = 0;   // (sideways only)
                const float len = length(d);
                if (len >= radius) continue;
                // right on it (a thin wall's plane): out the way its face looks
                if (len < 1e-5f) {
                    const vec3 e1{t->b[0] - t->a[0], t->b[1] - t->a[1], t->b[2] - t->a[2]}, e2{t->c[0] - t->a[0], t->c[1] - t->a[1], t->c[2] - t->a[2]};
                    vec3 nrm = cross(e1, e2);
                    nrm.y = 0;
                    if (length(nrm) < 1e-6f) continue;
                    d = normalize(nrm) * 1e-5f;
                }
                const float l = std::max(length(d), 1e-5f);
                const float depth = radius - l;
                if (depth > most) most = depth, push = d * (depth / l);
            }
        }
        if (most < 1e-5f) break;
        total += push;
    }
    return total;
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
