#pragma once
// The level drawn by Animus' renderer (Animus/src/render/SceneRenderer.h): Forma's own, on Vulkan, on our device
// (engine/vk's: Animus' device shares it), so that a level looks in Spatia as it does in Forma, its Material Brush
// paint, ambient occlusion, sky and shadows all Forma's. Each view (the desktop's, an eye's, a mirror's) is drawn into
// a picture and its depth, which Renderer::composite puts into the frame; what Spatia draws after (avatars, props,
// screens) is hidden by the level where it should be.
//
// Without Vulkan (--opengl, Windows, VR on OpenGL), or for a level not from Forma (FBX, glTF), ready() is false and
// the world is drawn as before (World::draw).
#include "client/render.hpp"

#include <memory>

namespace spatia {

class World;

class LevelRenderer {
public:
    LevelRenderer();
    ~LevelRenderer();
    // made on the GL layer's Vulkan device, once it is up; false: it can't be (then never ready)
    bool init(std::string& error);
    void shutdown();
    // drawn by Animus: Vulkan up, and a Forma level
    bool ready(const World& world) const;
    // a frame begins: the pictures of the last are free again
    void beginFrame();
    // the level as the view sees it, put into the frame being drawn (r: the frame's renderer, its exposure and gamma)
    bool draw(World& world, const View& view, Renderer& r);
    std::string deviceName() const;
    // the player's own ambient occlusion runs over the whole frame after (Settings > Video): then the level leaves its
    // own out (else the file's, as Forma shows it), so corners are never darkened twice
    bool occlusionAfter = false;
    bool sameMoment = false;   // (the next draw: the headset's other eye, a moment already drawn from the first)
    // the Video settings it draws by (Settings: shadows 0 off .. 3 high, their reach round you, soft, antialiasing):
    // a level is drawn as fast as they ask, never as richly as its file would like
    struct Quality {
        int shadows = 2, shadowDistance = 18, antialias = 0;
        bool softShadows = true;
        int reflections = 2;   // 0 off .. 3 high (light probes 64, 128, 256 texels a side)
        int globalIllumination = 2;   // 0 off .. 3 high (16, 32, 64 rays a probe; with light probes, at least 64)
        int foveation = 0;     // a headset's eyes: 0 off .. 3 high (View::lens)
    } quality;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

} // namespace spatia
