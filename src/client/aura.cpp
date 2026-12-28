// The light about a player whose avatar isn't here yet: they stand as the robot, two ribbons winding up round them, a ring
// at their feet filling as it comes. When it is here the ribbons rise and go out, and they are themselves.
#include "client/app.hpp"
#include <algorithm>
#include <cmath>

namespace spatia {

namespace {
constexpr float PI2 = 6.2831853f;
constexpr double FADE_IN = 0.3, FADE_OUT = 0.8;
} // namespace

void App::setAura(uint32_t id, bool coming, float progress) {
    auto it = auras_.find(id);
    if (coming) {
        if (it == auras_.end()) it = auras_.emplace(id, Aura{now}).first;
        if (it->second.doneAt >= 0) it->second = Aura{now};   // (another one now)
        it->second.progress = std::max(it->second.progress, std::clamp(progress, 0.0f, 1.0f));
    } else if (it != auras_.end()) {
        if (it->second.doneAt < 0) it->second.doneAt = now;
        if (now - it->second.doneAt > FADE_OUT) auras_.erase(it);
    }
}

void App::drawAura(uint32_t id, const V3& feet, float tall) {
    const auto it = auras_.find(id);
    if (it == auras_.end()) return;
    const Aura& a = it->second;
    const float out = a.doneAt < 0 ? 0 : float(std::clamp((now - a.doneAt) / FADE_OUT, 0.0, 1.0));
    const float light = float(std::clamp((now - a.since) / FADE_IN, 0.0, 1.0)) * (1 - out) * (1 - out);
    if (light <= 0.01f) return;
    const vec3 at{feet.x, feet.y, feet.z};
    const float h = std::clamp(tall, 0.5f, 3.0f) * 1.08f, r = 0.24f + 0.14f * h + out * 0.25f, t = float(std::fmod(now, 3600.0));
    // a ribbon: upright, winding round; bright at its head, thinning to nothing behind
    auto ribbon = [&](float turn, float wide, std::vector<vec3>& tris) {
        constexpr int N = 40;
        const float head = std::fmod(t * 0.45f + turn, 1.0f);
        vec3 lo, hi;
        for (int i = 0; i <= N; ++i) {
            const float s = float(i) / N, up = head * 1.5f - s * 0.55f;   // (its height, in the body's; out at the ends)
            const float show = std::clamp(up * 6, 0.0f, 1.0f) * std::clamp((1 - up) * 6, 0.0f, 1.0f) * (1 - s);
            const float ang = PI2 * (up * 1.6f + turn) + t * 1.7f, rr = r * (1 - 0.25f * std::fabs(up - 0.5f));
            const vec3 p = at + vec3(std::cos(ang) * rr, std::clamp(up, 0.0f, 1.0f) * h + out * 0.5f, std::sin(ang) * rr);
            const vec3 l = p - vec3(0, wide * show, 0), u = p + vec3(0, wide * show, 0);
            if (i) tris.insert(tris.end(), {lo, hi, l, hi, u, l});
            lo = l, hi = u;
        }
    };
    auto ring = [&](float y, float from, float to, float rad, float wide, std::vector<vec3>& tris) {   // (flat, a part of it: 0 .. 1)
        const int n = std::max(1, int(48 * (to - from)));
        for (int i = 0; i < n; ++i) {
            const float A = PI2 * (from + (to - from) * float(i) / float(n)), B = PI2 * (from + (to - from) * float(i + 1) / float(n));
            auto p = [&](float g, float q) { return at + vec3(std::cos(g) * q, y, std::sin(g) * q); };
            const vec3 a0 = p(A, rad - wide), a1 = p(A, rad + wide), b0 = p(B, rad - wide), b1 = p(B, rad + wide);
            tris.insert(tris.end(), {a0, a1, b0, a1, b1, b0});
        }
    };
    std::vector<vec3> glow, core, violet;
    for (float turn : {0.0f, 0.5f}) ribbon(turn, 0.055f * h, glow), ribbon(turn, 0.012f * h, core);
    for (float turn : {0.25f, 0.75f}) ribbon(turn, 0.03f * h, violet);
    ring(0.015f, 0, 1, r, 0.02f, glow);
    ring(0.018f, 0, std::max(0.02f, a.doneAt < 0 ? a.progress : 1.0f), r, 0.012f, core);
    // (motes rising)
    for (int i = 0; i < 14; ++i) {
        const float seed = float(i) * 0.61803f, up = std::fmod(t * (0.22f + 0.1f * std::fmod(seed * 7, 1.0f)) + seed, 1.0f);
        const float ang = PI2 * seed * 3 + t * 0.6f, q = 0.008f * h * std::sin(up * 3.14159f);
        const vec3 c = at + vec3(std::cos(ang) * r * 1.1f, up * h + out * 0.5f, std::sin(ang) * r * 1.1f);
        const vec3 T = c + vec3(0, q * 1.6f, 0), B = c - vec3(0, q * 1.6f, 0), L = c + vec3(-std::sin(ang) * q, 0, std::cos(ang) * q), R = c - vec3(-std::sin(ang) * q, 0, std::cos(ang) * q);
        core.insert(core.end(), {T, L, B, T, B, R});
    }
    const float c1[4] = {0.25f, 0.55f, 1.0f, 0.30f * light}, c2[4] = {0.75f, 0.90f, 1.0f, 0.85f * light}, c3[4] = {0.60f, 0.30f, 1.0f, 0.40f * light};
    renderer_.overlay(glow, c1, true), renderer_.overlay(violet, c3, true), renderer_.overlay(core, c2, true);
}

} // namespace spatia
