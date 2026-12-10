#pragma once
// The quick ring's arithmetic (the quick panel: Q; VR: the right controller's lower button). Its places go round
// clockwise from the top, PER_TURN to a turn; a direction (the mouse from the ring's middle, a thumbstick) points at
// one. More options than a turn holds make a spiral: option i sits at place i % PER_TURN, and the ring shows the
// turn about where it is pointed, following the pointer round and round (spin: which option, fractionally, is
// pointed at). The spiral goes into the view, in depth: the turns ahead further off (smaller, half seen), those behind
// nearer the eye and fading, so going round feels like going down it.
#include <algorithm>
#include <cmath>

namespace spatia::ring {

constexpr int PER_TURN = 8;
constexpr float TAU = 6.28318530718f;

// the place (0 .. PER_TURN, fractional) a direction points at: 0 up, then clockwise (x right, y up)
inline float slotOf(float x, float y) {
    float s = std::atan2(x, y) / TAU * float(PER_TURN);
    if (s < 0) s += float(PER_TURN);
    return s >= float(PER_TURN) ? 0.0f : s;
}

// the spin, pointed at `slot` now, from what it was: the same place on the turn nearest the spin before, within the
// options (count of them). A ring that holds them all has one turn: the spin is the slot
inline float follow(float spin, float slot, int count) {
    if (count <= PER_TURN) return slot;
    const float n = float(PER_TURN);
    const float s = slot + n * std::round((spin - slot) / n);
    return std::clamp(s, 0.0f, float(count - 1));
}

// the option a spin points at (-1: none, where a ring not full has no option)
inline int at(float spin, int count) {
    if (count <= 0) return -1;
    if (count <= PER_TURN) {
        const int i = int(std::lround(spin)) % PER_TURN;
        return i < count ? i : -1;
    }
    return std::clamp(int(std::lround(spin)), 0, count - 1);
}

// the spiral goes into the view: a turn on is TURN_DEPTH further from the eye (the ring pointed at: 1 from it), a turn
// back nearer. t: how far an option is along the spiral from the spin (i - spin); its depth, and how big it looks
constexpr float TURN_DEPTH = 0.45f;
inline float depth(float t) { return t / float(PER_TURN) * TURN_DEPTH; }
inline float scaleAt(float t) { return 1 / std::max(0.2f, 1 + depth(t)); }

// how much of option i shows (0 .. 1): the turn about the spin all of it; the turns ahead, back in the view, half
// seen and fading with depth (two turns on: gone); those behind, come nearer the eye, faint and soon gone
inline float shown(int i, float spin, int count) {
    if (count <= PER_TURN) return 1;
    const float t = float(i) - spin;
    if (t >= 0) {
        if (t <= 3) return 1;
        if (t <= 4) return 1 - 0.5f * (t - 3);
        return 0.5f * std::clamp(1 - (t - 4) / 16, 0.0f, 1.0f);
    }
    if (t >= -2.5f) return 1;
    if (t >= -3.5f) return 1 - 0.7f * (-2.5f - t);
    return 0.3f * std::clamp(1 + (t + 3.5f) / 1.5f, 0.0f, 1.0f);
}

} // namespace spatia::ring
