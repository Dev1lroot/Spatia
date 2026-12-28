#pragma once
// Drawing the world: Forma models (levels, avatars, props) with their materials and textures, skinned by their bones
// on the GPU; the flat world's floor and the sky; the windows' panels and the controllers' rays in VR.
//
// A material's own shader (Forma's custom surface shader: `void surface(inout Surface s)`, Animus/src/core/Material.h)
// runs only where the host allows custom shaders, this player has them on, and has them on for the model's owner;
// otherwise, or when it doesn't compile, the material is drawn plainly. In Spatia s.worldPos is Y up.
// It is all GLSL 3.30 through OpenGL calls: on Vulkan by Strata's translation (engine/vk), as Strata draws.
#include "common/model.hpp"
#include "engine/gl.hpp"
#include "engine/math.hpp"
#include "render/Shading.h"
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace spatia {

constexpr int MAX_BONES = 1024;   // (bones go to the shader in a texture: as many as a model has, up to this)
constexpr int MAX_MORPHS_DRAWN = 16;   // morph targets mixed in one draw (those weighing most)

struct GpuModel {
    struct Batch {
        GLuint vao = 0, vbo = 0, ebo = 0;
        GLsizei count = 0;
        int material = -1, part = -1;
        bool layer = false;           // a painted layer: drawn over the surface under it (ModelBatch::layer)
        bool shell = false;           // a layer over a surface (Forma's grass): casts no shadow (ModelBatch::shell)
        float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};   // its box in the model (what moves: its bones' reach unknown, never left out)
        bool doubleSided = false;     // seen from behind too (ModelBatch::doubleSided)
        bool still = false;           // nothing in it moves: left out when its box is out of view
        float farCut = 0;             // detail: drawn only this near the eye, fading out before it (ModelBatch::farCut)
        int lightmap = -1;            // its baked shadows' page (GpuModel::lightmaps)
        int maskPage = -1;            // a Material Brush layer's mask page (GpuModel::maskCover/maskColor), -1 none
        bool maskColour = false;      // (the colour painted, not its material: ModelBatch::maskColour)
        GLuint maskVbo = 0;           // its vertices' mask data (ModelBatch::maskVerts)
        GLuint morphTex = 0;          // its morphs' offsets: a row block each, `morphWidth` vertices a row
        int morphWidth = 1, morphRows = 0;
        std::map<int, int> morphRow;  // morph -> its first row
    };
    std::vector<Batch> batches;
    std::vector<GLuint> textures;      // by material (0: none)
    std::vector<GLuint> emissionMaps;
    std::vector<std::array<GLuint, 4>> pbrMaps;   // by material: normal, roughness, metallic, occlusion (0: none)
    std::vector<GLuint> lightmaps;                // its baked shadows' pages (Model::lightmaps)
    std::vector<GLuint> maskCover, maskColor;     // its Material Brush paint's pages (Model::masks; a colour 0 where none), and their index
    std::vector<char> maskOne;                    // (by page: of one slot, a byte a texel)
    GLuint maskIndex = 0;
    mutable std::vector<GLuint> extraTextures; // what an avatar's choices swap in (Model::extraTextures: made when first shown)
    Model model;                       // (its materials, bones, parts, morphs and box: the geometry itself is on the GPU)
    bool ownsTextures = true;          // (false: another model's, shared)
    std::shared_ptr<GpuModel> texOwner;   // (the model whose textures these are: kept while they are used here)
    ~GpuModel();
};

// how one model is drawn this time: its bones posed, its morphs' weights, which of its parts show
struct DrawState {
    const std::vector<mat4>* bones = nullptr;   // world: rest -> posed (null: it stands as placed)
    const std::vector<float>* morphs = nullptr; // by morph
    const std::vector<uint8_t>* parts = nullptr;// by part (0: hidden); null: all shown
    bool shaders = false;                       // its materials' own shaders may run
    float alpha = 1;
    const float* clip = nullptr;                // a plane (a, b, c, d: kept where ax+by+cz+d >= 0), for mirrors
    const std::vector<int>* textures = nullptr; // by material: an extra texture instead of its own (-1: its own)
    const std::vector<float>* hues = nullptr;   // by material: its hue turned (0 .. 1)
};

