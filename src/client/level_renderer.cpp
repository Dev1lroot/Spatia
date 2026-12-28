#include "client/level_renderer.hpp"

#include "client/world.hpp"
#include "engine/image.hpp"

#if defined(SPATIA_VULKAN)
#include "engine/vk/vkgl.hpp"
#include "render/Camera.h"
#include "render/Gpu.h"
#include "render/SceneRenderer.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <utility>
#include <vector>

namespace spatia {

#if defined(SPATIA_VULKAN)

namespace {

// a material's picture as Animus' renderer takes it: RGBA, at most maxSide on a side, rows from the bottom
bool decodeForGpu(const forma::Texture& t, int maxSide, std::vector<uint8_t>& rgba, int& w, int& h) {
    if (!t.valid() || maxSide < 1) return false;
    Image img;
    if (!decodePng(*t.data, img) || img.w <= 0 || img.h <= 0) return false;
    while ((img.w > maxSide || img.h > maxSide) && img.w > 1 && img.h > 1) {   // (halved, each pixel the four it was)
        Image hf;
        hf.w = img.w / 2, hf.h = img.h / 2;
        hf.rgba.resize(size_t(hf.w) * size_t(hf.h) * 4);
        for (int y = 0; y < hf.h; ++y)
            for (int x = 0; x < hf.w; ++x)
                for (int c = 0; c < 4; ++c) {
                    auto at = [&](int xx, int yy) { return int(img.rgba[(size_t(yy) * size_t(img.w) + size_t(xx)) * 4 + size_t(c)]); };
                    hf.rgba[(size_t(y) * size_t(hf.w) + size_t(x)) * 4 + size_t(c)] =
                        uint8_t((at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1) + 2) / 4);
                }
        img = std::move(hf);
    }
    w = img.w, h = img.h;
    rgba.resize(size_t(w) * size_t(h) * 4);
    for (int y = 0; y < h; ++y)   // (the GPU's rows from the bottom)
        std::memcpy(rgba.data() + size_t(y) * size_t(w) * 4, img.rgba.data() + size_t(h - 1 - y) * size_t(w) * 4, size_t(w) * 4);
    return true;
}

forma::Mat4 toForma(const mat4& m) {
    forma::Mat4 r;
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row) r.at(row, c) = double(m.m[c * 4 + row]);
    return r;
}

// Forma's axes (Z up) into Spatia's (Y up): (x, y, z) -> (x, z, -y)
forma::Mat4 formaToSpatiaAxes() {
    forma::Mat4 c;
    for (int i = 0; i < 16; ++i) c.m[i] = 0;
    c.at(0, 0) = 1, c.at(1, 2) = 1, c.at(2, 1) = -1, c.at(3, 3) = 1;
    return c;
}

forma::Color colour(const float* c) { return {c[0], c[1], c[2], 1.0f}; }

} // namespace

struct LevelRenderer::Impl {
    std::unique_ptr<forma::gpu::Device> dev;
    std::unique_ptr<forma::SceneRenderer> scene;
    forma::Document doc;
    std::string error;
    // a view's picture and depth, drawn by Animus, sampled by the GL calls (one each for the views of a frame)
    struct Picture {
        forma::gpu::Texture color, depth;
        unsigned glColor = 0, glDepth = 0;
        int w = 0, h = 0;
    };
    std::vector<Picture> pictures;
    size_t used = 0;
    uint64_t revision = ~0ull, shapeRevision = ~0ull, levelId = ~0ull, drawnId = ~0ull;   // (drawnId: the level last drawn)

