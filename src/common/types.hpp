#pragma once
// What the host and the players say to each other about the world: where things are, how a body stands, what a
// model costs to show, and the host's limits on what players may bring. Spatia's world is Y up, metres (a Forma
// model, Z up, is turned when it is read: forma_model.cpp).
#include "common/net.hpp"
#include <array>
#include <string>
#include <utility>
#include <vector>

namespace spatia {

struct V3 {
    float x = 0, y = 0, z = 0;
};
struct Quat {
    float x = 0, y = 0, z = 0, w = 1;
};

// where something is: its place, its turn, and how big it is drawn (1: as made)
struct Transform {
    V3 pos;
    Quat rot;
    float scale = 1;
};

// how a player stands this frame. The root is where their feet are (yaw: which way they face); the head and hands
// are in the world (Spatia's coordinates), whether from a headset and controllers or from the desktop's stand-ins.
struct Pose {
    V3 root;
    float yaw = 0;
    V3 headPos;
    Quat headRot;
    V3 handPos[2];        // left, right
    Quat handRot[2];
    uint8_t flags = 0;    // POSE_*
    uint8_t visemes[15] = {};   // the mouth: how much of each viseme (model.hpp's order), 0..255 (lipsync)
    uint8_t fingers[2][2] = {}; // each hand's curl: [0] the index finger (trigger), [1] the others (grip), 0..255
    // each hand's fingers where they are tracked (POSE_FINGERS_L / _R): thumb .. little, each its three joints' bends
    // (0 straight .. 255 curled) and its spread (128 none; more: towards the thumb)
    uint8_t digits[2][5][4] = {};
    // how the body is held: 0 standing (as tracked); 1 .. the built-in poses (builtinPoses()[n - 1]); 64 + k the
    // avatar's own k-th (avatar.json "poses")
    uint8_t posture = 0;
    // body trackers (Spatia OSC, common/osc.hpp; POSE_BODY): bones turned as tracked, each by its number in the
    // avatar's model, its turn from the T-pose in the body's frame (x right, y up, z back), at most MAX_BODY_BONES;
    // and how high the hips are, of their height standing (255: as the game holds them)
    std::vector<std::pair<uint16_t, Quat>> body;
    uint8_t bodyHips = 255;
    static constexpr size_t MAX_BODY_BONES = 64;
};
enum : uint8_t { POSE_VR = 1, POSE_LEFT_TRACKED = 2, POSE_RIGHT_TRACKED = 4, POSE_TALKING = 8, POSE_FINGERS_L = 16, POSE_FINGERS_R = 32,
                 POSE_BODY = 64 };

// what a model costs: counted by whoever has its bytes (the host counts every model itself before it lets it in)
struct ModelStats {
    uint64_t bytes = 0;
    uint32_t triangles = 0;
    uint32_t bones = 0;
    uint32_t textures = 0;
    V3 size;              // its box: width (x), height (y), depth (z), metres, as made (scale 1)
    V3 lo;                // its box's lowest corner (not sent: the host's own, where a prop rests)
    bool customShaders = false;   // a material of it has a shader of its own (Forma's "shaderOn")
};

// The host's rules for what players bring. Avatars and props are checked against them when they are offered and
// again whenever they change (an avatar or prop no longer allowed is taken away: the default avatar shows instead).
struct Policy {
    std::string serverName = "Spatia";
    uint32_t maxPlayers = 16;
    // avatars
    bool customAvatars = true;            // players may bring their own (off: everyone is the default avatar)
    bool protectedAvatars = true;         // and protected ones (sealed: the host can't look inside; each player's game counts them)
    uint64_t maxAvatarBytes = 64u << 20;
    uint32_t maxAvatarTriangles = 120000;
    // how tall an avatar may be (cm, its model's height as scaled): each player sets theirs, within these; one made
    // or set taller or shorter is scaled to the nearest limit
    float minAvatarCm = 100, maxAvatarCm = 200;
    // props
    bool props = true;                    // players may place models in the world
    uint64_t maxPropBytes = 16u << 20;
    uint32_t maxPropTriangles = 20000;
    V3 maxPropSize{2, 2, 2};              // its box, as placed (scaled), at most this: L W H in metres
    uint32_t maxPropsPerPlayer = 10;
    // floating screens (mirrors, browsers) players put up for everyone
    bool screens = true;
    uint32_t maxScreensPerPlayer = 3;
    // what players may use at all (off: none, shared or their own, and those up are taken down)
    bool mirrors = true, browsers = true;
    bool pens = true;                     // 3D pens (props, so "props" too): drawing in the air
    bool editor = false;                  // the editor (Place > Editor: primitives and models shaped together; props, so "props" too)
    bool physWand = false;                // the phys wand (Place > Tools: props made to fall, weigh and collide; props, so "props" too)
    bool magnet = true;                   // the Magnet (Place > Tools: things taken from afar)
    bool interact = true;                 // anything but walking (off: no placing, moving, pressing, drawing; only walking about)
    // (props, maxPropTriangles, maxPropSize, maxPropsPerPlayer, mirrors, browsers, pens, editor, physWand, magnet, interact: each
    // player's own, Abilities. The host keeps the rest as its world's and sends each player this with theirs in it)
    // both
    bool customShaders = false;           // models' own shaders run (off: their materials drawn plainly)
    bool avatarScripts = true;            // avatars' own scripts run (sandboxed JavaScript: tails, ears, faces)
    bool propScripts = true;              // props' scripts run (on the host: buttons, lids, what a .prop does)

