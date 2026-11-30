#pragma once
// A tracked hand's fingers from its joints, as OpenXR's XR_EXT_hand_tracking gives them (SteamVR passing Meta's hand
// tracking on, Index controllers' finger sensing, Monado, WiVRn). Kept apart from engine/vr.cpp so that the tests can
// check it with hands made to measure.
//
// The joints are in XR_EXT_hand_tracking's order (26: palm, wrist, the thumb's 4, then each finger's 5). Each joint
// looks along its -Z down the bone to the next joint, its +Y out of the back of the hand (the nail's side), +X the
// rest (right-handed: towards the little finger on the right hand, towards the thumb on the left).

namespace spatia {

struct HandJoint {
    float p[3] = {0, 0, 0};       // where (metres)
    float q[4] = {0, 0, 0, 1};    // turned (x, y, z, w)
};

constexpr int HAND_JOINTS = 26;

struct HandReading {
    // each finger (thumb .. little), its three joints from the hand out: 0 straight .. 1 curled
    float curl[5][3] = {};
    // each finger's spread at its base: -1 .. 1, more: towards the thumb (the thumb's: 0)
    float splay[5] = {};
    bool pinch = false;   // the thumb's and the index finger's tips together (a trigger)
    bool fist = false;    // the three last fingers curled (a grip)
};

HandReading readHand(const HandJoint (&j)[HAND_JOINTS], bool right);

} // namespace spatia
