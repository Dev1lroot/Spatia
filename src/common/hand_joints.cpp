#include "common/hand_joints.hpp"
#include <algorithm>
#include <cmath>

namespace spatia {
namespace {

struct Q { float x, y, z, w; };
struct V { float x, y, z; };
Q mul(Q a, Q b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
V rot(Q q, V v) {
    const Q r = mul(mul(q, {v.x, v.y, v.z, 0}), {-q.x, -q.y, -q.z, q.w});
    return {r.x, r.y, r.z};
}
Q quat(const HandJoint& j) { return {j.q[0], j.q[1], j.q[2], j.q[3]}; }
float dist(const HandJoint& a, const HandJoint& b) {
    return std::sqrt((a.p[0] - b.p[0]) * (a.p[0] - b.p[0]) + (a.p[1] - b.p[1]) * (a.p[1] - b.p[1]) + (a.p[2] - b.p[2]) * (a.p[2] - b.p[2]));
}

enum {
    PALM, WRIST, THUMB_METACARPAL, THUMB_PROXIMAL, THUMB_DISTAL, THUMB_TIP,
    INDEX_METACARPAL, INDEX_PROXIMAL, INDEX_INTERMEDIATE, INDEX_DISTAL, INDEX_TIP,
    MIDDLE_METACARPAL, MIDDLE_PROXIMAL, MIDDLE_INTERMEDIATE, MIDDLE_DISTAL, MIDDLE_TIP,
    RING_METACARPAL, RING_PROXIMAL, RING_INTERMEDIATE, RING_DISTAL, RING_TIP,
    LITTLE_METACARPAL, LITTLE_PROXIMAL, LITTLE_INTERMEDIATE, LITTLE_DISTAL, LITTLE_TIP,
};

} // namespace

HandReading readHand(const HandJoint (&j)[HAND_JOINTS], bool right) {
    HandReading out;
    // how far the bone from joint b turns from the bone from joint a (the bend at b): towards the palm (+), and
    // sideways (side: towards +X)
    auto bend = [&](int a, int b, float* side) {
        const Q qa = quat(j[a]);
        const V d = rot(mul({-qa.x, -qa.y, -qa.z, qa.w}, quat(j[b])), {0, 0, -1});
        if (side) *side = std::atan2(d.x, -d.z);
        return std::atan2(-d.y, -d.z);
    };
    auto unit = [](float x) { return std::clamp(x, 0.0f, 1.0f); };
    // the thumb. Its three bones are an avatar's thumb's three (Unity's "Thumb Proximal" is the metacarpal): the
    // metacarpal's turn across the palm, read from how near the tip comes to the ring finger's knuckle for the size of
    // the hand (the metacarpal's own turn at the wrist is too unlike from hand to hand); then the two joints' bends.
    // (The tip's joint is turned as the distal bone: there is no bend after it.)
    const float handLen = std::max(0.04f, dist(j[WRIST], j[MIDDLE_PROXIMAL]));
    const float across = dist(j[THUMB_TIP], j[RING_PROXIMAL]) / handLen;   // (about 1 open, 0.3 folded in)
    out.curl[0][0] = unit((0.95f - across) / 0.6f);
    out.curl[0][1] = unit(bend(THUMB_METACARPAL, THUMB_PROXIMAL, nullptr) / 0.9f);
    out.curl[0][2] = unit(bend(THUMB_PROXIMAL, THUMB_DISTAL, nullptr) / 1.0f);
    // the fingers: metacarpal, proximal, intermediate, distal; the bends at the knuckle and the two joints after it,
    // each as a share of about how far it bends (radians; as Avatar::bones bends them back)
    static const float full[3] = {1.45f, 1.65f, 1.25f};
    for (int f = 1; f < 5; ++f) {
        const int j0 = INDEX_METACARPAL + (f - 1) * 5;
        float side = 0;
        for (int k = 0; k < 3; ++k) out.curl[f][k] = unit(bend(j0 + k, j0 + k + 1, k == 0 ? &side : nullptr) / full[k]);
        // (+X is towards the thumb on the left hand, away from it on the right)
        out.splay[f] = std::clamp(side / 0.35f * (right ? -1.0f : 1.0f), -1.0f, 1.0f);
    }
    out.pinch = dist(j[THUMB_TIP], j[INDEX_TIP]) < 0.02f;
    float grip = 0;
    for (int f = 2; f < 5; ++f) grip += out.curl[f][0] + out.curl[f][1];
    out.fist = grip / 6 > 0.65f;
    return out;
}

} // namespace spatia
