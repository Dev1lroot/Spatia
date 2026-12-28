#if defined(_WIN32) || !defined(SPATIA_VR)
#include "engine/gl.hpp"   // (no OpenXR here: only its stand-ins, which use the game's GL)
#endif
#include "engine/vr.hpp"
#include "common/hand_joints.hpp"
#include "common/xr_runtimes.hpp"
#include <cmath>
#include <string>
#include <array>
#include <map>

#ifdef SPATIA_VR
#ifdef _WIN32
// (Windows: OpenXR on this window's WGL context; GL through the game's loader, engine/gl.hpp above)
#include <windows.h>
#include <tlhelp32.h>
#include <unknwn.h>   // (IUnknown: openxr_platform.h's Windows parts, which WIN32_LEAN_AND_MEAN leaves out)
#undef near
#undef far
#define GLFW_EXPOSE_NATIVE_WIN32
#define GLFW_EXPOSE_NATIVE_WGL
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#define XR_USE_PLATFORM_WIN32
#else
// (this file talks to OpenXR and GLX directly; it keeps the game's own GL header out of the way of GL/glx.h)
#define GLFW_EXPOSE_NATIVE_X11
#define GLFW_EXPOSE_NATIVE_GLX
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#include <GL/glx.h>
#define XR_USE_PLATFORM_XLIB
#endif
#define XR_USE_GRAPHICS_API_OPENGL
#ifdef SPATIA_VULKAN
#include <vulkan/vulkan.h>
#define XR_USE_GRAPHICS_API_VULKAN
#include "engine/vk/vkgl.hpp"
#endif
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>
#endif

namespace spatia {

// (vr_targets.cpp: what the eyes are drawn into, made with the game's own GL calls: this file's may be the system's)
namespace vrtargets {
void make(int w, int h, unsigned& tex, unsigned& depth, unsigned& fbo);
void drop(unsigned& tex, unsigned& depth, unsigned& fbo);
void turn(unsigned from, unsigned to, int w, int h);
}

mat4 VR::projection(const float fov[4], float n, float f) {
    const float l = fov[0], r = fov[1], u = fov[2], d = fov[3];   // tangents: left and down are negative
    const float w = r - l, h = u - d;
    mat4 m;
    m.m[0] = 2 / w, m.m[4] = 0, m.m[8] = (r + l) / w, m.m[12] = 0;
    m.m[1] = 0, m.m[5] = 2 / h, m.m[9] = (u + d) / h, m.m[13] = 0;
    m.m[2] = 0, m.m[6] = 0, m.m[10] = -(f + n) / (f - n), m.m[14] = -2 * f * n / (f - n);
    m.m[3] = 0, m.m[7] = 0, m.m[11] = -1, m.m[15] = 0;
    return m;
}

mat4 VR::rotation(const float q[4]) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    mat4 m;
    m(0, 0) = 1 - 2 * (y * y + z * z), m(0, 1) = 2 * (x * y - z * w), m(0, 2) = 2 * (x * z + y * w);
    m(1, 0) = 2 * (x * y + z * w), m(1, 1) = 1 - 2 * (x * x + z * z), m(1, 2) = 2 * (y * z - x * w);
    m(2, 0) = 2 * (x * z - y * w), m(2, 1) = 2 * (y * z + x * w), m(2, 2) = 1 - 2 * (x * x + y * y);
    return m;
}

vec3 VR::forward(const float q[4]) {
    const mat4 r = rotation(q);
    return {-r(0, 2), -r(1, 2), -r(2, 2)};   // (its -z)
}

vec3 VR::rotate(const float q[4], vec3 v) { return rotation(q).transformPoint(v); }

bool VR::panelHit(vec3 from, vec3 dir, float& x, float& y, float& dist) const {
    // the panel is part of a cylinder standing PANEL_CURVE behind its middle (round the viewer): the ray against that, in the
    // panel's own axes, from inside it to the far side
    const vec3 r = rotate(panelRot, {1, 0, 0}), u = rotate(panelRot, {0, 1, 0}), n = rotate(panelRot, {0, 0, 1});
    const vec3 o = from - (panelPos + n * PANEL_CURVE);
    const float ox = dot(o, r), oz = dot(o, n), dx = dot(dir, r), dz = dot(dir, n);
    const float a = dx * dx + dz * dz, b = ox * dx + oz * dz, c = ox * ox + oz * oz - PANEL_CURVE * PANEL_CURVE;
    const float disc = b * b - a * c;
    if (a < 1e-6f || disc < 0) return false;
    dist = (-b + std::sqrt(disc)) / a;
    if (dist <= 0) return false;
    const float hx = ox + dx * dist, hz = oz + dz * dist;
    if (hz > 0) return false;   // (the cylinder's far side from the panel)
    x = std::atan2(hx, -hz) * PANEL_CURVE / panelWidth + 0.5f;
    y = 0.5f - dot(from + dir * dist - panelPos, u) / panelHeight;
    return x >= 0 && x <= 1 && y >= 0 && y <= 1;
}

bool VR::simStart(int pw, int ph) {
    panelW = pw, panelH = ph;
    const char* tilt = std::getenv("SPATIA_VR_SIM_PITCH");
    const float a = -(tilt ? float(std::atof(tilt)) : 0.0f) * 3.14159265f / 360;
    headPos = {0, 1.6f, 0};
    headRot[0] = std::sin(a), headRot[1] = headRot[2] = 0, headRot[3] = std::cos(a);
    panelPos = {0, 1.6f, -1.4f};
    for (int e = 0; e < 2; ++e) {
        Eye& E = eyes[e];
        E.pos = {e ? 0.032f : -0.032f, 1.6f, 0};
        for (int k = 0; k < 4; ++k) E.rot[k] = headRot[k];
        // (as a headset's lens is: wider towards the outside, a little off centre)
        E.fov[0] = e ? -1.0f : -1.2f, E.fov[1] = e ? 1.2f : 1.0f, E.fov[2] = 1.15f, E.fov[3] = -1.25f;
        if (const char* zoom = std::getenv("SPATIA_VR_SIM_ZOOM"))
            for (float& f : E.fov) f /= float(std::atof(zoom));
    }
    simImages();
    return simOn_ = true;
}

void VR::simImages() {
    const char* big = std::getenv("SPATIA_VR_SIM_SIZE");
    const float w = big ? float(std::atoi(big)) : 1008;
    for (int e = 0; e < 2; ++e) {
        Eye& E = eyes[e];
        E.width = std::clamp(int(w * scale_), 64, 8192), E.height = E.width * 11 / 10;
        vrtargets::make(E.width, E.height, simTex_[e], simDepth_[e], simFbo_[e]);
        E.fbo = simFbo_[e];
    }
}

void VR::simStop() {
    if (!simOn_) return;
    simOn_ = false;
    for (int e = 0; e < 2; ++e) vrtargets::drop(simTex_[e], simDepth_[e], simFbo_[e]);
}

#ifndef SPATIA_VR

void VR::setScale(float k) {
    if (k == scale_) return;
    scale_ = k;
    if (simOn_) simStop(), simImages(), simOn_ = true;
}
struct VR::Impl {};
double VR::period() const { return simOn_ ? 1.0 / 90 : 0; }
VR::VR() = default;
VR::~VR() = default;
bool VR::built() { return false; }
bool VR::start(GLFWwindow*, int, int, std::string& error) {
    error = "this build has no VR (built without OpenXR, or on Linux without GLFW's X11 window)";
    return false;
}
bool VR::prepareVulkan(std::string& error) {
    error = "this build has no VR";
    return false;
}
const void* VR::vulkanHooks() const { return nullptr; }
bool VR::vulkan() const { return false; }
void VR::stop() {}
bool VR::running() const { return false; }
bool VR::beginFrame(bool& draw) { return draw = false; }
bool VR::handTracking() const { return false; }
void VR::endFrame() {}
void VR::recenter() {}

#else

