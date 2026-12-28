#include <thread>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <atomic>
#include <chrono>
// Vulkan's versions of the OpenGL calls the game makes (vkgl.hpp says how OpenGL's ways are kept).
#include "engine/gl.hpp"
#include "engine/vk/vkgl.hpp"
#include "engine/threads.hpp"
#include "engine/vk/vkshader.hpp"
#include <vulkan/vulkan.h>
#define VMA_IMPLEMENTATION
#define VMA_STATIC_VULKAN_FUNCTIONS 1
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 0
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
#include <vk_mem_alloc.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#include <GLFW/glfw3.h>
#ifdef SPATIA_DLSS
#include <nvsdk_ngx_helpers.h>
#include <nvsdk_ngx_helpers_vk.h>
#include <nvsdk_ngx_vk.h>
#include <filesystem>
#include <unistd.h>
#endif
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <unordered_map>
#include <vector>

namespace spatia::vkgl {

namespace {

void showerThread();
void showDrain();
void flushAndWait();
void rtStart();
long drawsThisRun = 0, pipelinesThisRun = 0, renderingsThisRun = 0, barriersThisRun = 0;   // (the performance test's)
constexpr int FRAMES = 2;          // frames recorded while the GPU works on the last
constexpr int UNITS = 34;          // texture units (the last two, past OpenGL's, for what only Vulkan has: the rays' texture holes, skins)
constexpr int ATTRIBS = 16;
constexpr int DRAW_BUFFERS = 8;
constexpr int QUERIES = 4096;      // timer queries (two timestamps each)

[[noreturn]] void die(const char* what, VkResult r) {
    std::fprintf(stderr, "Vulkan: %s failed (%d)\n", what, int(r));
    char note[256];
    std::snprintf(note, sizeof note, "Vulkan: %s failed (%d)", what, int(r));
    crashNote(note);
    std::abort();
}
#define VK(x) do { const VkResult r_ = (x); if (r_ != VK_SUCCESS) die(#x, r_); } while (0)

// ---------------------------------------------------------------- the objects

struct Image {
    VkImage img = VK_NULL_HANDLE;
    VmaAllocation mem = nullptr;
    VkFormat fmt = VK_FORMAT_UNDEFINED;
    VkImageType type = VK_IMAGE_TYPE_2D;
    VkImageViewType viewType = VK_IMAGE_VIEW_TYPE_2D;
    uint32_t w = 1, h = 1, d = 1, layers = 1, levels = 1;
    bool depth = false, integer = false;
    VkImageView view = VK_NULL_HANDLE;                  // all of it, to sample
    std::unordered_map<uint32_t, VkImageView> att;      // (level << 16 | layer): one level of one layer, to draw into
    bool external = false;                              // (another's: wrapExternal; not destroyed here)
    ~Image();
};

struct Store {   // a buffer's contents (glBufferData: a new one each time)
    VkBuffer buf = VK_NULL_HANDLE;
    VmaAllocation mem = nullptr;
    VkDeviceSize size = 0;
    void* map = nullptr;
    ~Store();
};

struct SamplerParams {
    GLenum minF = GL_NEAREST_MIPMAP_LINEAR, magF = GL_LINEAR, wrap[3] = {GL_REPEAT, GL_REPEAT, GL_REPEAT};
    float aniso = 1, border[4] = {0, 0, 0, 0};
    GLenum compareMode = GL_NONE, compareFunc = GL_LEQUAL;
    int maxLevel = 1000;
    VkSampler made[2][2] = {};   // (made for it: by integer image, by depth comparison)
};

struct Texture {
    GLenum target = 0;
    std::shared_ptr<Image> im;
    GLenum ifmt = 0;
    SamplerParams sp;
};

struct Attrib {
    bool on = false;
    GLuint buffer = 0;
    GLint size = 4;
    GLenum type = GL_FLOAT;
    bool norm = false, integer = false;
    GLsizei stride = 0;
    uintptr_t offset = 0;
};
struct Vao { Attrib a[ATTRIBS]; GLuint elements = 0; };

struct Att { GLuint name = 0; bool rb = false; int level = 0, layer = 0; };
struct Fbo {
    Att color[DRAW_BUFFERS], depth;
    GLenum draw[DRAW_BUFFERS] = {GL_COLOR_ATTACHMENT0, GL_NONE, GL_NONE, GL_NONE, GL_NONE, GL_NONE, GL_NONE, GL_NONE};
    GLenum read = GL_COLOR_ATTACHMENT0;
};

struct ShaderObj { GLenum type = 0; std::string src; };

struct Prog {
    GLuint vsName = 0, fsName = 0;
    bool linked = false;
    std::string log;
    Program p;
    uint32_t id = 0;   // (pipelines are kept by it)
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    std::vector<uint8_t> block;
    std::vector<int> unit;      // per uniform (samplers): the texture unit it reads (glUniform1i)
    struct Slot { size_t uniform; uint32_t binding; uint8_t kind; bool uint, shadow; };   // kind: 0 2D, 1 array, 2 3D, 3 cube
    std::vector<Slot> slots;
    bool dirty = true;
    uint64_t upFrame = ~0ull;   // the block as last put in the frame's ring: where
    VkBuffer upBuf = VK_NULL_HANDLE;
    VkDeviceSize upOff = 0;
};

struct Query { bool elapsed = false; bool used = false; };

// ---------------------------------------------------------------- rings: per frame, memory the CPU writes for the GPU

struct Ring {
    struct Block { VkBuffer buf; VmaAllocation mem; uint8_t* map; VkDeviceSize size, used; };
    std::vector<Block> blocks;
    size_t cur = 0;
};

// an acceleration structure, and the buffer it lies in
struct RtAs {
    VkBuffer buf = VK_NULL_HANDLE;
    VmaAllocation mem = nullptr;
    VkAccelerationStructureKHR as = VK_NULL_HANDLE;
    VkDeviceAddress addr = 0;
    ~RtAs();
};
struct RtMesh {
    std::shared_ptr<RtAs> as;
    std::shared_ptr<Store> cut;   // (every quad's words: the shaders read them by address)
    VkDeviceAddress cutAddr = 0;
};
struct RtFrame {   // a frame's scene: used again when the frame comes round (its fence waited on), bigger if need be
    std::shared_ptr<RtAs> tlas;
    std::shared_ptr<Store> scratch, inst, table;
    std::shared_ptr<Store> readback;   // (rtReadback's)
    bool readbackFull = false;
    uint32_t capacity = 0;
};

struct Frame {
    VkCommandPool pool = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> cmds;
    size_t nextCmd = 0;
    VkFence fence = VK_NULL_HANDLE;
    VkSemaphore acquired = VK_NULL_HANDLE, drawn = VK_NULL_HANDLE;   // (drawn: its drawing done, for the worker that shows it)
    VkCommandPool showPool = VK_NULL_HANDLE;                         // (the worker's: its copy onto the window)
    VkCommandBuffer showCmd = VK_NULL_HANDLE;
    std::shared_ptr<Image> shown;                                    // the finished picture, safe from the next frame's drawing
    Ring ring;
    std::vector<std::shared_ptr<void>> trash;           // let go of once the frame is done
    std::vector<std::shared_ptr<void>> staged;          // (big uploads' bytes: stagingAlloc)
    std::vector<std::function<void()>> later;
    RtFrame rt;
};

struct PipeKey {
    uint32_t prog;
    uint32_t nColor;
    VkFormat color[DRAW_BUFFERS];
    VkFormat depth;
    uint32_t topo;
    uint32_t blend;
    uint32_t sRGB, dRGB, sA, dA;
    uint32_t nIn;                                       // (the vertices' layout, where the device can't take it as it draws)
    struct { uint32_t location, format, stride; } in[ATTRIBS];
    bool operator==(const PipeKey& o) const { return std::memcmp(this, &o, sizeof(PipeKey)) == 0; }
};
struct PipeHash {
    size_t operator()(const PipeKey& k) const {
        const auto* p = reinterpret_cast<const uint8_t*>(&k);
        size_t h = 1469598103934665603ull;
        for (size_t i = 0; i < sizeof(PipeKey); ++i) h = (h ^ p[i]) * 1099511628211ull;
        return h;
    }
};

struct Unit { GLuint t2d = 0, tArray = 0, t3d = 0, tCube = 0, sampler = 0; };

// ---------------------------------------------------------------- everything

struct Ctx {
    bool alive = false;
    GLFWwindow* win = nullptr;
    VkInstance inst = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props{};
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    VmaAllocator vma = nullptr;
    PFN_vkCmdPushDescriptorSetKHR pushDescriptors = nullptr;
    PFN_vkCmdSetVertexInputEXT setVertexInput = nullptr;
    bool rt = false;
    bool shadingRate = false;   // (VK_KHR_fragment_shading_rate: Animus shades a view's edges coarsely, foveated)
    PFN_vkCreateAccelerationStructureKHR rtCreate = nullptr;
    PFN_vkDestroyAccelerationStructureKHR rtDestroy = nullptr;
    PFN_vkGetAccelerationStructureBuildSizesKHR rtSizes = nullptr;
    PFN_vkCmdBuildAccelerationStructuresKHR rtBuild = nullptr;
    PFN_vkGetAccelerationStructureDeviceAddressKHR rtAddress = nullptr;
    VkDeviceSize rtScratchAlign = 256;
    std::unordered_map<int, std::shared_ptr<RtMesh>> rtMeshes;
    int rtNext = 1;
    RtFrame rtEmpty;                                    // (no scene yet this frame: nothing, but something to bind)
    VkAccelerationStructureKHR rtCur = VK_NULL_HANDLE;  // what draws bind
    VkBuffer rtCurTable = VK_NULL_HANDLE;
    bool dualSrc = false, anisotropy = false, clipDistance = false, wideLines = false, blocks = false;
    VkPipelineCache cache = VK_NULL_HANDLE;

    // the window
    VkSwapchainKHR swap = VK_NULL_HANDLE;
    VkFormat swapFmt = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D extent{0, 0};
    std::vector<VkImage> swapImages;
    std::vector<VkSemaphore> rendered;   // per swapchain image
    bool vsync = true, swapDirty = false;
    // Putting a frame on the window can block until the GPU has finished it (NVIDIA's on Wayland does, some 8 ms at 720p):
    // on the main thread that would keep it from starting the next frame. So a worker does that part, on a queue of its own.
    VkQueue showQueue = VK_NULL_HANDLE;
    std::thread shower;
    std::mutex showLock;
    std::condition_variable showWake, showIdle;
    std::deque<int> showJobs;      // frames' indexes, oldest first
    bool showBusy = false, showStop = false;
    int showNow = -1;   // (the frame it is showing)
    std::atomic<bool> showStale{false};   // (the swapchain out of date, as the worker found)
    std::shared_ptr<Image> backColor, backDepth;   // the default framebuffer: drawn in, then copied onto the window

    Frame frames[FRAMES];
    int fi = 0;
    uint64_t serial = 1;   // frames begun
    VkCommandBuffer cmd = VK_NULL_HANDLE;   // being recorded
    bool rendering = false, unsynced = false;
    std::vector<VkImageView> activeColor;   // what the rendering in progress draws into
    VkImageView activeDepth = VK_NULL_HANDLE;
    VkExtent2D activeExtent{0, 0};
    std::vector<VkFormat> activeFormats;
    VkFormat activeDepthFmt = VK_FORMAT_UNDEFINED;
    VkPipeline boundPipe = VK_NULL_HANDLE;
    // what's been set in the command buffer, so a draw sets only what has changed: counters bumped by every change
    uint64_t texGen = 1, stateGen = 1, renderGen = 1;
    const Prog* descProg = nullptr;
    uint64_t descGen = 0, setStateGen = 0, setRenderGen = 0;
    VkBuffer descUbo = VK_NULL_HANDLE;
    VkDeviceSize descUboOff = 0;
    uint32_t pipeProg = 0, pipeTopo = 0;
    uint64_t pipeStateGen = 0, pipeRenderGen = 0;
    VkPrimitiveTopology setTopo = VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
    uint32_t viCount = UINT32_MAX;
    VkVertexInputBindingDescription2EXT viBinds[ATTRIBS];
    VkVertexInputAttributeDescription2EXT viAttrs[ATTRIBS];
    VkBuffer vbBuf[ATTRIBS] = {};
    VkDeviceSize vbOff[ATTRIBS] = {};

    // OpenGL's objects, by name
    std::unordered_map<GLuint, Texture> textures, renderbuffers;
    std::unordered_map<GLuint, std::shared_ptr<Store>> buffers;
    std::unordered_map<GLuint, Vao> vaos;
    std::unordered_map<GLuint, Fbo> fbos;
    std::unordered_map<GLuint, SamplerParams> samplers;
    std::unordered_map<GLuint, ShaderObj> shaders;
    std::unordered_map<GLuint, Prog> programs;
    std::unordered_map<GLuint, Query> queries;
    GLuint nextName = 1;
    uint32_t nextProgId = 1;

    std::unordered_map<PipeKey, VkPipeline, PipeHash> pipes;
    std::unordered_map<std::string, VkSampler> vkSamplers;
    VkQueryPool queryPool = VK_NULL_HANDLE;
    std::unordered_map<GLuint, uint32_t> querySlot;
    uint32_t nextSlot = 0;
    GLuint activeElapsed = 0;

    // stand-ins for what isn't bound: an image of each kind, the vertex attributes' default values
    std::shared_ptr<Image> dummy2D, dummy2DUint, dummyArray, dummy3D, dummy3DUint, dummyCube;
    std::shared_ptr<Store> defaults;

