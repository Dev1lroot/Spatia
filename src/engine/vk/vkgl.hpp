#pragma once
// The game's graphics through Vulkan. The client draws with OpenGL calls, each made through a pointer (gl_functions.hpp);
// these are Vulkan's own versions of them (vkgl.cpp), so all of the game's drawing goes through Vulkan with the
// drawing code as it is. Started with the window, instead of an OpenGL context; --opengl (or VR) keeps OpenGL.
//
// How OpenGL's ways are kept:
//   - one command buffer per frame, recorded as the calls come; a draw starts drawing into the framebuffer bound (a
//     dynamic rendering), which goes on until another is bound or something must be copied
//   - every image kept in the GENERAL layout; between one rendering (or copy) and the next, a barrier, so whatever was
//     drawn is there to be read (as OpenGL orders everything)
//   - images and buffers given new contents (glTexImage, glBufferData) are new ones, the old kept until the frames
//     that drew with them are done
//   - images laid out in memory as OpenGL's (the first row at the bottom of the picture), so pictures drawn and
//     pictures loaded read alike; the window's own picture is turned the right way up when it's shown
//   - OpenGL's depth (-1..1) through VK_EXT_depth_clip_control, its winding turned round (its y runs the other way)
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct GLFWwindow;

namespace spatia::vkgl {

// the device, the window's swapchain; the GL function pointers set to Vulkan's versions. false: why in error (the
// window can still be given an OpenGL context: nothing has been set)
// VR on Vulkan (engine/vr.cpp, XR_KHR_vulkan_enable2): OpenXR makes the instance and the device, and says which GPU
// the headset is on. (Handles as void*: no Vulkan header needed to name them.)
struct XrHooks {
    std::function<int(const void* instanceCreateInfo, void** instance)> createInstance;            // (a VkResult)
    std::function<void*(void* instance)> physicalDevice;
    std::function<int(void* physicalDevice, const void* deviceCreateInfo, void** device)> createDevice;
};
bool init(GLFWwindow* window, bool vsync, std::string& error, const XrHooks* xr = nullptr);
struct Handles {
    void *instance = nullptr, *physicalDevice = nullptr, *device = nullptr;
    uint32_t queueFamily = 0, queueIndex = 0;
    void* queue = nullptr;                     // (the one the GL calls' work goes to: index queueIndex)
    bool wideLines = false, anisotropy = false, blockCompression = false;   // (the device's features, as they were turned on)
    bool shadingRate = false;                  // (VK_KHR_fragment_shading_rate, its attachment)
};
Handles handles();
// a texture (GL name) copied into an image not ours (a VR swapchain's, VkImage), left ready to be shown
// (COLOR_ATTACHMENT_OPTIMAL); recorded in order with the frame's drawing
void copyToExternal(unsigned texture, uint64_t vkImage, int w, int h);
// An image not ours, on this device (Animus' renderer draws the level into it): a GL texture name to sample it by,
// nearest, clamped (depth: its depth). Its owner keeps it in VK_IMAGE_LAYOUT_GENERAL and destroys it (after
// glDeleteTextures of the name); externalWritten() after each time it is drawn into, before it is read.
unsigned wrapExternal(uint64_t vkImage, uint64_t vkView, int w, int h, bool depth);
void externalWritten();
// a texture (GL name) given a picture in BC7 blocks (Animus' render/BlockCompress), every mip level: a quarter of the
// memory of RGBA8. Where the GPU has it; it isn't written again
bool blockPictures();
bool blockPicture(unsigned texture, int w, int h, const std::vector<std::vector<uint8_t>>& levels);
std::string memoryReport();   // (dev aid: what the textures take)
// what is recorded so far, to the GPU now (and waited for): before the image is handed over
void submit();
bool active();
void present(bool show = true);   // the frame onto the window (glfwSwapBuffers' place; !show: only finished, the window as it was); the next frame begins
void finish();               // all handed in so far, done by the GPU
// (for the performance test: how long present's steps took, ms all told, since last asked; what the frames asked of Vulkan)
struct PresentStats { double submit = 0, acquire = 0, blit = 0, show = 0, fence = 0; int frames = 0; long draws = 0, pipelines = 0, renderings = 0, barriers = 0, descriptors = 0; };
PresentStats takeStats();
void setVsync(bool on);
void shutdown();             // (waits for the GPU; the GL calls do nothing after it)
std::string deviceName();
// the GPU's own memory: what we use of it and what the system gives us (VK_EXT_memory_budget, else VMA's estimate)
bool vramBudget(int& usedMB, int& budgetMB);

// DLSS (NVIDIA's, through its NGX library; SPATIA_DLSS builds): whether there is it here (an RTX GPU, its driver, the
// library beside the game), and if not, why
bool dlssAvailable();
// its lighter model (NVIDIA's convolutional one, in place of the transformer): for VR, two big pictures a frame
void dlssLight(bool on);
std::string dlssStatus();
// modes: 0 DLAA, 1 quality, 2 balanced, 3 performance, 4 ultra performance. The size to draw the scene at for a window's
bool dlssRenderSize(int mode, int outW, int outH, int& w, int& h);
// upscales (GL texture names): colour (HDR, the render size, its view nudged by jitter render pixels, right and up the
// image), its depth and motion (RG16F: how many pixels back to where each was last frame) into output (the window's
// size, RGBA16F). reset: nothing to take from the frames before. view: 0 or 1, each with its history (VR's two eyes)
bool dlssEvaluate(unsigned color, unsigned depth, unsigned motion, unsigned output, int mode, float jitterX, float jitterY, bool reset, int view = 0);

// Ray tracing (VK_KHR_ray_query, where the GPU has it; SPATIA_NO_RT in the environment: as if it hadn't). A mesh's quads
// (four corners each, xyz, as the chunks' index buffer lays them): those light can't pass, and those with holes in their
// texture; words: 12 for each quad, the solid first, for the shaders (SPATIA_RAY_GLSL). Returns its name (0: nothing in it).
// Outside a frame's scene until rtScene names it.
bool rtAvailable();
int rtMeshBuild(const float* solid, uint32_t solidQuads, const float* cut, const uint32_t* words, uint32_t cutQuads);
void rtMeshFree(int mesh);
// this frame's scene from here on: where each mesh is (3 x 4, row by row, about any origin the caller likes)
// mask: which rays see it (RT_TERRAIN: every one; RT_ENTITIES: only those that look for things that move)
enum : unsigned { RT_TERRAIN = 1, RT_ENTITIES = 2 };
struct RtInstance { float m[12]; int mesh; unsigned mask = RT_TERRAIN; };
void rtScene(const RtInstance* instances, uint32_t count);
// which frame of those in flight this is (0 ..< 4), for what's kept per frame
int rtFrameSlot();
// a texture (32 bits a texel) copied out at this point of the frame; into out, what this was given the last time this
// frame slot came round (false: nothing yet). Never waits.
bool rtReadback(unsigned texture, int w, int h, uint32_t* out);

}   // namespace spatia::vkgl
