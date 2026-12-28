#pragma once
// An avatar: a model with bones (Forma's, or an FBX / glTF rig), posed by its player.
//
// Its bones are known by their humanoid names (humanoidOf: Hips, Spine, Chest, Neck, Head, the eyes, each arm's
// shoulder, upper and lower arm and hand, each leg's, the fingers), however its maker named them (Unity's Hand.L,
// Mixamo's mixamorig:LeftHand, Blender's hand.L, VRChat's ...) or as its avatar.json maps them. Then each frame:
//   * the body stands where the player does, turned as they face; in VR its hips go down when the head does (crouching)
//   * the head turns as the headset does, the eyes where the headset's are
//   * each arm reaches its controller (two-bone IK, the elbow down and out), the hand turned as the controller is,
//     its fingers curled by the trigger (the index) and the grip (the others)
//   * each leg keeps its foot where it stands (two-bone IK, the knee forward)
//   * passive bones (tails, ears, hair: physics on, from Forma's bone properties or avatar.json) swing after their parents
//   * the mouth shows the pose's visemes (lipsync), the eyes blink, the avatar's menu sets its toggles and sliders
// A Forma avatar with only head, hand.L and hand.R moves those rigidly, as before.
#include "client/avatar_script.hpp"
#include "client/render.hpp"
#include "common/osc.hpp"
#include "common/types.hpp"
#include <functional>
#include <memory>

namespace spatia {

mat4 quatMat(const Quat& q);
Quat yawQuat(float yaw);                       // a turn about Y (0: facing -Z)
Quat quatFromMat(const mat4& m);
mat4 transformMat(const Transform& t);         // place * turn * scale
mat4 rigidInverse(const mat4& m);
mat4 inverseMat(const mat4& m);

enum Humanoid {
    H_HIPS, H_SPINE, H_CHEST, H_UPPER_CHEST, H_NECK, H_HEAD, H_EYE_L, H_EYE_R, H_JAW,
    H_SHOULDER_L, H_UPPER_ARM_L, H_LOWER_ARM_L, H_HAND_L, H_SHOULDER_R, H_UPPER_ARM_R, H_LOWER_ARM_R, H_HAND_R,
    H_UPPER_LEG_L, H_LOWER_LEG_L, H_FOOT_L, H_TOES_L, H_UPPER_LEG_R, H_LOWER_LEG_R, H_FOOT_R, H_TOES_R,
    H_FINGERS,                                 // then 2 sides x 5 fingers x 3 segments
    H_COUNT = H_FINGERS + 30
};
inline int fingerBone(int side, int finger, int seg) { return H_FINGERS + side * 15 + finger * 3 + seg; }   // finger 0 thumb .. 4 little
int humanoidOf(const std::string& boneName);   // -1: not one of them
const char* humanoidName(int h);

class Avatar {
public:
    std::shared_ptr<GpuModel> gpu;
    int hb[H_COUNT];                            // humanoid -> bone (-1)
    int head = -1, hand[2] = {-1, -1};
    V3 restEye{0, 1.6f, 0};                     // where its eyes are at rest
    V3 restHand[2]{{-0.22f, 1.2f, -0.3f}, {0.22f, 1.2f, -0.3f}};   // its palms at rest
    float hipsHeight = 0.9f, shoulderWidth = 0.36f;
    void bind(std::shared_ptr<GpuModel> g);
    // each bone's matrix (world: rest -> posed) for this pose; dt moves its passive bones on (0: they stay)
    std::vector<mat4> bones(const Pose& p, float dt = 0) const;
    // a posture by its number (Pose::posture): a built-in pose, or its own (avatar.json "poses"); null: standing
    const AvatarPose* posture(uint8_t id) const;
    static constexpr uint8_t PREVIEW_POSE = 255;   // (posture 255: previewPose, being made in the Creator Companion)
    AvatarPose previewPose;
    V3 posedEye(const std::vector<mat4>& bones) const;   // where its eyes are, posed (bones() of this frame)
    // its bones in the T-pose the body trackers turn them from (Spatia OSC's answer to /spatia/avatar/query)
    std::vector<OscAvatarBone> tposeBones() const;
    mat4 root(const Pose& p) const;
    // its morphs' weights (visemes from the pose, blinking, the menu's) and its parts shown, now
    const std::vector<float>& morphs(const Pose& p, double now) const;
    const std::vector<uint8_t>& parts() const;
    // what its menu swaps in now: each material's picture (an index into the model's extra textures; -1 its own), its hue
    const std::vector<int>& textures() const;
    const std::vector<float>& hues() const;
    // its lights that are on, where its bones (as posed: bones()) put them
    std::vector<ModelLight> lights(const std::vector<mat4>& bones) const;
    // every effect at work now, with how much (toggles on, the options chosen, the puppets' leaning)
    void effects(const std::function<void(const AvatarEffect&, float)>& f) const;
    void setChoice(size_t i, int option);
    void setPuppet(size_t i, float x, float y);
    // its menu: what is on, as the wire carries it (u64 toggles, u8 n, n sliders)
    std::vector<uint8_t> params() const;
    void setParams(const std::vector<uint8_t>& b);
    void setToggle(size_t i, bool on);          // (one of a group: the others off)
    // where the index finger of a hand (0 left, 1 right) ends, as posed (bones()), and the way it points; false: this
    // avatar has no such finger
    bool fingertip(const std::vector<mat4>& bones, int side, vec3& tip, vec3& dir) const;
    bool humanoidBody() const { return hb[H_UPPER_ARM_L] >= 0 && hb[H_LOWER_ARM_L] >= 0 && hb[H_HAND_L] >= 0; }
    AvatarConfig config;                        // (its toggles and sliders as now set)
    std::shared_ptr<AvatarScript> script;       // its own scripts (avatar.json), if it has any
    bool scriptsAllowed = true;                 // (the host and the player let them run)

private:
    std::vector<mat4> rest_, restLocal_;
    mat4 handFix_[2];                           // the rest hand turned to a controller held at rest
    std::vector<mat4> tposeFix_;                // each bone's turn from its rest to the T-pose (body trackers)
    V3 palmLocal_[2];                           // the palm in the hand's own frame
    V3 eyeLocal_;                               // the eyes in the head's own frame
    mutable std::vector<vec3> tip_, tipPrev_;   // passive bones' tips
    mutable bool physInit_ = false;
    mutable std::vector<float> morphW_;
    mutable std::vector<uint8_t> parts_;
    mutable std::vector<int> textures_;
    mutable std::vector<float> hues_;
    mutable double blinkAt_ = 2, lastNow_ = 0, scriptTime_ = 0;
    mutable V3 lastRoot_;
    mutable float speed_ = 0;
    // walking (no tracker on the feet): how it moves, where it is in its step, how much it walks
    mutable V3 walkPrev_;
    mutable vec3 walkVel_;
    mutable float walkPhase_ = 0, walkAmt_ = 0;
    mutable bool walkInit_ = false;
    mutable float blink_ = 0;
};

// the desktop's stand-ins for a headset and controllers: the eyes at the avatar's height looking along yaw / pitch,
// the hands before the hips (the right one out before the eyes when it holds something)
Pose desktopPose(const Avatar& a, V3 feet, float yaw, float pitch, bool rightOut, uint8_t posture = 0);   // (posture: its eyes and hands lowered as it holds)

} // namespace spatia