    // OpenGL's state
    GLenum activeUnit = 0;
    Unit units[UNITS];
    GLuint program = 0, vao = 0, arrayBuffer = 0, drawFbo = 0, readFbo = 0, renderbuffer = 0;
    bool blend = false, depthTest = false, cull = false, polyOffset = false, clip0 = false, scissor = false;
    GLenum sRGB = GL_ONE, dRGB = GL_ZERO, sA = GL_ONE, dA = GL_ZERO;
    GLenum depthFunc = GL_LESS, cullFace = GL_BACK, frontFace = GL_CCW;
    bool depthMask = true;
    float offFactor = 0, offUnits = 0;
    GLint viewport[4] = {0, 0, 1, 1};
    GLint scissorBox[4] = {0, 0, 1, 1};
    double depthNear = 0, depthFar = 1;
    float clearColor[4] = {0, 0, 0, 0};
    int unpackAlign = 4, packAlign = 4;
    std::string name;
#ifdef SPATIA_DLSS
    struct {
        bool ok = false, light = false;
        std::string why = "not started";
        bool failed = false, said = false;   // (it would not start: when to try again)
        std::chrono::steady_clock::time_point retry;
        NVSDK_NGX_Parameter* caps = nullptr;
        struct View {   // (each with its history: the window's or the left eye's, the right eye's)
            NVSDK_NGX_Handle* handle = nullptr;
            int mode = -1;
            bool light = false;
            uint32_t inW = 0, inH = 0, outW = 0, outH = 0;
        } views[2];
    } dlss;
#endif
};
Ctx* g = nullptr;

Image::~Image() {
    if (!g || !g->dev || external) return;
    for (auto& [k, v] : att) vkDestroyImageView(g->dev, v, nullptr);
    if (view) vkDestroyImageView(g->dev, view, nullptr);
    if (img) vmaDestroyImage(g->vma, img, mem);
}
Store::~Store() {
    if (g && g->dev && buf) vmaDestroyBuffer(g->vma, buf, mem);
}
RtAs::~RtAs() {
    if (!g || !g->dev) return;
    if (as) g->rtDestroy(g->dev, as, nullptr);
    if (buf) vmaDestroyBuffer(g->vma, buf, mem);
}

GLuint newName() { return g->nextName++; }
Frame& frame() { return g->frames[g->fi]; }
template <class T> void retire(const std::shared_ptr<T>& p) { if (p) frame().trash.push_back(p); }

// ---------------------------------------------------------------- formats

struct FormatInfo { VkFormat vk; int comps; int bytes; char kind; };   // kind: u unorm8, i uint8, h half, f float, d depth, U uint32
FormatInfo formatOf(GLenum ifmt) {
    switch (ifmt) {
    case GL_RGBA8: case GL_RGBA: case GL_RGB8: case GL_RGB: return {VK_FORMAT_R8G8B8A8_UNORM, 4, 4, 'u'};
    case GL_SRGB8_ALPHA8: return {VK_FORMAT_R8G8B8A8_SRGB, 4, 4, 'u'};
    case GL_R8: case GL_RED: return {VK_FORMAT_R8_UNORM, 1, 1, 'u'};
    case GL_RG8: case GL_RG: return {VK_FORMAT_R8G8_UNORM, 2, 2, 'u'};
    case GL_R8UI: return {VK_FORMAT_R8_UINT, 1, 1, 'i'};
    case GL_RG8UI: return {VK_FORMAT_R8G8_UINT, 2, 2, 'i'};
    case GL_RGBA8UI: return {VK_FORMAT_R8G8B8A8_UINT, 4, 4, 'i'};
    case GL_R32UI: return {VK_FORMAT_R32_UINT, 1, 4, 'U'};
    case GL_RGBA16F: case GL_RGB16F: return {VK_FORMAT_R16G16B16A16_SFLOAT, 4, 8, 'h'};
    case GL_RG16F: return {VK_FORMAT_R16G16_SFLOAT, 2, 4, 'h'};
    case GL_R16F: return {VK_FORMAT_R16_SFLOAT, 1, 2, 'h'};
    case GL_R32F: return {VK_FORMAT_R32_SFLOAT, 1, 4, 'f'};
    case GL_RG32F: return {VK_FORMAT_R32G32_SFLOAT, 2, 8, 'f'};
    case GL_RGBA32F: case GL_RGB32F: return {VK_FORMAT_R32G32B32A32_SFLOAT, 4, 16, 'f'};
    case GL_R11F_G11F_B10F: return {VK_FORMAT_B10G11R11_UFLOAT_PACK32, 3, 4, 'p'};
    case GL_DEPTH_COMPONENT: case GL_DEPTH_COMPONENT16: case GL_DEPTH_COMPONENT24: case GL_DEPTH_COMPONENT32F:
    case GL_DEPTH24_STENCIL8: case GL_DEPTH_COMPONENT32:
        return {VK_FORMAT_D32_SFLOAT, 1, 4, 'd'};
    default:
        std::fprintf(stderr, "Vulkan: texture format 0x%x taken as RGBA8\n", ifmt);
        return {VK_FORMAT_R8G8B8A8_UNORM, 4, 4, 'u'};
    }
}

uint16_t toHalf(float f) {
    uint32_t x;
    std::memcpy(&x, &f, 4);
    const uint32_t sign = (x >> 16) & 0x8000;
    int e = int((x >> 23) & 0xff) - 127 + 15;
    uint32_t m = x & 0x7fffff;
    if (((x >> 23) & 0xff) == 0xff) return uint16_t(sign | 0x7c00 | (m ? 0x200 : 0));
    if (e >= 31) return uint16_t(sign | 0x7c00);
    if (e <= 0) {
        if (e < -10) return uint16_t(sign);
        m |= 0x800000;
        const int s = 14 - e;
        return uint16_t(sign | ((m + (1u << (s - 1))) >> s));
    }
    return uint16_t(sign | (uint32_t(e) << 10) | ((m + 0x1000) >> 13));
}

int compsOf(GLenum format) {
    switch (format) {
    case GL_RED: case GL_RED_INTEGER: case GL_DEPTH_COMPONENT: return 1;
    case GL_RG: case GL_RG_INTEGER: return 2;
    case GL_RGB: case GL_RGB_INTEGER: case GL_BGR: return 3;
    default: return 4;
    }
}
int typeBytes(GLenum type) {
    switch (type) {
    case GL_UNSIGNED_BYTE: case GL_BYTE: return 1;
    case GL_HALF_FLOAT: case GL_UNSIGNED_SHORT: case GL_SHORT: return 2;
    default: return 4;
    }
}

// pixels as the client gives them (rows aligned to unpackAlign) into the image's own layout, packed tight
std::vector<uint8_t> convert(const void* data, GLenum format, GLenum type, int w, int h, int d, const FormatInfo& dst) {
    const int sc = compsOf(format), sb = typeBytes(type);
    const size_t srcRow = (size_t(w) * size_t(sc * sb) + size_t(g->unpackAlign) - 1) / size_t(g->unpackAlign) * size_t(g->unpackAlign);
    const size_t dstRow = size_t(w) * size_t(dst.bytes);
    std::vector<uint8_t> out(dstRow * size_t(h) * size_t(d));
    const auto* src = static_cast<const uint8_t*>(data);
    const bool same = (sc == dst.comps) && ((sb == 1 && (dst.kind == 'u' || dst.kind == 'i')) || (sb == 2 && type == GL_HALF_FLOAT && dst.kind == 'h') ||
                                            (sb == 4 && type == GL_FLOAT && dst.kind == 'f') || (sb == 4 && dst.kind == 'U'));
    for (int z = 0; z < d; ++z)
        for (int y = 0; y < h; ++y) {
            const uint8_t* s = src + (size_t(z) * size_t(h) + size_t(y)) * srcRow;
            uint8_t* o = out.data() + (size_t(z) * size_t(h) + size_t(y)) * dstRow;
            if (same) { std::memcpy(o, s, dstRow); continue; }
            for (int x = 0; x < w; ++x) {
                float v[4] = {0, 0, 0, 1};
                uint32_t iv[4] = {0, 0, 0, 1};
                for (int c = 0; c < sc && c < 4; ++c) {
                    const uint8_t* p = s + (size_t(x) * size_t(sc) + size_t(c)) * size_t(sb);
                    if (type == GL_UNSIGNED_BYTE) v[c] = float(*p) / 255.0f, iv[c] = *p;
                    else if (type == GL_FLOAT) std::memcpy(&v[c], p, 4), iv[c] = uint32_t(v[c]);
                    else if (type == GL_UNSIGNED_SHORT) { uint16_t u; std::memcpy(&u, p, 2); v[c] = float(u) / 65535.0f, iv[c] = u; }
                    else if (type == GL_UNSIGNED_INT) { uint32_t u; std::memcpy(&u, p, 4); v[c] = float(u), iv[c] = u; }
                }
                if (sc == 3 && format == GL_BGR) std::swap(v[0], v[2]);
                if (sc < 4) v[3] = 1, iv[3] = 1;
                if (dst.comps == 4 && sc == 3 && dst.kind == 'i') iv[3] = 255;
                uint8_t* q = o + size_t(x) * size_t(dst.bytes);
                for (int c = 0; c < dst.comps; ++c) {
                    switch (dst.kind) {
                    case 'u': q[c] = uint8_t(std::clamp(v[c], 0.0f, 1.0f) * 255.0f + 0.5f); break;
                    case 'i': q[c] = uint8_t(iv[c]); break;
                    case 'h': { const uint16_t hv = toHalf(v[c]); std::memcpy(q + c * 2, &hv, 2); break; }
                    case 'f': std::memcpy(q + c * 4, &v[c], 4); break;
                    case 'U': std::memcpy(q + c * 4, &iv[c], 4); break;
                    default: break;
                    }
                }
            }
        }
    return out;
}

VkCompareOp compareOf(GLenum f) {
    switch (f) {
    case GL_NEVER: return VK_COMPARE_OP_NEVER;
    case GL_LESS: return VK_COMPARE_OP_LESS;
    case GL_EQUAL: return VK_COMPARE_OP_EQUAL;
    case GL_LEQUAL: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case GL_GREATER: return VK_COMPARE_OP_GREATER;
    case GL_NOTEQUAL: return VK_COMPARE_OP_NOT_EQUAL;
    case GL_GEQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    default: return VK_COMPARE_OP_ALWAYS;
    }
}

VkBlendFactor blendOf(GLenum f) {
    switch (f) {
    case GL_ZERO: return VK_BLEND_FACTOR_ZERO;
    case GL_ONE: return VK_BLEND_FACTOR_ONE;
    case GL_SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR;
    case GL_ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case GL_DST_COLOR: return VK_BLEND_FACTOR_DST_COLOR;
    case GL_ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case GL_SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
    case GL_ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case GL_DST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA;
    case GL_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case GL_SRC1_COLOR: return VK_BLEND_FACTOR_SRC1_COLOR;
    case GL_ONE_MINUS_SRC1_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case GL_SRC1_ALPHA: return VK_BLEND_FACTOR_SRC1_ALPHA;
    case GL_ONE_MINUS_SRC1_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    case GL_SRC_ALPHA_SATURATE: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    default: return VK_BLEND_FACTOR_ONE;
    }
}

VkFormat vertexFormat(GLenum type, int size, bool norm, bool integer) {
    static const VkFormat F[4] = {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT};
    const int i = std::clamp(size, 1, 4) - 1;
    auto pick = [&](const VkFormat (&n)[4], const VkFormat (&s)[4], const VkFormat (&in)[4]) { return integer ? in[i] : norm ? n[i] : s[i]; };
    switch (type) {
    case GL_UNSIGNED_BYTE: {
        static const VkFormat n[4] = {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
        static const VkFormat s[4] = {VK_FORMAT_R8_USCALED, VK_FORMAT_R8G8_USCALED, VK_FORMAT_R8G8B8_USCALED, VK_FORMAT_R8G8B8A8_USCALED};
        static const VkFormat in[4] = {VK_FORMAT_R8_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8A8_UINT};
        return pick(n, s, in);
    }
    case GL_BYTE: {
        static const VkFormat n[4] = {VK_FORMAT_R8_SNORM, VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8B8_SNORM, VK_FORMAT_R8G8B8A8_SNORM};
        static const VkFormat s[4] = {VK_FORMAT_R8_SSCALED, VK_FORMAT_R8G8_SSCALED, VK_FORMAT_R8G8B8_SSCALED, VK_FORMAT_R8G8B8A8_SSCALED};
        static const VkFormat in[4] = {VK_FORMAT_R8_SINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8B8_SINT, VK_FORMAT_R8G8B8A8_SINT};
        return pick(n, s, in);
    }
    case GL_UNSIGNED_SHORT: {
        static const VkFormat n[4] = {VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16B16_UNORM, VK_FORMAT_R16G16B16A16_UNORM};
        static const VkFormat s[4] = {VK_FORMAT_R16_USCALED, VK_FORMAT_R16G16_USCALED, VK_FORMAT_R16G16B16_USCALED, VK_FORMAT_R16G16B16A16_USCALED};
        static const VkFormat in[4] = {VK_FORMAT_R16_UINT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16B16_UINT, VK_FORMAT_R16G16B16A16_UINT};
        return pick(n, s, in);
    }
    case GL_SHORT: {
        static const VkFormat n[4] = {VK_FORMAT_R16_SNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16B16_SNORM, VK_FORMAT_R16G16B16A16_SNORM};
        static const VkFormat s[4] = {VK_FORMAT_R16_SSCALED, VK_FORMAT_R16G16_SSCALED, VK_FORMAT_R16G16B16_SSCALED, VK_FORMAT_R16G16B16A16_SSCALED};
        static const VkFormat in[4] = {VK_FORMAT_R16_SINT, VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16B16_SINT, VK_FORMAT_R16G16B16A16_SINT};
        return pick(n, s, in);
    }
    case GL_UNSIGNED_INT: {
        static const VkFormat in[4] = {VK_FORMAT_R32_UINT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32A32_UINT};
        return integer ? in[i] : F[i];
    }
    case GL_INT: {
        static const VkFormat in[4] = {VK_FORMAT_R32_SINT, VK_FORMAT_R32G32_SINT, VK_FORMAT_R32G32B32_SINT, VK_FORMAT_R32G32B32A32_SINT};
        return integer ? in[i] : F[i];
    }
    case GL_HALF_FLOAT: {
        static const VkFormat h[4] = {VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT};
        return h[i];
    }
    default: return F[i];
    }
}

// ---------------------------------------------------------------- recording

void resetTracking() {
    g->descProg = nullptr, g->setStateGen = 0, g->setRenderGen = 0, g->pipeProg = 0, g->boundPipe = VK_NULL_HANDLE;
    g->setTopo = VK_PRIMITIVE_TOPOLOGY_MAX_ENUM, g->viCount = UINT32_MAX;
    std::fill(std::begin(g->vbBuf), std::end(g->vbBuf), VK_NULL_HANDLE);
}

VkCommandBuffer newCommandBuffer() {
    Frame& f = frame();
    if (f.nextCmd == f.cmds.size()) {
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = f.pool, ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, ai.commandBufferCount = 1;
        VkCommandBuffer c;
        VK(vkAllocateCommandBuffers(g->dev, &ai, &c));
        f.cmds.push_back(c);
    }
    VkCommandBuffer c = f.cmds[f.nextCmd++];
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK(vkBeginCommandBuffer(c, &bi));
    return c;
}

void endRendering() {
    if (!g->rendering) return;
    vkCmdEndRendering(g->cmd);
    g->rendering = false;
    g->unsynced = true;
}

// everything recorded so far done before what comes next (OpenGL's order: outside a rendering only)
void sync() {
    endRendering();
    if (!g->unsynced) return;
    VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.memoryBarrierCount = 1, di.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(g->cmd, &di);
    ++barriersThisRun;
    g->unsynced = false;
}

// CPU-written memory for this frame (uniforms, uploads)
struct Slice { VkBuffer buf; VkDeviceSize off; uint8_t* p; };
Slice ringAlloc(VkDeviceSize size, VkDeviceSize align) {
    Ring& r = frame().ring;
    for (;;) {
        if (r.cur < r.blocks.size()) {
            Ring::Block& b = r.blocks[r.cur];
            const VkDeviceSize at = (b.used + align - 1) / align * align;
            if (at + size <= b.size) {
                b.used = at + size;
                return {b.buf, at, b.map + at};
            }
            ++r.cur;
            continue;
        }
        Ring::Block b{};
        b.size = std::max<VkDeviceSize>(VkDeviceSize(8) << 20, size + align);
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = b.size;
        bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo info{};
        VK(vmaCreateBuffer(g->vma, &bi, &ai, &b.buf, &b.mem, &info));
        b.map = static_cast<uint8_t*>(info.pMappedData);
        r.blocks.push_back(b);
    }
}

// ---------------------------------------------------------------- images

bool isDepthFormat(VkFormat f) { return f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_D16_UNORM; }
bool isIntFormat(VkFormat f) {
    return f == VK_FORMAT_R8_UINT || f == VK_FORMAT_R8G8_UINT || f == VK_FORMAT_R8G8B8A8_UINT || f == VK_FORMAT_R32_UINT;
}

std::shared_ptr<Image> makeImage(VkImageType type, VkImageViewType viewType, VkFormat fmt, uint32_t w, uint32_t h, uint32_t d, uint32_t layers,
                                 uint32_t levels) {
    auto im = std::make_shared<Image>();
    im->type = type, im->viewType = viewType, im->fmt = fmt, im->w = w, im->h = h, im->d = d, im->layers = layers, im->levels = levels;
    im->depth = isDepthFormat(fmt), im->integer = isIntFormat(fmt);
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = type, ci.format = fmt, ci.extent = {w, h, d}, ci.mipLevels = levels, ci.arrayLayers = layers;
    ci.samples = VK_SAMPLE_COUNT_1_BIT, ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g->phys, fmt, &fp);
    if (!im->depth && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) ci.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (im->depth) ci.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    else if (type == VK_IMAGE_TYPE_2D && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (viewType == VK_IMAGE_VIEW_TYPE_CUBE) ci.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    VK(vmaCreateImage(g->vma, &ci, &ai, &im->img, &im->mem, nullptr));
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = im->img, vi.viewType = viewType, vi.format = fmt;
    vi.subresourceRange = {VkImageAspectFlags(im->depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, levels, 0, layers};
    VK(vkCreateImageView(g->dev, &vi, nullptr, &im->view));
    // into the GENERAL layout, where it stays (cleared, so nothing reads garbage)
    sync();
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = VK_PIPELINE_STAGE_2_NONE, b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = im->img, b.subresourceRange = vi.subresourceRange;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1, di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(g->cmd, &di);
    if (im->depth) {
        VkClearDepthStencilValue z{1.0f, 0};
        vkCmdClearDepthStencilImage(g->cmd, im->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &vi.subresourceRange);
    } else {
        VkClearColorValue c{};
        vkCmdClearColorImage(g->cmd, im->img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &vi.subresourceRange);
    }
    g->unsynced = true;
    return im;
}

VkImageView attView(Image& im, uint32_t level, uint32_t layer) {
    const uint32_t key = level << 16 | layer;
    auto it = im.att.find(key);
    if (it != im.att.end()) return it->second;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = im.img, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = im.fmt;
    vi.subresourceRange = {VkImageAspectFlags(im.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), level, 1, layer, 1};
    VkImageView v;
    VK(vkCreateImageView(g->dev, &vi, nullptr, &v));
    im.att[key] = v;
    return v;
}

uint32_t fullLevels(uint32_t w, uint32_t h, uint32_t d) {
    uint32_t n = 1, m = std::max({w, h, d});
    while (m > 1) m >>= 1, ++n;
    return n;
}

VkImageAspectFlags aspectOf(const Image& im) { return im.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT; }

// a texture's image given every level (generateMipmap, or a level past the first given): a new one, the first level
// copied over
void growLevels(Texture& t) {
    const auto old = t.im;
    if (!old || old->levels > 1) return;
    const uint32_t levels = fullLevels(old->w, old->h, old->type == VK_IMAGE_TYPE_3D ? old->d : 1);
    if (levels == 1) return;
    t.im = makeImage(old->type, old->viewType, old->fmt, old->w, old->h, old->d, old->layers, levels);
    sync();
    VkImageCopy c{};
    c.srcSubresource = {aspectOf(*old), 0, 0, old->layers};
    c.dstSubresource = c.srcSubresource;
    c.extent = {old->w, old->h, old->d};
    vkCmdCopyImage(g->cmd, old->img, VK_IMAGE_LAYOUT_GENERAL, t.im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    g->unsynced = true;
    retire(old);
    ++g->texGen;
}

// a big upload's bytes: a buffer of its own in the computer's memory, gone once the GPU has them (the frame's ring
// keeps what it grows to). Much of it in one frame, as a model with many pictures: sent off before there is more
Slice stagingAlloc(VkDeviceSize size) {
    if (size <= (VkDeviceSize(2) << 20)) return ringAlloc(size, 16);
    static VkDeviceSize held = 0;
    static uint64_t frameOf = 0;
    if (frameOf != g->serial) frameOf = g->serial, held = 0;
    if (held && held + size > (VkDeviceSize(128) << 20)) {
        flushAndWait();
        std::vector<std::shared_ptr<void>>& t = frame().staged;
        t.clear(), held = 0;
    }
    held += size;
    auto s = std::make_shared<Store>();
    s->size = size;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size, bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
    ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    VK(vmaCreateBuffer(g->vma, &bi, &ai, &s->buf, &s->mem, &info));
    frame().staged.push_back(s);
    return {s->buf, 0, static_cast<uint8_t*>(info.pMappedData)};
}

void upload(Image& im, uint32_t level, int x, int y, int z, int w, int h, int d, const std::vector<uint8_t>& px, bool layered) {
    if (px.empty()) return;
    const Slice s = stagingAlloc(px.size());
    sync();
    std::memcpy(s.p, px.data(), px.size());
    VkBufferImageCopy c{};
    c.bufferOffset = s.off;
    if (layered) {   // (an array's layers z .. z + d)
        c.imageSubresource = {aspectOf(im), level, uint32_t(z), uint32_t(d)};
        c.imageOffset = {x, y, 0}, c.imageExtent = {uint32_t(w), uint32_t(h), 1};
    } else {
        c.imageSubresource = {aspectOf(im), level, 0, 1};
        c.imageOffset = {x, y, z}, c.imageExtent = {uint32_t(w), uint32_t(h), uint32_t(d)};
    }
    vkCmdCopyBufferToImage(g->cmd, s.buf, im.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    g->unsynced = true;
}

// ---------------------------------------------------------------- textures by name and unit

Texture* boundTexture(GLenum target) {
    Unit& u = g->units[g->activeUnit];
    GLuint n = 0;
    switch (target) {
    case GL_TEXTURE_2D: n = u.t2d; break;
    case GL_TEXTURE_2D_ARRAY: n = u.tArray; break;
    case GL_TEXTURE_3D: n = u.t3d; break;
    default:
        if (target == GL_TEXTURE_CUBE_MAP || (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z)) n = u.tCube;
        break;
    }
    if (!n) return nullptr;
    auto it = g->textures.find(n);
    return it == g->textures.end() ? nullptr : &it->second;
}

VkSampler samplerFor(SamplerParams& sp, bool integer, bool compare) {
    VkSampler& made = sp.made[integer][compare];
    if (made) return made;
    const bool mip = sp.minF == GL_NEAREST_MIPMAP_NEAREST || sp.minF == GL_LINEAR_MIPMAP_NEAREST || sp.minF == GL_NEAREST_MIPMAP_LINEAR ||
                     sp.minF == GL_LINEAR_MIPMAP_LINEAR;
    char key[160];
    std::snprintf(key, sizeof(key), "%x %x %x %x %x %g %d %x %d %d %g %g %g %g", sp.minF, sp.magF, sp.wrap[0], sp.wrap[1], sp.wrap[2], double(sp.aniso),
                  int(compare), sp.compareFunc, sp.maxLevel, int(integer), double(sp.border[0]), double(sp.border[1]), double(sp.border[2]),
                  double(sp.border[3]));
    auto it = g->vkSamplers.find(key);
    if (it != g->vkSamplers.end()) return made = it->second;
    auto wrap = [](GLenum w) {
        switch (w) {
        case GL_CLAMP_TO_EDGE: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case GL_MIRRORED_REPEAT: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        case GL_CLAMP_TO_BORDER: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        }
    };
    VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    const bool linearMag = sp.magF == GL_LINEAR && !integer;
    const bool linearMin = (sp.minF == GL_LINEAR || sp.minF == GL_LINEAR_MIPMAP_NEAREST || sp.minF == GL_LINEAR_MIPMAP_LINEAR) && !integer;
    ci.magFilter = linearMag ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.minFilter = linearMin ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.mipmapMode = (sp.minF == GL_NEAREST_MIPMAP_LINEAR || sp.minF == GL_LINEAR_MIPMAP_LINEAR) && !integer ? VK_SAMPLER_MIPMAP_MODE_LINEAR
                                                                                                         : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = wrap(sp.wrap[0]), ci.addressModeV = wrap(sp.wrap[1]), ci.addressModeW = wrap(sp.wrap[2]);
    ci.minLod = 0;
    ci.maxLod = mip ? float(sp.maxLevel) : 0.25f;
    if (sp.aniso > 1 && g->anisotropy && mip && !integer)
        ci.anisotropyEnable = VK_TRUE, ci.maxAnisotropy = std::min(sp.aniso, g->props.limits.maxSamplerAnisotropy);
    if (compare) ci.compareEnable = VK_TRUE, ci.compareOp = compareOf(sp.compareFunc);
    const bool white = sp.border[0] + sp.border[1] + sp.border[2] > 1.5f;
    ci.borderColor = integer ? (sp.border[3] < 0.5f ? VK_BORDER_COLOR_INT_TRANSPARENT_BLACK : white ? VK_BORDER_COLOR_INT_OPAQUE_WHITE : VK_BORDER_COLOR_INT_OPAQUE_BLACK)
                             : (sp.border[3] < 0.5f ? VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK : white ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK);
    VK(vkCreateSampler(g->dev, &ci, nullptr, &made));
    g->vkSamplers[key] = made;
    return made;
}

// ---------------------------------------------------------------- framebuffers

struct Target { std::shared_ptr<Image> im; uint32_t level = 0, layer = 0; };

Target resolve(const Att& a) {
    if (!a.name) return {};
    auto& table = a.rb ? g->renderbuffers : g->textures;
    auto it = table.find(a.name);
    if (it == table.end() || !it->second.im) return {};
    return {it->second.im, uint32_t(a.level), uint32_t(a.layer)};
}

// the draw framebuffer's colour targets (by draw buffer: what fragment output i is drawn into) and depth
void drawTargets(GLuint fbo, std::vector<Target>& color, Target& depth) {
    color.clear();
    if (fbo == 0) {
        color.push_back({g->backColor, 0, 0});
        depth = {g->backDepth, 0, 0};
        return;
    }
    const Fbo& f = g->fbos[fbo];
    int last = -1;
    for (int i = 0; i < DRAW_BUFFERS; ++i)
        if (f.draw[i] != GL_NONE) last = i;
    for (int i = 0; i <= last; ++i) {
        if (f.draw[i] == GL_NONE) { color.push_back({}); continue; }
        color.push_back(resolve(f.color[f.draw[i] - GL_COLOR_ATTACHMENT0]));
    }
    depth = resolve(f.depth);
}

Target readTarget(bool depth) {
    if (g->readFbo == 0) return depth ? Target{g->backDepth, 0, 0} : Target{g->backColor, 0, 0};
    const Fbo& f = g->fbos[g->readFbo];
    if (depth) return resolve(f.depth);
    if (f.read == GL_NONE) return {};
    return resolve(f.color[f.read - GL_COLOR_ATTACHMENT0]);
}

// drawing into the bound framebuffer: from here on (if it isn't already)
// clearColor, clearDepth: a rendering begun by a clear begins cleared (nothing loaded back first, only to be
// thrown away); `cleared` says whether it did, else the caller clears
bool beginRendering(const float* clearColor = nullptr, bool clearDepth = false, bool* cleared = nullptr) {
    std::vector<Target> color;
    Target depth;
    drawTargets(g->drawFbo, color, depth);
    std::vector<VkImageView> views;
    std::vector<VkFormat> formats;
    uint32_t w = UINT32_MAX, h = UINT32_MAX;
    for (const Target& t : color) {
        if (!t.im) { views.push_back(VK_NULL_HANDLE), formats.push_back(VK_FORMAT_UNDEFINED); continue; }
        views.push_back(attView(*t.im, t.level, t.layer));
        formats.push_back(t.im->fmt);
        w = std::min(w, std::max(1u, t.im->w >> t.level)), h = std::min(h, std::max(1u, t.im->h >> t.level));
    }
    VkImageView dv = VK_NULL_HANDLE;
    if (depth.im) {
        dv = attView(*depth.im, depth.level, depth.layer);
        w = std::min(w, std::max(1u, depth.im->w >> depth.level)), h = std::min(h, std::max(1u, depth.im->h >> depth.level));
    }
    if (w == UINT32_MAX) return false;   // (nothing to draw into)
    if (g->rendering && views == g->activeColor && dv == g->activeDepth) return true;
    sync();
    std::vector<VkRenderingAttachmentInfo> ca(views.size());
    for (size_t i = 0; i < views.size(); ++i) {
        ca[i] = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        ca[i].imageView = views[i], ca[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, ca[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        if (clearColor && !isIntFormat(formats[i])) ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, std::memcpy(ca[i].clearValue.color.float32, clearColor, 16);
    }
    VkRenderingAttachmentInfo da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    da.imageView = dv, da.imageLayout = VK_IMAGE_LAYOUT_GENERAL, da.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    if (clearDepth) da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, da.clearValue.depthStencil = {1.0f, 0};
    if (cleared) *cleared = std::none_of(formats.begin(), formats.end(), isIntFormat);
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, {w, h}}, ri.layerCount = 1;
    ri.colorAttachmentCount = uint32_t(ca.size()), ri.pColorAttachments = ca.data();
    if (dv) ri.pDepthAttachment = &da;
    ++renderingsThisRun;
    vkCmdBeginRendering(g->cmd, &ri);
    g->rendering = true;
    g->activeColor = views, g->activeDepth = dv, g->activeExtent = {w, h};
    g->activeFormats = formats, g->activeDepthFmt = depth.im ? depth.im->fmt : VK_FORMAT_UNDEFINED;
    ++g->renderGen;
    return true;
}

// ---------------------------------------------------------------- pipelines

VkPipeline pipelineFor(Prog& p, GLenum mode) {
    PipeKey k;
    std::memset(&k, 0, sizeof(k));
    k.prog = p.id;
    k.nColor = uint32_t(g->activeFormats.size());
    for (size_t i = 0; i < g->activeFormats.size() && i < DRAW_BUFFERS; ++i) k.color[i] = g->activeFormats[i];
    k.depth = g->activeDepthFmt;
    k.topo = mode == GL_POINTS ? 0 : (mode == GL_LINES || mode == GL_LINE_STRIP) ? 1 : 2;
    k.blend = g->blend;
    if (g->blend) k.sRGB = g->sRGB, k.dRGB = g->dRGB, k.sA = g->sA, k.dA = g->dA;
    if (!g->setVertexInput) {
        k.nIn = g->viCount;
        for (uint32_t i = 0; i < g->viCount; ++i) k.in[i].location = g->viAttrs[i].location, k.in[i].format = uint32_t(g->viAttrs[i].format), k.in[i].stride = g->viBinds[i].stride;
    }
    auto it = g->pipes.find(k);
    if (it != g->pipes.end()) return it->second;

    VkPipelineShaderStageCreateInfo st[2]{};
    st[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT, st[0].module = p.vs, st[0].pName = "main";
    st[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT, st[1].module = p.fs, st[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkVertexInputBindingDescription vb[ATTRIBS];
    VkVertexInputAttributeDescription va[ATTRIBS];
    for (uint32_t i = 0; i < k.nIn; ++i)
        vb[i] = {i, k.in[i].stride, VK_VERTEX_INPUT_RATE_VERTEX}, va[i] = {k.in[i].location, i, VkFormat(k.in[i].format), 0};
    vi.vertexBindingDescriptionCount = vi.vertexAttributeDescriptionCount = k.nIn, vi.pVertexBindingDescriptions = vb, vi.pVertexAttributeDescriptions = va;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = k.topo == 0 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : k.topo == 1 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportDepthClipControlCreateInfoEXT clip{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT};
    clip.negativeOneToOne = VK_TRUE;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.pNext = &clip;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL, rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    std::vector<VkPipelineColorBlendAttachmentState> ba(k.nColor);
    for (auto& b : ba) {
        b = {};
        b.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        if (k.blend) {
            b.blendEnable = VK_TRUE;
            b.srcColorBlendFactor = blendOf(k.sRGB), b.dstColorBlendFactor = blendOf(k.dRGB), b.colorBlendOp = VK_BLEND_OP_ADD;
            b.srcAlphaBlendFactor = blendOf(k.sA), b.dstAlphaBlendFactor = blendOf(k.dA), b.alphaBlendOp = VK_BLEND_OP_ADD;
        }
    }
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = uint32_t(ba.size()), cb.pAttachments = ba.data();
    const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT, VK_DYNAMIC_STATE_CULL_MODE,
                                  VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
                                  VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
                                  VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE,
                                  VK_DYNAMIC_STATE_VERTEX_INPUT_EXT};   // (last: left out where there is none)
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = uint32_t(std::size(dyn)) - (g->setVertexInput ? 0 : 1), dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo rc{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rc.colorAttachmentCount = k.nColor, rc.pColorAttachmentFormats = k.color;
    rc.depthAttachmentFormat = k.depth;
    VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pi.pNext = &rc;
    pi.stageCount = 2, pi.pStages = st;
    pi.pVertexInputState = &vi, pi.pInputAssemblyState = &ia, pi.pViewportState = &vp, pi.pRasterizationState = &rs;
    pi.pMultisampleState = &ms, pi.pDepthStencilState = &ds, pi.pColorBlendState = &cb, pi.pDynamicState = &dy;
    pi.layout = p.layout;
    VkPipeline pipe;
    VK(vkCreateGraphicsPipelines(g->dev, g->cache, 1, &pi, nullptr, &pipe));
    g->pipes[k] = pipe;
    return pipe;
}

// ---------------------------------------------------------------- drawing

Prog* currentProgram() {
    if (!g->program) return nullptr;
    auto it = g->programs.find(g->program);
    return it == g->programs.end() || !it->second.linked ? nullptr : &it->second;
}

const std::shared_ptr<Image>& dummyFor(const Prog::Slot& sl) {
    switch (sl.kind) {
    case 1: return g->dummyArray;
    case 2: return sl.uint ? g->dummy3DUint : g->dummy3D;
    case 3: return g->dummyCube;
    default: return sl.uint ? g->dummy2DUint : g->dummy2D;
    }
}

bool prepareDraw(GLenum mode) {
    Prog* p = currentProgram();
    if (!p || !beginRendering()) return false;
    VkCommandBuffer c = g->cmd;
    const uint32_t topoClass = mode == GL_POINTS ? 0 : (mode == GL_LINES || mode == GL_LINE_STRIP) ? 1 : 2;
    // the fixed functions' state (when it, or what's drawn into, has changed)
    if (g->stateGen != g->setStateGen || g->renderGen != g->setRenderGen) {
        VkViewport vp{float(g->viewport[0]), float(g->viewport[1]), float(std::max(1, g->viewport[2])), float(std::max(1, g->viewport[3])),
                      float(g->depthNear), float(g->depthFar)};
        vkCmdSetViewportWithCount(c, 1, &vp);
        VkRect2D sc{{0, 0}, g->activeExtent};
        if (g->scissor) {   // (what's drawn into is kept bottom row first, as OpenGL's is: its box as it stands, kept inside what's drawn into)
            const int H = int(g->activeExtent.height), W = int(g->activeExtent.width);
            const int x0 = std::clamp(g->scissorBox[0], 0, W), x1 = std::clamp(g->scissorBox[0] + g->scissorBox[2], 0, W);
            const int y0 = std::clamp(g->scissorBox[1], 0, H), y1 = std::clamp(g->scissorBox[1] + g->scissorBox[3], 0, H);
            sc.offset = {x0, y0}, sc.extent = {uint32_t(x1 - x0), uint32_t(y1 - y0)};
        }
        vkCmdSetScissorWithCount(c, 1, &sc);
        vkCmdSetCullMode(c, !g->cull ? VK_CULL_MODE_NONE : g->cullFace == GL_FRONT ? VK_CULL_MODE_FRONT_BIT : g->cullFace == GL_BACK ? VK_CULL_MODE_BACK_BIT
                                                                                                                 : VK_CULL_MODE_FRONT_AND_BACK);
        vkCmdSetFrontFace(c, g->frontFace == GL_CCW ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE);   // (y the other way)
        const bool hasDepth = g->activeDepth != VK_NULL_HANDLE;
        vkCmdSetDepthTestEnable(c, g->depthTest && hasDepth);
        vkCmdSetDepthWriteEnable(c, g->depthTest && g->depthMask && hasDepth);   // (OpenGL writes no depth with the test off)
        vkCmdSetDepthCompareOp(c, compareOf(g->depthFunc));
        vkCmdSetDepthBiasEnable(c, g->polyOffset);
        vkCmdSetDepthBias(c, g->offUnits, 0.0f, g->offFactor);
        vkCmdSetStencilTestEnable(c, VK_FALSE);
        vkCmdSetDepthBoundsTestEnable(c, VK_FALSE);
        g->setStateGen = g->stateGen, g->setRenderGen = g->renderGen;
    }
    VkPrimitiveTopology topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    switch (mode) {
    case GL_POINTS: topo = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; break;
    case GL_LINES: topo = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
    case GL_LINE_STRIP: topo = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; break;
    case GL_TRIANGLE_STRIP: topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; break;
    case GL_TRIANGLE_FAN: topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN; break;
    default: break;
    }
    if (topo != g->setTopo) vkCmdSetPrimitiveTopology(c, topo), g->setTopo = topo;

    // the vertices: each attribute from its own binding (the layout set again only when it differs)
    const Vao& vao = g->vaos[g->vao];
    VkVertexInputBindingDescription2EXT binds[ATTRIBS];
    VkVertexInputAttributeDescription2EXT attrs[ATTRIBS];
    uint32_t n = 0;
    for (const Program::Input& in : p->p.inputs) {
        if (in.location < 0 || in.location >= ATTRIBS) continue;
        const Attrib& a = vao.a[in.location];
        VkBuffer buf = VK_NULL_HANDLE;
        VkDeviceSize off = 0;
        VkVertexInputBindingDescription2EXT& b = binds[n];
        b = {VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT};
        b.binding = n, b.inputRate = VK_VERTEX_INPUT_RATE_VERTEX, b.divisor = 1;
        VkVertexInputAttributeDescription2EXT& at = attrs[n];
        at = {VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT};
        at.location = uint32_t(in.location), at.binding = n, at.offset = 0;
        auto store = a.on ? g->buffers.find(a.buffer) : g->buffers.end();
        if (store != g->buffers.end() && store->second) {
            buf = store->second->buf, off = a.offset;
            at.format = vertexFormat(a.type, a.size, a.norm, a.integer);
            b.stride = a.stride ? uint32_t(a.stride) : uint32_t(a.size * typeBytes(a.type));
        } else {   // (not given: OpenGL's default, 0, 0, 0, 1)
            buf = g->defaults->buf, off = in.base == 'f' ? 0 : 16;
            at.format = in.base == 'f' ? VK_FORMAT_R32G32B32A32_SFLOAT : in.base == 'i' ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_UINT;
            b.stride = 0;
        }
        if (buf != g->vbBuf[n] || off != g->vbOff[n]) vkCmdBindVertexBuffers(c, n, 1, &buf, &off), g->vbBuf[n] = buf, g->vbOff[n] = off;
        ++n;
    }
    if (n != g->viCount || std::memcmp(binds, g->viBinds, sizeof(binds[0]) * n) != 0 || std::memcmp(attrs, g->viAttrs, sizeof(attrs[0]) * n) != 0) {
        if (g->setVertexInput) g->setVertexInput(c, n, binds, n, attrs);
        g->viCount = n;
        std::memcpy(g->viBinds, binds, sizeof(binds[0]) * n), std::memcpy(g->viAttrs, attrs, sizeof(attrs[0]) * n);
        if (!g->setVertexInput) g->boundPipe = VK_NULL_HANDLE;   // (another layout: another pipeline)
    }

    if (p->id != g->pipeProg || topoClass != g->pipeTopo || g->stateGen != g->pipeStateGen || g->renderGen != g->pipeRenderGen || !g->boundPipe) {
        const VkPipeline pipe = pipelineFor(*p, mode);
        if (pipe != g->boundPipe) vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe), g->boundPipe = pipe, ++pipelinesThisRun;
        g->pipeProg = p->id, g->pipeTopo = topoClass, g->pipeStateGen = g->stateGen, g->pipeRenderGen = g->renderGen;
    }

    // the uniforms (into this frame's ring, when they've changed), the textures (when any binding has)
    if (p->p.clipUniform >= 0) {
        const Uniform& u = p->p.uniforms[size_t(p->p.clipUniform)];
        const float on = g->clip0 ? 1.0f : 0.0f;
        if (std::memcmp(p->block.data() + u.offset, &on, 4) != 0) std::memcpy(p->block.data() + u.offset, &on, 4), p->dirty = true;
    }
    VkWriteDescriptorSet writes[1 + 64 + 2];
    VkWriteDescriptorSetAccelerationStructureKHR wa{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    VkDescriptorBufferInfo ti{};
    VkDescriptorImageInfo ii[64];
    uint32_t nw = 0;
    VkDescriptorBufferInfo bi{};
    const bool fresh = p != g->descProg || g->texGen != g->descGen;
    if (p->p.blockSize) {
        if (p->dirty || p->upFrame != g->serial) {
            const Slice s = ringAlloc(p->p.blockSize, g->props.limits.minUniformBufferOffsetAlignment);
            std::memcpy(s.p, p->block.data(), p->p.blockSize);
            p->upBuf = s.buf, p->upOff = s.off, p->upFrame = g->serial, p->dirty = false;
        }
        if (fresh || p->upBuf != g->descUbo || p->upOff != g->descUboOff) {
            bi = {p->upBuf, p->upOff, p->p.blockSize};
            VkWriteDescriptorSet& w = writes[nw++];
            w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstBinding = 0, w.descriptorCount = 1, w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, w.pBufferInfo = &bi;
            g->descUbo = p->upBuf, g->descUboOff = p->upOff;
        }
    }
    if (fresh) {
        uint32_t ni = 0;
        for (const Prog::Slot& sl : p->slots) {
            if (ni >= 64) break;
            const Unit& un = g->units[std::clamp(p->unit[sl.uniform], 0, UNITS - 1)];
            const GLuint name = sl.kind == 3 ? un.tCube : sl.kind == 1 ? un.tArray : sl.kind == 2 ? un.t3d : un.t2d;
            Texture* t = nullptr;
            if (name) {
                auto it = g->textures.find(name);
                if (it != g->textures.end() && it->second.im) t = &it->second;
            }
            const Image& im = t ? *t->im : *dummyFor(sl);
            static SamplerParams nearest{GL_NEAREST, GL_NEAREST};
            SamplerParams* sp = t ? &t->sp : &nearest;
            if (un.sampler)
                if (auto s = g->samplers.find(un.sampler); s != g->samplers.end()) sp = &s->second;
            ii[ni] = {samplerFor(*sp, im.integer, sl.shadow), im.view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet& w = writes[nw++];
            w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstBinding = sl.binding, w.descriptorCount = 1, w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w.pImageInfo = &ii[ni++];
        }
        if (p->p.rayBinding >= 0) {   // (the scene, its instances' table)
            wa.accelerationStructureCount = 1, wa.pAccelerationStructures = &g->rtCur;
            VkWriteDescriptorSet& w = writes[nw++];
            w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.pNext = &wa, w.dstBinding = uint32_t(p->p.rayBinding), w.descriptorCount = 1;
            w.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
            ti = {g->rtCurTable, 0, VK_WHOLE_SIZE};
            VkWriteDescriptorSet& t = writes[nw++];
            t = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            t.dstBinding = uint32_t(p->p.rayBinding) + 1, t.descriptorCount = 1, t.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            t.pBufferInfo = &ti;
        }
        g->descProg = p, g->descGen = g->texGen;
    }
    if (nw) g->pushDescriptors(c, VK_PIPELINE_BIND_POINT_GRAPHICS, p->layout, 0, nw, writes);
    return true;
}

// ---------------------------------------------------------------- the swapchain

void destroySwapchain() {
    for (VkSemaphore s : g->rendered) vkDestroySemaphore(g->dev, s, nullptr);
    g->rendered.clear();
    if (g->swap) vkDestroySwapchainKHR(g->dev, g->swap, nullptr);
    g->swap = VK_NULL_HANDLE;
}

void makeSwapchain() {
    vkDeviceWaitIdle(g->dev);
    VkSurfaceCapabilitiesKHR caps;
    VK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g->phys, g->surface, &caps));
    int fw = 0, fh = 0;
    glfwGetFramebufferSize(g->win, &fw, &fh);
    VkExtent2D e = caps.currentExtent;
    if (e.width == UINT32_MAX) e = {uint32_t(std::max(1, fw)), uint32_t(std::max(1, fh))};
    e.width = std::clamp(e.width, caps.minImageExtent.width, caps.maxImageExtent.width);
    e.height = std::clamp(e.height, caps.minImageExtent.height, caps.maxImageExtent.height);
    if (e.width == 0 || e.height == 0) return;   // (minimised)
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g->phys, g->surface, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(g->phys, g->surface, &n, modes.data());
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!g->vsync) {
        if (std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_IMMEDIATE_KHR) != modes.end()) mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
        else if (std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_MAILBOX_KHR) != modes.end()) mode = VK_PRESENT_MODE_MAILBOX_KHR;
    }
    vkGetPhysicalDeviceSurfaceFormatsKHR(g->phys, g->surface, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(g->phys, g->surface, &n, fmts.data());
    VkSurfaceFormatKHR fmt = fmts[0];
    for (const auto& f : fmts)
        if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) fmt = f;
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = g->surface;
    ci.minImageCount = std::max(caps.minImageCount, 3u);
    if (caps.maxImageCount) ci.minImageCount = std::min(ci.minImageCount, caps.maxImageCount);
    ci.imageFormat = fmt.format, ci.imageColorSpace = fmt.colorSpace, ci.imageExtent = e, ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode = mode, ci.clipped = VK_TRUE;
    ci.oldSwapchain = g->swap;
    VkSwapchainKHR sw;
    VK(vkCreateSwapchainKHR(g->dev, &ci, nullptr, &sw));
    destroySwapchain();
    g->swap = sw, g->swapFmt = fmt.format, g->extent = e;
    vkGetSwapchainImagesKHR(g->dev, sw, &n, nullptr);
    g->swapImages.resize(n);
    vkGetSwapchainImagesKHR(g->dev, sw, &n, g->swapImages.data());
    for (uint32_t i = 0; i < n; ++i) {
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore s;
        VK(vkCreateSemaphore(g->dev, &si, nullptr, &s));
        g->rendered.push_back(s);
    }
    g->swapDirty = false;
}

// the default framebuffer, as big as the window
void sizeBackbuffer() {
    int fw = 0, fh = 0;
    glfwGetFramebufferSize(g->win, &fw, &fh);
    if (fw <= 0 || fh <= 0) return;
    if (g->backColor && g->backColor->w == uint32_t(fw) && g->backColor->h == uint32_t(fh)) return;
    endRendering();
    retire(g->backColor), retire(g->backDepth);
    g->backColor = makeImage(VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, uint32_t(fw), uint32_t(fh), 1, 1, 1);
    g->backDepth = makeImage(VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_D32_SFLOAT, uint32_t(fw), uint32_t(fh), 1, 1, 1);
}

void beginFrame() {
    g->fi = (g->fi + 1) % FRAMES;
    Frame& f = frame();
    if (g->shower.joinable()) {   // (the worker still to send this frame's last picture off: its fence is the worker's until then,
                                  // not to be waited on meanwhile)
        std::unique_lock<std::mutex> lock(g->showLock);
        g->showIdle.wait(lock, [] {
            return !(g->showBusy && g->showNow == g->fi) && std::find(g->showJobs.begin(), g->showJobs.end(), g->fi) == g->showJobs.end();
        });
    }
    VK(vkWaitForFences(g->dev, 1, &f.fence, VK_TRUE, UINT64_MAX));
    VK(vkResetFences(g->dev, 1, &f.fence));
    f.trash.clear(), f.staged.clear();
    for (auto& fn : f.later) fn();
    f.later.clear();
    for (auto& b : f.ring.blocks) b.used = 0;
    f.ring.cur = 0;
    VK(vkResetCommandPool(g->dev, f.pool, 0));
    f.nextCmd = 0;
    ++g->serial;
    g->cmd = newCommandBuffer();
    resetTracking();
    g->rendering = false, g->unsynced = true;
    sizeBackbuffer();
}

// what's recorded so far, to the GPU (and, waiting, done): for reading back
void flushAndWait() {
    sync();
    VK(vkEndCommandBuffer(g->cmd));
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    VK(vkCreateFence(g->dev, &fci, nullptr, &fence));
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1, si.pCommandBuffers = &g->cmd;
    VK(vkQueueSubmit(g->queue, 1, &si, fence));
    VK(vkWaitForFences(g->dev, 1, &fence, VK_TRUE, UINT64_MAX));
    vkDestroyFence(g->dev, fence, nullptr);
    g->cmd = newCommandBuffer();
    resetTracking();
    g->unsynced = false;
}

// ---------------------------------------------------------------- the GL functions

#define ALIVE if (!g || !g->alive) return
#define ALIVE0 if (!g || !g->alive) return 0

void APIENTRY v_glActiveTexture(GLenum t) { ALIVE; g->activeUnit = std::min<GLenum>(t - GL_TEXTURE0, UNITS - 1); }
void APIENTRY v_glBindTexture(GLenum target, GLuint t) {
    ALIVE;
    Unit& u = g->units[g->activeUnit];
    switch (target) {
    case GL_TEXTURE_2D: u.t2d = t; break;
    case GL_TEXTURE_2D_ARRAY: u.tArray = t; break;
    case GL_TEXTURE_3D: u.t3d = t; break;
    case GL_TEXTURE_CUBE_MAP: u.tCube = t; break;
    default: break;
    }
    if (t) {
        Texture& tx = g->textures[t];
        if (!tx.target) tx.target = target;
    }
    ++g->texGen;
}
void APIENTRY v_glGenTextures(GLsizei n, GLuint* out) { ALIVE; for (GLsizei i = 0; i < n; ++i) out[i] = newName(), g->textures[out[i]]; }
void APIENTRY v_glDeleteTextures(GLsizei n, const GLuint* t) {
    ALIVE;
    for (GLsizei i = 0; i < n; ++i) {
        auto it = g->textures.find(t[i]);
        if (it == g->textures.end()) continue;
        retire(it->second.im);
        g->textures.erase(it);
        ++g->texGen;
        for (Unit& u : g->units) {
            if (u.t2d == t[i]) u.t2d = 0;
            if (u.tArray == t[i]) u.tArray = 0;
            if (u.t3d == t[i]) u.t3d = 0;
            if (u.tCube == t[i]) u.tCube = 0;
        }
    }
}

void texParam(SamplerParams& sp, GLenum pname, float v) {
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER: sp.minF = GLenum(v); break;
    case GL_TEXTURE_MAG_FILTER: sp.magF = GLenum(v); break;
    case GL_TEXTURE_WRAP_S: sp.wrap[0] = GLenum(v); break;
    case GL_TEXTURE_WRAP_T: sp.wrap[1] = GLenum(v); break;
    case GL_TEXTURE_WRAP_R: sp.wrap[2] = GLenum(v); break;
    case GL_TEXTURE_MAX_ANISOTROPY: sp.aniso = v; break;
    case GL_TEXTURE_COMPARE_MODE: sp.compareMode = GLenum(v); break;
    case GL_TEXTURE_COMPARE_FUNC: sp.compareFunc = GLenum(v); break;
    case GL_TEXTURE_MAX_LEVEL: sp.maxLevel = int(v); break;
    default: break;
    }
    std::memset(sp.made, 0, sizeof(sp.made));
    ++g->texGen;
}
void APIENTRY v_glTexParameteri(GLenum target, GLenum pname, GLint v) { ALIVE; if (Texture* t = boundTexture(target)) texParam(t->sp, pname, float(v)); }
void APIENTRY v_glTexParameterf(GLenum target, GLenum pname, GLfloat v) { ALIVE; if (Texture* t = boundTexture(target)) texParam(t->sp, pname, v); }
void APIENTRY v_glTexParameterfv(GLenum target, GLenum pname, const GLfloat* v) {
    ALIVE;
    Texture* t = boundTexture(target);
    if (!t) return;
    if (pname == GL_TEXTURE_BORDER_COLOR) std::memcpy(t->sp.border, v, sizeof(t->sp.border)), std::memset(t->sp.made, 0, sizeof(t->sp.made)), ++g->texGen;
    else texParam(t->sp, pname, v[0]);
}

// a texture's image (re)made for level 0 as given (unless it is already so)
void specify(Texture& t, GLenum target, GLint level, GLenum ifmt, int w, int h, int d) {
    const FormatInfo fi = formatOf(ifmt);
    VkImageType type = VK_IMAGE_TYPE_2D;
    VkImageViewType vt = VK_IMAGE_VIEW_TYPE_2D;
    uint32_t layers = 1, depth = 1;
    if (target == GL_TEXTURE_3D) type = VK_IMAGE_TYPE_3D, vt = VK_IMAGE_VIEW_TYPE_3D, depth = uint32_t(d);
    else if (target == GL_TEXTURE_2D_ARRAY) vt = VK_IMAGE_VIEW_TYPE_2D_ARRAY, layers = uint32_t(d);
    else if (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z) vt = VK_IMAGE_VIEW_TYPE_CUBE, layers = 6;
    if (level > 0) {
        if (t.im && t.im->levels == 1) growLevels(t);
        return;
    }
    if (t.im && t.im->fmt == fi.vk && t.im->w == uint32_t(w) && t.im->h == uint32_t(h) && t.im->d == depth && t.im->layers == layers &&
        t.im->viewType == vt)
        return;
    retire(t.im);
    t.ifmt = ifmt;
    t.im = makeImage(type, vt, fi.vk, uint32_t(w), uint32_t(h), depth, layers, 1);
    ++g->texGen;
}

void APIENTRY v_glTexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint, GLenum format, GLenum type, const void* data) {
    ALIVE;
    Texture* t = boundTexture(target);
    if (!t) return;
    specify(*t, target, level, GLenum(ifmt), w, h, 1);
    if (!data || !t->im) return;
    const bool face = target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z;
    const auto px = convert(data, format, type, w, h, 1, formatOf(t->ifmt));
    upload(*t->im, uint32_t(level), 0, 0, face ? int(target - GL_TEXTURE_CUBE_MAP_POSITIVE_X) : 0, w, h, 1, px, face);
}
void APIENTRY v_glTexImage3D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLsizei d, GLint, GLenum format, GLenum type,
                             const void* data) {
    ALIVE;
    Texture* t = boundTexture(target);
    if (!t) return;
    specify(*t, target, level, GLenum(ifmt), w, h, d);
    if (!data || !t->im) return;
    const auto px = convert(data, format, type, w, h, d, formatOf(t->ifmt));
    upload(*t->im, uint32_t(level), 0, 0, 0, w, h, d, px, target == GL_TEXTURE_2D_ARRAY);
}
void APIENTRY v_glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, const void* data) {
    ALIVE;
    Texture* t = boundTexture(target);
    if (!t || !t->im || !data) return;
    const bool face = target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z;
    const auto px = convert(data, format, type, w, h, 1, formatOf(t->ifmt));
    upload(*t->im, uint32_t(level), x, y, face ? int(target - GL_TEXTURE_CUBE_MAP_POSITIVE_X) : 0, w, h, 1, px, face);
}
void APIENTRY v_glTexSubImage3D(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d, GLenum format, GLenum type,
                                const void* data) {
    ALIVE;
    Texture* t = boundTexture(target);
    if (!t || !t->im || !data) return;
    const auto px = convert(data, format, type, w, h, d, formatOf(t->ifmt));
    upload(*t->im, uint32_t(level), x, y, z, w, h, d, px, target == GL_TEXTURE_2D_ARRAY);
}
void APIENTRY v_glPixelStorei(GLenum pname, GLint v) {
    ALIVE;
    if (pname == GL_UNPACK_ALIGNMENT) g->unpackAlign = std::max(1, v);
    else if (pname == GL_PACK_ALIGNMENT) g->packAlign = std::max(1, v);
}
void APIENTRY v_glGenerateMipmap(GLenum target) {
    ALIVE;
    Texture* t = boundTexture(target);
    if (!t || !t->im) return;
    growLevels(*t);
    Image& im = *t->im;
    sync();
    for (uint32_t l = 1; l < im.levels; ++l) {
        VkImageBlit b{};
        b.srcSubresource = {aspectOf(im), l - 1, 0, im.layers};
        b.dstSubresource = {aspectOf(im), l, 0, im.layers};
        const int32_t sw = int32_t(std::max(1u, im.w >> (l - 1))), sh = int32_t(std::max(1u, im.h >> (l - 1)));
        const int32_t sd = im.type == VK_IMAGE_TYPE_3D ? int32_t(std::max(1u, im.d >> (l - 1))) : 1;
        b.srcOffsets[1] = {sw, sh, sd};
        b.dstOffsets[1] = {std::max(1, sw / 2), std::max(1, sh / 2), std::max(1, sd / 2)};
        vkCmdBlitImage(g->cmd, im.img, VK_IMAGE_LAYOUT_GENERAL, im.img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, im.integer ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
        g->unsynced = true;
        sync();
    }
}

void APIENTRY v_glGenSamplers(GLsizei n, GLuint* out) { ALIVE; for (GLsizei i = 0; i < n; ++i) out[i] = newName(), g->samplers[out[i]]; }
void APIENTRY v_glBindSampler(GLuint unit, GLuint s) { ALIVE; if (unit < UNITS) g->units[unit].sampler = s, ++g->texGen; }
void APIENTRY v_glSamplerParameteri(GLuint s, GLenum pname, GLint v) { ALIVE; texParam(g->samplers[s], pname, float(v)); }
void APIENTRY v_glSamplerParameterf(GLuint s, GLenum pname, GLfloat v) { ALIVE; texParam(g->samplers[s], pname, v); }

// ---- buffers

void APIENTRY v_glGenBuffers(GLsizei n, GLuint* out) { ALIVE; for (GLsizei i = 0; i < n; ++i) out[i] = newName(), g->buffers[out[i]]; }
void APIENTRY v_glDeleteBuffers(GLsizei n, const GLuint* b) {
    ALIVE;
    for (GLsizei i = 0; i < n; ++i) {
        auto it = g->buffers.find(b[i]);
        if (it == g->buffers.end()) continue;
        retire(it->second);
        g->buffers.erase(it);
        if (g->arrayBuffer == b[i]) g->arrayBuffer = 0;
    }
}
GLuint& bufferBinding(GLenum target) {
    static GLuint none = 0;
    if (target == GL_ARRAY_BUFFER) return g->arrayBuffer;
    if (target == GL_ELEMENT_ARRAY_BUFFER) return g->vaos[g->vao].elements;
    return none;
}
void APIENTRY v_glBindBuffer(GLenum target, GLuint b) { ALIVE; bufferBinding(target) = b; }

std::shared_ptr<Store> makeStore(VkDeviceSize size, const void* data) {
    auto s = std::make_shared<Store>();
    s->size = size;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = std::max<VkDeviceSize>(size, 16);
    bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
               VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo ai{};
    const bool small = size <= 256 * 1024;
    if (small) {   // (written straight in, where the GPU can read it)
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    } else {
        ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    }
    VmaAllocationInfo info{};
    VK(vmaCreateBuffer(g->vma, &bi, &ai, &s->buf, &s->mem, &info));
    s->map = info.pMappedData;
    if (data && size) {
        if (s->map) std::memcpy(s->map, data, size);
        else {   // (by a copy, from this frame's ring)
            sync();
            const Slice sl = ringAlloc(size, 16);
            std::memcpy(sl.p, data, size);
            VkBufferCopy c{sl.off, 0, size};
            vkCmdCopyBuffer(g->cmd, sl.buf, s->buf, 1, &c);
            g->unsynced = true;
        }
    }
    return s;
}

void APIENTRY v_glBufferData(GLenum target, GLsizeiptr size, const void* data, GLenum) {
    ALIVE;
    const GLuint name = bufferBinding(target);
    if (!name) return;
    auto& slot = g->buffers[name];
    retire(slot);
    slot = makeStore(VkDeviceSize(size), data);
}
void APIENTRY v_glBufferSubData(GLenum target, GLintptr off, GLsizeiptr size, const void* data) {
    ALIVE;
    const GLuint name = bufferBinding(target);
    auto it = g->buffers.find(name);
    if (!name || it == g->buffers.end() || !it->second || !data) return;
    // (a new store: the old one's contents, then these over them, in order with the drawing)
    auto old = it->second;
    auto s = makeStore(old->size, nullptr);
    sync();
    VkBufferCopy c{0, 0, old->size};
    vkCmdCopyBuffer(g->cmd, old->buf, s->buf, 1, &c);
    sync();
    g->unsynced = true;
    for (GLsizeiptr at = 0; at < size; at += 65536) {
        const GLsizeiptr n = std::min<GLsizeiptr>(65536, size - at);
        vkCmdUpdateBuffer(g->cmd, s->buf, VkDeviceSize(off + at), VkDeviceSize((n + 3) & ~3), static_cast<const uint8_t*>(data) + at);
    }
    g->unsynced = true;
    retire(old);
    it->second = s;
}

// ---- vertex arrays

void APIENTRY v_glGenVertexArrays(GLsizei n, GLuint* out) { ALIVE; for (GLsizei i = 0; i < n; ++i) out[i] = newName(), g->vaos[out[i]]; }
void APIENTRY v_glDeleteVertexArrays(GLsizei n, const GLuint* v) {
    ALIVE;
    for (GLsizei i = 0; i < n; ++i) {
        if (!v[i]) continue;
        g->vaos.erase(v[i]);
        if (g->vao == v[i]) g->vao = 0;
    }
}
void APIENTRY v_glBindVertexArray(GLuint v) { ALIVE; g->vao = v; }
void APIENTRY v_glEnableVertexAttribArray(GLuint i) { ALIVE; if (i < ATTRIBS) g->vaos[g->vao].a[i].on = true; }
void APIENTRY v_glVertexAttribPointer(GLuint i, GLint size, GLenum type, GLboolean norm, GLsizei stride, const void* p) {
    ALIVE;
    if (i >= ATTRIBS) return;
    Attrib& a = g->vaos[g->vao].a[i];
    a.buffer = g->arrayBuffer, a.size = size, a.type = type, a.norm = norm, a.integer = false, a.stride = stride;
    a.offset = reinterpret_cast<uintptr_t>(p);
}
void APIENTRY v_glVertexAttribIPointer(GLuint i, GLint size, GLenum type, GLsizei stride, const void* p) {
    ALIVE;
    if (i >= ATTRIBS) return;
    Attrib& a = g->vaos[g->vao].a[i];
    a.buffer = g->arrayBuffer, a.size = size, a.type = type, a.norm = false, a.integer = true, a.stride = stride;
    a.offset = reinterpret_cast<uintptr_t>(p);
}

// ---- framebuffers

void APIENTRY v_glGenFramebuffers(GLsizei n, GLuint* out) { ALIVE; for (GLsizei i = 0; i < n; ++i) out[i] = newName(), g->fbos[out[i]]; }
void APIENTRY v_glDeleteFramebuffers(GLsizei n, const GLuint* f) {
    ALIVE;
    for (GLsizei i = 0; i < n; ++i) {
        if (!f[i]) continue;
        g->fbos.erase(f[i]);
        if (g->drawFbo == f[i]) g->drawFbo = 0;
        if (g->readFbo == f[i]) g->readFbo = 0;
    }
}
void APIENTRY v_glBindFramebuffer(GLenum target, GLuint f) {
    ALIVE;
    if (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER) g->drawFbo = f;
    if (target == GL_FRAMEBUFFER || target == GL_READ_FRAMEBUFFER) g->readFbo = f;
}
Fbo* fboFor(GLenum target) {
    const GLuint f = target == GL_READ_FRAMEBUFFER ? g->readFbo : g->drawFbo;
    if (!f) return nullptr;
    return &g->fbos[f];
}
Att* attachment(Fbo& f, GLenum a) {
    if (a == GL_DEPTH_ATTACHMENT || a == GL_DEPTH_STENCIL_ATTACHMENT) return &f.depth;
    if (a >= GL_COLOR_ATTACHMENT0 && a < GL_COLOR_ATTACHMENT0 + DRAW_BUFFERS) return &f.color[a - GL_COLOR_ATTACHMENT0];
    return nullptr;
}
void APIENTRY v_glFramebufferTexture2D(GLenum target, GLenum att, GLenum textarget, GLuint tex, GLint level) {
    ALIVE;
    Fbo* f = fboFor(target);
    if (!f) return;
    if (Att* a = attachment(*f, att)) {
        a->name = tex, a->rb = false, a->level = level;
        a->layer = textarget >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && textarget <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z ? int(textarget - GL_TEXTURE_CUBE_MAP_POSITIVE_X) : 0;
    }
}
void APIENTRY v_glFramebufferRenderbuffer(GLenum target, GLenum att, GLenum, GLuint rb) {
    ALIVE;
    Fbo* f = fboFor(target);
    if (!f) return;
    if (Att* a = attachment(*f, att)) a->name = rb, a->rb = true, a->level = 0, a->layer = 0;
}
void APIENTRY v_glDrawBuffer(GLenum b) {
    ALIVE;
    Fbo* f = fboFor(GL_DRAW_FRAMEBUFFER);
    if (!f) return;
    f->draw[0] = b == GL_BACK ? GL_COLOR_ATTACHMENT0 : b;
    for (int i = 1; i < DRAW_BUFFERS; ++i) f->draw[i] = GL_NONE;
}
void APIENTRY v_glDrawBuffers(GLsizei n, const GLenum* b) {
    ALIVE;
    Fbo* f = fboFor(GL_DRAW_FRAMEBUFFER);
    if (!f) return;
    for (int i = 0; i < DRAW_BUFFERS; ++i) f->draw[i] = i < n ? b[i] : GL_NONE;
}
void APIENTRY v_glReadBuffer(GLenum b) {
    ALIVE;
    if (Fbo* f = fboFor(GL_READ_FRAMEBUFFER)) f->read = b;
}
void APIENTRY v_glGenRenderbuffers(GLsizei n, GLuint* out) { ALIVE; for (GLsizei i = 0; i < n; ++i) out[i] = newName(), g->renderbuffers[out[i]]; }
void APIENTRY v_glDeleteRenderbuffers(GLsizei n, const GLuint* r) {
    ALIVE;
    for (GLsizei i = 0; i < n; ++i) {
        auto it = g->renderbuffers.find(r[i]);
        if (it == g->renderbuffers.end()) continue;
        retire(it->second.im);
        g->renderbuffers.erase(it);
    }
}
void APIENTRY v_glBindRenderbuffer(GLenum, GLuint r) { ALIVE; g->renderbuffer = r; }
void APIENTRY v_glRenderbufferStorage(GLenum, GLenum ifmt, GLsizei w, GLsizei h) {
    ALIVE;
    if (!g->renderbuffer) return;
    Texture& t = g->renderbuffers[g->renderbuffer];
    t.target = GL_RENDERBUFFER;
    specify(t, GL_TEXTURE_2D, 0, ifmt, w, h, 1);
}

// ---- programs

GLuint APIENTRY v_glCreateShader(GLenum type) { ALIVE0; const GLuint n = newName(); g->shaders[n].type = type; return n; }
void APIENTRY v_glShaderSource(GLuint s, GLsizei count, const GLchar* const* str, const GLint* len) {
    ALIVE;
    std::string src;
    for (GLsizei i = 0; i < count; ++i) src += len && len[i] >= 0 ? std::string(str[i], size_t(len[i])) : std::string(str[i]);
    g->shaders[s].src = src;
}
void APIENTRY v_glCompileShader(GLuint) {}   // (compiled with its program: the two are made to fit each other)
void APIENTRY v_glGetShaderiv(GLuint, GLenum pname, GLint* v) { if (pname == GL_COMPILE_STATUS) *v = GL_TRUE; else *v = 0; }
void APIENTRY v_glGetShaderInfoLog(GLuint, GLsizei size, GLsizei* len, GLchar* log) { if (size > 0) log[0] = 0; if (len) *len = 0; }
void APIENTRY v_glDeleteShader(GLuint s) { ALIVE; g->shaders.erase(s); }
GLuint APIENTRY v_glCreateProgram() { ALIVE0; const GLuint n = newName(); g->programs[n]; return n; }
void APIENTRY v_glAttachShader(GLuint p, GLuint s) {
    ALIVE;
    Prog& pr = g->programs[p];
    if (g->shaders[s].type == GL_VERTEX_SHADER) pr.vsName = s;
    else pr.fsName = s;
}
VkShaderModule moduleOf(const std::vector<uint32_t>& spv) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = spv.size() * 4, ci.pCode = spv.data();
    VkShaderModule m;
    VK(vkCreateShaderModule(g->dev, &ci, nullptr, &m));
    return m;
}
void APIENTRY v_glLinkProgram(GLuint pn) {
    ALIVE;
    Prog& p = g->programs[pn];
    p.linked = false, p.log.clear();
    if (!translateProgram(g->shaders[p.vsName].src, g->shaders[p.fsName].src, p.p, p.log)) return;
    p.vs = moduleOf(p.p.vs), p.fs = moduleOf(p.p.fs);
    std::vector<VkDescriptorSetLayoutBinding> b;
    if (p.p.blockSize) b.push_back({0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr});
    for (const Uniform& u : p.p.uniforms)
        if (u.sampler)
            b.push_back({uint32_t(u.binding), VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr});
    if (p.p.rayBinding >= 0) {
        b.push_back({uint32_t(p.p.rayBinding), VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr});
        b.push_back({uint32_t(p.p.rayBinding) + 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr});
    }
    VkDescriptorSetLayoutCreateInfo dci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    dci.bindingCount = uint32_t(b.size()), dci.pBindings = b.data();
    VK(vkCreateDescriptorSetLayout(g->dev, &dci, nullptr, &p.dsl));
    VkPipelineLayoutCreateInfo pci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pci.setLayoutCount = 1, pci.pSetLayouts = &p.dsl;
    VK(vkCreatePipelineLayout(g->dev, &pci, nullptr, &p.layout));
    p.block.assign(p.p.blockSize, 0);
    p.unit.assign(p.p.uniforms.size(), 0);
    p.slots.clear();
    for (size_t i = 0; i < p.p.uniforms.size(); ++i) {
        const Uniform& u = p.p.uniforms[i];
        if (!u.sampler) continue;
        const uint8_t kind = u.type.find("Cube") != std::string::npos ? 3 : u.type.find("2DArray") != std::string::npos ? 1
                           : u.type.find("3D") != std::string::npos ? 2 : 0;
        p.slots.push_back({i, uint32_t(u.binding), kind, u.type[0] == 'u' || u.type[0] == 'i', u.shadow});
    }
    p.id = g->nextProgId++;
    p.dirty = true;
    p.linked = true;
}
void APIENTRY v_glGetProgramiv(GLuint p, GLenum pname, GLint* v) {
    ALIVE;
    const Prog& pr = g->programs[p];
    if (pname == GL_LINK_STATUS) *v = pr.linked ? GL_TRUE : GL_FALSE;
    else if (pname == GL_INFO_LOG_LENGTH) *v = GLint(pr.log.size() + 1);
    else *v = 0;
}
void APIENTRY v_glGetProgramInfoLog(GLuint p, GLsizei size, GLsizei* len, GLchar* log) {
    ALIVE;
    const std::string& s = g->programs[p].log;
    const size_t n = std::min(s.size(), size_t(std::max(0, size - 1)));
    if (size > 0) std::memcpy(log, s.data(), n), log[n] = 0;
    if (len) *len = GLsizei(n);
    if (!s.empty()) std::fprintf(stderr, "Vulkan: shader program failed:\n%s\n", s.c_str());   // (the whole of it: the log may be cut)
}
void APIENTRY v_glDeleteProgram(GLuint p) {
    ALIVE;
    auto it = g->programs.find(p);
    if (it == g->programs.end()) return;
    // (its pipelines, layouts and modules kept: they may be in this frame's commands; few programs are ever let go of)
    g->programs.erase(it);
    if (g->program == p) g->program = 0;
}
void APIENTRY v_glUseProgram(GLuint p) { ALIVE; g->program = p; }

GLint APIENTRY v_glGetUniformLocation(GLuint pn, const GLchar* name) {
    ALIVE0 - 1;
    auto it = g->programs.find(pn);
    if (it == g->programs.end() || !it->second.linked) return -1;
    std::string n = name;
    int elem = 0;
    if (const size_t b = n.find('['); b != std::string::npos) elem = std::atoi(n.c_str() + b + 1), n = n.substr(0, b);
    const auto& us = it->second.p.uniforms;
    for (size_t i = 0; i < us.size(); ++i)
        if (us[i].name == n) return GLint(i) * 1024 + elem;
    return -1;
}

// where a uniform's element lies in the current program's block (null: nowhere)
uint8_t* uniformAt(GLint loc, int elemExtra, const Uniform** uOut = nullptr, Prog** pOut = nullptr) {
    if (loc < 0) return nullptr;
    Prog* p = currentProgram();
    if (!p) return nullptr;
    const size_t i = size_t(loc / 1024);
    const int elem = loc % 1024 + elemExtra;
    if (i >= p->p.uniforms.size()) return nullptr;
    const Uniform& u = p->p.uniforms[i];
    if (uOut) *uOut = &u;
    if (pOut) *pOut = p;
    if (u.sampler) return nullptr;
    if (elem > 0 && elem >= std::max(1, u.array)) return nullptr;
    p->dirty = true;
    return p->block.data() + u.offset + size_t(elem) * u.stride;
}
template <class T> void setU(GLint loc, int count, int comps, const T* v) {
    ALIVE;
    for (int e = 0; e < count; ++e) {
        const Uniform* u = nullptr;
        uint8_t* at = uniformAt(loc, e, &u);
        if (!at || !u) return;
        for (int c = 0; c < comps; ++c) {
            if (u->base == 'f') { const float f = float(v[e * comps + c]); std::memcpy(at + c * 4, &f, 4); }
            else { const int32_t x = int32_t(v[e * comps + c]); std::memcpy(at + c * 4, &x, 4); }
        }
    }
}
void APIENTRY v_glUniform1f(GLint l, GLfloat a) { setU(l, 1, 1, &a); }
void APIENTRY v_glUniform2f(GLint l, GLfloat a, GLfloat b) { const float v[2] = {a, b}; setU(l, 1, 2, v); }
void APIENTRY v_glUniform3f(GLint l, GLfloat a, GLfloat b, GLfloat c) { const float v[3] = {a, b, c}; setU(l, 1, 3, v); }
void APIENTRY v_glUniform4f(GLint l, GLfloat a, GLfloat b, GLfloat c, GLfloat d) { const float v[4] = {a, b, c, d}; setU(l, 1, 4, v); }
void APIENTRY v_glUniform1fv(GLint l, GLsizei n, const GLfloat* v) { setU(l, n, 1, v); }
void APIENTRY v_glUniform3fv(GLint l, GLsizei n, const GLfloat* v) { setU(l, n, 3, v); }
void APIENTRY v_glUniform3i(GLint l, GLint a, GLint b, GLint c) { const int v[3] = {a, b, c}; setU(l, 1, 3, v); }
void APIENTRY v_glUniform1i(GLint l, GLint a) {
    ALIVE;
    if (l < 0) return;
    Prog* p = currentProgram();
    if (!p) return;
    const size_t i = size_t(l / 1024);
    if (i < p->p.uniforms.size() && p->p.uniforms[i].sampler) {
        if (p->unit[i] != a) p->unit[i] = a, ++g->texGen;
        return;
    }
    setU(l, 1, 1, &a);
}
void APIENTRY v_glUniformMatrix3fv(GLint l, GLsizei n, GLboolean, const GLfloat* v) {
    ALIVE;
    for (int e = 0; e < n; ++e)
        if (uint8_t* at = uniformAt(l, e))
            for (int c = 0; c < 3; ++c) std::memcpy(at + c * 16, v + e * 9 + c * 3, 12);
}
void APIENTRY v_glUniformMatrix4fv(GLint l, GLsizei n, GLboolean, const GLfloat* v) {
    ALIVE;
    for (int e = 0; e < n; ++e)
        if (uint8_t* at = uniformAt(l, e)) std::memcpy(at, v + e * 16, 64);
}

// ---- state

bool* capability(GLenum cap) {
    switch (cap) {
    case GL_BLEND: return &g->blend;
    case GL_DEPTH_TEST: return &g->depthTest;
    case GL_CULL_FACE: return &g->cull;
    case GL_POLYGON_OFFSET_FILL: return &g->polyOffset;
    case GL_CLIP_DISTANCE0: return &g->clip0;
    case GL_SCISSOR_TEST: return &g->scissor;
    default: return nullptr;
    }
}
void APIENTRY v_glEnable(GLenum cap) { ALIVE; if (bool* b = capability(cap)) *b = true; ++g->stateGen; }
void APIENTRY v_glDisable(GLenum cap) { ALIVE; if (bool* b = capability(cap)) *b = false; ++g->stateGen; }
GLboolean APIENTRY v_glIsEnabled(GLenum cap) { ALIVE0; const bool* b = capability(cap); return b && *b ? GL_TRUE : GL_FALSE; }
void APIENTRY v_glBlendFunc(GLenum s, GLenum d) { ALIVE; g->sRGB = g->sA = s, g->dRGB = g->dA = d; ++g->stateGen; }
void APIENTRY v_glBlendFuncSeparate(GLenum s, GLenum d, GLenum sa, GLenum da) { ALIVE; g->sRGB = s, g->dRGB = d, g->sA = sa, g->dA = da; ++g->stateGen; }
void APIENTRY v_glDepthFunc(GLenum f) { ALIVE; g->depthFunc = f; ++g->stateGen; }
void APIENTRY v_glDepthMask(GLboolean m) { ALIVE; g->depthMask = m; ++g->stateGen; }
void APIENTRY v_glDepthRange(GLdouble n, GLdouble f) { ALIVE; g->depthNear = n, g->depthFar = f; ++g->stateGen; }
void APIENTRY v_glCullFace(GLenum m) { ALIVE; g->cullFace = m; ++g->stateGen; }
void APIENTRY v_glFrontFace(GLenum m) { ALIVE; g->frontFace = m; ++g->stateGen; }
void APIENTRY v_glPolygonOffset(GLfloat f, GLfloat u) { ALIVE; g->offFactor = f, g->offUnits = u; ++g->stateGen; }
void APIENTRY v_glColorMask(GLboolean, GLboolean, GLboolean, GLboolean) {}   // (only the headset's window asks, and that's always OpenGL)
void APIENTRY v_glClearDepth(GLdouble) {}   // (always 1 here)
void APIENTRY v_glScissor(GLint x, GLint y, GLsizei w, GLsizei h) { ALIVE; g->scissorBox[0] = x, g->scissorBox[1] = y, g->scissorBox[2] = w, g->scissorBox[3] = h; ++g->stateGen; }
void APIENTRY v_glViewport(GLint x, GLint y, GLsizei w, GLsizei h) { ALIVE; g->viewport[0] = x, g->viewport[1] = y, g->viewport[2] = w, g->viewport[3] = h; ++g->stateGen; }
void APIENTRY v_glClearColor(GLfloat r, GLfloat gg, GLfloat b, GLfloat a) { ALIVE; g->clearColor[0] = r, g->clearColor[1] = gg, g->clearColor[2] = b, g->clearColor[3] = a; }

void clearAttachment(int index, const float* color, bool depth) {
    if (!beginRendering()) return;
    VkClearAttachment ca{};
    if (depth) {
        if (!g->activeDepth) return;
        ca.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT, ca.clearValue.depthStencil = {1.0f, 0};
    } else {
        if (index >= int(g->activeColor.size()) || !g->activeColor[size_t(index)]) return;
        ca.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, ca.colorAttachment = uint32_t(index);
        std::memcpy(ca.clearValue.color.float32, color, 16);
        if (index < int(g->activeFormats.size()) && isIntFormat(g->activeFormats[size_t(index)]))
            for (int c = 0; c < 4; ++c) ca.clearValue.color.uint32[c] = uint32_t(color[c]);
    }
    VkClearRect r{{{0, 0}, g->activeExtent}, 0, 1};
    vkCmdClearAttachments(g->cmd, 1, &ca, 1, &r);
}
void APIENTRY v_glClear(GLbitfield mask) {
    ALIVE;
    bool cleared = false;
    if (!beginRendering(mask & GL_COLOR_BUFFER_BIT ? g->clearColor : nullptr, (mask & GL_DEPTH_BUFFER_BIT) && g->depthMask, &cleared) || cleared) return;
    if (mask & GL_COLOR_BUFFER_BIT)
        for (size_t i = 0; i < g->activeColor.size(); ++i) clearAttachment(int(i), g->clearColor, false);
    if ((mask & GL_DEPTH_BUFFER_BIT) && g->depthMask) clearAttachment(0, nullptr, true);
}
void APIENTRY v_glClearBufferfv(GLenum buffer, GLint drawbuffer, const GLfloat* v) {
    ALIVE;
    if (buffer == GL_COLOR) clearAttachment(drawbuffer, v, false);
    else if (buffer == GL_DEPTH) clearAttachment(0, nullptr, true);
}

// ---- drawing

void APIENTRY v_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    ALIVE;
    if (count <= 0 || !prepareDraw(mode)) return;
    ++drawsThisRun;
    vkCmdDraw(g->cmd, uint32_t(count), 1, uint32_t(first), 0);
}
void APIENTRY v_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices) {
    ALIVE;
    if (count <= 0) return;
    auto it = g->buffers.find(g->vaos[g->vao].elements);
    if (it == g->buffers.end() || !it->second || !prepareDraw(mode)) return;
    vkCmdBindIndexBuffer(g->cmd, it->second->buf, VkDeviceSize(reinterpret_cast<uintptr_t>(indices)),
                         type == GL_UNSIGNED_SHORT ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
    ++drawsThisRun;
    vkCmdDrawIndexed(g->cmd, uint32_t(count), 1, 0, 0, 0);
}

// ---- copies

// one image's region onto another's: copied when alike, else scaled (blit)
void copyRegion(const Target& s, const Target& d, int sx0, int sy0, int sx1, int sy1, int dx0, int dy0, int dx1, int dy1, bool linear) {
    if (!s.im || !d.im) return;
    sync();
    const bool same = s.im->fmt == d.im->fmt && sx1 - sx0 == dx1 - dx0 && sy1 - sy0 == dy1 - dy0 && sx1 > sx0 && sy1 > sy0;
    if (same) {
        VkImageCopy c{};
        c.srcSubresource = {aspectOf(*s.im), s.level, s.layer, 1};
        c.dstSubresource = {aspectOf(*d.im), d.level, d.layer, 1};
        c.srcOffset = {sx0, sy0, 0}, c.dstOffset = {dx0, dy0, 0};
        c.extent = {uint32_t(sx1 - sx0), uint32_t(sy1 - sy0), 1};
        vkCmdCopyImage(g->cmd, s.im->img, VK_IMAGE_LAYOUT_GENERAL, d.im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    } else {
        VkImageBlit b{};
        b.srcSubresource = {aspectOf(*s.im), s.level, s.layer, 1};
        b.dstSubresource = {aspectOf(*d.im), d.level, d.layer, 1};
        b.srcOffsets[0] = {sx0, sy0, 0}, b.srcOffsets[1] = {sx1, sy1, 1};
        b.dstOffsets[0] = {dx0, dy0, 0}, b.dstOffsets[1] = {dx1, dy1, 1};
        vkCmdBlitImage(g->cmd, s.im->img, VK_IMAGE_LAYOUT_GENERAL, d.im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b,
                       linear && !s.im->depth && !s.im->integer ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    }
    g->unsynced = true;
}
void APIENTRY v_glBlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield mask, GLenum filter) {
    ALIVE;
    std::vector<Target> color;
    Target depth;
    drawTargets(g->drawFbo, color, depth);
    if (mask & GL_COLOR_BUFFER_BIT) {
        const Target s = readTarget(false);
        for (const Target& d : color)
            if (d.im) copyRegion(s, d, sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, filter == GL_LINEAR);
    }
    if (mask & GL_DEPTH_BUFFER_BIT) copyRegion(readTarget(true), depth, sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, false);
}
void APIENTRY v_glCopyTexSubImage2D(GLenum target, GLint level, GLint xo, GLint yo, GLint x, GLint y, GLsizei w, GLsizei h) {
    ALIVE;
    Texture* t = boundTexture(target);
    if (!t || !t->im) return;
    copyRegion(readTarget(false), {t->im, uint32_t(level), 0}, x, y, x + w, y + h, xo, yo, xo + w, yo + h, false);
}
void APIENTRY v_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void* out) {
    ALIVE;
    const Target s = readTarget(format == GL_DEPTH_COMPONENT);
    if (!s.im || w <= 0 || h <= 0) return;
    const FormatInfo fi{s.im->fmt, 4, s.im->depth ? 4 : (s.im->fmt == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4), 'u'};
    const VkDeviceSize size = VkDeviceSize(w) * VkDeviceSize(h) * VkDeviceSize(fi.bytes);
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size, bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO, ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VkBuffer buf;
    VmaAllocation mem;
    VmaAllocationInfo info{};
    VK(vmaCreateBuffer(g->vma, &bi, &ai, &buf, &mem, &info));
    sync();
    VkBufferImageCopy c{};
    c.imageSubresource = {aspectOf(*s.im), s.level, s.layer, 1};
    c.imageOffset = {x, y, 0}, c.imageExtent = {uint32_t(w), uint32_t(h), 1};
    vkCmdCopyImageToBuffer(g->cmd, s.im->img, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &c);
    g->unsynced = true;
    flushAndWait();
    vmaInvalidateAllocation(g->vma, mem, 0, VK_WHOLE_SIZE);
    const auto* src = static_cast<const uint8_t*>(info.pMappedData);
    const int oc = compsOf(format);
    const size_t row = (size_t(w) * size_t(oc) + size_t(g->packAlign) - 1) / size_t(g->packAlign) * size_t(g->packAlign);
    auto* dst = static_cast<uint8_t*>(out);
    for (int r = 0; r < h; ++r)
        for (int px = 0; px < w; ++px) {
            const uint8_t* s4 = src + (size_t(r) * size_t(w) + size_t(px)) * 4;
            uint8_t* o = dst + size_t(r) * row + size_t(px) * size_t(oc);
            if (type == GL_UNSIGNED_BYTE && fi.bytes == 4)
                for (int k = 0; k < oc; ++k) o[k] = s4[k];
        }
    vmaDestroyBuffer(g->vma, buf, mem);
}

// ---- queries (the GPU's clock)

uint32_t slotOf(GLuint q) {
    auto it = g->querySlot.find(q);
    if (it != g->querySlot.end()) return it->second;
    const uint32_t s = (g->nextSlot++ % (QUERIES / 2)) * 2;
    g->querySlot[q] = s;
    return s;
}
void APIENTRY v_glGenQueries(GLsizei n, GLuint* out) { ALIVE; for (GLsizei i = 0; i < n; ++i) out[i] = newName(), g->queries[out[i]]; }
void stamp(uint32_t slot) {
    vkResetQueryPool(g->dev, g->queryPool, slot, 1);
    vkCmdWriteTimestamp2(g->cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, g->queryPool, slot);
}
void APIENTRY v_glQueryCounter(GLuint q, GLenum) {
    ALIVE;
    Query& qq = g->queries[q];
    qq.elapsed = false, qq.used = true;
    stamp(slotOf(q));
}
void APIENTRY v_glBeginQuery(GLenum, GLuint q) {
    ALIVE;
    Query& qq = g->queries[q];
    qq.elapsed = true, qq.used = true;
    g->activeElapsed = q;
    stamp(slotOf(q));
}
void APIENTRY v_glEndQuery(GLenum) {
    ALIVE;
    if (g->activeElapsed) stamp(slotOf(g->activeElapsed) + 1);
    g->activeElapsed = 0;
}
void APIENTRY v_glGetQueryObjectui64v(GLuint q, GLenum pname, GLuint64* v) {
    ALIVE;
    *v = 0;
    const Query& qq = g->queries[q];
    if (!qq.used) return;
    const uint32_t s = slotOf(q);
    uint64_t t[2] = {0, 0};
    const VkResult r = vkGetQueryPoolResults(g->dev, g->queryPool, s, qq.elapsed ? 2 : 1, sizeof(t), t, 8, VK_QUERY_RESULT_64_BIT);
    if (pname == GL_QUERY_RESULT_AVAILABLE) { *v = r == VK_SUCCESS; return; }
    if (r != VK_SUCCESS) return;
    const double period = double(g->props.limits.timestampPeriod);
    *v = qq.elapsed ? GLuint64(double(t[1] - t[0]) * period) : GLuint64(double(t[0]) * period);
}

// ---- what is asked of it

GLenum APIENTRY v_glGetError() { return GL_NO_ERROR; }
const GLubyte* APIENTRY v_glGetString(GLenum name) {
    static std::string s;
    if (!g) return reinterpret_cast<const GLubyte*>("");
    switch (name) {
    case GL_VENDOR: s = "Vulkan"; break;
    case GL_RENDERER: s = g->name; break;
    case GL_VERSION: {
        const uint32_t v = g->props.apiVersion;
        s = "Vulkan " + std::to_string(VK_API_VERSION_MAJOR(v)) + "." + std::to_string(VK_API_VERSION_MINOR(v)) + "." +
            std::to_string(VK_API_VERSION_PATCH(v));
        break;
    }
    case GL_SHADING_LANGUAGE_VERSION: s = "4.50 (SPIR-V, through glslang)"; break;
    default: s.clear();
    }
    return reinterpret_cast<const GLubyte*>(s.c_str());
}
const GLubyte* APIENTRY v_glGetStringi(GLenum, GLuint) { return reinterpret_cast<const GLubyte*>(""); }
void APIENTRY v_glGetIntegerv(GLenum pname, GLint* v) {
    ALIVE;
    switch (pname) {
    case GL_VIEWPORT: std::memcpy(v, g->viewport, sizeof(g->viewport)); break;
    case GL_FRAMEBUFFER_BINDING: *v = GLint(g->drawFbo); break;
    case GL_READ_FRAMEBUFFER_BINDING: *v = GLint(g->readFbo); break;
    case GL_MAX_ARRAY_TEXTURE_LAYERS: *v = GLint(g->props.limits.maxImageArrayLayers); break;
    case GL_MAX_TEXTURE_SIZE: *v = GLint(g->props.limits.maxImageDimension2D); break;
    case GL_MAX_TEXTURE_IMAGE_UNITS: *v = UNITS; break;
    case GL_NUM_EXTENSIONS: *v = 0; break;
    case GL_CURRENT_PROGRAM: *v = GLint(g->program); break;
    default: *v = 0;
    }
}
void APIENTRY v_glGetFloatv(GLenum pname, GLfloat* v) {
    ALIVE;
    if (pname == GL_MAX_TEXTURE_MAX_ANISOTROPY) *v = g->anisotropy ? g->props.limits.maxSamplerAnisotropy : 1.0f;
    else *v = 0;
}

void install() {
    gbgl_glActiveTexture = v_glActiveTexture;
    gbgl_glAttachShader = v_glAttachShader;
    gbgl_glBeginQuery = v_glBeginQuery;
    gbgl_glBindBuffer = v_glBindBuffer;
    gbgl_glBindFramebuffer = v_glBindFramebuffer;
    gbgl_glBindRenderbuffer = v_glBindRenderbuffer;
    gbgl_glBindSampler = v_glBindSampler;
    gbgl_glBindTexture = v_glBindTexture;
    gbgl_glBindVertexArray = v_glBindVertexArray;
    gbgl_glBlendFunc = v_glBlendFunc;
    gbgl_glBlendFuncSeparate = v_glBlendFuncSeparate;
    gbgl_glBlitFramebuffer = v_glBlitFramebuffer;
    gbgl_glBufferData = v_glBufferData;
    gbgl_glBufferSubData = v_glBufferSubData;
    gbgl_glClear = v_glClear;
    gbgl_glClearBufferfv = v_glClearBufferfv;
    gbgl_glClearColor = v_glClearColor;
    gbgl_glCompileShader = v_glCompileShader;
    gbgl_glCopyTexSubImage2D = v_glCopyTexSubImage2D;
    gbgl_glCreateProgram = v_glCreateProgram;
    gbgl_glCreateShader = v_glCreateShader;
    gbgl_glCullFace = v_glCullFace;
    gbgl_glDeleteBuffers = v_glDeleteBuffers;
    gbgl_glDeleteFramebuffers = v_glDeleteFramebuffers;
    gbgl_glDeleteProgram = v_glDeleteProgram;
    gbgl_glDeleteRenderbuffers = v_glDeleteRenderbuffers;
    gbgl_glDeleteShader = v_glDeleteShader;
    gbgl_glDeleteTextures = v_glDeleteTextures;
    gbgl_glDeleteVertexArrays = v_glDeleteVertexArrays;
    gbgl_glDepthFunc = v_glDepthFunc;
    gbgl_glDepthMask = v_glDepthMask;
    gbgl_glDepthRange = v_glDepthRange;
    gbgl_glDisable = v_glDisable;
    gbgl_glDrawArrays = v_glDrawArrays;
    gbgl_glDrawBuffer = v_glDrawBuffer;
    gbgl_glDrawBuffers = v_glDrawBuffers;
    gbgl_glDrawElements = v_glDrawElements;
    gbgl_glEnable = v_glEnable;
    gbgl_glEnableVertexAttribArray = v_glEnableVertexAttribArray;
    gbgl_glEndQuery = v_glEndQuery;
    gbgl_glFramebufferRenderbuffer = v_glFramebufferRenderbuffer;
    gbgl_glFramebufferTexture2D = v_glFramebufferTexture2D;
    gbgl_glFrontFace = v_glFrontFace;
    gbgl_glGenBuffers = v_glGenBuffers;
    gbgl_glGenFramebuffers = v_glGenFramebuffers;
    gbgl_glGenQueries = v_glGenQueries;
    gbgl_glGenRenderbuffers = v_glGenRenderbuffers;
    gbgl_glGenSamplers = v_glGenSamplers;
    gbgl_glGenTextures = v_glGenTextures;
    gbgl_glGenVertexArrays = v_glGenVertexArrays;
    gbgl_glGenerateMipmap = v_glGenerateMipmap;
    gbgl_glGetError = v_glGetError;
    gbgl_glGetFloatv = v_glGetFloatv;
    gbgl_glGetIntegerv = v_glGetIntegerv;
    gbgl_glGetProgramInfoLog = v_glGetProgramInfoLog;
    gbgl_glGetProgramiv = v_glGetProgramiv;
    gbgl_glGetQueryObjectui64v = v_glGetQueryObjectui64v;
    gbgl_glGetShaderInfoLog = v_glGetShaderInfoLog;
    gbgl_glGetShaderiv = v_glGetShaderiv;
    gbgl_glGetString = v_glGetString;
    gbgl_glGetStringi = v_glGetStringi;
    gbgl_glGetUniformLocation = v_glGetUniformLocation;
    gbgl_glIsEnabled = v_glIsEnabled;
    gbgl_glLinkProgram = v_glLinkProgram;
    gbgl_glPixelStorei = v_glPixelStorei;
    gbgl_glPolygonOffset = v_glPolygonOffset;
    gbgl_glQueryCounter = v_glQueryCounter;
    gbgl_glReadBuffer = v_glReadBuffer;
    gbgl_glReadPixels = v_glReadPixels;
    gbgl_glRenderbufferStorage = v_glRenderbufferStorage;
    gbgl_glSamplerParameterf = v_glSamplerParameterf;
    gbgl_glSamplerParameteri = v_glSamplerParameteri;
    gbgl_glShaderSource = v_glShaderSource;
    gbgl_glTexImage2D = v_glTexImage2D;
    gbgl_glTexImage3D = v_glTexImage3D;
    gbgl_glTexParameterf = v_glTexParameterf;
    gbgl_glTexParameterfv = v_glTexParameterfv;
    gbgl_glTexParameteri = v_glTexParameteri;
    gbgl_glTexSubImage2D = v_glTexSubImage2D;
    gbgl_glTexSubImage3D = v_glTexSubImage3D;
    gbgl_glUniform1f = v_glUniform1f;
    gbgl_glUniform1fv = v_glUniform1fv;
    gbgl_glUniform1i = v_glUniform1i;
    gbgl_glUniform2f = v_glUniform2f;
    gbgl_glUniform3f = v_glUniform3f;
    gbgl_glUniform3fv = v_glUniform3fv;
    gbgl_glUniform3i = v_glUniform3i;
    gbgl_glUniform4f = v_glUniform4f;
    gbgl_glUniformMatrix3fv = v_glUniformMatrix3fv;
    gbgl_glUniformMatrix4fv = v_glUniformMatrix4fv;
    gbgl_glUseProgram = v_glUseProgram;
    gbgl_glVertexAttribIPointer = v_glVertexAttribIPointer;
    gbgl_glVertexAttribPointer = v_glVertexAttribPointer;
    gbgl_glViewport = v_glViewport;
    gbgl_glScissor = v_glScissor;
    gbgl_glClearDepth = v_glClearDepth;
    gbgl_glColorMask = v_glColorMask;
}

VKAPI_ATTR VkBool32 VKAPI_CALL onMessage(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT,
                                         const VkDebugUtilsMessengerCallbackDataEXT* d, void*) {
    if (sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        static int shown = 0;
        if (shown++ < 200) std::fprintf(stderr, "Vulkan validation: %s\n", d->pMessage);
    }
    return VK_FALSE;
}

std::shared_ptr<Store> defaultsStore() {
    const float f[4] = {0, 0, 0, 1};
    const int32_t i[4] = {0, 0, 0, 1};
    uint8_t data[32];
    std::memcpy(data, f, 16), std::memcpy(data + 16, i, 16);
    return makeStore(32, data);
}

std::string pipelineCachePath() {
    const char* xdg = std::getenv("XDG_CACHE_HOME");
    const char* home = std::getenv("HOME");
    return (xdg && *xdg ? std::string(xdg) : std::string(home ? home : "/tmp") + "/.cache") + "/spatia/vulkan_pipelines.bin";
}

#ifdef SPATIA_DLSS
// NGX: started with the device; its DLSS library (libnvidia-ngx-dlss.so) beside the game's executable
void ngxStart() {
    auto& d = g->dlss;
    std::error_code ec;
    const std::filesystem::path exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    const std::string exeDir = ec ? std::string(".") : exe.parent_path().string();
    const char* xdg = std::getenv("XDG_CACHE_HOME");
    const char* home = std::getenv("HOME");
    const std::string data = (xdg && *xdg ? std::string(xdg) : std::string(home ? home : "/tmp") + "/.cache") + "/spatia/ngx";
    std::filesystem::create_directories(data, ec);
    static std::wstring wdata, wexe;
    wdata.assign(data.begin(), data.end()), wexe.assign(exeDir.begin(), exeDir.end());
    static const wchar_t* paths[1];
    paths[0] = wexe.c_str();
    NVSDK_NGX_FeatureCommonInfo info{};
    info.PathListInfo.Path = paths, info.PathListInfo.Length = 1;
    info.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_OFF;
    NVSDK_NGX_Result r = NVSDK_NGX_VULKAN_Init_with_ProjectID("5c7e3a1b-9f2d-4e8a-b6c4-0d1e2f3a4b5c", NVSDK_NGX_ENGINE_TYPE_CUSTOM, SPATIA_VERSION,
                                                              wdata.c_str(), g->inst, g->phys, g->dev, vkGetInstanceProcAddr, vkGetDeviceProcAddr,
                                                              &info);
    char hex[16];
    if (NVSDK_NGX_FAILED(r)) {
        std::snprintf(hex, sizeof(hex), "0x%08x", unsigned(r));
        d.why = std::string("NGX would not start (") + hex + "; not an NVIDIA RTX GPU or driver?)";
        return;
    }
    r = NVSDK_NGX_VULKAN_GetCapabilityParameters(&d.caps);
    if (NVSDK_NGX_FAILED(r) || !d.caps) { d.why = "NGX has no capability parameters"; return; }
    int avail = 0, driver = 0;
    NVSDK_NGX_Parameter_GetI(d.caps, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &driver);
    if (driver) { d.why = "the NVIDIA driver is too old for DLSS"; return; }
    r = NVSDK_NGX_Parameter_GetI(d.caps, NVSDK_NGX_Parameter_SuperSampling_Available, &avail);
    if (NVSDK_NGX_FAILED(r) || !avail) {
        int init = 0;
        NVSDK_NGX_Parameter_GetI(d.caps, NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &init);
        std::snprintf(hex, sizeof(hex), "0x%08x", unsigned(init));
        d.why = std::string("not available here (") + hex + ": libnvidia-ngx-dlss.so beside the game? an RTX GPU?)";
        return;
    }
    d.ok = true, d.why = "ready";
}

NVSDK_NGX_PerfQuality_Value qualityOf(int mode) {
    switch (mode) {
    case 0: return NVSDK_NGX_PerfQuality_Value_DLAA;
    case 1: return NVSDK_NGX_PerfQuality_Value_MaxQuality;
    case 2: return NVSDK_NGX_PerfQuality_Value_Balanced;
    case 3: return NVSDK_NGX_PerfQuality_Value_MaxPerf;
    default: return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
    }
}

NVSDK_NGX_Resource_VK resourceOf(const Image& im, bool write) {
    const VkImageSubresourceRange range{aspectOf(im), 0, 1, 0, 1};
    return NVSDK_NGX_Create_ImageView_Resource_VK(attView(const_cast<Image&>(im), 0, 0), im.img, range, im.fmt, im.w, im.h, write);
}
#endif

}   // namespace

