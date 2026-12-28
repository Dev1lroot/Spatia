#pragma once
// Models: what levels, avatars and props are, whatever they were made in. Spatia reads:
//   .forma         Forma's own (open JSON: Forma/src/io/NativeFormat.h), bones and all       (forma_model.cpp)
//   .fbx, .obj     by ufbx: skins, blend shapes (lipsync, expressions), materials, textures (model_import.cpp)
//   .gltf, .glb    by cgltf: skins, morph targets, materials, textures                      (model_import.cpp)
//   a package      a model with what it needs beside it (textures, .mtl, .bin) and its avatar.json (package.cpp)
// Every one is turned into Spatia's own: Y up, metres, indexed triangles in batches (one material of one part each),
// bones with their rest frames, morph targets, and an avatar's config (visemes, blink, toggles, bone physics, scripts).
//
// Their bytes come from other players as often as from disk: every reader is defensive (sizes capped, indices
// checked, no recursion a file can deepen), and the host counts a model's cost itself (modelStats) before anyone sees it.
#include "common/types.hpp"
#include <array>
#include <cmath>
#include <limits>
#include <cstdint>
#include "core/Material.h"   // (Forma's: its SurfaceSpec)
#include "core/PaintMask.h"  // (Forma's: its Material Brush's paint, laid out for drawing)
#include <map>
#include <string>
#include <vector>

