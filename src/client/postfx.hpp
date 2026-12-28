#pragma once
// Post-processing for strong graphics cards, after Strata's (Strata/src/client/postfx.cpp and its shaders), all of it
// optional (Settings > Video > Effects): the world is drawn into a picture of its own (bigger than the screen for
// supersampling), then
//   ambient occlusion  each pixel's place and facing found from the depth; 16 points in the half-sphere over it tried:
//                      the more are buried, the darker (half size, then blurred where the depth agrees)
//   bloom              what is brightest, blurred through ever smaller copies and added back: it glows
//   anti-aliasing      supersampling (the bigger picture filtered down) and / or FXAA (edges smoothed along their way);
//                      TAA (the view nudged a fraction of a pixel each frame, the frames gathered where each pixel was:
//                      Karis 2014, as Strata does); DLAA / DLSS (NVIDIA's, through the Vulkan layer: the scene, its
//                      depth and how far each pixel moved, upscaled and smoothed), then sharpened
// and the result written where the world would have gone (the window, a headset's eye). Spatia lights and tone-maps
// in each shader, so bloom picks the picture's near-white parts rather than an HDR frame's over-white ones.
#include "client/render.hpp"
#include "common/model.hpp"
#include "common/store.hpp"
#include <map>
#include <vector>
#include <string>
#include "engine/gl.hpp"
#include "engine/math.hpp"

namespace spatia {

class PostFx {
public:
    ~PostFx();
    static bool wanted(const Settings& s) { return s.antialias > 0 || s.ambientOcclusion || s.bloom; }
    static float scale(const Settings& s) { return s.antialias == 2 ? 1.5f : s.antialias == 3 || s.antialias == 4 ? 2.0f : 1.0f; }
    static bool dlssHere();          // (NVIDIA's DLSS can run: an RTX card, its driver, a Vulkan build with the SDK)
    static std::string dlssWhy();    // (why not)
    // the picture to draw the world into (w x h times the supersampling; DLSS: smaller, as NVIDIA's mode says): bound,
    // cleared; its size (for the View). dlssView: whose DLSS history (0 the window or the left eye, 1 the right one; -1
    // none: TAA). resolution: the picture's size times this (DLSS says its own)
    bool begin(int w, int h, const Settings& s, int& drawW, int& drawH, int dlssView = 0, float resolution = 1);
    void bind();   // back to drawing into that picture (after drawing elsewhere)
    // TAA, DLSS: the view nudged by a fraction of a pixel (its projection), a new place each frame
    void jitter(View& v);
    // the effects, into target (w x h; its framebuffer bound back): v, the view the world was drawn with
    void end(GLuint target, int w, int h, const View& v, const Settings& s);
    // the eye is in this body of water (a level's func_water) for the next begin..end: the world is seen through its
    // shader (its own if it has one and ownShaders, else Strata's underwater look), effects or none. Said each frame
    // the mirrors in the picture, for this end(): what is seen in one moves as what stands that far behind its glass, not
    // as the glass (else it smears as one walks)
    struct Mirror {
        GLuint depth = 0;       // its picture's depth
        mat4 quad, toView;      // the glass (a unit quad's place); its picture's clip space back to the eye's view space
        float rect[4] = {-1, -1, 1, 1};
    };
    std::vector<Mirror> mirrors;
    void underwater(const ModelWater* w, float time, bool ownShaders);

private:
    struct Tex {
        GLuint tex = 0, fbo = 0;
        int w = 0, h = 0;
    };
    bool init();
    void fit(Tex& t, int w, int h, bool linear);
    void pass(GLuint prog, Tex* to, int w, int h);
    bool ready_ = false, failed_ = false;
    GLuint vao_ = 0, sceneFbo_ = 0, sceneColor_ = 0, sceneDepth_ = 0;
    int sw_ = 0, sh_ = 0;
    GLuint ssao_ = 0, aoBlur_ = 0, bright_ = 0, down_ = 0, up_ = 0, composite_ = 0, fxaa_ = 0, taa_ = 0, sharpen_ = 0, motion_ = 0;
    Tex ao_, aoSmooth_, mid_;
    // TAA and DLSS: their history (two, read and written in turn: half floats), the nudge, last frame's view
    Tex hist_[2], motionTex_, dlssOut_, seen_;
    GLuint seenCopy_ = 0, seenMirror_ = 0;
    GLuint seenDepth(const View& v);   // the depth, what mirrors show behind their glass
    int histCur_ = 0, dlssView_ = 0;
    unsigned frame_ = 0;
    bool taaOn_ = false, dlssOn_ = false, histValid_ = false, dlssValid_ = false, jittered_ = false;
    float jx_ = 0, jy_ = 0;
    mat4 proj_, prevVP_;
    vec3 prevEye_;
    void fitF(Tex& t, int w, int h, GLenum format);
    static constexpr int LEVELS = 5;
    Tex bloom_[LEVELS];
    // under water
    const ModelWater* water_ = nullptr;
    float time_ = 0;
    bool ownShaders_ = false;
    GLuint under_ = 0;
    Tex underPic_;
    std::map<std::string, GLuint> ownUnder_;   // (func_waters' own shaders by their source: 0, one that failed)
};

} // namespace spatia