// ---------------------------------------------------------------- DLSS

void dlssLight(bool on) {
#ifdef SPATIA_DLSS
    if (g) g->dlss.light = on;
#else
    (void)on;
#endif
}

bool dlssAvailable() {
#ifdef SPATIA_DLSS
    return active() && g->dlss.ok && (!g->dlss.failed || std::chrono::steady_clock::now() >= g->dlss.retry);
#else
    return false;
#endif
}

std::string dlssStatus() {
#ifdef SPATIA_DLSS
    return g ? g->dlss.why : "Vulkan is off";
#else
    return "not in this build";
#endif
}

bool dlssRenderSize(int mode, int outW, int outH, int& w, int& h) {
    w = outW, h = outH;
#ifdef SPATIA_DLSS
    if (!dlssAvailable()) return false;
    if (mode == 0) return true;   // (DLAA: the window's own size)
    unsigned ow = 0, oh = 0, mxw, mxh, mnw, mnh;
    float sharp = 0;
    const NVSDK_NGX_Result r = NGX_DLSS_GET_OPTIMAL_SETTINGS(g->dlss.caps, unsigned(outW), unsigned(outH), qualityOf(mode), &ow, &oh, &mxw, &mxh,
                                                             &mnw, &mnh, &sharp);
    if (NVSDK_NGX_FAILED(r) || !ow || !oh) return false;
    w = int(ow), h = int(oh);
    return true;
#else
    (void)mode;
    return false;
#endif
}