namespace {
// a quaternion turned about +y by an angle (right-handed: (0, 0, -1) goes to (-sin a, 0, -cos a))
XrQuaternionf aboutY(float a) { return {0, std::sin(a / 2), 0, std::cos(a / 2)}; }
// about +x ((0, 0, -1) goes up for a > 0)
XrQuaternionf aboutX(float a) { return {std::sin(a / 2), 0, 0, std::cos(a / 2)}; }
XrQuaternionf mul(const XrQuaternionf& a, const XrQuaternionf& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
XrVector3f qrotate(const XrQuaternionf& q, const XrVector3f& v) {   // q v q*
    const XrQuaternionf p{v.x, v.y, v.z, 0}, c{-q.x, -q.y, -q.z, q.w};
    const XrQuaternionf r = mul(mul(q, p), c);
    return {r.x, r.y, r.z};
}
}


struct VR::Impl {
    XrInstance instance = XR_NULL_HANDLE;
    XrSystemId system = XR_NULL_SYSTEM_ID;
    XrSession session = XR_NULL_HANDLE;
    XrSpace local = XR_NULL_HANDLE, stage = XR_NULL_HANDLE;   // (the second: its height 0 is the floor, where the runtime knows it)
    float floorY = 0;          // (the floor's height in the first)
    bool floorKnown = false;
    bool centreAtFocus = true;
    bool sessionRunning = false, lost = false, began = false, acquired = false;
    bool vulkan = false;   // (the session on the game's Vulkan: XR_KHR_vulkan_enable2)
#ifdef SPATIA_VULKAN
    vkgl::XrHooks hooks;
    XrGraphicsRequirementsVulkan2KHR vkReq{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
#endif
    struct Chain {
        XrSwapchain handle = XR_NULL_HANDLE;
        int w = 0, h = 0;
        std::vector<uint64_t> vkImages;          // (Vulkan: the swapchain's images; drawn into our own, then copied)
        unsigned tex = 0, rb = 0, fbo = 0;       // (Vulkan: our own, behind the game's GL)
        unsigned turned = 0, turnedRb = 0, turnedFbo = 0;   // (Vulkan: it turned over, as the headset's images lie: their first row is the top)
        std::vector<XrSwapchainImageOpenGLKHR> images;
        std::vector<GLuint> fbos;
        GLuint depth = 0;
        uint32_t index = 0;
    };
    Chain eye[2];
    // the controllers: an action set (the aim, the buttons, the thumbstick) on both hands
    XrActionSet actions = XR_NULL_HANDLE;
    XrAction aimAction = XR_NULL_HANDLE, triggerAction = XR_NULL_HANDLE, gripAction = XR_NULL_HANDLE, lowerAction = XR_NULL_HANDLE,
             upperAction = XR_NULL_HANDLE, stickClickAction = XR_NULL_HANDLE, stickAction = XR_NULL_HANDLE;
    XrResult syncWas = XR_ERROR_RUNTIME_FAILURE;
    XrPath handPath[2] = {XR_NULL_PATH, XR_NULL_PATH};
    uint64_t aimWas[2] = {99, 99};
    XrSpace aimSpace[2] = {XR_NULL_HANDLE, XR_NULL_HANDLE};
    // finger tracking (XR_EXT_hand_tracking): a tracker each hand, where the runtime has it
    bool handExt = false;
    XrHandTrackerEXT tracker[2] = {XR_NULL_HANDLE, XR_NULL_HANDLE};
    PFN_xrLocateHandJointsEXT locateJoints = nullptr;
    PFN_xrDestroyHandTrackerEXT destroyTracker = nullptr;
    void makeTrackers() {
        if (!handExt) return;
        XrSystemHandTrackingPropertiesEXT ht{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT};
        XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
        sp.next = &ht;
        if (XR_FAILED(xrGetSystemProperties(instance, system, &sp)) || !ht.supportsHandTracking) return;
        PFN_xrCreateHandTrackerEXT create = nullptr;
        xrGetInstanceProcAddr(instance, "xrCreateHandTrackerEXT", reinterpret_cast<PFN_xrVoidFunction*>(&create));
        xrGetInstanceProcAddr(instance, "xrLocateHandJointsEXT", reinterpret_cast<PFN_xrVoidFunction*>(&locateJoints));
        xrGetInstanceProcAddr(instance, "xrDestroyHandTrackerEXT", reinterpret_cast<PFN_xrVoidFunction*>(&destroyTracker));
        if (!create || !locateJoints || !destroyTracker) return;
        for (int h = 0; h < 2; ++h) {
            XrHandTrackerCreateInfoEXT ci{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
            ci.hand = h ? XR_HAND_RIGHT_EXT : XR_HAND_LEFT_EXT;
            ci.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
            if (XR_FAILED(create(session, &ci, &tracker[h]))) tracker[h] = XR_NULL_HANDLE;
        }
        if (tracker[0] || tracker[1]) std::cout << "VR: finger tracking on\n";
    }
    // each hand's joints: its fingers' bends and spread; and, holding no controller, the hand as one (pinch, fist)
    void readFingers(VR& vr) {
        for (int h = 0; h < 2; ++h) {
            Hand& hand = vr.hands[h];
            hand.fingersTracked = hand.handOnly = false;
            if (!tracker[h] || !locateJoints) continue;
            XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
            XrHandJointLocationsEXT locs{XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
            locs.jointCount = XR_HAND_JOINT_COUNT_EXT, locs.jointLocations = joints;
            XrHandJointsLocateInfoEXT li{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
            li.baseSpace = local, li.time = frame.predictedDisplayTime;
            if (XR_FAILED(locateJoints(tracker[h], &li, &locs)) || !locs.isActive) continue;
            const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
            bool valid = true;
            for (const auto& j : joints) valid = valid && (j.locationFlags & need) == need;
            if (!valid) continue;
            HandJoint hj[HAND_JOINTS];
            for (int i = 0; i < HAND_JOINTS; ++i) {
                const XrPosef& jp = joints[i].pose;
                hj[i].p[0] = jp.position.x, hj[i].p[1] = jp.position.y, hj[i].p[2] = jp.position.z;
                hj[i].q[0] = jp.orientation.x, hj[i].q[1] = jp.orientation.y, hj[i].q[2] = jp.orientation.z, hj[i].q[3] = jp.orientation.w;
            }
            const HandReading r = readHand(hj, h == 1);
            std::copy(&r.curl[0][0], &r.curl[0][0] + 15, &hand.curl[0][0]);
            std::copy(r.splay, r.splay + 5, hand.splay);
            hand.fingersTracked = true;
            if (!hand.active) {   // no controller: the hand is one; the wrist placed and turned as a held controller's aim
                XrVector3f p;
                XrQuaternionf q;
                centred(joints[XR_HAND_JOINT_PALM_EXT].pose, p, q);
                hand.active = hand.handOnly = true;
                hand.pos = {p.x, p.y, p.z}, hand.rot[0] = q.x, hand.rot[1] = q.y, hand.rot[2] = q.z, hand.rot[3] = q.w;
                hand.trigger = r.pinch;   // (thumb and index together)
                hand.grip = r.fist;
            }
        }
    }
    bool focused = false;
    XrFrameState frame{XR_TYPE_FRAME_STATE};
    XrView views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    bool viewsValid = false;
    // re-centring: the room turned by -yaw about where the head was, so that it is the middle, facing ahead
    float centreYaw = 0;
    XrVector3f centre{0, 0, 0};
    bool wantCentre = true;
    // the panel: it follows the head (a little smoothed), always square before the eyes, without the head's tilt
    float panelYaw = 0, panelPitch = 0;
    vec3 panelAnchor;
    bool panelPlaced = false;

    bool makeChain(Chain& c, int64_t format, int w, int h, bool depth) {
        XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        ci.format = format, ci.sampleCount = 1, ci.width = uint32_t(w), ci.height = uint32_t(h);
        ci.faceCount = 1, ci.arraySize = 1, ci.mipCount = 1;
        if (vulkan) ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        if (XR_FAILED(xrCreateSwapchain(session, &ci, &c.handle))) return false;
        c.w = w, c.h = h;
        uint32_t n = 0;
#ifdef SPATIA_VULKAN
        if (vulkan) {
            xrEnumerateSwapchainImages(c.handle, 0, &n, nullptr);
            std::vector<XrSwapchainImageVulkan2KHR> im(n, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR});
            xrEnumerateSwapchainImages(c.handle, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(im.data()));
            for (const auto& x : im) c.vkImages.push_back(reinterpret_cast<uint64_t>(x.image));
            vrtargets::make(w, h, c.tex, c.rb, c.fbo);
            vrtargets::make(w, h, c.turned, c.turnedRb, c.turnedFbo);
            return true;
        }
#endif
        xrEnumerateSwapchainImages(c.handle, 0, &n, nullptr);
        c.images.assign(n, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_KHR});
        xrEnumerateSwapchainImages(c.handle, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(c.images.data()));
        if (depth) {
            glGenRenderbuffers(1, &c.depth);
            glBindRenderbuffer(GL_RENDERBUFFER, c.depth);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
        }
        c.fbos.assign(n, 0);
        glGenFramebuffers(GLsizei(n), c.fbos.data());
        for (uint32_t i = 0; i < n; ++i) {   // a framebuffer for each of its images
            glBindFramebuffer(GL_FRAMEBUFFER, c.fbos[i]);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, c.images[i].image, 0);
            if (depth) glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, c.depth);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return true;
    }
    int64_t format = 0;
    int wantW[2] = {}, wantH[2] = {}, maxW[2] = {}, maxH[2] = {};   // (each eye's size as the headset asks, and its most)
    bool makeEyes(float k) {
        for (size_t e = 0; e < 2; ++e) {
            k = std::min(k, std::min(float(maxW[e]) / float(std::max(1, wantW[e])), float(maxH[e]) / float(std::max(1, wantH[e]))));   // (never over its most, its shape kept)
        }
        for (size_t e = 0; e < 2; ++e)
            if (!makeChain(eye[e], format, std::max(64, int(float(wantW[e]) * k)), std::max(64, int(float(wantH[e]) * k)), true)) return false;
        std::cout << "VR: each eye " << eye[0].w << " x " << eye[0].h << " (the headset asks for " << wantW[0] << " x " << wantH[0] << ")\n";
        return true;
    }
    void dropChain(Chain& c) {
        if (vulkan && c.fbo) vrtargets::drop(c.tex, c.rb, c.fbo), vrtargets::drop(c.turned, c.turnedRb, c.turnedFbo);
        if (!c.fbos.empty()) glDeleteFramebuffers(GLsizei(c.fbos.size()), c.fbos.data());
        if (c.depth) glDeleteRenderbuffers(1, &c.depth);
        if (c.handle) xrDestroySwapchain(c.handle);
        c = Chain{};
    }
    bool acquire(Chain& c) {
        XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        if (XR_FAILED(xrAcquireSwapchainImage(c.handle, &ai, &c.index))) return false;
        XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wi.timeout = XR_INFINITE_DURATION;
        return XR_SUCCEEDED(xrWaitSwapchainImage(c.handle, &wi));
    }
    void release(Chain& c) {
        XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        xrReleaseSwapchainImage(c.handle, &ri);
    }
    void makeActions() {
        auto path = [&](const char* s) {
            XrPath p = XR_NULL_PATH;
            xrStringToPath(instance, s, &p);
            return p;
        };
        handPath[0] = path("/user/hand/left"), handPath[1] = path("/user/hand/right");
        XrActionSetCreateInfo si{XR_TYPE_ACTION_SET_CREATE_INFO};
        std::strcpy(si.actionSetName, "game");
        std::strcpy(si.localizedActionSetName, "Game");
        if (XR_FAILED(xrCreateActionSet(instance, &si, &actions))) return;
        auto action = [&](XrAction& a, XrActionType type, const char* name, const char* title) {
            XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO};
            ai.actionType = type;
            std::strcpy(ai.actionName, name);
            std::strcpy(ai.localizedActionName, title);
            ai.countSubactionPaths = 2, ai.subactionPaths = handPath;
            xrCreateAction(actions, &ai, &a);
        };
        // the buttons as they are (what each does is the game's: Settings > Controls)
        action(aimAction, XR_ACTION_TYPE_POSE_INPUT, "aim", "Point");
        action(triggerAction, XR_ACTION_TYPE_BOOLEAN_INPUT, "trigger", "Trigger");
        action(gripAction, XR_ACTION_TYPE_BOOLEAN_INPUT, "grip", "Grip");
        action(lowerAction, XR_ACTION_TYPE_BOOLEAN_INPUT, "lower_button", "Lower button (X, A)");
        action(upperAction, XR_ACTION_TYPE_BOOLEAN_INPUT, "upper_button", "Upper button (Y, B)");
        action(stickClickAction, XR_ACTION_TYPE_BOOLEAN_INPUT, "stick_click", "Thumbstick press");
        action(stickAction, XR_ACTION_TYPE_VECTOR2F_INPUT, "stick", "Thumbstick (left: walk, right: turn)");
        // what each kind of controller has for them (the runtime takes whichever is in your hands)
        struct B { XrAction* a; const char* p; };
        auto suggest = [&](const char* profile, std::initializer_list<B> bs) {
            std::vector<XrActionSuggestedBinding> sb;
            for (const B& b : bs) sb.push_back({*b.a, path(b.p)});
            XrInteractionProfileSuggestedBinding is{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
            is.interactionProfile = path(profile);
            is.countSuggestedBindings = uint32_t(sb.size()), is.suggestedBindings = sb.data();
            if (const XrResult r = xrSuggestInteractionProfileBindings(instance, &is); XR_FAILED(r)) std::cout << "VR: no bindings for " << profile << " (" << int(r) << ")\n";
        };
        suggest("/interaction_profiles/oculus/touch_controller",
                {{&aimAction, "/user/hand/left/input/aim/pose"}, {&aimAction, "/user/hand/right/input/aim/pose"},
                 {&triggerAction, "/user/hand/left/input/trigger/value"}, {&triggerAction, "/user/hand/right/input/trigger/value"},
                 {&gripAction, "/user/hand/left/input/squeeze/value"}, {&gripAction, "/user/hand/right/input/squeeze/value"},
                 {&lowerAction, "/user/hand/left/input/x/click"}, {&lowerAction, "/user/hand/right/input/a/click"},
                 {&upperAction, "/user/hand/left/input/y/click"}, {&upperAction, "/user/hand/right/input/b/click"},
                 {&stickClickAction, "/user/hand/left/input/thumbstick/click"}, {&stickClickAction, "/user/hand/right/input/thumbstick/click"},
                 {&stickAction, "/user/hand/left/input/thumbstick"}, {&stickAction, "/user/hand/right/input/thumbstick"}});
        suggest("/interaction_profiles/valve/index_controller",
                {{&aimAction, "/user/hand/left/input/aim/pose"}, {&aimAction, "/user/hand/right/input/aim/pose"},
                 {&triggerAction, "/user/hand/left/input/trigger/click"}, {&triggerAction, "/user/hand/right/input/trigger/click"},
                 {&gripAction, "/user/hand/left/input/squeeze/value"}, {&gripAction, "/user/hand/right/input/squeeze/value"},
                 {&lowerAction, "/user/hand/left/input/a/click"}, {&lowerAction, "/user/hand/right/input/a/click"},
                 {&upperAction, "/user/hand/left/input/b/click"}, {&upperAction, "/user/hand/right/input/b/click"},
                 {&stickClickAction, "/user/hand/left/input/thumbstick/click"}, {&stickClickAction, "/user/hand/right/input/thumbstick/click"},
                 {&stickAction, "/user/hand/left/input/thumbstick"}, {&stickAction, "/user/hand/right/input/thumbstick"}});
        suggest("/interaction_profiles/htc/vive_controller",
                {{&aimAction, "/user/hand/left/input/aim/pose"}, {&aimAction, "/user/hand/right/input/aim/pose"},
                 {&triggerAction, "/user/hand/left/input/trigger/click"}, {&triggerAction, "/user/hand/right/input/trigger/click"},
                 {&gripAction, "/user/hand/left/input/squeeze/click"}, {&gripAction, "/user/hand/right/input/squeeze/click"},
                 {&upperAction, "/user/hand/left/input/menu/click"}, {&upperAction, "/user/hand/right/input/menu/click"},
                 {&stickClickAction, "/user/hand/left/input/trackpad/click"}, {&stickClickAction, "/user/hand/right/input/trackpad/click"},
                 {&stickAction, "/user/hand/left/input/trackpad"}, {&stickAction, "/user/hand/right/input/trackpad"}});
        suggest("/interaction_profiles/khr/simple_controller",
                {{&aimAction, "/user/hand/left/input/aim/pose"}, {&aimAction, "/user/hand/right/input/aim/pose"},
                 {&triggerAction, "/user/hand/left/input/select/click"}, {&triggerAction, "/user/hand/right/input/select/click"},
                 {&upperAction, "/user/hand/left/input/menu/click"}, {&upperAction, "/user/hand/right/input/menu/click"}});
        for (int h = 0; h < 2; ++h) {
            XrActionSpaceCreateInfo ci{XR_TYPE_ACTION_SPACE_CREATE_INFO};
            ci.action = aimAction, ci.subactionPath = handPath[h];
            ci.poseInActionSpace.orientation.w = 1;
            if (const XrResult r = xrCreateActionSpace(session, &ci, &aimSpace[h]); XR_FAILED(r)) std::cout << "VR: no aim (" << int(r) << ")\n";
        }
        XrSessionActionSetsAttachInfo at{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
        at.countActionSets = 1, at.actionSets = &actions;
        if (const XrResult r = xrAttachSessionActionSets(session, &at); XR_FAILED(r)) std::cout << "VR: no controllers (" << int(r) << ")\n";
    }
    // the controllers now: synced (only while the headset is on us and the game has the focus), placed in the room
    void readHands(VR& vr) {
        for (Hand& h : vr.hands) h.active = h.trigger = h.grip = h.stickClick = h.lower = h.upper = false, h.stick[0] = h.stick[1] = 0;
        if (!actions || !focused) return;
        XrActiveActionSet active{actions, XR_NULL_PATH};
        XrActionsSyncInfo sy{XR_TYPE_ACTIONS_SYNC_INFO};
        sy.countActiveActionSets = 1, sy.activeActionSets = &active;
        const XrResult synced = xrSyncActions(session, &sy);
        if (synced != syncWas) std::cout << "VR: controllers " << int(synced) << "\n", syncWas = synced;
        if (XR_FAILED(synced)) return;
        for (int h = 0; h < 2; ++h) {
            Hand& hand = vr.hands[h];
            auto pressed = [&](XrAction a) {
                XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
                gi.action = a, gi.subactionPath = handPath[h];
                XrActionStateBoolean st{XR_TYPE_ACTION_STATE_BOOLEAN};
                return XR_SUCCEEDED(xrGetActionStateBoolean(session, &gi, &st)) && st.isActive && st.currentState;
            };
            hand.trigger = pressed(triggerAction), hand.grip = pressed(gripAction), hand.stickClick = pressed(stickClickAction);
            hand.lower = pressed(lowerAction), hand.upper = pressed(upperAction);
            {
                XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
                gi.action = stickAction, gi.subactionPath = handPath[h];
                XrActionStateVector2f st{XR_TYPE_ACTION_STATE_VECTOR2F};
                if (XR_SUCCEEDED(xrGetActionStateVector2f(session, &gi, &st)) && st.isActive)
                    hand.stick[0] = st.currentState.x, hand.stick[1] = st.currentState.y;
            }
            if (!aimSpace[h]) continue;
            XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
            const XrResult located = xrLocateSpace(aimSpace[h], local, frame.predictedDisplayTime, &loc);
            if (const uint64_t s = uint64_t(loc.locationFlags) | (XR_FAILED(located) ? 1u << 16 : 0); s != aimWas[h]) {   // (what became of each, in the log)
                aimWas[h] = s;
                XrInteractionProfileState ps{XR_TYPE_INTERACTION_PROFILE_STATE};
                xrGetCurrentInteractionProfile(session, handPath[h], &ps);
                char name[XR_MAX_PATH_LENGTH] = "none";
                uint32_t n = 0;
                if (ps.interactionProfile) xrPathToString(instance, ps.interactionProfile, sizeof name, &n, name);
                std::cout << "VR: hand " << h << ": " << int(located) << ", flags " << loc.locationFlags << ", as " << name << "\n";
            }
            if (XR_FAILED(located)) continue;
            const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
            if ((loc.locationFlags & need) != need) continue;
            XrVector3f p;
            XrQuaternionf q;
            centred(loc.pose, p, q);
            hand.active = true;
            hand.pos = {p.x, p.y, p.z}, hand.rot[0] = q.x, hand.rot[1] = q.y, hand.rot[2] = q.z, hand.rot[3] = q.w;
        }
    }
    // a pose in the room as the game has it (re-centred)
    void centred(const XrPosef& in, XrVector3f& pos, XrQuaternionf& rot) const {
        const XrQuaternionf back = aboutY(-centreYaw);
        pos = qrotate(back, {in.position.x - centre.x, in.position.y - centre.y, in.position.z - centre.z});
        rot = mul(back, in.orientation);
    }
};

VR::VR() : impl_(std::make_unique<Impl>()) {}
VR::~VR() { stop(); }
bool VR::built() { return true; }
bool VR::running() const { return simOn_ || (impl_->session && !impl_->lost); }
bool VR::handTracking() const { return impl_->tracker[0] || impl_->tracker[1] || (simOn_ && std::getenv("SPATIA_VR_SIM_FINGERS")); }
void VR::recenter() { impl_->wantCentre = true; }

// ---- which OpenXR runtime ----
// The loader only ever reads the one active runtime, which WiVRn makes itself while it runs and SteamVR doesn't unless
// told to (so "SteamVR running" could mean another runtime, or none). So we look at what is running, and has a headset,
// and name it to the loader ourselves (XR_RUNTIME_JSON, which it reads each time an instance is made); an
// XR_RUNTIME_JSON already set is obeyed. The order: common/xr_runtimes.
namespace {
namespace fs = std::filesystem;
using State = XrRuntimeFound::State;

#ifdef _WIN32
int setenv(const char* name, const char* value, int) { return _putenv_s(name, value); }
int unsetenv(const char* name) { return _putenv_s(name, ""); }

bool processRunning(std::initializer_list<const wchar_t*> names) {
    const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (all == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W e{};
    e.dwSize = sizeof e;
    bool found = false;
    for (BOOL ok = Process32FirstW(all, &e); ok && !found; ok = Process32NextW(all, &e))
        for (const wchar_t* n : names) found = found || _wcsicmp(e.szExeFile, n) == 0;
    CloseHandle(all);
    return found;
}

// the runtimes that have put themselves in the registry; which is the active one the loader knows
std::vector<XrRuntime> runtimesToTry() {
    XrRuntimeFound steam{"SteamVR", {}, processRunning({L"vrserver.exe"}) ? State::Running : State::Installed};
    XrRuntimeFound meta{"Meta Quest Link", {}, State::Installed}, others{"another runtime", {}, State::Installed};
    HKEY key;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Khronos\\OpenXR\\1\\AvailableRuntimes", 0, KEY_READ | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS) {
        for (DWORD i = 0;; ++i) {
            char path[1024];
            DWORD n = sizeof path, off = 0, size = sizeof off, type = 0;
            if (RegEnumValueA(key, i, path, &n, nullptr, &type, reinterpret_cast<BYTE*>(&off), &size) != ERROR_SUCCESS) break;
            if (type == REG_DWORD && off) continue;   // (switched off)
            const std::string m(path, n);
            (m.find("steamxr") != std::string::npos ? steam : m.find("oculus") != std::string::npos ? meta : others).manifests.push_back(m);
        }
        RegCloseKey(key);
    }
    if (steam.manifests.empty()) steam.state = State::Installed;   // (not to be taken for the active one)
    return xrRuntimeOrder({steam, meta, others});
}
#else
bool processRunning(std::initializer_list<const char*> names) {
    std::error_code ec;
    for (auto& e : fs::directory_iterator("/proc", ec)) {
        const std::string pid = e.path().filename().string();
        if (pid.empty() || !std::isdigit(static_cast<unsigned char>(pid[0]))) continue;
        std::ifstream f(e.path() / "comm");
        std::string comm;
        std::getline(f, comm);
        for (const char* n : names)
            if (comm == n) return true;
    }
    return false;
}

std::vector<std::string> steamVRManifests() {
    const char* h = std::getenv("HOME");
    const fs::path home = h ? h : "";
    std::vector<fs::path> libraries;
    for (const char* root : {".local/share/Steam", ".steam/steam", ".steam/root", ".var/app/com.valvesoftware.Steam/.local/share/Steam"}) {
        const fs::path steam = home / root;
        libraries.push_back(steam);
        std::ifstream vdf(steam / "steamapps" / "libraryfolders.vdf");   // (a game library on another disk)
        for (std::string line; std::getline(vdf, line);) {
            const size_t key = line.find("\"path\"");
            if (key == std::string::npos) continue;
            const size_t a = line.find('"', key + 6), b = a == std::string::npos ? a : line.find('"', a + 1);
            if (b != std::string::npos) libraries.push_back(line.substr(a + 1, b - a - 1));
        }
    }
    std::vector<std::string> out;
    std::error_code ec;
    for (const fs::path& lib : libraries) {
        const fs::path m = lib / "steamapps/common/SteamVR/steamxr_linux64.json";
        if (!fs::exists(m, ec)) continue;
        const std::string real = fs::canonical(m, ec).string();
        if (!ec && std::find(out.begin(), out.end(), real) == out.end()) out.push_back(real);
    }
    return out;
}

std::vector<std::string> wivrnManifests() {
    const char* h = std::getenv("HOME");
    const fs::path home = h ? h : "";
    std::vector<std::string> out;
    std::error_code ec;
    for (const fs::path& m : {fs::path("/usr/share/openxr/1/openxr_wivrn.json"), fs::path("/usr/local/share/openxr/1/openxr_wivrn.json"),
                              fs::path("/var/lib/flatpak/app/io.github.wivrn.wivrn/current/active/files/share/openxr/1/openxr_wivrn.json"),
                              home / ".local/share/flatpak/app/io.github.wivrn.wivrn/current/active/files/share/openxr/1/openxr_wivrn.json"})
        if (fs::exists(m, ec)) out.push_back(m.string());
    return out;
}

// WiVRn's server runs on with no headset on it; it says on the session's bus whether one is (an older one, or no bus:
// taken as on)
State wivrnState() {
    if (!processRunning({"wivrn-server"})) return State::Installed;
    FILE* p = popen("busctl --user --auto-start=no --timeout=2 get-property io.github.wivrn.Server /io/github/wivrn/Server io.github.wivrn.Server HeadsetConnected 2>/dev/null", "r");
    char said[64] = {};
    if (p) {
        if (!std::fgets(said, sizeof said, p)) said[0] = 0;
        pclose(p);
    }
    const std::string s = said;
    return s.rfind("b true", 0) == 0 ? State::Connected : s.rfind("b false", 0) == 0 ? State::Idle : State::Running;
}

// the runtime the system calls active, by the file the loader would read (empty: none)
std::string activeRuntime() {
    const char* c = std::getenv("XDG_CONFIG_HOME");
    const char* h = std::getenv("HOME");
    const fs::path mine = c && *c ? fs::path(c) : fs::path(h ? h : "") / ".config";
    std::error_code ec;
    for (const fs::path& dir : {mine, fs::path("/etc/xdg"), fs::path("/usr/local/etc"), fs::path("/etc")})
        for (const char* name : {"active_runtime.x86_64.json", "active_runtime.json"}) {
            const fs::path f = dir / "openxr/1" / name;
            if (!fs::exists(f, ec)) continue;
            std::ifstream in(f);
            std::string text(4096, '\0');
            in.read(text.data(), std::streamsize(text.size()));
            text.resize(size_t(in.gcount()));
            return fs::weakly_canonical(f, ec).string() + "\n" + text;
        }
    return "";
}

std::vector<XrRuntime> runtimesToTry() {
    std::vector<std::string> monado;
    for (const char* m : {"/usr/share/openxr/1/openxr_monado.json", "/usr/local/share/openxr/1/openxr_monado.json"})
        if (std::error_code ec; fs::exists(m, ec)) monado.push_back(m);
    const State wivrn = wivrnState();
    const std::string active = activeRuntime();
    const bool activeWaits = wivrn == State::Idle && active.find("wivrn") != std::string::npos;
    return xrRuntimeOrder({{"SteamVR", steamVRManifests(), processRunning({"vrserver"}) ? State::Running : State::Installed},
                           {"WiVRn", wivrnManifests(), wivrn},
                           {"Monado", monado, processRunning({"monado-service"}) ? State::Running : State::Installed}},
                          !active.empty() && !activeWaits);
}
#endif
}   // namespace

// an OpenXR instance with this graphics extension, on the first runtime that has a headset
static bool openInstance(XrInstance& instance, XrSystemId& system, const char* ext, std::string& error, bool* handTracking = nullptr) {
    struct { XrInstance instance; XrSystemId system; } vv{XR_NULL_HANDLE, XR_NULL_SYSTEM_ID};
    auto& v = vv;
    std::vector<const char*> exts{ext};
    const uint32_t base = uint32_t(exts.size());
    exts.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
    uint32_t nExt = base;
    XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO};
    std::strncpy(ici.applicationInfo.applicationName, "Spatia", XR_MAX_APPLICATION_NAME_SIZE - 1);
    std::strncpy(ici.applicationInfo.engineName, "Spatia", XR_MAX_ENGINE_NAME_SIZE - 1);
    ici.applicationInfo.applicationVersion = 1;
    ici.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    ici.enabledExtensionCount = nExt, ici.enabledExtensionNames = exts.data();
    XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};
    sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    // each runtime in turn, till one has a headset for us
    const bool named = std::getenv("XR_RUNTIME_JSON") != nullptr;
    std::string tried;
    bool found = false;
    std::vector<XrRuntime> runtimes;
    if (named) runtimes.push_back({"XR_RUNTIME_JSON", ""});
    else runtimes = runtimesToTry();
    for (const XrRuntime& r : runtimes) {
        if (!named) {
            if (r.manifest.empty()) unsetenv("XR_RUNTIME_JSON");
            else setenv("XR_RUNTIME_JSON", r.manifest.c_str(), 1);
        }
        {   // finger tracking: asked for where this runtime has it
            nExt = base;
            uint32_t n = 0;
            xrEnumerateInstanceExtensionProperties(nullptr, 0, &n, nullptr);
            std::vector<XrExtensionProperties> props(n, {XR_TYPE_EXTENSION_PROPERTIES});
            xrEnumerateInstanceExtensionProperties(nullptr, n, &n, props.data());
            for (const auto& p : props)
                if (std::strcmp(p.extensionName, XR_EXT_HAND_TRACKING_EXTENSION_NAME) == 0) nExt = base + 1;
            ici.enabledExtensionCount = nExt;
            if (handTracking) *handTracking = nExt > base;
        }
        tried += (tried.empty() ? "" : ", ") + r.name;
        if (XR_FAILED(xrCreateInstance(&ici, &v.instance))) {
            tried += " (didn't start)";
            v.instance = XR_NULL_HANDLE;
            continue;
        }
        if (XR_SUCCEEDED(xrGetSystem(v.instance, &sgi, &v.system))) {
            XrInstanceProperties props{XR_TYPE_INSTANCE_PROPERTIES};
            xrGetInstanceProperties(v.instance, &props);
            std::cout << "VR: " << props.runtimeName << " (" << r.name << ")\n";
            found = true;
            break;
        }
        tried += " (no headset on it)";
        xrDestroyInstance(v.instance);
        v.instance = XR_NULL_HANDLE;
    }
    if (!found && !named) unsetenv("XR_RUNTIME_JSON");   // (the next try searches them all again)
    if (!found) return error = ("no headset through any OpenXR runtime (tried " + (tried.empty() ? std::string("none: none has one, or none is installed") : tried) + "): connect the headset to SteamVR or WiVRn first"), false;
    instance = v.instance, system = v.system;
    return true;
}

bool VR::prepareVulkan(std::string& error) {
#ifndef SPATIA_VULKAN
    error = "this build draws VR with OpenGL";
    return false;
#else
    Impl& v = *impl_;
    if (!openInstance(v.instance, v.system, XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME, error, &v.handExt)) return false;
    auto fn = [&](const char* name) {
        PFN_xrVoidFunction f = nullptr;
        xrGetInstanceProcAddr(v.instance, name, &f);
        return f;
    };
    auto req = reinterpret_cast<PFN_xrGetVulkanGraphicsRequirements2KHR>(fn("xrGetVulkanGraphicsRequirements2KHR"));
    auto mkInst = reinterpret_cast<PFN_xrCreateVulkanInstanceKHR>(fn("xrCreateVulkanInstanceKHR"));
    auto getDev = reinterpret_cast<PFN_xrGetVulkanGraphicsDevice2KHR>(fn("xrGetVulkanGraphicsDevice2KHR"));
    auto mkDev = reinterpret_cast<PFN_xrCreateVulkanDeviceKHR>(fn("xrCreateVulkanDeviceKHR"));
    if (!req || !mkInst || !getDev || !mkDev || XR_FAILED(req(v.instance, v.system, &v.vkReq))) {
        xrDestroyInstance(v.instance);
        v.instance = XR_NULL_HANDLE;
        return error = "the runtime has no Vulkan for VR", false;
    }
    Impl* ip = &v;
    v.hooks.createInstance = [ip, mkInst](const void* ci, void** inst) {
        XrVulkanInstanceCreateInfoKHR x{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
        x.systemId = ip->system;
        x.pfnGetInstanceProcAddr = &vkGetInstanceProcAddr;
        x.vulkanCreateInfo = static_cast<const VkInstanceCreateInfo*>(ci);
        VkResult r = VK_ERROR_INITIALIZATION_FAILED;
        if (XR_FAILED(mkInst(ip->instance, &x, reinterpret_cast<VkInstance*>(inst), &r))) return int(VK_ERROR_INITIALIZATION_FAILED);
        return int(r);
    };
    v.hooks.physicalDevice = [ip, getDev](void* inst) -> void* {
        XrVulkanGraphicsDeviceGetInfoKHR gi{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
        gi.systemId = ip->system;
        gi.vulkanInstance = static_cast<VkInstance>(inst);
        VkPhysicalDevice pd = VK_NULL_HANDLE;
        if (XR_FAILED(getDev(ip->instance, &gi, &pd))) return nullptr;
        return pd;
    };
    v.hooks.createDevice = [ip, mkDev](void* pd, const void* ci, void** dev) {
        XrVulkanDeviceCreateInfoKHR x{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
        x.systemId = ip->system;
        x.pfnGetInstanceProcAddr = &vkGetInstanceProcAddr;
        x.vulkanPhysicalDevice = static_cast<VkPhysicalDevice>(pd);
        x.vulkanCreateInfo = static_cast<const VkDeviceCreateInfo*>(ci);
        VkResult r = VK_ERROR_INITIALIZATION_FAILED;
        if (XR_FAILED(mkDev(ip->instance, &x, reinterpret_cast<VkDevice*>(dev), &r))) return int(VK_ERROR_INITIALIZATION_FAILED);
        return int(r);
    };
    v.vulkan = true;
    return true;
#endif
}

const void* VR::vulkanHooks() const {
#ifdef SPATIA_VULKAN
    return impl_->vulkan ? &impl_->hooks : nullptr;
#else
    return nullptr;
#endif
}

bool VR::vulkan() const { return impl_->vulkan; }

bool VR::start(GLFWwindow* window, int pw, int ph, std::string& error) {
    window_ = window;
    if (simulate) return simStart(pw, ph);
    Impl& v = *impl_;
    auto fail = [&](const std::string& why) {
        error = why;
        stop();
        return false;
    };
    if (!v.instance && !openInstance(v.instance, v.system, XR_KHR_OPENGL_ENABLE_EXTENSION_NAME, error, &v.handExt)) return fail(error);
    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
    sci.systemId = v.system;
#ifdef SPATIA_VULKAN
    XrGraphicsBindingVulkan2KHR vkBinding{XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR};
    if (v.vulkan) {   // the session on the game's own Vulkan (made on prepareVulkan's hooks)
        const vkgl::Handles h = vkgl::handles();
        vkBinding.instance = static_cast<VkInstance>(h.instance);
        vkBinding.physicalDevice = static_cast<VkPhysicalDevice>(h.physicalDevice);
        vkBinding.device = static_cast<VkDevice>(h.device);
        vkBinding.queueFamilyIndex = h.queueFamily, vkBinding.queueIndex = h.queueIndex;
        sci.next = &vkBinding;
    }
#endif
    if (!v.vulkan) {
        PFN_xrGetOpenGLGraphicsRequirementsKHR requirements = nullptr;
        xrGetInstanceProcAddr(v.instance, "xrGetOpenGLGraphicsRequirementsKHR", reinterpret_cast<PFN_xrVoidFunction*>(&requirements));
        XrGraphicsRequirementsOpenGLKHR req{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_KHR};
        if (!requirements || XR_FAILED(requirements(v.instance, v.system, &req))) return fail("the runtime won't say what OpenGL it needs");

#ifdef _WIN32
        // the session, on this window's WGL context
        XrGraphicsBindingOpenGLWin32KHR binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_WIN32_KHR};
        binding.hGLRC = glfwGetWGLContext(window);
        binding.hDC = GetDC(glfwGetWin32Window(window));
        if (!binding.hGLRC || !binding.hDC) return fail("VR needs the window's OpenGL context (WGL)");
#else
        // the session, on this window's GLX context (an X11 window: on Wayland, through XWayland)
        Display* dpy = glfwGetX11Display();
        GLXContext ctx = glfwGetGLXContext(window);
        if (!dpy || !ctx) return fail("VR needs the window on X11 (GLX); start with --vr so it opens there");
        XrGraphicsBindingOpenGLXlibKHR binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_XLIB_KHR};
        binding.xDisplay = dpy;
        binding.glxContext = ctx;
        binding.glxDrawable = glfwGetGLXWindow(window);
        int fbId = 0;
        glXQueryContext(dpy, ctx, GLX_FBCONFIG_ID, &fbId);
        const int attribs[] = {GLX_FBCONFIG_ID, fbId, None};
        int count = 0;
        if (GLXFBConfig* configs = glXChooseFBConfig(dpy, DefaultScreen(dpy), attribs, &count)) {
            if (count > 0) {
                binding.glxFBConfig = configs[0];
                if (XVisualInfo* vi = glXGetVisualFromFBConfig(dpy, configs[0])) binding.visualid = uint32_t(vi->visualid), XFree(vi);
            }
            XFree(configs);
        }
#endif
        sci.next = &binding;
        if (XR_FAILED(xrCreateSession(v.instance, &sci, &v.session))) return fail("the runtime wouldn't start a session");
    } else if (XR_FAILED(xrCreateSession(v.instance, &sci, &v.session))) return fail("the runtime wouldn't start a Vulkan session");
    XrReferenceSpaceCreateInfo rci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;   // seated: the room round where the head was at the start
    rci.poseInReferenceSpace.orientation.w = 1;
    if (XR_FAILED(xrCreateReferenceSpace(v.session, &rci, &v.local))) return fail("no seated space");
    rci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    if (XR_FAILED(xrCreateReferenceSpace(v.session, &rci, &v.stage))) v.stage = XR_NULL_HANDLE;
    v.makeActions();   // (no controllers is fine: the keyboard and mouse still play)
    v.makeTrackers();  // (and the fingers, where the runtime tracks them)

    // the eyes' images (the size the headset asks for); the panel is the window's size
    uint32_t nViews = 0;
    xrEnumerateViewConfigurationViews(v.instance, v.system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &nViews, nullptr);
    std::vector<XrViewConfigurationView> cfg(nViews, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
    xrEnumerateViewConfigurationViews(v.instance, v.system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, nViews, &nViews, cfg.data());
    if (nViews < 2) return fail("the headset doesn't show two eyes");
    uint32_t nFormats = 0;
    xrEnumerateSwapchainFormats(v.session, 0, &nFormats, nullptr);
    std::vector<int64_t> formats(nFormats);
    xrEnumerateSwapchainFormats(v.session, nFormats, &nFormats, formats.data());
    // sRGB: what we draw is already brightened for a screen; written as it is (no sRGB conversion on), it shows right
    int64_t format = 0;
    for (int64_t want : {int64_t(GL_SRGB8_ALPHA8), int64_t(GL_RGBA8)})
        if (!v.vulkan && !format && std::find(formats.begin(), formats.end(), want) != formats.end()) format = want;
#ifdef SPATIA_VULKAN
    // (Vulkan: RGBA, as our images are, so the copy is of the bytes as they are; sRGB first, as OpenGL's)
    for (int64_t want : {int64_t(VK_FORMAT_R8G8B8A8_SRGB), int64_t(VK_FORMAT_R8G8B8A8_UNORM)})
        if (v.vulkan && !format && std::find(formats.begin(), formats.end(), want) != formats.end()) format = want;
#endif
    if (!format && !formats.empty()) format = formats[0];
    v.format = format;
    for (size_t e = 0; e < 2; ++e) {
        v.wantW[e] = int(cfg[e].recommendedImageRectWidth), v.wantH[e] = int(cfg[e].recommendedImageRectHeight);
        v.maxW[e] = int(cfg[e].maxImageRectWidth), v.maxH[e] = int(cfg[e].maxImageRectHeight);
    }
    if (!v.makeEyes(scale_)) return fail("couldn't make the eyes' images");
    panelW = pw, panelH = ph;
    panelHeight = panelWidth * float(ph) / float(std::max(1, pw));
    for (int e = 0; e < 2; ++e) eyes[e].width = v.eye[e].w, eyes[e].height = v.eye[e].h;
    return true;
}

void VR::setScale(float k) {
    if (k == scale_ || !std::isfinite(k)) return;
    scale_ = std::clamp(k, 0.25f, 2.0f);
    if (simOn_) {
        simStop(), simImages(), simOn_ = true;
        return;
    }
    Impl& v = *impl_;
    if (!v.session || v.lost || v.began) return;
#ifdef SPATIA_VULKAN
    if (v.vulkan) vkgl::finish();   // (nothing on its way to the old ones)
#endif
    for (auto& c : v.eye) v.dropChain(c);
    if (!v.makeEyes(scale_)) {   // (it wouldn't: as the headset asks)
        for (auto& c : v.eye) v.dropChain(c);
        if (!v.makeEyes(1)) { v.lost = true; return; }
    }
    for (int e = 0; e < 2; ++e) eyes[e].width = v.eye[e].w, eyes[e].height = v.eye[e].h;
}

void VR::stop() {
    simStop();
    Impl& v = *impl_;
    if (v.session && v.sessionRunning) xrEndSession(v.session);
    for (auto& c : v.eye) v.dropChain(c);
    for (XrSpace& a : v.aimSpace)
        if (a) xrDestroySpace(a);
    for (XrHandTrackerEXT& t : v.tracker)
        if (t && v.destroyTracker) v.destroyTracker(t);
    if (v.actions) xrDestroyActionSet(v.actions);   // (its actions with it)
    if (v.stage) xrDestroySpace(v.stage);
    if (v.local) xrDestroySpace(v.local);
    if (v.session) xrDestroySession(v.session);
    if (v.instance) xrDestroyInstance(v.instance);
    *impl_ = Impl{};
}

double VR::period() const { return simOn_ ? 1.0 / 90 : double(impl_->frame.predictedDisplayPeriod) * 1e-9; }

bool VR::beginFrame(bool& draw) {
    if (simOn_) {   // (the head moving about, slowly, as a real one is never still)
        const char* tilt = std::getenv("SPATIA_VR_SIM_PITCH");
        const float t = float(glfwGetTime());
        const float a = -(tilt ? float(std::atof(tilt)) : 0.0f) * 3.14159265f / 360, b = std::getenv("SPATIA_VR_SIM_MOVE") ? std::sin(t * 0.7f) * 0.6f : 0.0f;
        const float qx = std::sin(a) * std::cos(b), qy = std::cos(a) * std::sin(b), qz = -std::sin(a) * std::sin(b), qw = std::cos(a) * std::cos(b);
        headRot[0] = qx, headRot[1] = qy, headRot[2] = qz, headRot[3] = qw;
        if (const char* y = std::getenv("SPATIA_VR_SIM_Y")) headPos.y = float(std::atof(y));
        if (std::getenv("SPATIA_VR_SIM_HANDS"))   // (both arms going up and out, by turns)
            for (int h = 0; h < 2; ++h) {
                hands[h].active = true;
                const float lift = std::sin(t * 1.3f + float(h) * 3.14159f);
                const bool near = std::string(std::getenv("SPATIA_VR_SIM_HANDS")) == "near";   // (held still, close before the eyes)
                const vec3 off = near ? rotate(headRot, {h ? 0.09f : -0.09f, -0.06f, -0.3f})
                                      : rotate(headRot, {h ? 0.25f : -0.25f, -0.25f + lift * 0.1f, -0.35f});   // (before the head, as it is turned)
                hands[h].pos = {headPos.x + off.x, headPos.y + off.y, headPos.z + off.z};
                for (int k = 0; k < 4; ++k) hands[h].rot[k] = headRot[k];   // (pointing where it looks)
                if (std::getenv("SPATIA_VR_SIM_FINGERS")) {   // (the fingers closing one after another, and opening; spread)
                    hands[h].fingersTracked = true;
                    // (or held in a gesture: fist, point, thumb (up), open, spread)
                    const std::string g = std::getenv("SPATIA_VR_SIM_FINGERS");
                    static const std::map<std::string, std::array<float, 5>> gestures = {
                        {"fist", {1, 1, 1, 1, 1}}, {"point", {1, 0, 1, 1, 1}}, {"thumb", {0, 1, 1, 1, 1}}, {"open", {0, 0, 0, 0, 0}}, {"spread", {0, 0, 0, 0, 0}}};
                    if (auto it = gestures.find(g); it != gestures.end()) {
                        for (int f = 0; f < 5; ++f) {
                            for (int k = 0; k < 3; ++k) hands[h].curl[f][k] = it->second[size_t(f)];
                            hands[h].splay[f] = g == "spread" ? (2 - float(f)) * 0.5f : 0;
                        }
                        continue;
                    }
                    for (int f = 0; f < 5; ++f) {
                        const float c = 0.5f + 0.5f * std::sin(t * 2 - float(f) * 0.7f);
                        for (int k = 0; k < 3; ++k) hands[h].curl[f][k] = c;
                        hands[h].splay[f] = (1 - c) * (float(f) - 2) * 0.5f;
                    }
                }
            }
        for (int e = 0; e < 2; ++e) {
            for (int k = 0; k < 4; ++k) eyes[e].rot[k] = headRot[k];
            const vec3 side = rotate(headRot, {e ? 0.032f : -0.032f, 0, 0});
            eyes[e].pos = {headPos.x + side.x, headPos.y + side.y, headPos.z + side.z};
        }
        return draw = true;
    }
    Impl& v = *impl_;
    draw = false;
    if (!v.session || v.lost) return false;
    // what the runtime has to say: the session ready, stopping, lost
    XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(v.instance, &ev) == XR_SUCCESS) {
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            const auto& sc = *reinterpret_cast<XrEventDataSessionStateChanged*>(&ev);
            std::cout << "VR: session state " << int(sc.state) << "\n";
            v.focused = sc.state == XR_SESSION_STATE_FOCUSED;
            if (sc.state == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
                bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                v.sessionRunning = XR_SUCCEEDED(xrBeginSession(v.session, &bi));
                v.centreAtFocus = true;
            } else if (sc.state == XR_SESSION_STATE_FOCUSED) {   // the headset put on: where you look now is ahead
                if (v.centreAtFocus) v.wantCentre = true;   // (not each time its own menu closes)
                v.centreAtFocus = false;
            } else if (sc.state == XR_SESSION_STATE_STOPPING) {
                xrEndSession(v.session);
                v.sessionRunning = false;
            } else if (sc.state == XR_SESSION_STATE_EXITING || sc.state == XR_SESSION_STATE_LOSS_PENDING) {
                v.lost = true;
            }
        } else if (ev.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {   // re-centred in the runtime
            v.wantCentre = true;
        } else if (ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
            v.lost = true;
        }
        ev = {XR_TYPE_EVENT_DATA_BUFFER};
    }
    if (!v.sessionRunning || v.lost) return false;
    XrFrameWaitInfo wi{XR_TYPE_FRAME_WAIT_INFO};
    v.frame = {XR_TYPE_FRAME_STATE};
    if (XR_FAILED(xrWaitFrame(v.session, &wi, &v.frame))) return false;
    XrFrameBeginInfo bi{XR_TYPE_FRAME_BEGIN_INFO};
    if (XR_FAILED(xrBeginFrame(v.session, &bi))) return false;
    v.began = true;
    // where the eyes are, at the moment the frame will be shown
    XrViewLocateInfo li{XR_TYPE_VIEW_LOCATE_INFO};
    li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    li.displayTime = v.frame.predictedDisplayTime;
    li.space = v.local;
    XrViewState vs{XR_TYPE_VIEW_STATE};
    uint32_t n = 0;
    v.viewsValid = XR_SUCCEEDED(xrLocateViews(v.session, &li, &vs, 2, &n, v.views)) && n == 2 &&
                   (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) && (vs.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT);
    if (!v.viewsValid) return true;
    const XrVector3f mid{(v.views[0].pose.position.x + v.views[1].pose.position.x) / 2,
                         (v.views[0].pose.position.y + v.views[1].pose.position.y) / 2,
                         (v.views[0].pose.position.z + v.views[1].pose.position.z) / 2};
    if (v.stage) {   // where the floor is (it may be set anew while we play)
        XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
        if (XR_SUCCEEDED(xrLocateSpace(v.stage, v.local, v.frame.predictedDisplayTime, &loc)) && (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT))
            v.floorY = loc.pose.position.y, v.floorKnown = true;
    }
    if (v.wantCentre) {   // here and this way (about the vertical only) become the middle and ahead
        const XrVector3f f = qrotate(v.views[0].pose.orientation, {0, 0, -1});
        v.centreYaw = std::atan2(-f.x, -f.z);
        v.centre = mid;
        if (!v.floorKnown) v.floorY = mid.y - 1.6f;   // (unknown: as if standing now)
        ++centred;
        v.wantCentre = false;
        v.panelPlaced = false;
    }
    v.centre.y = v.floorY;   // (heights: above the floor)
    XrPosef headPose{v.views[0].pose.orientation, mid};
    XrVector3f p;
    XrQuaternionf q;
    v.centred(headPose, p, q);
    headPos = {p.x, p.y, p.z}, headRot[0] = q.x, headRot[1] = q.y, headRot[2] = q.z, headRot[3] = q.w;
    for (int e = 0; e < 2; ++e) {
        v.centred(v.views[e].pose, p, q);
        eyes[e].pos = {p.x, p.y, p.z};
        eyes[e].rot[0] = q.x, eyes[e].rot[1] = q.y, eyes[e].rot[2] = q.z, eyes[e].rot[3] = q.w;
        const XrFovf& fv = v.views[e].fov;
        eyes[e].fov[0] = std::tan(fv.angleLeft), eyes[e].fov[1] = std::tan(fv.angleRight);
        eyes[e].fov[2] = std::tan(fv.angleUp), eyes[e].fov[3] = std::tan(fv.angleDown);
    }
    {   // the panel after the head (in the re-centred room): 1.4 m ahead, facing the eyes square on
        const vec3 f = forward(headRot);
        const float yaw = std::atan2(-f.x, -f.z), pitch = std::asin(std::clamp(f.y, -1.0f, 1.0f));
        const float dt = std::clamp(float(v.frame.predictedDisplayPeriod) * 1e-9f, 0.001f, 0.1f);
        const float k = std::min(1.0f, dt * 12);   // (smoothed a little: the head's own tremble doesn't shake it)
        if (!v.panelPlaced) {
            v.panelYaw = yaw, v.panelPitch = pitch, v.panelAnchor = headPos, v.panelPlaced = true;
        } else {
            v.panelYaw += std::remainder(yaw - v.panelYaw, 6.2831853f) * k;
            v.panelPitch += (pitch - v.panelPitch) * k;
            v.panelAnchor = v.panelAnchor + (headPos - v.panelAnchor) * k;
        }
        const XrQuaternionf turn = mul(aboutY(v.panelYaw), aboutX(v.panelPitch));
        panelRot[0] = turn.x, panelRot[1] = turn.y, panelRot[2] = turn.z, panelRot[3] = turn.w;
        panelPos = v.panelAnchor + rotate(panelRot, {0, 0, -1.4f});
    }
    v.readHands(*this);
    v.readFingers(*this);
    if (!v.frame.shouldRender) return true;
    v.acquired = v.acquire(v.eye[0]) && v.acquire(v.eye[1]);
    if (!v.acquired) return true;
    for (int e = 0; e < 2; ++e) eyes[e].fbo = v.vulkan ? v.eye[e].fbo : v.eye[e].fbos[v.eye[e].index];
    draw = true;
    return true;
}

void VR::endFrame() {
    if (simOn_) return;
    Impl& v = *impl_;
    if (!v.began) return;
    v.began = false;
    std::vector<XrCompositionLayerBaseHeader*> layers;
    XrCompositionLayerProjectionView pv[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}, {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    XrCompositionLayerProjection proj{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    if (v.acquired) {
#ifdef SPATIA_VULKAN
        if (v.vulkan) {   // our eyes' images into the headset's (each acquired one), and all of it to the GPU before they go
            for (auto& c : v.eye) {
                if (c.index >= c.vkImages.size()) continue;
                vrtargets::turn(c.fbo, c.turnedFbo, c.w, c.h);
                vkgl::copyToExternal(c.turned, c.vkImages[c.index], c.w, c.h);
            }
            vkgl::submit();
        }
#endif
        for (auto& c : v.eye) v.release(c);
        v.acquired = false;
        if (v.viewsValid) {
            for (int e = 0; e < 2; ++e) {   // each eye's image, from where it was (as the runtime gave it)
                pv[e].pose = v.views[e].pose;
                pv[e].fov = v.views[e].fov;
                pv[e].subImage.swapchain = v.eye[e].handle;
                pv[e].subImage.imageRect = {{0, 0}, {v.eye[e].w, v.eye[e].h}};
            }
            proj.space = v.local, proj.viewCount = 2, proj.views = pv;
            layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&proj));
        }
    }
    XrFrameEndInfo ei{XR_TYPE_FRAME_END_INFO};
    ei.displayTime = v.frame.predictedDisplayTime;
    ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    ei.layerCount = uint32_t(layers.size());
    ei.layers = layers.data();
    xrEndFrame(v.session, &ei);
    if (window_ && !v.vulkan) glfwMakeContextCurrent(window_);   // (a runtime may leave another context current: the window must still swap ours)
}

#endif

} // namespace spatia