    void free(Picture& p) {
        if (p.glColor) glDeleteTextures(1, &p.glColor);
        if (p.glDepth) glDeleteTextures(1, &p.glDepth);
        if (dev) {
            if (p.color) dev->destroy(p.color);
            if (p.depth) dev->destroy(p.depth);
        }
        p = Picture();
    }
    bool make(Picture& p, int w, int h) {
        if (p.w == w && p.h == h && p.glColor) return true;
        if (p.glColor) vkgl::finish();   // (what still reads the old ones, on the GPU: done with them)
        free(p);
        forma::gpu::TextureDesc d;
        d.width = w, d.height = h, d.target = true;
        d.format = forma::gpu::Format::RGBA8;
        p.color = dev->createTexture(d);
        d.format = forma::gpu::Format::Depth32F;
        p.depth = dev->createTexture(d);
        uint64_t img = 0, view = 0, dimg = 0, dview = 0;
        int layout = 0;
        if (!p.color || !p.depth || !forma::gpu::vulkanImage(*dev, p.color, img, view, layout) ||
            !forma::gpu::vulkanImage(*dev, p.depth, dimg, dview, layout)) {
            free(p);
            return false;
        }
        p.glColor = vkgl::wrapExternal(img, view, w, h, false);
        p.glDepth = vkgl::wrapExternal(dimg, dview, w, h, true);
        p.w = w, p.h = h;
        return p.glColor && p.glDepth;
    }
    void style(const ModelSky& s) {
        forma::RenderStyle& st = doc.style;
        st = forma::RenderStyle();
        // Forma's Game Mode: only the world shows, its sun's shadows always on
        st.showAxes = st.showGuides = st.showHidden = st.showObjects = false;
        st.xray = st.backEdges = st.edges = false;
        st.highlightSolids = false;
        st.shadows = true;
        st.faceStyle = forma::RenderStyle::Shaded;
        st.colors = s.colors, st.textures = s.textures, st.shaders = s.shaders;
        st.sky = s.showSky, st.ground = s.showGround;
        st.ambientOcclusion = s.ambientOcclusion, st.cinematic = s.cinematic, st.lightRays = s.lightRays;
        st.backfaceCulling = true;   // (faces' fronts only, as Forma's Game Mode: backs are for modelling)
        st.sun = s.sun, st.sunAzimuth = s.azimuth, st.sunAltitude = s.altitude, st.sunIntensity = s.intensity;
        st.skyColor = colour(s.sky), st.groundColor = colour(s.ground);
        st.antialiasing = true;
    }
};

LevelRenderer::LevelRenderer() : d_(std::make_unique<Impl>()) {}
LevelRenderer::~LevelRenderer() { shutdown(); }

bool LevelRenderer::init(std::string& error) {
    if (d_->scene) return true;
    if (std::getenv("SPATIA_LEVEL_SPATIA")) return error = "Spatia's own (SPATIA_LEVEL_SPATIA)", false;
    if (!vkgl::active()) return error = "the game draws with OpenGL", false;
    const vkgl::Handles h = vkgl::handles();
    if (!h.device || !h.queue) return error = "no Vulkan device", false;
    forma::gpu::VulkanSetup s;
    s.shared.instance = h.instance, s.shared.physicalDevice = h.physicalDevice, s.shared.device = h.device;
    s.shared.queue = h.queue, s.shared.queueFamily = h.queueFamily;
    s.shared.wideLines = h.wideLines, s.shared.anisotropy = h.anisotropy, s.shared.blockCompression = h.blockCompression;
    s.shared.shadingRate = h.shadingRate;
    s.shared.rayQuery = vkgl::rtAvailable();   // (its ray queries on: Animus traces with them)
    d_->dev = forma::gpu::createVulkan(s, error);
    if (!d_->dev) return false;
    d_->scene = std::make_unique<forma::SceneRenderer>(*d_->dev, decodeForGpu);
    std::string log;
    if (!d_->scene->initialize(&log)) {
        error = "Animus' renderer: " + log;
        d_->scene.reset(), d_->dev.reset();
        return false;
    }
    d_->scene->setSoftShadows(true);
    d_->scene->setDetailReach(!std::getenv("SPATIA_NO_LOD"));   // (a world walked in: far detail left out, as Spatia always did)
    return true;
}

void LevelRenderer::shutdown() {
    if (!d_ || !d_->dev) return;
    if (vkgl::active()) vkgl::finish();   // (Animus' device waits for ours as it goes: nothing may be using it then, the worker that shows frames neither)
    for (auto& p : d_->pictures) d_->free(p);
    d_->pictures.clear();
    if (d_->scene) d_->scene->cleanup();
    d_->scene.reset();
    d_->doc.state = forma::ModelState();
    d_->dev.reset();
}

bool LevelRenderer::ready(const World& world) const { return d_->scene && world.formaLevel(); }

void LevelRenderer::beginFrame() { d_->used = 0; }

std::string LevelRenderer::deviceName() const { return d_->dev ? d_->dev->description() : std::string(); }