bool dlssEvaluate(unsigned color, unsigned depth, unsigned motion, unsigned output, int mode, float jitterX, float jitterY, bool reset, int view) {
#ifdef SPATIA_DLSS
    if (!dlssAvailable()) return false;
    auto img = [](unsigned name) -> std::shared_ptr<Image> {
        auto it = g->textures.find(name);
        return it == g->textures.end() ? nullptr : it->second.im;
    };
    const auto c = img(color), d = img(depth), m = img(motion), o = img(output);
    if (!c || !d || !m || !o) return false;
    auto& all = g->dlss;
    auto& s = all.views[view == 1 ? 1 : 0];
    sync();
    if (!s.handle || s.mode != mode || s.light != all.light || s.inW != c->w || s.inH != c->h || s.outW != o->w || s.outH != o->h) {
        if (s.handle) {   // (another size or mode: made again, once the GPU is done with it)
            showDrain();
            vkDeviceWaitIdle(g->dev);
            NVSDK_NGX_VULKAN_ReleaseFeature(s.handle);
            s.handle = nullptr;
        }
        NVSDK_NGX_DLSS_Create_Params cp{};
        cp.Feature.InWidth = c->w, cp.Feature.InHeight = c->h, cp.Feature.InTargetWidth = o->w, cp.Feature.InTargetHeight = o->h;
        cp.Feature.InPerfQualityValue = qualityOf(mode);
        cp.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
        {   // (which of its models: its own choice, or the light one)
            static const int forced = std::getenv("SPATIA_DLSS_PRESET") ? std::atoi(std::getenv("SPATIA_DLSS_PRESET")) : -1;   // (dev aid)
            const unsigned preset = forced >= 0 ? unsigned(forced) : !all.light ? 0u : unsigned(mode == 0 || mode == 4 ? NVSDK_NGX_DLSS_Hint_Render_Preset_F : NVSDK_NGX_DLSS_Hint_Render_Preset_E);
            for (const char* k : {NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
                                  NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
                                  NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance})
                NVSDK_NGX_Parameter_SetUI(all.caps, k, preset);
        }
        const NVSDK_NGX_Result r = NGX_VULKAN_CREATE_DLSS_EXT(g->cmd, 1, 1, &s.handle, all.caps, &cp);
        if (NVSDK_NGX_FAILED(r) || !s.handle) {
            char hex[16];
            std::snprintf(hex, sizeof(hex), "0x%08x", unsigned(r));
            // (mostly the graphics card's memory, full just now: tried again in a while, TAA till then)
            all.why = std::string("could not start, the graphics card's memory may be full (") + hex + "); tried again every few seconds";
            all.failed = true, all.retry = std::chrono::steady_clock::now() + std::chrono::seconds(8);
            s.handle = nullptr;
            if (!all.said) std::cerr << "DLSS: " << all.why << "\n", all.said = true;
            resetTracking();
            return false;
        }
        if (all.failed) all.failed = false, all.why = "ready", std::cerr << "DLSS: started\n";
        s.mode = mode, s.light = all.light, s.inW = c->w, s.inH = c->h, s.outW = o->w, s.outH = o->h;
        reset = true;
    }
    NVSDK_NGX_Resource_VK rc = resourceOf(*c, false), rd = resourceOf(*d, false), rm = resourceOf(*m, false), ro = resourceOf(*o, true);
    NVSDK_NGX_VK_DLSS_Eval_Params ep{};
    ep.Feature.pInColor = &rc, ep.Feature.pInOutput = &ro;
    ep.pInDepth = &rd, ep.pInMotionVectors = &rm;
    ep.InJitterOffsetX = jitterX, ep.InJitterOffsetY = jitterY;
    ep.InRenderSubrectDimensions = {c->w, c->h};
    ep.InReset = reset ? 1 : 0;
    ep.InMVScaleX = 1.0f, ep.InMVScaleY = 1.0f;
    const NVSDK_NGX_Result r = NGX_VULKAN_EVALUATE_DLSS_EXT(g->cmd, s.handle, all.caps, &ep);
    resetTracking();   // (NGX bound its own pipeline and descriptors)
    g->unsynced = true;
    if (NVSDK_NGX_FAILED(r)) {
        static int said = 0;
        if (said++ < 5) std::fprintf(stderr, "DLSS: evaluate failed (0x%08x)\n", unsigned(r));
        return false;
    }
    return true;
#else
    (void)color, (void)depth, (void)motion, (void)output, (void)mode, (void)jitterX, (void)jitterY, (void)reset, (void)view;
    return false;
#endif
}

