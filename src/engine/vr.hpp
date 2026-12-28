#pragma once
// VR (OpenXR): the game in a headset, through whatever OpenXR runtime is installed (SteamVR, Monado, ...).
//
// Which runtime is worked out at the start from what is running (VR::start). A seated viewer: each eye's view of the world is drawn into the headset's images, the head turns and moves the
// camera, and the menus and the HUD are on a panel floating in front of you (the window's own size, so the mouse works
// on it as on the screen; the game draws it into each eye, where this says it is). The keyboard and mouse still play
// the game; the mouse turns your body, your head looks about. The controllers point at the panel and click it with the
// trigger. In the world the hands are drawn where the controllers are and aim; what each button does is the game's
// (Settings > Controls). The left stick walks (the way the head looks), the right one turns. The window shows what
// the left eye sees.
//
// Built only where OpenXR (and, on Linux, GLFW's X11 window: SteamVR's OpenGL goes through GLX) is to be had
// (SPATIA_VR); elsewhere VR::start says so.
#include "engine/math.hpp"
#include <memory>
#include <string>

struct GLFWwindow;

namespace spatia {

class VR {
public:
    struct Eye {
        vec3 pos;            // where the eye is (the room, re-centred: metres; -z is ahead, +y up)
        float rot[4] = {0, 0, 0, 1};   // which way it looks (a quaternion x, y, z, w)
        float fov[4] = {};   // its view's edges: the tangents of the angles left, right, up, down
        int width = 0, height = 0;
        unsigned fbo = 0;    // its image this frame (with a depth buffer), to draw into
    };
    struct Hand {            // a controller: where it points from (its aim), and its buttons
        bool active = false; // held and tracked
        vec3 pos;
        float rot[4] = {0, 0, 0, 1};   // (it points along its -z)
        bool trigger = false, grip = false;
        bool lower = false, upper = false;    // the face buttons: X and Y on the left hand, A and B on the right
        bool stickClick = false;              // the thumbstick pressed in (a Vive's trackpad)
        float stick[2] = {0, 0};              // its thumbstick (a Vive's trackpad): x right, y ahead, -1..1
        // its fingers, where the runtime tracks them (XR_EXT_hand_tracking: a Quest's hands through SteamVR, Index
        // knuckles): each finger's (thumb .. little) bend at each of its three joints, 0 straight .. 1 curled, and how far
        // it is spread from the middle finger's way (-1 .. 1, towards the thumb +)
        bool fingersTracked = false;
        float curl[5][3] = {};
        float splay[5] = {};
        bool handOnly = false;                // (no controller held: the tracked hand is the controller; pinch, fist)
    };
    VR();
    ~VR();
    bool handTracking() const;          // the runtime tracks fingers (and this session asked it to)
    // no headset, for trying VR's drawing out (--vr-sim): a still head (SPATIA_VR_SIM_PITCH degrees down), eyes' images of our own
    bool simulate = false;
    static bool built();   // whether this build has VR at all
    // VR on Vulkan: before the game's Vulkan is made, OpenXR is asked for a headset (XR_KHR_vulkan_enable2); then the
    // hooks (vk/vkgl.hpp XrHooks) make the game's Vulkan on its GPU, and start() runs the session on it. false: no
    // headset or no Vulkan in the runtime (OpenGL's way, as Strata's, is still there).
    bool prepareVulkan(std::string& error);
    const void* vulkanHooks() const;   // (a vkgl::XrHooks)
    bool vulkan() const;               // the session draws through Vulkan
    // after the window's GL context is current (or the game's Vulkan made, on prepareVulkan's hooks); false (and why)
    // if there is no headset or runtime
    bool start(GLFWwindow* window, int panelW, int panelH, std::string& error);
    void stop();
    bool running() const;   // started and not lost (the headset unplugged, the runtime closed)

    // One frame: beginFrame waits for the headset's moment and says whether to draw (the session is running and the
    // headset shows us); then the eyes' and the panel's images are drawn into; endFrame hands them over. endFrame
    // after every beginFrame that returned true.
    bool beginFrame(bool& draw);
    void endFrame();
    double period() const;   // (seconds a frame of the headset's lasts; 0: not known yet)
    Eye eyes[2];
    vec3 headPos;                  // the head: between the eyes (its height: above the room's floor)
    // the eyes' resolution, times what the headset asks for (0.5 .. 1.5): their images made again when it changes. Between frames
    void setScale(float k);
    int centred = 0;               // how many times the room was re-centred (each time: where you stand, anew)
    float headRot[4] = {0, 0, 0, 1};
    Hand hands[2];                 // left, right
    // the panel: its size in pixels (the window's at the start) and in the room (metres), its middle and its turn
    // (upright, facing back at you along its +z; it follows the head lazily)
    int panelW = 0, panelH = 0;
    float panelWidth = 1.6f, panelHeight = 0.9f;
    vec3 panelPos;
    float panelRot[4] = {0, 0, 0, 1};
    static constexpr float PANEL_CURVE = 2.0f;   // metres: the radius it curves round you with
    void recenter();               // where the head is now becomes the middle, facing ahead (and the panel before it)
    // where a ray from the room meets the panel: x, y in 0..1 from its top left (false if it misses)
    bool panelHit(vec3 from, vec3 dir, float& x, float& y, float& dist) const;
    // a projection for an eye (OpenGL clip space); a turn (quaternion) as a matrix, and the way it looks
    static mat4 projection(const float fov[4], float nearPlane, float farPlane);
    static mat4 rotation(const float q[4]);
    static vec3 forward(const float q[4]);
    static vec3 rotate(const float q[4], vec3 v);

private:
    bool simStart(int panelW, int panelH);
    void simStop();
    unsigned simFbo_[2] = {}, simTex_[2] = {}, simDepth_[2] = {};
    void simImages();
    bool simOn_ = false;
    float scale_ = 1;
    GLFWwindow* window_ = nullptr;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace spatia