    void write(Writer& w) const;
    bool read(Reader& r);
};

// What one player may do in an instance: the admin sets it for each, and for whoever comes next (the defaults: a few
// small props, no editor, no browsers, no phys wand). The host's own player may do anything (unlimited()).
struct Abilities {
    bool interact = true;                 // off: only walking about (no placing, moving, pressing, drawing)
    bool props = true;
    uint32_t maxProps = 3;
    uint32_t maxPropTriangles = 1000;
    V3 maxPropSize{0.5f, 0.5f, 0.5f};     // (its box, as placed: L W H in metres)
    bool mirrors = true, browsers = false, pens = true, editor = false, physWand = false, magnet = true;

    static Abilities unlimited();
    void applyTo(Policy& p) const;        // (the player's policy: the world's, these in it)
    bool operator==(const Abilities&) const = default;
};

// why a model may not come in under a policy ("" = it may); scale: a prop's as placed
std::string checkAvatar(const Policy& p, const ModelStats& s);
std::string checkProp(const Policy& p, const ModelStats& s, float scale);
// the height (cm) an avatar is shown at: what its player asked for (0: as made), kept within the policy's limits
float avatarHeightCm(const Policy& p, float madeCm, float wantedCm);

void writeV3(Writer& w, const V3& v);
V3 readV3(Reader& r);
void writeQuat(Writer& w, const Quat& q);
Quat readQuat(Reader& r);   // (normalised: a turn, whatever was sent)
void writeTransform(Writer& w, const Transform& t);
Transform readTransform(Reader& r);   // (scale kept to 0.01 .. 100)
void writePose(Writer& w, const Pose& p);
Pose readPose(Reader& r);
void writeStats(Writer& w, const ModelStats& s);
ModelStats readStats(Reader& r);

std::string humanBytes(uint64_t n);   // "1.5 MB"

// A floating screen: a mirror, or a web page, hanging where it was put (its front facing +z of its turn), w x h
// metres. Shared ones (for everyone) are the host's to keep; a player's own are theirs alone.
enum class ScreenKind : uint8_t { Mirror = 1, Browser = 2 };
struct Screen {
    uint32_t id = 0, owner = 0;
    ScreenKind kind = ScreenKind::Mirror;
    Transform xf;
    float w = 1.2f, h = 1.8f;
    std::string url;          // (a browser's)
    bool shared = false;      // public (its eye open: everyone sees it), else only its owner's
    bool pinned = false;      // not moved or sized (by accident) till unpinned
    bool locked = false;      // only its owner (and the host's admin) use it: its page, its address
};
void writeScreen(Writer& w, const Screen& s);   // (kind, transform, size, url)
bool readScreen(Reader& r, Screen& s);

} // namespace spatia