// ---------------------------------------------------------------- starting, the frame, stopping

bool init(GLFWwindow* window, bool vsync, std::string& error, const XrHooks* xr) {
    if (!glfwVulkanSupported()) { error = "no Vulkan loader or driver found"; return false; }
    auto ctx = std::make_unique<Ctx>();
    g = ctx.get();
    auto fail = [&](const std::string& why) {
        error = why;
        if (g->dev) vkDestroyDevice(g->dev, nullptr);
        if (g->surface) vkDestroySurfaceKHR(g->inst, g->surface, nullptr);
        if (g->inst) vkDestroyInstance(g->inst, nullptr);
        g = nullptr;
        return false;
    };
    g->win = window, g->vsync = vsync;
    const bool validate = std::getenv("SPATIA_VK_VALIDATION") != nullptr;

    // the instance
    uint32_t n = 0;
    const char** wanted = glfwGetRequiredInstanceExtensions(&n);
    std::vector<const char*> exts(wanted, wanted + n);
    if (validate) exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
#ifdef SPATIA_DLSS
    unsigned ngxInstN = 0, ngxDevN = 0;
    const char** ngxInst = nullptr;
    const char** ngxDev = nullptr;
    NVSDK_NGX_VULKAN_RequiredExtensions(&ngxInstN, &ngxInst, &ngxDevN, &ngxDev);
    {   // (those the loader has)
        uint32_t m = 0;
        vkEnumerateInstanceExtensionProperties(nullptr, &m, nullptr);
        std::vector<VkExtensionProperties> have(m);
        vkEnumerateInstanceExtensionProperties(nullptr, &m, have.data());
        for (unsigned i = 0; i < ngxInstN; ++i) {
            const bool there = std::any_of(have.begin(), have.end(), [&](const VkExtensionProperties& h) { return std::strcmp(h.extensionName, ngxInst[i]) == 0; });
            const bool dup = std::any_of(exts.begin(), exts.end(), [&](const char* e) { return std::strcmp(e, ngxInst[i]) == 0; });
            if (there && !dup) exts.push_back(ngxInst[i]);
        }
    }
#endif
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Spatia", app.pEngineName = "Spatia", app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = uint32_t(exts.size()), ici.ppEnabledExtensionNames = exts.data();
    const char* layer = "VK_LAYER_KHRONOS_validation";
    if (validate) ici.enabledLayerCount = 1, ici.ppEnabledLayerNames = &layer;
    if (xr) {   // (OpenXR makes it, with what the headset's runtime needs added)
        void* inst = nullptr;
        if (xr->createInstance(&ici, &inst) != VK_SUCCESS || !inst) return fail("OpenXR could not make a Vulkan 1.3 instance");
        g->inst = static_cast<VkInstance>(inst);
    } else if (vkCreateInstance(&ici, nullptr, &g->inst) != VK_SUCCESS) return fail("could not make a Vulkan 1.3 instance");
    if (validate) {
        auto make = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(g->inst, "vkCreateDebugUtilsMessengerEXT"));
        VkDebugUtilsMessengerCreateInfoEXT mi{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
        mi.pfnUserCallback = onMessage;
        if (make) make(g->inst, &mi, nullptr, &g->messenger);
    }
    if (glfwCreateWindowSurface(g->inst, window, nullptr, &g->surface) != VK_SUCCESS) return fail("could not make the window's surface");

    // the device: one that can draw onto the window, Vulkan 1.3, with what we need; the discrete one first
    vkEnumeratePhysicalDevices(g->inst, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n);
    vkEnumeratePhysicalDevices(g->inst, &n, devs.data());
    if (xr) {   // (the one the headset is on, only)
        VkPhysicalDevice want = static_cast<VkPhysicalDevice>(xr->physicalDevice(g->inst));
        if (!want) return fail("OpenXR named no GPU for the headset");
        devs.assign(1, want);
    }
    const char* need[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME};
    int best = -1;
    std::string why = "no GPU with Vulkan 1.3";
    for (size_t i = 0; i < devs.size(); ++i) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(devs[i], &p);
        if (p.apiVersion < VK_API_VERSION_1_3) continue;
        uint32_t m = 0;
        vkEnumerateDeviceExtensionProperties(devs[i], nullptr, &m, nullptr);
        std::vector<VkExtensionProperties> have(m);
        vkEnumerateDeviceExtensionProperties(devs[i], nullptr, &m, have.data());
        bool ok = true;
        for (const char* e : need)
            if (std::none_of(have.begin(), have.end(), [&](const VkExtensionProperties& h) { return std::strcmp(h.extensionName, e) == 0; }))
                ok = false, why = std::string(p.deviceName) + " has no " + e;
        uint32_t qn = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qn);
        vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &qn, qs.data());
        int fam = -1;
        for (uint32_t q = 0; q < qn; ++q) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(devs[i], q, g->surface, &present);
            if ((qs[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) { fam = int(q); break; }
        }
        if (!ok || fam < 0) continue;
        if (best < 0 || p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) best = int(i), g->family = uint32_t(fam);
        if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) break;
    }
    if (best < 0) return fail(why);
    g->phys = devs[size_t(best)];
    vkGetPhysicalDeviceProperties(g->phys, &g->props);
    g->name = g->props.deviceName;

    VkPhysicalDeviceFeatures have{};
    vkGetPhysicalDeviceFeatures(g->phys, &have);
    std::vector<const char*> exts2(std::begin(need), std::end(need));
    bool layouts = false;   // (VK_EXT_vertex_input_dynamic_state: not every device has it; then a pipeline for each layout)
    bool unified = false;   // (VK_KHR_unified_image_layouts: GENERAL as fast as the layouts made for each use)
    bool rates = false;     // (VK_KHR_fragment_shading_rate: Handles::shadingRate)
    bool budget = false;    // (VK_EXT_memory_budget: how much of the GPU's memory the system gives us, and we use)
    {
        uint32_t m = 0;
        vkEnumerateDeviceExtensionProperties(g->phys, nullptr, &m, nullptr);
        std::vector<VkExtensionProperties> ext(m);
        vkEnumerateDeviceExtensionProperties(g->phys, nullptr, &m, ext.data());
        for (const auto& e : ext) {
            if (std::strcmp(e.extensionName, VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME) == 0) unified = true;
            if (std::strcmp(e.extensionName, VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME) == 0) layouts = !std::getenv("SPATIA_NO_VERTEX_INPUT");
            if (std::strcmp(e.extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) == 0) budget = true;
            if (std::strcmp(e.extensionName, VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME) == 0) rates = true;
        }
    }
    if (layouts) exts2.push_back(VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME);
    if (unified) exts2.push_back(VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME);
    if (budget) exts2.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    // ray tracing, if it has all it takes
    VkPhysicalDeviceAccelerationStructureFeaturesKHR asf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceRayQueryFeaturesKHR rqf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    if (!std::getenv("SPATIA_NO_RT")) {
        const char* rtExts[] = {VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
        uint32_t m = 0;
        vkEnumerateDeviceExtensionProperties(g->phys, nullptr, &m, nullptr);
        std::vector<VkExtensionProperties> ext(m);
        vkEnumerateDeviceExtensionProperties(g->phys, nullptr, &m, ext.data());
        bool all = true;
        for (const char* e : rtExts)
            all = all && std::any_of(ext.begin(), ext.end(), [&](const VkExtensionProperties& h) { return std::strcmp(h.extensionName, e) == 0; });
        if (all) {
            VkPhysicalDeviceVulkan12Features q12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
            rqf.pNext = &asf, asf.pNext = &q12;
            VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            q.pNext = &rqf;
            vkGetPhysicalDeviceFeatures2(g->phys, &q);
            g->rt = asf.accelerationStructure && rqf.rayQuery && q12.bufferDeviceAddress;
            asf.pNext = rqf.pNext = nullptr;
        }
        if (g->rt) exts2.insert(exts2.end(), std::begin(rtExts), std::end(rtExts));
    }
#ifdef SPATIA_DLSS
    {   // (the device extensions NGX wants, those it has)
        uint32_t m = 0;
        vkEnumerateDeviceExtensionProperties(g->phys, nullptr, &m, nullptr);
        std::vector<VkExtensionProperties> ext(m);
        vkEnumerateDeviceExtensionProperties(g->phys, nullptr, &m, ext.data());
        for (unsigned i = 0; i < ngxDevN; ++i) {
            const bool there = std::any_of(ext.begin(), ext.end(), [&](const VkExtensionProperties& h) { return std::strcmp(h.extensionName, ngxDev[i]) == 0; });
            const bool dup = std::any_of(exts2.begin(), exts2.end(), [&](const char* e) { return std::strcmp(e, ngxDev[i]) == 0; });
            if (there && !dup) exts2.push_back(ngxDev[i]);
        }
    }
#endif
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    f2.features.dualSrcBlend = g->dualSrc = have.dualSrcBlend;
    f2.features.samplerAnisotropy = g->anisotropy = have.samplerAnisotropy;
    f2.features.textureCompressionBC = g->blocks = have.textureCompressionBC;
    f2.features.shaderClipDistance = g->clipDistance = have.shaderClipDistance;
    f2.features.largePoints = have.largePoints;
    f2.features.independentBlend = have.independentBlend;
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    f12.hostQueryReset = VK_TRUE;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.dynamicRendering = VK_TRUE, f13.synchronization2 = VK_TRUE;
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT eds{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT};
    eds.extendedDynamicState = VK_TRUE;
    VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT vids{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT};
    vids.vertexInputDynamicState = VK_TRUE;
    VkPhysicalDeviceDepthClipControlFeaturesEXT dcc{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT};
    dcc.depthClipControl = VK_TRUE;
    VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR uil{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR};
    uil.unifiedImageLayouts = VK_TRUE;
    f2.pNext = &f12, f12.pNext = &f13, f13.pNext = &dcc;
    if (layouts) f13.pNext = &vids, vids.pNext = &dcc;
    if (unified) dcc.pNext = &uil;
    if (g->rt) {
        f12.bufferDeviceAddress = VK_TRUE;
        f2.features.shaderInt64 = have.shaderInt64;
        asf = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
        asf.accelerationStructure = VK_TRUE;
        rqf = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
        rqf.rayQuery = VK_TRUE;
        rqf.pNext = &asf, asf.pNext = f2.pNext, f2.pNext = &rqf;
    }
    VkPhysicalDeviceFragmentShadingRateFeaturesKHR fsr{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR};
    if (rates) {
        VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        q.pNext = &fsr;
        vkGetPhysicalDeviceFeatures2(g->phys, &q);
        g->shadingRate = fsr.pipelineFragmentShadingRate && fsr.attachmentFragmentShadingRate;
        if (g->shadingRate) {
            fsr.primitiveFragmentShadingRate = VK_FALSE, fsr.pNext = f2.pNext, f2.pNext = &fsr;
            if (std::none_of(exts2.begin(), exts2.end(), [](const char* e) { return std::strcmp(e, VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME) == 0; }))
                exts2.push_back(VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME);
        }
    }
    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    uint32_t nFamilies = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g->phys, &nFamilies, nullptr);
    std::vector<VkQueueFamilyProperties> families(nFamilies);
    vkGetPhysicalDeviceQueueFamilyProperties(g->phys, &nFamilies, families.data());
    const bool twoQueues = families[g->family].queueCount >= 2;
    const float prios[2] = {prio, prio};
    qci.queueFamilyIndex = g->family, qci.queueCount = twoQueues ? 2 : 1, qci.pQueuePriorities = prios;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = &f2;
    dci.queueCreateInfoCount = 1, dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = uint32_t(exts2.size()), dci.ppEnabledExtensionNames = exts2.data();
    if (xr) {
        void* dev = nullptr;
        if (const int r = xr->createDevice(g->phys, &dci, &dev); r != VK_SUCCESS || !dev)
            return fail("OpenXR could not make the device (" + std::to_string(r) + ")");
        g->dev = static_cast<VkDevice>(dev);
    } else if (const VkResult r = vkCreateDevice(g->phys, &dci, nullptr, &g->dev); r != VK_SUCCESS)
        return fail("could not make the device (" + std::to_string(int(r)) + ")");
    vkGetDeviceQueue(g->dev, g->family, 0, &g->queue);
    if (twoQueues) vkGetDeviceQueue(g->dev, g->family, 1, &g->showQueue);   // (none: shown on the main thread, as it comes)
    g->pushDescriptors = reinterpret_cast<PFN_vkCmdPushDescriptorSetKHR>(vkGetDeviceProcAddr(g->dev, "vkCmdPushDescriptorSetKHR"));
    if (layouts) g->setVertexInput = reinterpret_cast<PFN_vkCmdSetVertexInputEXT>(vkGetDeviceProcAddr(g->dev, "vkCmdSetVertexInputEXT"));
    if (!g->pushDescriptors || (layouts && !g->setVertexInput)) return fail("the device's extensions have no functions");

    VmaAllocatorCreateInfo vci{};
    vci.physicalDevice = g->phys, vci.device = g->dev, vci.instance = g->inst, vci.vulkanApiVersion = VK_API_VERSION_1_3;
    if (budget) vci.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;   // (without it, VMA's own estimate)
    if (g->rt) vci.flags |= VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    VK(vmaCreateAllocator(&vci, &g->vma));
    // the pipelines made in sessions before: kept on disk, so this one doesn't stop to compile them again (the driver
    // checks the file is its own, for this GPU, and ignores it if not)
    VkPipelineCacheCreateInfo pcci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    std::vector<char> cached;
    {
        std::ifstream f(pipelineCachePath(), std::ios::binary);
        if (f) cached.assign(std::istreambuf_iterator<char>(f), {});
    }
    pcci.initialDataSize = cached.size(), pcci.pInitialData = cached.empty() ? nullptr : cached.data();
    if (vkCreatePipelineCache(g->dev, &pcci, nullptr, &g->cache) != VK_SUCCESS) {
        pcci.initialDataSize = 0, pcci.pInitialData = nullptr;
        VK(vkCreatePipelineCache(g->dev, &pcci, nullptr, &g->cache));
    }
    VkQueryPoolCreateInfo qpi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qpi.queryType = VK_QUERY_TYPE_TIMESTAMP, qpi.queryCount = QUERIES;
    VK(vkCreateQueryPool(g->dev, &qpi, nullptr, &g->queryPool));
    vkResetQueryPool(g->dev, g->queryPool, 0, QUERIES);

    for (Frame& f : g->frames) {
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.queueFamilyIndex = g->family;
        VK(vkCreateCommandPool(g->dev, &pci, nullptr, &f.pool));
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VK(vkCreateFence(g->dev, &fci, nullptr, &f.fence));
        VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VK(vkCreateSemaphore(g->dev, &sci, nullptr, &f.acquired));
        VK(vkCreateSemaphore(g->dev, &sci, nullptr, &f.drawn));
        pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        VK(vkCreateCommandPool(g->dev, &pci, nullptr, &f.showPool));
        pci.flags = 0;
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = f.showPool, cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, cai.commandBufferCount = 1;
        VK(vkAllocateCommandBuffers(g->dev, &cai, &f.showCmd));
    }
    makeSwapchain();
    if (g->showQueue) g->shower = std::thread(showerThread);
    g->alive = true;
    ctx.release();
    beginFrame();
    // the stand-ins
    g->dummy2D = makeImage(VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 1, 1);
    g->dummy2DUint = makeImage(VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8_UINT, 1, 1, 1, 1, 1);
    g->dummyArray = makeImage(VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 1, 1);
    g->dummy3D = makeImage(VK_IMAGE_TYPE_3D, VK_IMAGE_VIEW_TYPE_3D, VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 1, 1);
    g->dummy3DUint = makeImage(VK_IMAGE_TYPE_3D, VK_IMAGE_VIEW_TYPE_3D, VK_FORMAT_R8_UINT, 1, 1, 1, 1, 1);
    g->dummyCube = makeImage(VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_CUBE, VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 6, 1);
    g->defaults = defaultsStore();
    g->vaos[0];
    int fw = 0, fh = 0;
    glfwGetFramebufferSize(window, &fw, &fh);
    g->viewport[2] = std::max(1, fw), g->viewport[3] = std::max(1, fh);
    install();