struct View {
    mat4 view, proj;
    vec3 eye;
    int width = 0, height = 0;
    bool flipped = false;   // its triangles' winding turned round (a mirror's view, a view drawn upside down): faces' sides swap
    // a mirror's: nothing nearer than its glass (n . p + d >= 0, the eye on the other side), the near plane laid on it
    bool cut = false;
    float plane[4] = {0, 0, 0, 0};
    bool lens = false;      // a headset's eye: shaded finely in its middle only (Settings::foveation)
    mat4 cutProj() const;   // (its projection so)
};

// rounded corners for a quad: its size (w x h, as drawn), the radius (the same units), which corners (1 bottom-left,
// 2 bottom-right, 4 top-left, 8 top-right); r 0: square
struct RoundedQuad {
    float w = 1, h = 1, r = 0;
    int corners = 15;
};

class Renderer {
public:
    bool init();
    // a batch's vertices put elsewhere (as many as it has: common/avatar_stream's surfaces)
    void reshape(GpuModel& g, size_t batch, const std::vector<ModelVertex>& verts);
    bool cover = false;   // everything drawn leaves its cover in the alpha, foliage and cut-outs too (a picture to be cut out)
    // sharing: a model of the same materials (the same avatar at another height): its textures used, not made again
    std::shared_ptr<GpuModel> upload(Model&& m, std::shared_ptr<GpuModel> sharing = nullptr);
    void beginScene(const View& v, float time);
    void sky();
    // a picture of this view drawn elsewhere (Animus' of the level, on our device: client/level_renderer) and its
    // depth (both the view's size), put into what is drawn as if drawn here
    void composite(GLuint picture, GLuint depth);
    void floor(float size = 200);   // the flat world's
    // a model placed (model -> world), as `st` says
    void draw(const GpuModel& m, const mat4& xf, const DrawState& st = {});
    // (as before: bones, shaders)
    void draw(const GpuModel& m, const mat4& xf, const std::vector<mat4>* bones, bool shaders, float alpha = 1) {
        DrawState st;
        st.bones = bones, st.shaders = shaders, st.alpha = alpha;
        draw(m, xf, st);
    }
    void setClip(const float* plane);   // every draw after it clipped by the plane (null: none), until changed
    void box(const mat4& xf, const float color[4], float emission = 0);   // a unit box (-0.5 .. 0.5), for rays and handles
    using Round = RoundedQuad;
    void panel(GLuint tex, const mat4& xf, float alpha = 1, Round rd = {}, const float* tint = nullptr);   // a window's picture on a unit quad (-0.5 .. 0.5, facing +z)
    void board(const mat4& xf, const float color[4], Round rd = {});
    // triangles (three points each, in the world) in one flat colour, see-through, over everything drawn (no depth
    // test): a poser's bones and its handles
    void overlay(const std::vector<vec3>& tris, const float color[4], bool light = false);   // (light: added to what is there, behind what is before it)
    // pens' lines: flat ribbons turned to face the eye (made so in the vertex shader: 2 vertices a point, 2 triangles
    // a piece), round dots at their ends; unlit, the colour chosen as it is. A vertex: its point on the line, the
    // line's way there (0: a dot, square to the eye), its corner (across -1 .. 1, along: a dot's -1 .. 1, else 0), half
    // the width. Sent to the GPU again only when `revision` is not the last one drawn (the same lines in every pass and
    // eye of a frame). slot: 0 everyone's lines, 1 the one we are drawing (small, made again as it grows)
    struct StrokeVertex {
        float pos[3], dir[3], corner[2], half;
        uint8_t color[4];
        float normal[3] = {0, 0, 0};   // (painted on a wall: the way out of it, which it faces; none: it faces the eye)
    };
    void strokes(const std::vector<StrokeVertex>& verts, const std::vector<uint32_t>& tris, uint32_t revision, int slot = 0);   // (slots 2, 3: walls')
    // a mirror on a unit quad: tex is what its reflected view drew, left and right swapped, of this part of this view
    // (rect: x0, y0, x1, y1 of its -1 .. 1)
    void mirror(GLuint tex, const mat4& xf, Round rd = {}, const float* rect = nullptr, const std::vector<V3>* shape = nullptr);   // (shape: triangles in it, -0.5 .. 0.5; none: all of it)
    const View& view() const { return v_; }
    void setLights(const std::vector<ModelLight>& lights, const ModelSky& sky = {});   // (a level's: and its sun and sky)
    void addLights(const std::vector<ModelLight>& lights);   // (after the level's: avatars' own, this frame)
    // the sun's shadows: what is drawn between begin and end is drawn into its shadow map (around focus, radius
    // metres), not the view; then every draw after is shaded by it
    void beginShadow(vec3 focus, float radius);
    // what the player's computer can do and their taste (Settings > Video)
    struct Look {
        float exposure = 1, gamma = 1;
        bool full = true, fog = true, soft = true;
        int shadowSize = 2048;   // (0: no shadows)
    } look;
    void endShadow();
    bool shadowPass() const { return shadowPass_; }
    int shadersFailed() const { return failed_; }

private:
    GLuint program(const std::string& surface);   // the mesh program with this surface shader ("": the plain one)
    std::map<std::string, GLuint> programs_;
    std::map<std::string, bool> broken_;
    std::map<std::string, std::vector<forma::ShaderProp>> shaderProps_;   // (a custom shader's sliders, by its source)
    std::map<std::string, GLuint> shadowProgs_;   // (a shader that moves its surface: its shadow pass's, by source; 0: none)
    GLuint shadowProgram(const std::string& surface);
    GLuint boneTex_ = 0;
    int boneTexRows_ = 0;
    float clip_[4] = {0, 0, 0, 0};
    bool clipOn_ = false;
    mat4 raysProj_;   // (the view's projection as its pixels' rays go: not cut at a mirror's glass)
    GLuint overlayProg_ = 0, overlayVao_ = 0, overlayVbo_ = 0;
    GLuint strokeProg_ = 0, strokeVao_[4] = {}, strokeVbo_[4] = {}, strokeEbo_[4] = {};
    uint32_t strokeRev_[4] = {~0u, ~0u, ~0u, ~0u};
    GLsizei strokeCount_[4] = {};
    void overlayBuffer();
    GLuint mirrorProg_ = 0, skyProg_ = 0, compositeProg_ = 0, floorProg_ = 0, panelProg_ = 0, white_ = 0, emptyVao_ = 0, quadVao_ = 0, quadVbo_ = 0;
    std::shared_ptr<GpuModel> cube_;
    View v_;
    float time_ = 0;
    int failed_ = 0;
    vec3 sun_ = normalize(vec3(0.35f, 0.85f, 0.4f));
    std::vector<ModelLight> lights_, levelLights_;
    ModelSky sky_;
    animus::shading::Environment env_;        // the sun and the sky, as Forma's (Z up)
    animus::shading::LightUniforms lightU_;   // lights_, as the shared shading takes them (Z up)
    void updateShading();
    void setShading(GLuint prog);             // env_ and lightU_ to a program's uniforms
    GLuint shadowFbo_ = 0, shadowTex_ = 0, shadowDepth_ = 0, shadowProg_ = 0;
    int shadowSize_ = 2048;
    mat4 shadowVP_;
    bool shadowPass_ = false, shadowReady_ = false;
    View viewBeforeShadow_;
    void bindShadow(GLuint prog, int unit);
};

// a model's pictures decoded (and made into blocks, where the graphics card reads them) ahead, on any thread: while
// what this gives back is held, textureFromBytes takes them from it, and has only to hand them to the graphics card
struct PicturesAhead;
void packMorphs(Model& m);   // its morphs' offsets as the graphics card takes them (upload does it if it wasn't done): on any thread
std::shared_ptr<PicturesAhead> decodeAhead(const Model& m);
GLuint textureFromBytes(const std::vector<uint8_t>& file, bool repeat = true);   // (0: not a picture)
// textures made from now on: at most this big (halved till they fit), filtered at an angle this much (1 .. 16)
void setTextureQuality(int maxSize, int anisotropy);

} // namespace spatia