namespace spatia {

struct ModelVertex {
    float pos[3];
    float normal[3];
    float uv[2];
    float paint = 1;                   // a painted layer's cover here (0 .. 1: ModelBatch::layer), else 1
    float uv2[2] = {0, 0};             // where it is on its batch's lightmap (Forma's baked shadows)
    uint16_t bone[4] = {0, 0, 0, 0};   // into Model::bones (weight 0: none)
    float weight[4] = {0, 0, 0, 0};    // summing to 1, or all 0: follows no bone (stays as the model is placed)
    // what a Forma material's surface made it (Forma's Surface: layer, part, seed, height): part 0 the surface, 1 a
    // layer over it (grass), 2 a thing strewn on it (a rock, a tuft); a thing's tint
    float surf[4] = {0, 0, 0, 0.5f};
    float tint[3] = {1, 1, 1};
};

struct ModelMaterial {
    std::string name;
    float color[4] = {0.8f, 0.8f, 0.8f, 1};
    float opacity = 1;
    float emission[4] = {0, 0, 0, 0};
    bool blend = false, cutout = false;   // see-through (blended), or holes by its texture's alpha
    bool doubleSided = false;             // seen from behind too (avatar.json's; most are not: ModelBatch::doubleSided)
    bool foliage = false;                 // (Forma's) shaded as facing up from either side: baked grass, lit as its ground
    bool surfaceOnly = false;             // (Forma's) only what its surface makes: never drawn over a face as paint
    bool pbr = false;                     // (Forma's advanced(): maps, a surface, cut-outs or PBR asked for) shaded physically
                                          // based; else the plain look (Animus' render/Shading.h), as Forma draws it
    // how its picture and its colour make its base: -1 the picture times the colour (glTF, FBX); 0 .. 1 (Forma's) the
    // colour mixed towards the picture (1: the picture alone, its colour only its average)
    float baseStrength = -1;
    std::vector<uint8_t> texture;      // the image file's bytes (PNG/JPEG), empty: none
    std::vector<uint8_t> emissionMap;
    // PBR (Forma's): without its map, metallic and roughness are the plain values; with it, they scale it. The normal
    // map's strength bends its normals; the occlusion map darkens cavities by its strength
    float metallic = 0, roughness = 0.7f, normalStrength = 1, occlusionStrength = 1;
    std::vector<uint8_t> normalMap, metallicMap, roughnessMap, occlusionMap;
    float texWorld[2] = {1, 1};        // (Forma: one tile's size, metres, for its default projection)
    bool shaderOn = false;
    std::string shader;                // Forma's custom GLSL (run only where host and player allow)
    std::map<std::string, std::array<float, 4>> shaderProps;
    // Forma's surface: relief, layers, strewn things (made into triangles when loaded), tiles varied; the Height map
    // the relief may come from (its bytes; read when loaded, never sent to the GPU), and holes by the texture's alpha
    forma::SurfaceSpec surface;
    std::vector<uint8_t> heightMap;
};

// a material's pictures dropped (once they are on the GPU, or for a copy that shares another's)
inline void dropPictures(ModelMaterial& mt) {
    for (std::vector<uint8_t>* v : {&mt.texture, &mt.emissionMap, &mt.normalMap, &mt.metallicMap, &mt.roughnessMap, &mt.occlusionMap, &mt.heightMap})
        std::vector<uint8_t>().swap(*v);
}

// one morph target's offsets for one batch's vertices (x y z each)
struct ModelMorphDelta {
    int morph = -1;                    // into Model::morphs
    std::vector<float> delta;
};

// one material of one part: indexed triangles
struct ModelBatch {
    int material = -1;                 // -1: the default (white)
    int part = -1;                     // into Model::parts (-1: the model itself)
    bool solid = true;                 // walked on and into (a Forma component's "collision" off: only seen)
    bool layer = false;                // a painted layer (Forma's Material Brush): drawn over what is under it, by each vertex's paint
    bool doubleSided = false;          // its faces seen from behind too (a Forma component's flag), else only their fronts
    bool shell = false;                // layers over a surface (Forma's grass): only seen, cast no shadow
    // detail (Forma's func_detail, what a surface strews): drawn only this near the eye, metres, thinning out before
    // it (by its size: what is small on screen is not drawn); 0 always drawn
    float farCut = 0;
    int lightmap = -1;                 // its baked shadows' page (Model::lightmaps), -1 none
    // a painted layer of Forma's Material Brush over its faces' masks (Model::masks): drawn as `layer`, its cover from
    // the mask page (the materials' channels; maskColour: the colour painted over them, not its material)
    int maskPage = -1;
    bool maskColour = false;
    std::vector<ModelVertex> verts;
    std::vector<uint32_t> indices;     // three a triangle
    std::vector<ModelMorphDelta> morphs;
    std::vector<uint16_t> morphTexels; // (made ready for the graphics card: the renderer's packMorphs)
    // (a mask layer's) by vertex: its texel from its tiles' box (2), the box's run of the index: first, across,
    // down (3), and its material's slot + 4 x the slots of those up to it, as bits (1) (core/PaintMask.h)
    std::vector<std::array<float, 6>> maskVerts;
};

struct BonePhysics {                   // a passive bone (a tail, ears, hair): it swings after its parent
    bool on = false;
    float stiffness = 0.35f;           // 0 limp .. 1 stiff: how hard it goes back to its rest
    float damping = 0.25f;             // 0 bouncy .. 1 dead
    float gravity = 0.3f;              // how much it hangs
};

struct ModelBone {
    std::string name;
    int parent = -1;                   // (always before it)
    V3 head, tail;                     // (Forma's bones: where it runs; others: its origin and its first child's)
    float roll = 0;
    float rest[16];                    // its frame at rest in the model (column-major): skinning is posed * rest^-1
    BonePhysics physics;
};

// where players come into a level (Forma's spawn points): on the ground, facing yaw (Spatia's: 0 faces -Z)
struct ModelSpawn {
    V3 pos;
    float yaw = 0;
};

// A mirror of the level's own (Forma's func_mirror): one flat face of it, any outline.
struct ModelMirror {
    V3 at, right, up, normal;   // its rectangle's middle and axes (unit), Spatia's; the normal: the side that reflects
    float w = 0, h = 0;
    std::vector<V3> shape;      // its triangles in the rectangle, -0.5 .. 0.5 each way (z 0)
};
constexpr size_t MAX_LEVEL_MIRRORS = 16;

// A body of water (Forma's func_water): a volume, any closed shape (a box, a pond's basin, a tank in the air). Players
// inside it swim in it (Jump held: up, Crouch held: down, looking up or down while moving: that way) and see through
// its shader while their eyes are in it. From older files, a flat face alone: the water is everything under it.
struct ModelWater {
    std::vector<V3> tris;      // its triangles, three corners each (Spatia's axes)
    V3 min, max;               // its bounds
    bool flat = false;         // (one flat face: from its level down)
    float level = 0;           // its top's height
    float color[3] = {0.16f, 0.36f, 0.42f};   // its material's colour (the default look under it tints by it)
    std::string shader;        // GLSL: how it looks from inside (see docs/water.md); empty: Strata's underwater look
    std::string name;          // (its targetname)
    // where an upright line through (x, z) meets it: each height, in no order
    template <class F> void crossings(float x, float z, F&& each) const {
        x += 1.37e-4f, z += 0.91e-4f;   // (off any shared edge or corner, so a line through one counts it once)
        for (size_t i = 0; i + 2 < tris.size(); i += 3) {
            const V3 &a = tris[i], &b = tris[i + 1], &c = tris[i + 2];
            const float d = (b.x - a.x) * (c.z - a.z) - (c.x - a.x) * (b.z - a.z);
            if (std::fabs(d) < 1e-12f) continue;   // (upright: the line runs along it)
            const float u = ((x - a.x) * (c.z - a.z) - (c.x - a.x) * (z - a.z)) / d;
            const float v = ((b.x - a.x) * (z - a.z) - (x - a.x) * (b.z - a.z)) / d;
            if (u < 0 || v < 0 || u + v > 1) continue;
            each(a.y + u * (b.y - a.y) + v * (c.y - a.y));
        }
    }
    // p inside it: the line up from it leaves through its surface an odd number of times (flat: p under the face)
    bool contains(V3 p) const {
        if (p.x < min.x || p.x > max.x || p.z < min.z || p.z > max.z || p.y > max.y || (!flat && p.y < min.y)) return false;
        int n = 0;
        crossings(p.x, p.z, [&](float y) { n += y > p.y; });
        return flat ? n > 0 : (n & 1) != 0;
    }
    // the height of its surface over p (the first crossing up from it); -inf where there is none
    float surfaceAbove(V3 p) const {
        float best = std::numeric_limits<float>::infinity();
        crossings(p.x, p.z, [&](float y) { if (y > p.y && y < best) best = y; });
        return std::isfinite(best) ? best : -std::numeric_limits<float>::infinity();
    }
};

struct ModelLight {
    enum Kind { Point, Spot, Directional } kind = Point;
    V3 pos, target;
    float color[3] = {1, 0.95f, 0.85f};
    float intensity = 3, range = 15, cone = 50;
    float softness = 0.3f;   // a spot: 0 a hard edge .. 1 fading from its middle
};

// The 15 visemes (Oculus' / VRChat's order): what a mouth shows for a sound. A pose carries how much of each.
enum Viseme { V_SIL, V_PP, V_FF, V_TH, V_DD, V_KK, V_CH, V_SS, V_NN, V_RR, V_AA, V_E, V_IH, V_OH, V_OU, VISEME_COUNT };
extern const char* const VISEME_NAMES[VISEME_COUNT];   // sil PP FF TH DD kk CH SS nn RR aa E ih oh ou

// An avatar's own menu and wiring (avatar.json in its package; a Forma avatar's in its file's "avatar" object):
//   { "visemes": { "aa": "vrc.v_aa", ... } (else found by name), "blink": "vrc.blink",
//     "bones": { "Head": "head", ... } (a bone's humanoid name, where its own doesn't say),
//     "physics": { "Tail": { "stiffness": 0.3, "damping": 0.2, "gravity": 0.4, "chain": true } },
//     "toggles": [ { "name": "Hat", "parts": ["Hat"], "default": false, "icon": "hat.png" },
//                  { "name": "Blep", "shapes": { "MOUTH Blep": 1 }, "expression": true } ],
//     "choices": [ { "name": "Collar", "default": 1, "options": [
//                      { "name": "Off", "hide": ["Collar"] },
//                      { "name": "Spiked", "parts": ["Collar"], "shapes": { "Spikes": 1 } } ] },
//                  { "name": "Shirt design", "options": [ { "name": "Stripes", "textures": { "Shirt": "stripes.jpg" } } ] } ],
//     "puppets": [ { "name": "Eyes", "right": { "name": "Smug", "shapes": { "EYES Smug": 1 } }, "left": {...}, "up": {...}, "down": {...} } ],
//     "sliders": [ { "name": "Cheeks", "shape": "Cheeks Puff" }, { "name": "Hue", "hue": ["Body", "Collar"] } ],
//     "attachments": [ { "name": "Hat", "model": "hat.obj", "bone": "Head", "offset": [0, -0.05, -0.12],
//                        "rotate": [0, 0, 0], "scale": 0.002, "materials": { "Hat": { "texture": "hat.png" } } } ],
//     "lights": [ { "name": "Cat vision", "bone": "Head", "offset": [0, 0.05, -0.1], "color": [0, 1, 0.1],
//                   "intensity": 1, "range": 8, "cone": 150, "default": false } ],
//     "materials": { "Body": { "texture": "body.png", "color": [1,1,1,1], "emission": "eye_glow.png" } },
//     "shapes": { "Blush": 1 } (weights at rest: a menu's effect may take them down, -1),
//     "params": [ { "name": "wave", "default": 0 } ] (values for its scripts, set by the local API),
//     "scripts": [ "wag.js" ], "scale": 0.19, "rotate": [0, 0, 0] }
// What a control does (an effect; on while a toggle is, while an option is chosen, by how far a puppet leans its way):
//   "parts" shown, "hide" hidden, "shapes" set, "textures" swapped (a material's), "bones" turned ({ "Ear.L": [x, y, z]
//   degrees, in the bone's own frame }), "lights" on (by name).
struct AvatarEffect {
    std::vector<int> parts, hide;
    std::vector<std::pair<int, float>> shapes;
    std::vector<std::pair<int, int>> textures;       // material -> Model::extraTextures
    std::vector<std::pair<int, V3>> bones;           // bone -> its turn (degrees, x y z)
    std::vector<int> lights;                         // into AvatarConfig::lights
    bool empty() const { return parts.empty() && hide.empty() && shapes.empty() && textures.empty() && bones.empty() && lights.empty(); }
};
struct AvatarToggle {
    std::string name, group;           // (in a group, one at a time)
    std::vector<int> parts;            // shown while on
    std::vector<std::pair<int, float>> shapes;   // morphs set while on
    AvatarEffect fx;                   // (and the rest of what it does)
    bool on = false;
    bool expression = false;           // a face: in the quick emotions menu
    std::string icon;                  // a picture's file in the package (shown in the menus), "" none
};
struct AvatarChoice {                  // one of several (a design, a tail): its chosen one's effect
    std::string name;
    std::vector<std::string> options;
    std::vector<AvatarEffect> fx;
    int value = 0;
};
struct AvatarPuppet {                  // a pad: leaning right, left, up or down sets that way's effect, by how far
    std::string name;
    std::string labels[4];             // right, left, up, down
    AvatarEffect fx[4];
    float x = 0, y = 0;                // -1 .. 1
};
struct AvatarSlider {
    std::string name;
    int morph = -1;
    std::vector<int> hue;              // (else) the materials whose hue it turns: 0 .. 1 a whole turn
    float value = 0;
};
// a value of the avatar's own, not in its menu (VRChat's expression parameters): its scripts read it, the local API
// (docs/api.md) and its scripts' readers set it; everyone sees it as its player has it
struct AvatarParam {
    std::string name;
    float value = 0;                   // 0 .. 1
};
struct AvatarLight {
    std::string name;
    int bone = -1;
    V3 offset;                         // from the bone, in the avatar's own frame (metres; -Z ahead)
    float color[3] = {1, 1, 1};
    float intensity = 1, range = 8, cone = 0;   // cone: a spot's angle (degrees), 0 a point
    bool on = false;                   // (on by itself, a switch of its own in the menu; else only by effects)
    bool own = false;                  // has its own switch
};
// something worn that isn't in the model: put on a bone when it is read (a part of its own, shown or not by toggles)
struct AvatarAttachment {
    std::string name, model, bone;
    V3 offset, rotate;
    float scale = 1;
    bool center = false;               // its box's middle at the bone (else its own origin)
    std::string json;                  // (its "materials", applied to what it brings)
};
// a pose (a posture): how the body is held, whatever its rig. Its hips this high (of their height standing: 0 on
// the ground), its eyes this high (the view's height), tipped forward by pitch (degrees: 90 lying face down, -90 face
// up, about the hips), and limbs aimed: each humanoid bone (avatar.hpp's names: "LeftUpperLeg" ...) pointing this way
// in the body's frame (x right, y up, z ahead, the body not tipped), bones not named as the rest of the pose takes
// them. feet: the legs reach the ground under it (crouching) instead of being aimed
struct AvatarPose {
    std::string name;
    float hips = 1, eye = 1, pitch = 0;
    bool feet = false;
    std::vector<std::pair<std::string, V3>> aims;
    std::string icon;                  // a picture's file in the package (its tile in the pose menu), "" none
};
const std::vector<AvatarPose>& builtinPoses();   // crouch, sit in the air, sit on the floor, lie face up, lie face down, crawl
std::string poseToJson(const AvatarPose& p);     // (one pose's JSON object, as avatar.json "poses" holds them)
bool poseFromJson(const std::string& json, AvatarPose& out);

struct AvatarConfig {
    int visemes[VISEME_COUNT];
    int blink = -1;
    std::vector<AvatarToggle> toggles;
    std::vector<AvatarSlider> sliders;
    std::vector<std::pair<int, float>> shapes;   // "shapes": its blend shapes' weights at rest (as Unity's renderer has them)
    std::vector<AvatarChoice> choices;
    std::vector<AvatarPuppet> puppets;
    std::vector<AvatarLight> lights;
    std::vector<AvatarParam> params;   // "params": [ { "name": "wave", "default": 0 } ]
    std::vector<AvatarAttachment> attachments;   // (applied as the model is read: then left empty)
    std::map<std::string, std::vector<uint8_t>> icons;   // the menu's pictures, by file name
    std::vector<std::pair<std::string, std::string>> scripts;   // file name, source
    std::map<std::string, std::string> humanoid;                // bone name -> humanoid name
    float scale = 1;                   // "scale": as Unity's import scale (0.19: a model made 5 units tall, shown 1 m)
    V3 rotate;                         // "rotate": [x, y, z] degrees, after it is stood up
    AvatarConfig() { std::fill(visemes, visemes + VISEME_COUNT, -1); }
    std::vector<AvatarPose> poses;                   // "poses": its own, in the pose menu after the built-in ones
};

// a level's sun and sky (Forma's render style, its file's "view"."style"): as Forma shows it
struct ModelSky {
    bool set = false;                  // (the file said; else Forma's defaults)
    bool sun = true;
    float azimuth = 207, altitude = 48, intensity = 1;   // degrees clockwise from north (+Y), above the horizon
    float sky[3] = {98 / 255.f, 160 / 255.f, 232 / 255.f}, ground[3] = {206 / 255.f, 202 / 255.f, 190 / 255.f};
    // the rest of Forma's look the file was saved with (Animus' renderer draws a level with it: client/level_renderer)
    bool showSky = true, showGround = true, ambientOcclusion = false, cinematic = false, backfaceCulling = false;
    float lightRays = 0.5f;
    bool colors = true, textures = true, shaders = true;
};

struct Model {
    std::vector<ModelMaterial> materials;
    std::vector<ModelBatch> batches;
    std::vector<ModelBone> bones;
    std::vector<std::string> parts;    // its meshes' names (what toggles show and hide)
    std::vector<std::string> morphs;   // its morph targets' names
    std::vector<std::vector<uint8_t>> extraTextures;   // pictures its avatar's choices swap in (image files' bytes)
    std::vector<ModelLight> lights;
    ModelSky sky;
    std::vector<ModelSpawn> spawns;                  // (a level's: Forma's spawn points)
    std::vector<ModelMirror> mirrors;                // (a level's: Forma's func_mirror)
    std::vector<ModelWater> water;                   // (a level's: Forma's func_water, at most 64)
    // a level's baked shadows (Forma's Bake Shadows): each page a picture (PNG): red the sun's share, green the sky's
    std::vector<std::vector<uint8_t>> lightmaps;
    // a level's Material Brush paint (Forma's face masks): pages and their index, as the mask layers' batches use them
    forma::MaskAtlas masks;
    AvatarConfig avatar;
    V3 min, max;                       // its box
    ModelStats stats;                  // (bytes: of what it was read from)
    std::string format;                // "forma", "fbx", "obj", "gltf", "package"
    int bone(const std::string& name) const;   // -1 if none
    int morph(const std::string& name) const;
    int part(const std::string& name) const;
};

struct ModelLimits {
    size_t maxBytes = 128u << 20;
    size_t maxVertices = 2'000'000;
    size_t maxTriangles = 2'000'000;
    size_t maxBones = 1024;
    size_t maxMorphs = 512;
    size_t maxInstances = 100'000;     // placements, nested ones counted out
};

// any of the formats above, told apart by their bytes. false: why in error. statsOnly: count it, keep no geometry.
bool loadModel(const std::vector<uint8_t>& bytes, Model& out, std::string& error, const ModelLimits& lim = {}, bool statsOnly = false);
bool loadModelFile(const std::string& path, Model& out, std::string& error, const ModelLimits& lim = {});
bool modelStats(const std::vector<uint8_t>& bytes, ModelStats& out, std::string& error, const ModelLimits& lim = {});
// the readers themselves (loadModel picks one)
bool loadForma(const std::vector<uint8_t>& bytes, Model& out, std::string& error, const ModelLimits& lim = {}, bool statsOnly = false);
// files: what lies beside the model (its textures, .mtl, .bin), by name
bool loadForeign(const std::vector<uint8_t>& bytes, const std::string& name, const std::map<std::string, std::vector<uint8_t>>& files,
                 Model& out, std::string& error, const ModelLimits& lim, bool statsOnly);

// ---- packages: a model with what it needs, as one asset ----
// zip archives (archive.hpp): .avatar (avatar.json names its "model"), .world (world.json names its "level")
bool isPackage(const std::vector<uint8_t>& bytes);
// a world's "objects" (world.json) loaded and placed into out, after what is there (its materials, parts appended)
bool placeWorldObjects(const std::map<std::string, std::vector<uint8_t>>& files, Model& out, std::string& error, const ModelLimits& lim = {});
bool readPackage(const std::vector<uint8_t>& bytes, std::map<std::string, std::vector<uint8_t>>& files, std::string& model, std::string& error);
std::vector<uint8_t> writePackage(const std::map<std::string, std::vector<uint8_t>>& files, const std::string& model);
// what a player brings from disk: a .forma as it is; anything else packed with the files it names (its textures, an
// .mtl, a .bin, found beside it or in a Textures folder near it) and its avatar.json (<model>.json or avatar.json beside it)
bool packModelFile(const std::string& path, std::vector<uint8_t>& out, std::string& error);
// the files a model names outside itself: (material, file) for its textures, ("", file) for an .mtl or a .bin
std::vector<std::pair<std::string, std::string>> modelFileRefs(const std::vector<uint8_t>& bytes, const std::string& name);
// an avatar.json read into a model (its materials, toggles, visemes ...); files: the package's, for textures and scripts
void applyAvatarJson(const std::string& json, const std::map<std::string, std::vector<uint8_t>>& files, Model& m);
// visemes, blink found by their usual names (vrc.v_aa, v_aa, viseme_aa, mouth_a ...) where the config leaves them out
void findVisemes(Model& m);
// an avatar that faces +Z (most made for Unity) turned round to face -Z, as Spatia's do; true if it was
bool faceForward(Model& m);
// an avatar lying down (its head along Z from its hips: a Z-up file that says it is Y up) stood up; true if it was
bool standUp(Model& m);
// everything in a model moved by a matrix (column-major; turn, scale and move only)
void transformModel(Model& m, const float M[16]);

// The default avatar (a head and two hands, on the head and hand.L / hand.R bones), as .forma bytes.
std::vector<uint8_t> defaultAvatarForma();
// The avatar whoever has none wears: assetsDir/avatars/default.avatar, else default.forma there, else the one above (""
// for assetsDir: that one). As tall as from its feet's floor to its top, though nothing of it may be down there: the
// host sizes who wears it from that, so the game and the host both take it from here.
Model loadDefaultAvatar(const std::string& assetsDir);

// a column-major 4x4 for a bone's frame: origin, then the axes
void boneFrame(const V3& head, const V3& tail, float roll, float out[16]);

bool readFileBytes(const std::string& path, std::vector<uint8_t>& out, size_t maxBytes = 128u << 20);
bool writeFileBytes(const std::string& path, const std::vector<uint8_t>& data);
// a file put in another's place, the other gone (Windows' rename won't replace a file: this does, as Linux's)
bool replaceFile(const std::string& from, const std::string& to);

} // namespace spatia