#ifdef SPATIA_DLSS
    ngxStart();
    std::cout << "DLSS: " << g->dlss.why << "\n";
#endif
    rtStart();
    std::cout << "Ray tracing: " << (g->rt ? "yes" : "no") << "\n";
    std::cout << "Vulkan: " << g->name << " (" << VK_API_VERSION_MAJOR(g->props.apiVersion) << "." << VK_API_VERSION_MINOR(g->props.apiVersion)
              << ")" << (validate ? ", validated" : "") << "\n";
    return true;
}

bool active() { return g && g->alive; }
std::string deviceName() { return g ? g->name : ""; }

// ---------------------------------------------------------------- ray tracing

namespace {

std::shared_ptr<Store> rtBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool host) {
    auto s = std::make_shared<Store>();
    s->size = size;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = std::max<VkDeviceSize>(size, 16), bi.usage = usage;
    VmaAllocationCreateInfo ai{};
    ai.usage = host ? VMA_MEMORY_USAGE_AUTO : VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (host) ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    VK(vmaCreateBuffer(g->vma, &bi, &ai, &s->buf, &s->mem, &info));
    s->map = info.pMappedData;
    return s;
}

VkDeviceAddress rtAddressOf(VkBuffer b) {
    VkBufferDeviceAddressInfo ai{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    ai.buffer = b;
    return vkGetBufferDeviceAddress(g->dev, &ai);
}

std::shared_ptr<RtAs> rtMakeAs(VkAccelerationStructureTypeKHR type, VkDeviceSize size) {
    auto a = std::make_shared<RtAs>();
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size, bi.usage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    VK(vmaCreateBuffer(g->vma, &bi, &ai, &a->buf, &a->mem, nullptr));
    VkAccelerationStructureCreateInfoKHR ci{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
    ci.buffer = a->buf, ci.size = size, ci.type = type;
    VK(g->rtCreate(g->dev, &ci, nullptr, &a->as));
    VkAccelerationStructureDeviceAddressInfoKHR di{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
    di.accelerationStructure = a->as;
    a->addr = g->rtAddress(g->dev, &di);
    return a;
}

constexpr VkBufferUsageFlags RT_INPUT = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
constexpr VkBufferUsageFlags RT_SCRATCH = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

// records the building of f's scene of n instances (already in f.inst), f made big enough first (old = retired)
void rtRecordTlas(VkCommandBuffer c, RtFrame& f, uint32_t n, const std::function<void(const std::shared_ptr<void>&)>& old) {
    VkAccelerationStructureGeometryKHR geo{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    geo.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    geo.geometry.instances = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR};
    VkAccelerationStructureBuildGeometryInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    info.geometryCount = 1, info.pGeometries = &geo;
    if (!f.tlas || n > f.capacity) {
        const uint32_t cap = std::max<uint32_t>(std::max(n, f.capacity * 2), 256);
        VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        g->rtSizes(g->dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &cap, &sizes);
        if (f.tlas) old(f.tlas), old(f.scratch);
        f.tlas = rtMakeAs(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, sizes.accelerationStructureSize);
        f.scratch = rtBuffer(sizes.buildScratchSize + g->rtScratchAlign, RT_SCRATCH, false);
        f.capacity = cap;
    }
    geo.geometry.instances.data.deviceAddress = rtAddressOf(f.inst->buf);
    info.dstAccelerationStructure = f.tlas->as;
    info.scratchData.deviceAddress = (rtAddressOf(f.scratch->buf) + g->rtScratchAlign - 1) & ~(g->rtScratchAlign - 1);
    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = n;
    const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
    g->rtBuild(c, 1, &info, &ranges);
}

// (at the start: the functions, and the empty scene that's bound until there is one)
void rtStart() {
    setRayQuery(g->rt);
    if (!g->rt) return;
    g->rtCreate = reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(vkGetDeviceProcAddr(g->dev, "vkCreateAccelerationStructureKHR"));
    g->rtDestroy = reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(vkGetDeviceProcAddr(g->dev, "vkDestroyAccelerationStructureKHR"));
    g->rtSizes = reinterpret_cast<PFN_vkGetAccelerationStructureBuildSizesKHR>(vkGetDeviceProcAddr(g->dev, "vkGetAccelerationStructureBuildSizesKHR"));
    g->rtBuild = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(vkGetDeviceProcAddr(g->dev, "vkCmdBuildAccelerationStructuresKHR"));
    g->rtAddress = reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(vkGetDeviceProcAddr(g->dev, "vkGetAccelerationStructureDeviceAddressKHR"));
    VkPhysicalDeviceAccelerationStructurePropertiesKHR ap{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    p2.pNext = &ap;
    vkGetPhysicalDeviceProperties2(g->phys, &p2);
    g->rtScratchAlign = std::max<VkDeviceSize>(ap.minAccelerationStructureScratchOffsetAlignment, 1);
    // (submitted on its own, and waited for: before any frame)
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.queueFamilyIndex = g->family;
    VkCommandPool pool = VK_NULL_HANDLE;
    VK(vkCreateCommandPool(g->dev, &pci, nullptr, &pool));
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool, cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, cai.commandBufferCount = 1;
    VkCommandBuffer c = VK_NULL_HANDLE;
    VK(vkAllocateCommandBuffers(g->dev, &cai, &c));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK(vkBeginCommandBuffer(c, &bi));
    RtFrame& e = g->rtEmpty;
    e.inst = rtBuffer(sizeof(VkAccelerationStructureInstanceKHR), RT_INPUT, true);
    e.table = rtBuffer(16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
    rtRecordTlas(c, e, 0, [](const std::shared_ptr<void>&) {});
    VK(vkEndCommandBuffer(c));
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1, si.pCommandBuffers = &c;
    VK(vkQueueSubmit(g->queue, 1, &si, VK_NULL_HANDLE));
    VK(vkQueueWaitIdle(g->queue));
    vkDestroyCommandPool(g->dev, pool, nullptr);
    g->rtCur = e.tlas->as, g->rtCurTable = e.table->buf;
}

}   // namespace

bool rtAvailable() { return active() && g->rt; }

int rtMeshBuild(const float* solid, uint32_t solidQuads, const float* cut, const uint32_t* words, uint32_t cutQuads) {
    if (!rtAvailable() || (!solidQuads && !cutQuads)) return 0;
    sync();
    // the corners and the triangles' indices, for the build alone
    struct Part { const float* pos; uint32_t quads; VkDeviceSize posAt, idxAt; } parts[2] = {{solid, solidQuads, 0, 0}, {cut, cutQuads, 0, 0}};
    VkDeviceSize total = 0;
    for (Part& p : parts) {
        p.posAt = total, total += VkDeviceSize(p.quads) * 4 * 12;
        p.idxAt = total, total += VkDeviceSize(p.quads) * 6 * 4;
    }
    auto in = rtBuffer(total, RT_INPUT, true);
    const VkDeviceAddress inAddr = rtAddressOf(in->buf);
    VkAccelerationStructureGeometryKHR geos[2];
    uint32_t counts[2];
    VkAccelerationStructureBuildRangeInfoKHR ranges[2];
    uint32_t ng = 0;
    for (int k = 0; k < 2; ++k) {
        const Part& p = parts[k];
        if (!p.quads) continue;
        auto* base = static_cast<uint8_t*>(in->map);
        std::memcpy(base + p.posAt, p.pos, size_t(p.quads) * 4 * 12);
        auto* idx = reinterpret_cast<uint32_t*>(base + p.idxAt);
        for (uint32_t q = 0; q < p.quads; ++q) {
            const uint32_t b = q * 4;
            idx[q * 6] = b, idx[q * 6 + 1] = b + 1, idx[q * 6 + 2] = b + 2, idx[q * 6 + 3] = b, idx[q * 6 + 4] = b + 2, idx[q * 6 + 5] = b + 3;
        }
        VkAccelerationStructureGeometryKHR& ge = geos[ng];
        ge = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        ge.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        ge.flags = k == 0 ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
        ge.geometry.triangles = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR};
        ge.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        ge.geometry.triangles.vertexData.deviceAddress = inAddr + p.posAt;
        ge.geometry.triangles.vertexStride = 12;
        ge.geometry.triangles.maxVertex = p.quads * 4 - 1;
        ge.geometry.triangles.indexType = VK_INDEX_TYPE_UINT32;
        ge.geometry.triangles.indexData.deviceAddress = inAddr + p.idxAt;
        counts[ng] = p.quads * 2;
        ranges[ng] = {};
        ranges[ng].primitiveCount = p.quads * 2;
        ++ng;
    }
    VkAccelerationStructureBuildGeometryInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    info.geometryCount = ng, info.pGeometries = geos;
    VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    g->rtSizes(g->dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, counts, &sizes);
    auto mesh = std::make_shared<RtMesh>();
    mesh->as = rtMakeAs(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, sizes.accelerationStructureSize);
    auto scratch = rtBuffer(sizes.buildScratchSize + g->rtScratchAlign, RT_SCRATCH, false);
    info.dstAccelerationStructure = mesh->as->as;
    info.scratchData.deviceAddress = (rtAddressOf(scratch->buf) + g->rtScratchAlign - 1) & ~(g->rtScratchAlign - 1);
    const VkAccelerationStructureBuildRangeInfoKHR* pr = ranges;
    g->rtBuild(g->cmd, 1, &info, &pr);
    g->unsynced = true;
    {
        const size_t bytes = size_t(solidQuads + cutQuads) * 48;
        mesh->cut = rtBuffer(16 + bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, true);
        const uint32_t head[4] = {solidQuads, cutQuads, 0, 0};
        std::memcpy(mesh->cut->map, head, 16);
        std::memcpy(static_cast<uint8_t*>(mesh->cut->map) + 16, words, bytes);
        mesh->cutAddr = rtAddressOf(mesh->cut->buf);
    }
    retire(in), retire(scratch);
    const int name = g->rtNext++;
    g->rtMeshes[name] = std::move(mesh);
    return name;
}

void rtMeshFree(int name) {
    if (!rtAvailable() || !name) return;
    auto it = g->rtMeshes.find(name);
    if (it == g->rtMeshes.end()) return;
    retire(it->second);   // (the frames drawing with it finish first)
    g->rtMeshes.erase(it);
}

void rtScene(const RtInstance* instances, uint32_t count) {
    if (!rtAvailable()) return;
    sync();   // (the meshes built so far, before the scene made of them)
    RtFrame& f = frame().rt;
    if (!f.inst || f.inst->size < VkDeviceSize(count) * sizeof(VkAccelerationStructureInstanceKHR)) {
        const VkDeviceSize n = std::max<VkDeviceSize>(count * 2, 256);
        retire(f.inst), retire(f.table);
        f.inst = rtBuffer(n * sizeof(VkAccelerationStructureInstanceKHR), RT_INPUT, true);
        f.table = rtBuffer(n * 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
    }
    auto* out = static_cast<VkAccelerationStructureInstanceKHR*>(f.inst->map);
    auto* table = static_cast<uint64_t*>(f.table->map);
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i) {
        auto it = g->rtMeshes.find(instances[i].mesh);
        if (it == g->rtMeshes.end()) continue;
        VkAccelerationStructureInstanceKHR v{};
        std::memcpy(&v.transform, instances[i].m, sizeof(v.transform));
        v.instanceCustomIndex = n, v.mask = instances[i].mask & 0xFF;
        v.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        v.accelerationStructureReference = it->second->as->addr;
        out[n] = v;
        table[n++] = it->second->cutAddr;
    }
    rtRecordTlas(g->cmd, f, n, [](const std::shared_ptr<void>& p) { retire(p); });
    g->unsynced = true;
    sync();   // (built before anything reads it)
    g->rtCur = f.tlas->as, g->rtCurTable = f.table->buf;
    ++g->texGen;
}

int rtFrameSlot() { return active() ? int(g->fi) : 0; }

bool rtReadback(unsigned texture, int w, int h, uint32_t* out) {
    if (!rtAvailable()) return false;
    auto it = g->textures.find(texture);
    if (it == g->textures.end() || !it->second.im) return false;
    RtFrame& f = frame().rt;
    const VkDeviceSize size = VkDeviceSize(w) * VkDeviceSize(h) * 4;
    bool got = false;
    if (f.readback && f.readback->size == size && f.readbackFull) {   // (this frame slot's fence has been waited on)
        vmaInvalidateAllocation(g->vma, f.readback->mem, 0, VK_WHOLE_SIZE);
        std::memcpy(out, f.readback->map, size_t(size));
        got = true;
    }
    if (!f.readback || f.readback->size != size) {
        retire(f.readback);
        auto s = std::make_shared<Store>();
        s->size = size;
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = size, bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO, ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo info{};
        VK(vmaCreateBuffer(g->vma, &bi, &ai, &s->buf, &s->mem, &info));
        s->map = info.pMappedData;
        f.readback = s;
    }
    g->unsynced = true;
    sync();
    const Image& im = *it->second.im;
    VkBufferImageCopy c{};
    c.imageSubresource = {aspectOf(im), 0, 0, 1};
    c.imageExtent = {uint32_t(w), uint32_t(h), 1};
    vkCmdCopyImageToBuffer(g->cmd, im.img, VK_IMAGE_LAYOUT_GENERAL, f.readback->buf, 1, &c);
    g->unsynced = true;
    f.readbackFull = true;
    return got;
}

bool vramBudget(int& usedMB, int& budgetMB) {
    if (!g || !g->vma) return false;
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(g->phys, &mp);
    VmaBudget b[VK_MAX_MEMORY_HEAPS];
    vmaGetHeapBudgets(g->vma, b);
    VkDeviceSize used = 0, total = 0;
    for (uint32_t h = 0; h < mp.memoryHeapCount; ++h)
        if (mp.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) used += b[h].usage, total += b[h].budget;
    if (!total) return false;
    usedMB = int(used >> 20), budgetMB = int(total >> 20);
    return true;
}

void setVsync(bool on) {
    if (!active() || g->vsync == on) return;
    g->vsync = on, g->swapDirty = true;
}

namespace {
PresentStats gStats;
std::atomic<double> gWorkerMs[2];   // (the worker's: waiting for an image; showing it)
double stamp() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// a frame onto the window, the default framebuffer turned the right way up: waits for what it needs, and may block
void showFrame(Frame& f, VkQueue queue) {
    const double t0 = stamp();
    uint32_t idx = 0;
    VkResult r = g->swap ? vkAcquireNextImageKHR(g->dev, g->swap, UINT64_MAX, f.acquired, VK_NULL_HANDLE, &idx) : VK_ERROR_OUT_OF_DATE_KHR;
    const double t1 = stamp();
    const bool shown = r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
    VkCommandBuffer c = f.showCmd;
    VK(vkResetCommandBuffer(c, 0));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK(vkBeginCommandBuffer(c, &bi));
    if (shown) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, b.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = g->swapImages[idx], b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, mb.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
        VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        di.memoryBarrierCount = 1, di.pMemoryBarriers = &mb;
        di.imageMemoryBarrierCount = 1, di.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(c, &di);
        if (f.shown) {
            VkImageBlit bl{};
            bl.srcSubresource = bl.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            const int32_t w = int32_t(f.shown->w), h = int32_t(f.shown->h);
            bl.srcOffsets[0] = {0, h, 0}, bl.srcOffsets[1] = {w, 0, 1};   // (the first row is the bottom one)
            bl.dstOffsets[1] = {int32_t(g->extent.width), int32_t(g->extent.height), 1};
            vkCmdBlitImage(c, f.shown->img, VK_IMAGE_LAYOUT_GENERAL, g->swapImages[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl,
                           VK_FILTER_NEAREST);
        }
        b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_NONE, b.dstAccessMask = 0;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        di.memoryBarrierCount = 0;
        vkCmdPipelineBarrier2(c, &di);
    }
    VK(vkEndCommandBuffer(c));
    VkSubmitInfo s2{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    const VkSemaphore waits[2] = {f.drawn, f.acquired};
    const VkPipelineStageFlags stages[2] = {VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT};
    s2.waitSemaphoreCount = shown ? 2 : 1, s2.pWaitSemaphores = waits, s2.pWaitDstStageMask = stages;
    s2.commandBufferCount = 1, s2.pCommandBuffers = &c;
    if (shown) s2.signalSemaphoreCount = 1, s2.pSignalSemaphores = &g->rendered[idx];
    VK(vkQueueSubmit(queue, 1, &s2, f.fence));
    const double t2 = stamp();
    if (shown) {
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1, pi.pWaitSemaphores = &g->rendered[idx];
        pi.swapchainCount = 1, pi.pSwapchains = &g->swap, pi.pImageIndices = &idx;
        r = vkQueuePresentKHR(queue, &pi);
    }
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) g->showStale = true;
    const double t3 = stamp();
    gWorkerMs[0] = gWorkerMs[0] + (t1 - t0), gWorkerMs[1] = gWorkerMs[1] + (t3 - t2);
}

void showerThread() {
    nameThisThread("st-present");
    std::unique_lock<std::mutex> lock(g->showLock);
    for (;;) {
        g->showWake.wait(lock, [] { return g->showStop || !g->showJobs.empty(); });
        if (g->showJobs.empty()) return;   // (stopping, all shown)
        const int fi = g->showJobs.front();
        g->showJobs.pop_front();
        g->showBusy = true, g->showNow = fi;
        lock.unlock();
        showFrame(g->frames[fi], g->showQueue);
        lock.lock();
        g->showBusy = false;
        g->showIdle.notify_all();
    }
}

// everything handed to the worker on the window (before the swapchain changes, or the device waits: it needs its queues left alone)
void showDrain() {
    if (!g->shower.joinable()) return;
    std::unique_lock<std::mutex> lock(g->showLock);
    g->showIdle.wait(lock, [] { return g->showJobs.empty() && !g->showBusy; });
}

}   // namespace

PresentStats takeStats() {
    PresentStats s = gStats;
    s.draws = drawsThisRun, s.pipelines = pipelinesThisRun, s.renderings = renderingsThisRun, s.barriers = barriersThisRun;
    s.acquire = gWorkerMs[0], s.show = gWorkerMs[1];
    gWorkerMs[0] = 0, gWorkerMs[1] = 0;
    gStats = {};
    drawsThisRun = pipelinesThisRun = renderingsThisRun = barriersThisRun = 0;
    return s;
}

Handles handles() {
    Handles h;
    if (!g) return h;
    h.instance = g->inst, h.physicalDevice = g->phys, h.device = g->dev, h.queueFamily = g->family, h.queueIndex = 0;
    h.queue = g->queue, h.wideLines = g->wideLines, h.anisotropy = g->anisotropy, h.blockCompression = g->blocks;
    h.shadingRate = g->shadingRate;
    return h;
}

unsigned wrapExternal(uint64_t vkImage, uint64_t vkView, int w, int h, bool depth) {
    if (!g || !g->dev || !vkImage || !vkView || w <= 0 || h <= 0) return 0;
    const GLuint name = newName();
    Texture& t = g->textures[name];
    t.target = GL_TEXTURE_2D;
    auto im = std::make_shared<Image>();
    im->img = reinterpret_cast<VkImage>(vkImage), im->view = reinterpret_cast<VkImageView>(vkView);
    im->external = true;
    im->w = uint32_t(w), im->h = uint32_t(h), im->depth = depth;
    im->fmt = depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
    t.im = std::move(im);
    t.ifmt = depth ? GL_DEPTH_COMPONENT32F : GL_RGBA8;
    t.sp.minF = t.sp.magF = GL_NEAREST;
    t.sp.wrap[0] = t.sp.wrap[1] = t.sp.wrap[2] = GL_CLAMP_TO_EDGE;
    t.sp.maxLevel = 0;
    return name;
}

bool blockPictures() { return active() && g->blocks; }

bool blockPicture(unsigned texture, int w, int h, const std::vector<std::vector<uint8_t>>& levels) {
    if (!blockPictures() || levels.empty() || w <= 0 || h <= 0) return false;
    auto it = g->textures.find(texture);
    if (it == g->textures.end()) return false;
    size_t bytes = 0;
    for (const auto& l : levels) bytes += l.size();
    const Slice s = stagingAlloc(bytes);
    auto im = std::make_shared<Image>();
    im->fmt = VK_FORMAT_BC7_UNORM_BLOCK, im->w = uint32_t(w), im->h = uint32_t(h), im->levels = uint32_t(levels.size());
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D, ci.format = im->fmt, ci.extent = {im->w, im->h, 1}, ci.mipLevels = im->levels, ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT, ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateImage(g->vma, &ci, &ai, &im->img, &im->mem, nullptr) != VK_SUCCESS) return false;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = im->img, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = im->fmt;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, im->levels, 0, 1};
    VK(vkCreateImageView(g->dev, &vi, nullptr, &im->view));
    sync();
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = VK_PIPELINE_STAGE_2_NONE, b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, b.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = im->img, b.subresourceRange = vi.subresourceRange;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1, di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(g->cmd, &di);
    std::vector<VkBufferImageCopy> copies;
    VkDeviceSize at = s.off;
    for (uint32_t m = 0; m < im->levels; ++m) {
        std::memcpy(s.p + (at - s.off), levels[m].data(), levels[m].size());
        VkBufferImageCopy c{};
        c.bufferOffset = at, c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1};
        c.imageExtent = {std::max(1u, im->w >> m), std::max(1u, im->h >> m), 1};
        copies.push_back(c), at += levels[m].size();
    }
    vkCmdCopyBufferToImage(g->cmd, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, uint32_t(copies.size()), copies.data());
    g->unsynced = true;
    retire(it->second.im);
    it->second.target = GL_TEXTURE_2D, it->second.im = std::move(im), it->second.ifmt = GL_RGBA8;
    ++g->texGen;
    return true;
}

