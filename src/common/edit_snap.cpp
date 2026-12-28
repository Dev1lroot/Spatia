#include "common/edit_snap.hpp"
#include <algorithm>
#include <cmath>

namespace spatia::snap {

namespace {
constexpr float NEAR_VR = 0.035f, NEAR_VR_LINE = 0.022f;   // (metres from the tip)
constexpr float NEAR_ANGLE = 0.02f, NEAR_ANGLE_LINE = 0.014f;   // (the desktop: aside of the ray, a metre away)
constexpr float BEHIND = 0.03f;                              // (hidden by the surface looked at: not snapped to)

// how far off the pointer a point is, 1 the most that still snaps
float off(const Query& q, vec3 w, bool line) {
    if (q.p.vr) return length(w - q.p.tip) / (line ? NEAR_VR_LINE : NEAR_VR);
    const float t = dot(w - q.p.o, q.p.d);
    if (t < 0.05f || (q.surface && t > dot(q.surfaceAt - q.p.o, q.p.d) + BEHIND)) return 1e9f;
    return length(q.p.o + q.p.d * t - w) / (t * (line ? NEAR_ANGLE_LINE : NEAR_ANGLE));
}
// the point of a line (through at, along) nearest the pointer
bool nearestOn(const Query& q, vec3 at, vec3 along, float& t) {
    if (q.p.vr) return t = dot(q.p.tip - at, along), true;
    return alongLine(q.p.o, q.p.d, at, along, t);
}
vec3 unit(vec3 v) {
    const float l = length(v);
    return l > 1e-9f ? v * (1 / l) : vec3();
}
} // namespace

const char* label(Kind k) {
    switch (k) {
    case Kind::Endpoint: return "Endpoint";
    case Kind::Midpoint: return "Midpoint";
    case Kind::Center: return "Center";
    case Kind::Intersection: return "Intersection";
    case Kind::OnEdge: return "On Edge";
    case Kind::AxisRed: return "On Red Axis";
    case Kind::AxisGreen: return "On Green Axis";
    case Kind::AxisBlue: return "On Blue Axis";
    case Kind::Parallel: return "Parallel to Edge";
    case Kind::Perpendicular: return "Perpendicular to Edge";
    case Kind::FromPoint: return "From Point";
    case Kind::OnFace: return "On Face";
    default: return "";
    }
}

float stepped(float l, float step) { return step > 0 ? std::round(l / step) * step : l; }

bool alongLine(vec3 o, vec3 d, vec3 at, vec3 along, float& t) {
    const vec3 w = at - o;
    const float b = dot(along, d), den = 1 - b * b;
    if (den < 1e-4f) return false;
    t = (b * dot(d, w) - dot(along, w)) / den;
    return true;
}

Result find(const Scene& s, const Query& q) {
    Result r;
    // a point: the nearest of those near enough (a corner before a middle as near)
    float best = 1;
    for (const Point& p : s.points) {
        const float d = off(q, p.at, false) + (p.kind == Kind::Endpoint ? 0 : 0.15f);
        if (d < best) best = d, r.at = p.at, r.kind = p.kind, r.on = p.on;
    }
    if (r.kind != Kind::None) return r;

    // the lines from where the drawing started: the axes, along and square to the edges that meet there
    struct Way { vec3 dir; Kind kind; };
    std::vector<Way> ways;
    if (q.drawing) {
        for (int k = 0; k < 3; ++k) ways.push_back({unit(q.axes[k]), Kind(int(Kind::AxisRed) + k)});
        for (const Line& e : s.edges) {
            if (length(e.a - q.from) > 1e-3f && length(e.b - q.from) > 1e-3f) continue;
            const vec3 along = unit(e.b - e.a);
            ways.push_back({along, Kind::Parallel});
            if (q.surface) ways.push_back({unit(cross(q.surfaceN, along)), Kind::Perpendicular});
        }
    }
    const Way* way = nullptr;
    float wayT = 0;
    best = 1;
    for (const Way& w : ways) {
        float t;
        if (length(w.dir) < 0.5f || !nearestOn(q, q.from, w.dir, t) || std::fabs(t) < 2e-3f || std::fabs(t) > 50) continue;
        const float d = off(q, q.from + w.dir * t, true) + (w.kind < Kind::Parallel ? 0 : 0.1f);
        if (d < best) best = d, way = &w, wayT = t;
    }

    // the edge under the pointer, where it is nearest; where a line from the start crosses it
    const Line* edge = nullptr;
    vec3 edgeAt;
    best = 1;
    for (const Line& e : s.edges) {
        const float len = length(e.b - e.a);
        if (len < 1e-5f) continue;
        const vec3 along = (e.b - e.a) * (1 / len);
        float t;
        if (!nearestOn(q, e.a, along, t)) continue;
        const vec3 at = e.a + along * std::clamp(t, 0.0f, len);
        const float d = off(q, at, true);
        if (d < best) best = d, edge = &e, edgeAt = at;
    }
    if (edge) {
        const float len = length(edge->b - edge->a);
        const vec3 along = (edge->b - edge->a) * (1 / len);
        for (const Way& w : ways) {
            const vec3 n = cross(w.dir, along);
            const float nn = dot(n, n);
            if (nn < 1e-6f) continue;
            const vec3 ab = edge->a - q.from;
            const float t = dot(cross(ab, along), n) / nn, u = dot(cross(ab, w.dir), n) / nn;
            const vec3 x = edge->a + along * u;
            if (u < -1e-4f || u > len + 1e-4f || std::fabs(t) < 2e-3f || length(q.from + w.dir * t - x) > 1e-3f || off(q, x, false) > 1) continue;
            r.at = x, r.kind = Kind::Intersection, r.on = edge->on;
            return r;
        }
        if (!way) {
            r.at = edgeAt, r.kind = Kind::OnEdge, r.on = edge->on;
            // (a whole number of steps from the start, where the edge goes on from it)
            if (q.drawing && q.step > 0 && length(cross(q.from - edge->a, along)) < 1e-3f) {
                const float at = dot(edgeAt - q.from, along), to = stepped(at, q.step);
                const vec3 x = q.from + along * to;
                const float u = dot(x - edge->a, along);
                if (u >= 0 && u <= len && std::fabs(to) > 1e-6f) r.at = x;
            }
            return r;
        }
    }
    if (way) {
        r.kind = way->kind, r.on = q.surface && std::fabs(dot(way->dir, q.surfaceN)) < 1e-3f && std::fabs(dot(q.surfaceAt - q.from, q.surfaceN)) < 1e-3f ? q.surfaceOn : 0;
        // level with another point (its place along this line), if the pointer is about there; else in whole steps
        float level = 0.5f;
        for (const Point& p : s.points) {
            if (p.kind != Kind::Endpoint || length(p.at - q.from) < 1e-3f) continue;
            const float t = dot(p.at - q.from, way->dir);
            const vec3 x = q.from + way->dir * t;
            if (std::fabs(t) < 2e-3f || length(x - p.at) < 1e-3f) continue;
            if (const float d = off(q, x, false); d < level) level = d, r.at = x, r.guide = true, r.guideFrom = p.at;
        }
        if (r.guide) return r.kind = Kind::FromPoint, r;
        float t = stepped(wayT, q.step);
        if (t == 0) t = wayT > 0 ? q.step : -q.step;
        r.at = q.from + way->dir * t;
        return r;
    }

    // a face, or free: its length from the start in whole steps, its direction as it is
    if (q.surface) r.at = q.surfaceAt, r.kind = Kind::OnFace, r.on = q.surfaceOn;
    else if (q.p.vr) r.at = q.p.tip;
    else r.at = q.p.o + q.p.d * (q.drawing ? std::max(0.3f, dot(q.from - q.p.o, q.p.d)) : q.free);
    if (q.drawing && q.step > 0) {
        const vec3 to = r.at - q.from;
        const float l = length(to);
        if (l > 1e-6f) r.at = q.from + to * (std::max(q.step, stepped(l, q.step)) / l);
    }
    return r;
}

namespace {
// where a flat shape drawn from q.from lies (its sides' ways u, v, its way out n) and where the pointer is on it
bool lay(const Query& q, const Result& aim, vec3& n, vec3& u, vec3& v, vec3& to) {
    const bool point = isPoint(aim.kind) || aim.kind == Kind::OnEdge;
    to = q.p.vr && !point ? q.p.tip : aim.at;
    if (length(n) > 0.5f) {   // (a face's: its sides along the axes there, where they lie in it; else level and upward)
        n = unit(n);
        u = {};
        for (const vec3& a : q.axes)
            if (std::fabs(dot(unit(a), n)) < 1e-3f) { u = unit(a); break; }
        if (length(u) < 0.5f) u = unit(cross(std::fabs(n.y) < 0.99f ? vec3(0, 1, 0) : vec3(1, 0, 0), n));
        v = unit(cross(n, u));
    } else {
        const vec3 a[3] = {unit(q.axes[0]), unit(q.axes[1]), unit(q.axes[2])};
        int drop = 2;
        if (q.p.vr || point) {   // (both corners known: the plane they lie flattest on)
            const vec3 d = to - q.from;
            const float k[3] = {std::fabs(dot(d, a[0])), std::fabs(dot(d, a[1])), std::fabs(dot(d, a[2]))};
            drop = int(std::min_element(k, k + 3) - k);
        } else if (std::fabs(dot(q.p.d, a[2])) < 0.35f) {   // (looked at level: an upright one, facing us)
            drop = std::fabs(dot(q.p.d, a[0])) > std::fabs(dot(q.p.d, a[1])) ? 0 : 1;
        }
        n = a[drop], u = a[drop == 0 ? 1 : 0], v = a[drop == 2 ? 1 : 2];
    }
    if (!q.p.vr && !point) {   // (where the ray meets the plane)
        const float den = dot(q.p.d, n);
        if (std::fabs(den) < 1e-4f) return false;
        const float t = dot(q.from - q.p.o, n) / den;
        if (t < 0.02f || t > 50) return false;
        to = q.p.o + q.p.d * t;
    }
    return true;
}
} // namespace

Rect rectangle(const Query& q, const Result& aim, vec3 n) {
    Rect r;
    const bool point = isPoint(aim.kind) || aim.kind == Kind::OnEdge;
    vec3 u, v, to;
    if (!lay(q, aim, n, u, v, to)) return r;
    float w = dot(to - q.from, u), h = dot(to - q.from, v);
    if (!point) {
        w = stepped(w, q.step), h = stepped(h, q.step);
        const float aw = std::fabs(w), ah = std::fabs(h);
        if (aw > 1e-3f && std::fabs(aw - ah) < 0.03f * std::max(aw, ah)) h = std::copysign(aw, h);
    }
    r.w = std::fabs(w), r.h = std::fabs(h), r.square = r.w > 1e-3f && std::fabs(r.w - r.h) < 1e-5f;
    r.c[0] = q.from, r.c[1] = q.from + u * w, r.c[2] = r.c[1] + v * h, r.c[3] = q.from + v * h;
    return r;
}

Round round(const Query& q, const Result& aim, vec3 n, int sides) {
    Round r;
    const bool point = isPoint(aim.kind) || aim.kind == Kind::OnEdge;
    vec3 u, v, to;
    if (!lay(q, aim, n, u, v, to)) return r;
    const float x = dot(to - q.from, u), y = dot(to - q.from, v), size = std::hypot(x, y);
    if (size < 1e-6f) return r;
    r.radius = point ? size : stepped(size, q.step);
    float a = std::atan2(y, x);
    constexpr float QUARTER = 1.57079633f;
    const float square = std::round(a / QUARTER) * QUARTER;   // (its first corner along an axis, when nearly so)
    if (!point && std::fabs(a - square) < 0.08f) a = square;
    sides = std::clamp(sides, 3, 96);
    for (int i = 0; i < sides; ++i) {
        const float t = a + 4 * QUARTER * float(i) / float(sides);
        r.c.push_back(q.from + (u * std::cos(t) + v * std::sin(t)) * r.radius);
    }
    return r;
}

} // namespace spatia::snap