bool LevelRenderer::draw(World& world, const View& view, Renderer& r) {
    forma::ModelState* level = world.formaLevelState();
    if (!d_->scene || !level || view.flipped || view.width <= 0 || view.height <= 0) return false;
    Impl& d = *d_;
    if (d.used >= 12) return false;   // (a frame's views: the desktop's, two eyes, a camera, mirrors)
    if (d.pictures.size() <= d.used) d.pictures.resize(d.used + 1);
    Impl::Picture& p = d.pictures[d.used];
    if (!d.make(p, view.width, view.height)) return false;
    ++d.used;
    // a new level (World > Switch, or one taken back): what the renderer kept of the last let go. Its pictures are
    // kept by their materials' numbers, read again only when the document's materials change: the next level's
    // material 0 is not the last one's
    if (d.levelId != world.formaLevelId() || world.formaRevision() < d.revision) {
        d.scene->invalidate();
        ++d.doc.materialsRevision;
        d.levelId = world.formaLevelId();
    }
    d.revision = world.formaRevision();
    d.style(world.sky());
    {   // as the Video settings ask: the level's file says how it may look, the player how fast it must be
        forma::RenderStyle& st = d.doc.style;
        const Quality& q = quality;
        st.shadows = q.shadows > 0;
        st.ambientOcclusion = false;   // (Spatia's own, over the whole frame, when it is on: occlusionAfter)
        st.cinematic = st.cinematic && q.shadows >= 3;   // (light rays, ray-traced shadows: on High only)
        if (!st.cinematic) st.lightRays = 0;
        st.antialiasing = q.antialias == 1;   // (its multisampling: TAA, DLAA, DLSS and supersampling smooth it already; both cost twice)
        const int side = q.shadows >= 3 ? 4096 : q.shadows == 2 ? 2048 : 1024;
        d.scene->setShadowMapSize(side, side);
        d.scene->setSoftShadows(q.shadows > 0 && q.softShadows, std::clamp(double(q.shadowDistance), 4.0, 200.0));
        const int gi = std::clamp(q.globalIllumination, 0, 3);
        d.scene->setReflections(q.reflections > 0 ? 32 << std::clamp(q.reflections, 1, 3) : gi > 0 ? 64 : 0);   // (GI: their sky)
        d.scene->setGlobalIllumination(gi > 0 ? 8 << gi : 0);
    }
    // the camera: Spatia's view of Forma's axes, Spatia's projection (its near and far read back from it)
    const float m10 = view.proj.m[10], m14 = view.proj.m[14];
    const bool persp = std::fabs(view.proj.m[11]) > 0.5f;
    const double zn = persp ? double(m14) / double(m10 - 1) : (double(m14) + 1) / double(m10);
    const double zf = persp ? double(m14) / double(m10 + 1) : (double(m14) - 1) / double(m10);
    forma::Camera cam;
    cam.setViewport(view.width, view.height);
    cam.setMatrices(toForma(view.view) * formaToSpatiaAxes(), toForma(view.proj), std::fabs(zn), std::fabs(zf));
    if (view.cut) cam.cutBefore({view.plane[0], -view.plane[2], view.plane[1]}, view.plane[3]);   // (Y up to Z up)
    {   // through a lens: its edges shaded coarsely (its middle rounded, or TAA's jitter would move it every frame)
        forma::SceneRenderer::Foveation f;
        if (view.lens && !view.cut && quality.foveation > 0) {
            static const float R[3][2] = {{0.85f, 1.4f}, {0.65f, 1.05f}, {0.5f, 0.8f}};   // (tangents: 40, 33, 27 degrees fine)
            const float* r = R[std::clamp(quality.foveation, 1, 3) - 1];
            auto step = [](float v) { return std::round(v * 50) / 50; };
            f = {step(-view.proj.m[8]), step(-view.proj.m[9]), step(1 / view.proj.m[0]), step(1 / std::fabs(view.proj.m[5])), r[0], r[1]};
        }
        d.scene->setFoveation(f);
    }
    int sw = 0, sh = 0;
    if (!d.dev->beginFrame(sw, sh)) return false;
    // (the level lent to our document while it is drawn: moved, not copied, and given back)
    std::swap(d.doc.state, *level);
    // (a mirror's view: with the shadows and the light the level was last drawn with)
    d.scene->setSameMoment(std::exchange(sameMoment, false) || (view.cut && d.drawnId == world.formaLevelId()));
    d.drawnId = world.formaLevelId();
    d.scene->render(d.doc, cam, forma::Preview(), 1.0, {p.color, p.depth});
    std::swap(d.doc.state, *level);
    d.dev->endFrame();
    vkgl::externalWritten();
    r.composite(p.glColor, p.glDepth);
    return true;
}

#else   // (no Vulkan in this build: Spatia's own drawing)

struct LevelRenderer::Impl {};
LevelRenderer::LevelRenderer() : d_(std::make_unique<Impl>()) {}
LevelRenderer::~LevelRenderer() = default;
bool LevelRenderer::init(std::string& error) { return error = "built without Vulkan", false; }
void LevelRenderer::shutdown() {}
bool LevelRenderer::ready(const World&) const { return false; }
void LevelRenderer::beginFrame() {}
bool LevelRenderer::draw(World&, const View&, Renderer&) { return false; }
std::string LevelRenderer::deviceName() const { return {}; }

#endif

} // namespace spatia