std::string memoryReport() {   // (dev aid: what the pictures take, the greatest first)
    if (!active()) return "";
    std::map<std::string, std::pair<int, double>> by;
    for (const auto& [name, t] : g->textures) {
        if (!t.im || t.im->external || !t.im->mem) continue;
        VmaAllocationInfo info{};
        vmaGetAllocationInfo(g->vma, t.im->mem, &info);
        auto& e = by[std::to_string(t.im->w) + "x" + std::to_string(t.im->h) + " format " + std::to_string(int(t.im->fmt))];
        ++e.first, e.second += double(info.size) / 1048576;
    }
    std::vector<std::pair<double, std::string>> all;
    double sum = 0;
    for (const auto& [k, e] : by) all.push_back({e.second, k + " x" + std::to_string(e.first)}), sum += e.second;
    std::sort(all.rbegin(), all.rend());
    VkDeviceSize ring = 0;
    for (const Frame& f : g->frames)
        for (const auto& b : f.ring.blocks) ring += b.size;
    char line[160];
    std::snprintf(line, sizeof line, "[mem] textures %.0f MB, rings %.0f MB", sum, double(ring) / 1048576);
    std::string out = line;
    for (size_t i = 0; i < all.size() && i < 8; ++i) std::snprintf(line, sizeof line, "\n[mem]   %.0f MB: ", all[i].first), out += line + all[i].second;
    return out;
}

void externalWritten() {
    ALIVE;
    // (its owner's work went to the queue before ours: a barrier here, the rendering under way ended for it and
    // taken up again at the next draw)
    endRendering();
    g->unsynced = true;
    sync();
}

void copyToExternal(unsigned texture, uint64_t vkImage, int w, int h) {
    ALIVE;
    auto it = g->textures.find(texture);
    if (it == g->textures.end() || !it->second.im || !vkImage) return;
    sync();   // (what was drawn into it, done)
    const VkImage dst = reinterpret_cast<VkImage>(vkImage);
    auto barrier = [&](VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 s0, VkAccessFlags2 a0, VkPipelineStageFlags2 s1, VkAccessFlags2 a1) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = s0, b.srcAccessMask = a0, b.dstStageMask = s1, b.dstAccessMask = a1;
        b.oldLayout = from, b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = dst;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        di.imageMemoryBarrierCount = 1, di.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(g->cmd, &di);
    };
    barrier(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            VK_ACCESS_2_TRANSFER_WRITE_BIT);
    // (a raw copy: an sRGB swapchain gets the bytes as drawn, as OpenGL's did)
    VkImageCopy c{};
    c.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.extent = {uint32_t(std::min<int>(w, int(it->second.im->w))), uint32_t(std::min<int>(h, int(it->second.im->h))), 1};
    vkCmdCopyImage(g->cmd, it->second.im->img, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    barrier(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    g->unsynced = true;
}

void submit() {   // (handed to the GPU, not waited for: OpenXR's runtime orders its own work after ours on the queue)
    ALIVE;
    sync();
    VK(vkEndCommandBuffer(g->cmd));
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1, si.pCommandBuffers = &g->cmd;
    VK(vkQueueSubmit(g->queue, 1, &si, VK_NULL_HANDLE));
    g->cmd = newCommandBuffer();
    resetTracking();
}

void finish() {
    ALIVE;
    showDrain();   // (the worker's queue at rest too: whoever asks may be about to wait for the whole device, which wants every queue left alone)
    flushAndWait();
}

void present(bool show) {
    if (!active()) return;
    const double t0 = stamp();
    sync();
    if (g->rt) g->rtCur = g->rtEmpty.tlas->as, g->rtCurTable = g->rtEmpty.table->buf, ++g->texGen;   // (the next frame's scene is its own)
    Frame& f = frame();
    // the finished picture copied out of the way: the next frame draws over the default framebuffer, perhaps before it is shown
    if (show && g->backColor) {
        if (!f.shown || f.shown->w != g->backColor->w || f.shown->h != g->backColor->h) {
            retire(f.shown);
            f.shown = makeImage(VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, g->backColor->w, g->backColor->h, 1, 1, 1);
            sync();   // (ready to be copied into)
        }
        VkImageCopy cp{};
        cp.srcSubresource = cp.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        cp.extent = {g->backColor->w, g->backColor->h, 1};
        vkCmdCopyImage(g->cmd, g->backColor->img, VK_IMAGE_LAYOUT_GENERAL, f.shown->img, VK_IMAGE_LAYOUT_GENERAL, 1, &cp);
    }
    VK(vkEndCommandBuffer(g->cmd));
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1, si.pCommandBuffers = &g->cmd;
    if (show) si.signalSemaphoreCount = 1, si.pSignalSemaphores = &f.drawn;
    VK(vkQueueSubmit(g->queue, 1, &si, show ? VK_NULL_HANDLE : f.fence));
    const double t1 = stamp();
    if (!show) {   // (nothing for the window: in VR, where the headset is what is looked at)
        beginFrame();
        gStats.submit += t1 - t0, gStats.fence += stamp() - t1, ++gStats.frames;
        return;
    }
    if (g->showStale.exchange(false)) g->swapDirty = true;
    if (g->backColor && (g->extent.width != g->backColor->w || g->extent.height != g->backColor->h)) g->swapDirty = true;
    if (g->swapDirty || !g->swap) {
        showDrain();
        makeSwapchain();
    }
    if (g->shower.joinable()) {
        std::lock_guard<std::mutex> lock(g->showLock);
        g->showJobs.push_back(g->fi);
        g->showWake.notify_one();
    } else {
        showFrame(f, g->queue);
    }
    const double t2 = stamp();
    beginFrame();
    const double t3 = stamp();
    gStats.submit += t1 - t0, gStats.blit += t2 - t1, gStats.fence += t3 - t2, ++gStats.frames;
}


void shutdown() {
    if (!active()) return;
    if (g->shower.joinable()) {   // (all it has been given shown, first)
        {
            std::lock_guard<std::mutex> lock(g->showLock);
            g->showStop = true;
        }
        g->showWake.notify_all();
        g->shower.join();
    }
    vkDeviceWaitIdle(g->dev);
    for (Frame& f : g->frames) vkDestroyCommandPool(g->dev, f.showPool, nullptr), vkDestroySemaphore(g->dev, f.drawn, nullptr), f.shown.reset();
    size_t size = 0;   // (the pipelines, for the next session)
    if (vkGetPipelineCacheData(g->dev, g->cache, &size, nullptr) == VK_SUCCESS && size) {
        std::vector<char> data(size);
        if (vkGetPipelineCacheData(g->dev, g->cache, &size, data.data()) == VK_SUCCESS) {
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(pipelineCachePath()).parent_path(), ec);
            std::ofstream(pipelineCachePath(), std::ios::binary).write(data.data(), std::streamsize(size));
        }
    }
    g->alive = false;   // (the rest is left to the end of the process: the game's objects may still be let go of after this)
}

}   // namespace spatia::vkgl
