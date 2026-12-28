// Headless tests: Forma models read as Spatia reads them, the host's rules, and whole sessions between a host and
// players over the loopback (joining, the password, signatures, avatars and props sent and checked, blocking, kicks
// and bans). Each run keeps its data in a folder of its own (SPATIA_DATA).
#include "render/Shading.h"
#include "client/avatar_script.hpp"
#include "client/lipsync.hpp"
#include "client/session.hpp"
#include "common/xr_runtimes.hpp"
#include "common/avatar_stream.hpp"
#include "common/model_lod.hpp"
#include "common/model.hpp"
#include "common/archive.hpp"
#include "common/pack_check.hpp"
#include "common/pack_sign.hpp"
#include "common/creator_project.hpp"
#include "common/prop.hpp"
#include "common/store.hpp"
#include "common/library.hpp"
#include "common/api_server.hpp"
#include "common/hand_joints.hpp"
#include "common/ray_pick.hpp"
#include "common/quick_ring.hpp"
#include "common/world_extras.hpp"
#include "common/ease.hpp"
#include "common/edit_shape.hpp"
#include "common/edit_snap.hpp"
#include "common/stream_relay.hpp"
#include "common/model_history.hpp"
#include "common/primitives.hpp"
#include "core/Solids.h"
#include "common/osc.hpp"
#include "engine/image.hpp"
#include "common/forma_pack.hpp"
#include "core/BodyFile.h"
#include "common/forma_state.hpp"
#include "core/MaterialGraph.h"
#include "common/ground.hpp"
#include "engine/sockets.hpp"
#include <array>
#include <atomic>
#include "engine/identity.hpp"
#include "server/host.hpp"
#include "server/physics.hpp"
#include <miniz.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <thread>

using namespace spatia;
namespace fs = std::filesystem;

static int failed = 0, passed = 0;
#ifdef _WIN32   // (Windows has no setenv)
static int setenv(const char* name, const char* value, int) { return _putenv_s(name, value); }
#endif
#define CHECK(c)                                                                     \
    do {                                                                             \
        if (c) ++passed;                                                             \
        else ++failed, std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);    \
    } while (0)

#if __has_include("private/avatar_tests.inc")
#define SPATIA_PRIVATE_TESTS 1
#endif

static double clock0() {
    static const auto t0 = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

// runs host and players until `done` (or a few seconds pass)
static bool pump(Host& host, std::vector<Session*> players, const std::function<bool()>& done, double most = 5) {
    const double end = clock0() + most;
    while (clock0() < end) {
        const double now = clock0();
        host.tick(now);
        for (Session* s : players) s->tick(now);
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

// a box prop as Forma writes one (Z up): w x d x h metres
static std::vector<uint8_t> boxForma(double w, double d, double h) {
    nlohmann::json v = nlohmann::json::array(), f = nlohmann::json::array();
    for (int i = 0; i < 8; ++i) v.push_back({(i & 1) ? w : 0.0, (i & 2) ? d : 0.0, (i & 4) ? h : 0.0});
    const int F[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}};
    for (auto& q : F) f.push_back({{"outer", {q[0], q[1], q[2], q[3]}}, {"front", {{"material", -1}}}, {"back", {{"material", -1}}}});
    const std::string s = nlohmann::json{{"format", "Forma"}, {"version", 1}, {"vertices", v}, {"faces", f}, {"materials", nlohmann::json::array()}}.dump();
    return {s.begin(), s.end()};
}

#ifdef SPATIA_PRIVATE_TESTS
#include "private/avatar_tests.inc"
#endif

static void testModels() {
    std::string err;
    Model m;
    const std::vector<uint8_t> def = defaultAvatarForma();
    CHECK(loadForma(def, m, err));
    CHECK(m.bones.size() == 3 && m.bone("head") == 0 && m.bone("hand.L") == 1 && m.bone("hand.R") == 2);
    CHECK(m.stats.triangles == 3 * 2 * 12);   // three parts, two boxes each
    CHECK(m.materials.size() == 2 && m.materials[1].emission[2] > 0);
    // Y up now: the head's top at about 1.72 m, the hands ahead (-Z) of it
    CHECK(std::fabs(m.max.y - 1.72f) < 0.01f && m.min.z < -0.3f);
    size_t followHead = 0;
    for (const ModelBatch& b : m.batches)
        for (const ModelVertex& v : b.verts) followHead += v.weight[0] == 1 && v.bone[0] == 0;
    CHECK(followHead == 24 * 3);   // the head's two boxes follow the head bone
    // a binary .forma (version 4) reads as the same body in JSON does, alone and in a .scena; damaged ones are refused
    {
        using namespace forma;
        Mesh box;
        for (int i = 0; i < 4; ++i) box.addVertexRaw(forma::Vec3(i == 1 || i == 2 ? 2 : 0, i > 1 ? 2 : 0, 0));
        for (int i = 0; i < 4; ++i) box.addVertexRaw(forma::Vec3(i == 1 || i == 2 ? 1.5 : 0.5, i > 1 ? 1.5 : 0.5, 0));
        box.addFaceRaw({0, 1, 2, 3}, {{4, 5, 6, 7}}, forma::Vec3(0, 0, 1));
        box.addFaceRaw({4, 5, 6, 7}, {}, forma::Vec3(0, 0, 1));
        box.faces[1].front.material = 0;
        box.vertices[0].paint = {{0, 0.5f, 1.75f}};
        const nlohmann::json body = {{"format", "Forma"}, {"version", 4}, {"mesh", 1},
                                     {"components", {{{"name", "Part"}, {"mesh", 0}}}},
                                     {"instances", {{{"component", 0}, {"transform", {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 1, 1}}}}}};
        const std::string mesh = packMesh(box), none = packMesh(Mesh()), file = writeBodyFile(body.dump(), {mesh, none});
        Model r;
        CHECK(loadForma({file.begin(), file.end()}, r, err));
        CHECK(r.stats.triangles == 10 && std::fabs(r.max.x - 2) < 1e-5f && std::fabs(r.max.y - 1) < 1e-5f);   // (8 round the hole, 2 in it)
        ModelState st;
        CHECK(readFormaState({file.begin(), file.end()}, st, err) && st.defs.size() == 1 && st.defs[0].mesh.faces.size() == 2 &&
              st.defs[0].mesh.faces[0].holes.size() == 1 && st.defs[0].mesh.vertices.size() == 8);
        auto bytes = [](const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); };
        Files scene;
        scene["scene.json"] = bytes(R"({"format":"Scena","version":2,"body":"(newer) ","binaryBody":"body.forma","materials":[]})");
        scene["body.forma"] = bytes(file);
        CHECK(loadForma(writeZip(scene), r, err) && r.stats.triangles == 10);
        scene["body.forma"] = bytes(file.substr(0, file.size() - 40));
        CHECK(!loadForma(writeZip(scene), r, err) && !err.empty());
        std::string wrong = file;
        wrong[file.find("MESH") + 16] = char(0x7F);   // (more vertices than there is room for)
        CHECK(!loadForma(bytes(wrong), r, err) && !err.empty());
        nlohmann::json twice = body;   // (one mesh named again and again: a small file made huge)
        twice["components"].push_back({{"name", "Again"}, {"mesh", 0}});
        CHECK(!loadForma(bytes(writeBodyFile(twice.dump(), {mesh, none})), r, err));
    }
    // water (Forma's func_water): plain geometry, not walked on, its top face the water's outline and level; a painted
    // weight with a size (the Surface Painter's) reads
    {
        nlohmann::json quad = {{"name", "Water"},
                               {"vertices", {{0, 0, 0}, {2, 0, 0}, {2, 2, 0}, {0, 2, 0}}},
                               {"faces", {{{"outer", {0, 1, 2, 3}}, {"normal", {0, 0, 1}}}}}};
        nlohmann::json j = {{"format", "Forma"},
                            {"vertices", {{-5, -5, 0}, {5, -5, 0}, {5, 5, 0}}},
                            {"faces", {{{"outer", {0, 1, 2}}}}},
                            {"paint", {{0, 0, 0.5, 1.75}, {1, 0, 0.5}}},
                            {"materials", {{{"name", "Tall Grass"}, {"surfaceOnly", true}}}},
                            {"components", {quad}},
                            {"instances", {{{"component", 0}, {"transform", {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 1.5, 1}}, {"collision", false},
                                            {"entity", {{"classname", "func_water"}, {"targetname", "pond"}}}}}}};
        const std::string s = j.dump();
        Model r;
        CHECK(loadForma({s.begin(), s.end()}, r, err));
        CHECK(r.water.size() == 1 && std::fabs(r.water[0].level - 1.5f) < 1e-4f);
        CHECK(r.water.size() == 1 && r.water[0].flat && r.water[0].contains({1, 1, -1}) && !r.water[0].contains({1, 2, -1}));
        CHECK(r.water.size() == 1 && !r.water[0].contains({3, 1, -1}) && !r.water[0].contains({1, 1, 1}));
        // a volume (a box 2 x 2 x 2 from z = 1.5): in it only between its bottom and its top, its surface over it
        nlohmann::json box = {{"name", "Tank"},
                              {"vertices", {{0, 0, 0}, {2, 0, 0}, {2, 2, 0}, {0, 2, 0}, {0, 0, 2}, {2, 0, 2}, {2, 2, 2}, {0, 2, 2}}},
                              {"faces", {{{"outer", {0, 3, 2, 1}}, {"normal", {0, 0, -1}}}, {{"outer", {4, 5, 6, 7}}, {"normal", {0, 0, 1}}},
                                         {{"outer", {0, 1, 5, 4}}, {"normal", {0, -1, 0}}}, {{"outer", {1, 2, 6, 5}}, {"normal", {1, 0, 0}}},
                                         {{"outer", {2, 3, 7, 6}}, {"normal", {0, 1, 0}}}, {{"outer", {3, 0, 4, 7}}, {"normal", {-1, 0, 0}}}}}};
        j["components"] = {box};
        j["instances"][0]["entity"]["shader"] = "void main() { frag = vec4(1.0); }";
        const std::string s2 = j.dump();
        Model r2;
        CHECK(loadForma({s2.begin(), s2.end()}, r2, err));
        CHECK(r2.water.size() == 1 && !r2.water[0].flat && std::fabs(r2.water[0].level - 3.5f) < 1e-4f && !r2.water[0].shader.empty());
        if (r2.water.size() == 1) {
            const ModelWater& w = r2.water[0];
            CHECK(w.contains({1, 2, -1}) /* (under its quads' diagonals) */ && w.contains({0.5f, 3.4f, -1.5f}) && w.contains({1, 1.6f, -1}));
            CHECK(!w.contains({1, 1.4f, -1}) && !w.contains({1, 3.6f, -1}) && !w.contains({3, 2, -1}) && !w.contains({1, 2, 1}));
            CHECK(std::fabs(w.surfaceAbove({1, 2, -1}) - 3.5f) < 1e-4f);
        }
    }
    // a mirror (func_mirror): a pane's front and back, not its rims; where it stands, whatever way it is turned
    {
        nlohmann::json pane = {{"name", "Mirror"},
                               {"vertices", {{0, 0, 0}, {2, 0, 0}, {2, 0.1, 0}, {0, 0.1, 0}, {0, 0, 3}, {2, 0, 3}, {2, 0.1, 3}, {0, 0.1, 3}}},
                               {"faces", {{{"outer", {0, 3, 2, 1}}, {"normal", {0, 0, -1}}}, {{"outer", {4, 5, 6, 7}}, {"normal", {0, 0, 1}}},
                                          {{"outer", {0, 1, 5, 4}}, {"normal", {0, -1, 0}}}, {{"outer", {2, 3, 7, 6}}, {"normal", {0, 1, 0}}},
                                          {{"outer", {1, 2, 6, 5}}, {"normal", {1, 0, 0}}}, {{"outer", {3, 0, 4, 7}}, {"normal", {-1, 0, 0}}}}}};
        nlohmann::json j = {{"format", "Forma"}, {"vertices", nlohmann::json::array()}, {"faces", nlohmann::json::array()}, {"components", {pane}},
                            {"instances", {{{"component", 0}, {"transform", {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 5, 0, 1, 1}},
                                            {"entity", {{"classname", "func_mirror"}, {"targetname", "glass"}}}}}}};
        for (const bool flipped : {false, true}) {   // (turned round by a mirroring transform: its sides still face out)
            if (flipped) j["instances"][0]["transform"] = {-1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 7, 0, 1, 1};
            const std::string s = j.dump();
            Model r;
            CHECK(loadForma({s.begin(), s.end()}, r, err) && r.mirrors.size() == 2);
            for (const ModelMirror& m : r.mirrors) {
                CHECK(std::fabs(m.w - 2) < 1e-4f && std::fabs(m.h - 3) < 1e-4f && m.shape.size() == 6);
                CHECK(std::fabs(m.at.x - 6) < 1e-4f && std::fabs(m.at.y - 2.5f) < 1e-4f && std::fabs(m.up.y - 1) < 1e-4f);
                const float out = m.at.z > -0.05f ? 1.0f : -1.0f;   // (Forma's y 0 is Spatia's z 0: that side faces +z)
                CHECK(std::fabs(m.normal.z - out) < 1e-4f);
            }
        }
        nlohmann::json many = j;
        for (int i = 0; i < 40; ++i) many["instances"].push_back(j["instances"][0]);
        const std::string s = many.dump();
        Model r;
        CHECK(loadForma({s.begin(), s.end()}, r, err) && r.mirrors.size() == MAX_LEVEL_MIRRORS);
    }
    // detail (func_detail) gets a reach by its size; a level cut into chunks keeps every triangle, each chunk small
    {
        nlohmann::json quad = {{"name", "Tree"},
                               {"vertices", {{0, 0, 0}, {1, 0, 0}, {1, 0, 2}, {0, 0, 2}}},
                               {"faces", {{{"outer", {0, 1, 2, 3}}}}}};
        nlohmann::json v = nlohmann::json::array(), f = nlohmann::json::array();
        for (int i = 0; i <= 10; ++i)
            for (int k = 0; k <= 10; ++k) v.push_back({i * 20.0, k * 20.0, 0.0});
        for (int i = 0; i < 10; ++i)
            for (int k = 0; k < 10; ++k) f.push_back({{"outer", {i * 11 + k, (i + 1) * 11 + k, (i + 1) * 11 + k + 1, i * 11 + k + 1}}});
        nlohmann::json j = {{"format", "Forma"}, {"vertices", v}, {"faces", f}, {"components", {quad}},
                            {"instances", {{{"component", 0}, {"transform", {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 5, 5, 0, 1}}, {"collision", false},
                                            {"entity", {{"classname", "func_detail"}}}}}}};
        const std::string s = j.dump();
        Model r;
        CHECK(loadForma({s.begin(), s.end()}, r, err));
        float reach = 0;
        size_t before = 0;
        for (const ModelBatch& b : r.batches) reach = std::max(reach, b.farCut), before += b.indices.size();
        CHECK(reach >= 100 && reach <= 200);   // (2 m tall: some 110 m, in steps: 200)
        chunkModel(r, 32);
        size_t after = 0, chunks = 0;
        bool small = true;
        for (const ModelBatch& b : r.batches) {
            after += b.indices.size(), chunks += b.farCut == 0;
            float lo = 1e30f, hi = -1e30f;
            for (const ModelVertex& mv : b.verts) lo = std::min(lo, mv.pos[0]), hi = std::max(hi, mv.pos[0]);
            small = small && hi - lo <= 32 + 20;
        }
        CHECK(after == before && chunks >= 25 && small);
    }
    // a component with its own rig (Forma packs bones with their geometry), placed twice: each copy has its own bones,
    // its vertices skinned by them
    {
        nlohmann::json v = nlohmann::json::array(), f = nlohmann::json::array(), w = nlohmann::json::array();
        for (int i = 0; i < 8; ++i) {
            v.push_back({(i & 1) ? 1.0 : 0.0, (i & 2) ? 1.0 : 0.0, (i & 4) ? 2.0 : 0.0});
            w.push_back({{"v", i}, {"bones", {(i & 4) ? 1 : 0}}, {"weights", {1.0}}});
        }
        const int F[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}};
        for (auto& q : F) f.push_back({{"outer", {q[0], q[1], q[2], q[3]}}});
        nlohmann::json comp = {{"name", "rigged"}, {"vertices", v}, {"faces", f},
                               {"skeleton", {{"bones", {{{"name", "low"}, {"head", {0.5, 0.5, 0}}, {"tail", {0.5, 0.5, 1}}},
                                                        {{"name", "up"}, {"parent", 0}, {"head", {0.5, 0.5, 1}}, {"tail", {0.5, 0.5, 2}}}}},
                                             {"weights", w}}}};
        auto at = [](double x) { return nlohmann::json{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, 0, 0, 1}; };
        nlohmann::json j = {{"format", "Forma"}, {"vertices", nlohmann::json::array()}, {"faces", nlohmann::json::array()},
                            {"components", {comp}}, {"instances", {{{"component", 0}, {"transform", at(0)}}, {{"component", 0}, {"transform", at(5)}}}}};
        const std::string s = j.dump();
        Model r;
        CHECK(loadForma({s.begin(), s.end()}, r, err) && r.bones.size() == 4 && r.stats.bones == 4);
        CHECK(r.bones.size() == 4 && r.bones[1].parent == 0 && r.bones[3].parent == 2 && std::fabs(r.bones[2].head.x - 5.5f) < 1e-4f);
        bool ok = !r.batches.empty();
        for (const ModelBatch& b : r.batches)
            for (const ModelVertex& mv : b.verts) {
                const int copy = mv.pos[0] > 3 ? 2 : 0, upper = mv.pos[1] > 1 ? 1 : 0;   // (Y up here)
                ok = ok && mv.weight[0] == 1 && mv.bone[0] == copy + upper;
            }
        CHECK(ok);   // each copy's vertices follow that copy's bones, the top ones the upper bone
    }
    // a face with a hole: a square ring is 8 triangles
    {
        nlohmann::json j = {{"format", "Forma"},
                            {"vertices", {{0, 0, 0}, {4, 0, 0}, {4, 4, 0}, {0, 4, 0}, {1, 1, 0}, {3, 1, 0}, {3, 3, 0}, {1, 3, 0}}},
                            {"faces", {{{"outer", {0, 1, 2, 3}}, {"holes", {{7, 6, 5, 4}}}, {"normal", {0, 0, 1}}}}}};
        const std::string s = j.dump();
        Model r;
        CHECK(loadForma({s.begin(), s.end()}, r, err) && r.stats.triangles == 8);
    }
    // what is not a model, or a broken one, is turned away, never crashes
    for (const char* bad : {"", "{", "[]", "{\"format\":\"Forma\",\"faces\":[{\"outer\":[0,1,99]}],\"vertices\":[[0,0,0]]}",
                            "{\"format\":\"Other\"}", "{\"format\":\"Forma\",\"instances\":[{\"component\":5}],\"components\":[]}"}) {
        Model r;
        const std::string s = bad;
        const bool ok = loadForma({s.begin(), s.end()}, r, err);
        CHECK(!ok || r.stats.triangles == 0);
    }
    // components inside themselves can't loop for ever
    {
        nlohmann::json comp = {{"name", "a"}, {"vertices", {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}}, {"faces", {{{"outer", {0, 1, 2}}}}}};
        nlohmann::json j = {{"format", "Forma"}, {"components", {comp}},
                            {"instances", {{{"component", 0}}, {{"component", 0}, {"parent", 0}}}}};
        const std::string s = j.dump();
        Model r;
        CHECK(!loadForma({s.begin(), s.end()}, r, err));
    }
    // Forma's own sample reads
    if (fs::exists("../Forma/samples/stairs.forma")) {
        Model r;
        CHECK(loadModelFile("../Forma/samples/stairs.forma", r, err) && r.stats.triangles > 0);
    }
    // the box: its size, Y up
    {
        Model r;
        CHECK(loadForma(boxForma(0.5, 0.3, 0.2), r, err));
        CHECK(std::fabs(r.stats.size.x - 0.5f) < 1e-4f && std::fabs(r.stats.size.y - 0.2f) < 1e-4f && std::fabs(r.stats.size.z - 0.3f) < 1e-4f);
    }
#ifdef SPATIA_PRIVATE_TESTS
    testPrivateAvatar();   // (an avatar of the user's own, kept out of the public repository)
    testPrivateLobbyWalls();
#endif
    std::printf("[ ok ] models\n");
}

// Forma's Material Brush paint (a face's mask, Animus/src/core/PaintMask.h) read by both readers, as layers over the
// face: a material's (its slot and those below it) and the colour's, over the mask's pages and their index
// Forma's look (Animus' render/Shading.h): a level's sun and sky, which materials are physically based, its lights
static void testFormaLook() {
    std::string err;
    nlohmann::json j = {{"format", "Forma"},
                        {"vertices", {{-5, -5, 0}, {5, -5, 0}, {5, 5, 0}}},
                        {"faces", {{{"outer", {0, 1, 2}}}}},
                        {"materials", {{{"name", "Plain"}}, {{"name", "Shiny"}, {"pbr", true}}, {{"name", "Cut"}, {"cutout", true}}}},
                        {"objects", {{{"kind", "spot"}, {"pos", {0, 0, 3}}, {"target", {0, 0, 0}}, {"softness", 0.7}, {"intensity", 2}}}},
                        {"view", {{"style", {{"sun", true}, {"sunAzimuth", 90}, {"sunAltitude", 30}, {"sunIntensity", 99},
                                             {"skyColor", {0.1, 0.2, 0.3, 1}}, {"groundColor", {0.4, 0.5, 7, 1}}}}}}};
    const std::string s = j.dump();
    Model r;
    CHECK(loadForma({s.begin(), s.end()}, r, err));
    CHECK(r.materials.size() == 3 && !r.materials[0].pbr && r.materials[1].pbr && r.materials[2].pbr);
    forma::ModelState lamps;   // (and as Animus draws them, whatever else is among them)
    nlohmann::json jl = j;
    for (const char* bad : {R"({"kind": "camera", "pos": [0, 0, 0]})", R"({"kind": "point", "pos": ["x"]})", R"({"kind": "point", "pos": [1, 2, 3], "enabled": false, "intensity": -4})", "7"})
        jl["objects"].push_back(nlohmann::json::parse(bad));
    const std::string sl = jl.dump();
    CHECK(readFormaState({sl.begin(), sl.end()}, lamps, err) && lamps.objects.size() == 2 && lamps.objects[0].kind == forma::SceneObject::SpotLight);
    CHECK(lamps.objects.size() == 2 && lamps.objects[0].pos.z == 3 && lamps.objects[0].intensity == 2 && !lamps.objects[1].enabled && lamps.objects[1].intensity == 0);
    CHECK(r.lights.size() == 1 && r.lights[0].kind == ModelLight::Spot && std::fabs(r.lights[0].softness - 0.7f) < 1e-6f);
    CHECK(r.sky.set && r.sky.sun && r.sky.azimuth == 90 && r.sky.altitude == 30);
    CHECK(r.sky.intensity == 10 && std::fabs(r.sky.sky[2] - 0.3f) < 1e-6f && r.sky.ground[2] == 1);   // (capped)
    // no style: Forma's own sun and sky
    j.erase("view");
    const std::string s2 = j.dump();
    Model r2;
    CHECK(loadForma({s2.begin(), s2.end()}, r2, err) && !r2.sky.set && r2.sky.azimuth == 207);
    // the lights as the shaders take them: the strongest first, a spot's cone and edge
    namespace sh = animus::shading;
    std::vector<sh::Light> ls(sh::kMaxLights + 3);
    for (size_t i = 0; i < ls.size(); ++i) ls[i].intensity = double(i + 1);
    ls[0].kind = sh::Light::Spot, ls[0].coneAngle = 60, ls[0].softness = 0.5, ls[0].intensity = 1000, ls[0].aim = animus::Vec3(0, 0, -2);
    const sh::LightUniforms u = sh::packLights(ls);
    CHECK(u.count == sh::kMaxLights && u.color[0] > 999 && u.param[0] == 1);
    CHECK(std::fabs(u.param[2] - std::cos(30 * 3.14159265 / 180)) < 1e-5 && std::fabs(u.inner[0] - std::cos(15 * 3.14159265 / 180)) < 1e-5);
    CHECK(std::fabs(u.dir[2] - 1) < 1e-6);   // (towards the light)
    // the sun: warm and dim when low, gone below the horizon; the sky dims with it
    const sh::Environment noon = sh::environment(true, animus::Vec3(0, 0, 1), 1, {}, {}, {});
    const sh::Environment night = sh::environment(true, animus::Vec3(0, 0.99, -0.14).normalized(), 1, {}, {}, {});
    CHECK(noon.sunColor.x > 0.5 && night.sunColor.length() < 1e-9 && night.envSky.x < noon.envSky.x);
}

static void testFormaMasks() {
    // a tile: the material in slot 0 over its left half, red paint on one texel
    Image img;
    img.w = forma::kMaskTile, img.h = 2 * forma::kMaskTile;
    img.rgba.assign(size_t(img.w) * img.h * 4, 0);
    for (int y = 0; y < forma::kMaskTile; ++y)
        for (int x = 0; x < forma::kMaskTile / 2; ++x) img.px(x, y)[0] = 255;
    img.px(40, forma::kMaskTile + 10)[0] = 255, img.px(40, forma::kMaskTile + 10)[3] = 255;
    const std::string path = (fs::temp_directory_path() / "spatia-mask-test.png").string();
    CHECK(savePng(path, img));
    const std::vector<uint8_t> png = readFile(path);
    fs::remove(path);
    std::string b64;
    {
        static const char* A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        size_t i = 0;
        for (; i + 2 < png.size(); i += 3) {
            const uint32_t v = uint32_t(png[i]) << 16 | uint32_t(png[i + 1]) << 8 | png[i + 2];
            b64 += A[v >> 18 & 63], b64 += A[v >> 12 & 63], b64 += A[v >> 6 & 63], b64 += A[v & 63];
        }
        if (i < png.size()) {
            const uint32_t v = uint32_t(png[i]) << 16 | (i + 1 < png.size() ? uint32_t(png[i + 1]) << 8 : 0);
            b64 += A[v >> 18 & 63], b64 += A[v >> 12 & 63], b64 += i + 1 < png.size() ? A[v >> 6 & 63] : '=', b64 += '=';
        }
    }
    const nlohmann::json mask = {{"origin", {0, 0, 0}}, {"u", {100, 0, 0}}, {"v", {0, 100, 0}}, {"mats", {0, -1, -1, -1}},
                                 {"tiles", {{0, 0}}}, {"pictures", {{{"data", b64}}}}};
    const nlohmann::json j = {{"format", "Forma"},
                              {"vertices", {{0, 0, 0}, {0.6, 0, 0}, {0.6, 0.6, 0}, {0, 0.6, 0}}},
                              {"faces", {{{"outer", {0, 1, 2, 3}}, {"normal", {0, 0, 1}}, {"mask", mask}}}},
                              {"materials", {{{"name", "Brick"}}}}};
    const std::string s = j.dump();
    std::string err;
    auto check = [&](const Model& m, const char* how) {
        int mat = 0, colour = 0, other = 0;
        bool sized = true, info = true;
        for (const ModelBatch& b : m.batches) {
            if (b.maskPage < 0) { ++other; continue; }
            sized = sized && b.layer && b.maskVerts.size() == b.verts.size() && !b.verts.empty();
            if (b.maskColour) ++colour, info = info && b.material == -1;
            else {
                ++mat;
                for (const auto& mv : b.maskVerts) info = info && mv[5] == 4.0f && mv[3] == 1.0f && mv[4] == 1.0f;   // (slot 0, below it: slot 0; one tile)
            }
        }
        CHECK(mat == 1 && colour == 1 && other == 1 && sized && info);
        // one material: a page of a byte a texel, its colour beside it (some was painted)
        CHECK(m.masks.pages.size() == 1 && m.masks.pages[0].one && !m.masks.pages[0].color.empty() && m.masks.indexRows() == 1);
        // the tile's texel (10, 10), through the index: its cell's, on the page. As read, the mask was laid out again
        // from the corner of its face's box (two texels round it): that texel is (12, 12) now, the red one (42, 12)
        const uint8_t* e = m.masks.index.data();
        CHECK(e[3] == 255);
        const int px = e[0] * forma::kMaskCell + 1 + 12, py = e[1] * forma::kMaskCell + 1 + 12;
        CHECK(m.masks.pages[0].cover.size() == size_t(forma::kMaskPageSize) * forma::kMaskPageSize);
        CHECK(m.masks.pages[0].cover[size_t(py) * forma::kMaskPageSize + px] == 255);
        CHECK(m.masks.pages[0].cover[size_t(py) * forma::kMaskPageSize + px + 30] == 0);   // (its right half: not painted)
        CHECK(m.masks.pages[0].color[(size_t(py) * forma::kMaskPageSize + px + 30) * 4 + 3] == 255);
        if (!(mat == 1 && colour == 1)) std::printf("  (masks read by %s)\n", how);
    };
    Model r;
    CHECK(loadForma({s.begin(), s.end()}, r, err));
    check(r, "loadForma");
    forma::ModelState st;
    CHECK(readFormaState({s.begin(), s.end()}, st, err));
    CHECK(st.mesh.faces.size() == 1 && st.mesh.faces[0].mask && st.mesh.faces[0].mask->tiles.size() == 1);
    Model shown;
    shown.materials = r.materials;
    appendFormaMesh(st.mesh, forma::Mat4(), -1, shown);
    check(shown, "appendFormaMesh");
    // a mask that is no picture, or too many tiles: read as none
    nlohmann::json bad = j;
    bad["faces"][0]["mask"]["pictures"][0]["data"] = "AAAA";
    const std::string sb = bad.dump();
    Model rb;
    CHECK(loadForma({sb.begin(), sb.end()}, rb, err) && rb.masks.pages.empty());
    // the budget on a model's paint, all told (Animus': kMaxMaskBytes, as Forma reads it): a big world's painted
    // paths (some 100000 tiles of one material) are kept whole; past it, a mask that does not fit is left out, never
    // read in part
    CHECK(forma::kMaxMaskBytes >= size_t(100000) * forma::kMaskTexels);
    const nlohmann::json& mj = j["faces"][0]["mask"];
    const std::vector<forma::Vec3> corners = {{0, 0, 0}, {0.6, 0, 0}, {0.6, 0.6, 0}, {0, 0.6, 0}};
    forma::MaskBudget budget;
    budget.left = 2 * forma::kMaskTexels + forma::kMaskTileBytes;   // (two tiles of one material, and a colour: one tile, with its colour, fits)
    auto first = readFormaMask(mj, 4, corners, budget);
    CHECK(first && first->tiles.size() == 1 && !budget.over && budget.left == forma::kMaskTexels);
    CHECK(!readFormaMask(mj, 4, corners, budget) && budget.over && budget.left == forma::kMaskTexels);
    // its materials past the model's: none
    forma::MaskBudget all;
    auto none = readFormaMask(mj, 0, corners, all);
    CHECK(none && none->mats[0] == -1);
}

// a level's materials read whole for Animus' renderer (client/level_renderer): colours, pictures, maps, surface
static void testFormaMaterials() {
    std::printf("forma materials (whole, for Animus' renderer)\n");
    // (a 1x1 PNG)
    const std::string png = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8DwHwAFBQIAX8jx0gAAAABJRU5ErkJggg==";
    nlohmann::json mat = {{"name", "Grass"}, {"color", {0.2, 0.6, 0.1, 1}}, {"opacity", 0.9}, {"pbr", true}, {"baseStrength", 0.75},
                          {"texture", {{"mime", "image/png"}, {"width", 2.5}, {"height", 1.5}, {"data", png}}},
                          {"emission", {1, 0.5, 0, 2}},
                          {"maps", {{"normal", {{"strength", 1.5}, {"texture", {{"data", png}}}}}, {"roughness", {{"strength", 0.3}}}}},
                          {"shaderOn", true}, {"shader", "void surface() {}"}, {"shaderProps", {{"uTint", {1, 0, 0, 1}}}},
                          {"surface", {{"relief", {{"amount", 0.2}, {"pattern", "noise"}}}}}, {"cutout", true}};
    nlohmann::json j = {{"format", "Forma"}, {"version", 1}, {"materials", {mat, {{"name", "Bad"}, {"texture", {{"data", 7}}}, {"color", "x"}}}}};
    const std::string s = j.dump();
    std::string err;
    forma::ModelState st;
    CHECK(readFormaState({s.begin(), s.end()}, st, err, true));
    CHECK(st.materials.size() == 2);
    if (st.materials.size() == 2) {
        const forma::Material& m = st.materials[0];
        CHECK(m.name == "Grass" && std::fabs(m.color.g - 0.6f) < 1e-5f && std::fabs(m.opacity - 0.9f) < 1e-5f && m.pbr);
        CHECK(std::fabs(m.baseStrength - 0.75f) < 1e-5f && m.cutout && m.shaderOn && m.shaderProps.count("uTint"));
        CHECK(m.hasTexture() && m.texture.worldWidth == 2.5 && m.texture.worldHeight == 1.5 && m.texture.revision != 0);
        CHECK(m.hasMap(forma::MapNormal) && std::fabs(m.maps[forma::MapNormal].strength - 1.5f) < 1e-5f);
        CHECK(!m.hasMap(forma::MapRoughness) && std::fabs(m.maps[forma::MapRoughness].strength - 0.3f) < 1e-5f);
        CHECK(std::fabs(m.emission.r - 1) < 1e-5f && std::fabs(m.emission.a - 2) < 1e-5f && m.surface.relief > 0.19);
        CHECK(m.texture.revision != m.maps[forma::MapNormal].tex.revision);   // (each picture its own, for the GPU's cache)
        // a material that says nonsense: read as a plain one, never a crash
        const forma::Material& b = st.materials[1];
        CHECK(b.name == "Bad" && !b.hasTexture() && b.color == forma::Material().color);
    }
    // for geometry and physics alone: their names only, no pictures kept
    forma::ModelState plain;
    CHECK(readFormaState({s.begin(), s.end()}, plain, err) && plain.materials.size() == 2 && !plain.materials[0].hasTexture());
}

static void testPolicy() {
    Policy p;
    ModelStats s;
    s.bytes = 1000, s.triangles = 100, s.size = {0.5f, 0.5f, 0.5f};
    CHECK(checkAvatar(p, s).empty() && checkProp(p, s, 1).empty());
    p.customAvatars = false;
    CHECK(!checkAvatar(p, s).empty());
    p.maxPropSize = {1, 0.2f, 1};   // only things lower than 20 cm
    CHECK(!checkProp(p, s, 1).empty() && checkProp(p, s, 0.4f).empty());
    p.maxPropTriangles = 50;
    CHECK(!checkProp(p, s, 0.1f).empty());
    Writer w;
    p.write(w);
    Policy q;
    Reader r(w.buf);
    CHECK(q.read(r) && r.done() && q.maxPropTriangles == 50 && !q.customAvatars && std::fabs(q.maxPropSize.y - 0.2f) < 1e-6f);
    std::printf("[ ok ] policy\n");
}

static void testSessions() {
    const std::string dir = (fs::temp_directory_path() / ("spatia-test-" + std::to_string(std::rand()))).string();
    fs::create_directories(dir);
#ifdef _WIN32
    _putenv_s("SPATIA_DATA", dir.c_str());
#else
    setenv("SPATIA_DATA", dir.c_str(), 1);
#endif
    std::string err;
    auto alice = characters::create("Alice", err);
    auto bob = characters::create("Bob", err);
    CHECK(alice && bob && characters::list().size() == 2);
    if (!alice || !bob) return;

    HostConfig cfg;
    cfg.defaults = Abilities::unlimited();   // (these sessions are of other things: everyone may do anything)
    cfg.port = 0;
    cfg.lan = false;
    cfg.password = "secret";
    cfg.policy.serverName = "Test";
    cfg.defaults.maxPropSize = {1, 1, 1};
    Host host;
    std::vector<std::string> logLines;
    host.log = [&](const std::string& s) { logLines.push_back(s); };
    CHECK(host.start(cfg, err, "127.0.0.1"));
    const uint16_t port = host.port();

    // the wrong password: refused, and the session says why
    {
        Session s;
        CHECK(s.connect("127.0.0.1", port, alice->name, alice->keyPath(), "guess", err));
        pump(host, {&s}, [&] { return s.state() == Session::State::Closed; });
        CHECK(s.state() == Session::State::Closed && s.closedWhy.find("password") != std::string::npos);
    }
    Session a, b;
    CHECK(a.connect("127.0.0.1", port, alice->name, alice->keyPath(), "secret", err));
    CHECK(b.connect("127.0.0.1", port, bob->name, bob->keyPath(), "secret", err));
    CHECK(pump(host, {&a, &b}, [&] { return a.state() == Session::State::Joined && b.state() == Session::State::Joined && a.peers.size() == 1 && b.peers.size() == 1; }));
    CHECK(a.serverName == "Test" && a.peers.begin()->second.name == "Bob" && a.peers.begin()->second.uuid == b.myUuid);
    host.setAdmin(a.myUuid);

    // an avatar: sent to the host, counted there, shown to Bob, fetched by him
    const std::vector<uint8_t> av = defaultAvatarForma();
    const std::string avHash = sha256Hex(av);
    fs::remove(assets::path(avHash));
    a.offerAvatar(av);
    CHECK(pump(host, {&a, &b}, [&] { return b.peers.count(a.myId) && b.peers[a.myId].avatarHash == avHash; }));
    CHECK(b.peers[a.myId].avatarStats.triangles == 72);
    CHECK(b.want(avHash));   // (the same machine's cache: here already)

    // the host lowers its avatar limit under it: Alice is told, and shown with the default
    Policy pol = host.policy();
    pol.maxAvatarTriangles = 10;
    host.setPolicy(pol);
    CHECK(pump(host, {&a, &b}, [&] { return !a.avatarProblem.empty() && b.peers[a.myId].avatarHash.empty(); }));
    CHECK(b.policy.maxAvatarTriangles == 10);

    // props (Bob's: Alice, the host, has no limits): one small enough, one too big (and the same one scaled down: fine)
    const std::vector<uint8_t> small = boxForma(0.3, 0.3, 0.3), big = boxForma(1.5, 0.5, 0.5);
    Transform xf;
    xf.pos = {0, 1, -1};
    b.placeProp(small, xf);
    b.placeProp(big, xf);
    CHECK(pump(host, {&a, &b}, [&] { return b.props.size() == 1 && a.props.size() == 1; }));
    bool rejected = false;
    for (const auto& e : b.events) rejected = rejected || (e.kind == Session::Event::Error && e.text.find("bigger") != std::string::npos);
    CHECK(rejected);
    xf.scale = 0.5f;
    b.placeProp(big, xf);
    CHECK(pump(host, {&a, &b}, [&] { return b.props.size() == 2; }));
    // Bob moves one, Alice sees it
    const uint32_t pid = b.props.begin()->first;
    Transform moved = b.props.begin()->second.xf;
    moved.pos = {2, 1, 2};
    b.moveProp(pid, moved, 2);
    CHECK(pump(host, {&a, &b}, [&] { return a.props.count(pid) && std::fabs(a.props[pid].xf.pos.x - 2) < 1e-4f && a.props[pid].holder == b.myId; }));
    // the host shrinks the allowed size: the bigger prop goes
    Abilities smaller = host.config().defaults;
    smaller.maxPropSize = {0.5f, 0.5f, 0.5f};
    host.setDefaultAbilities(smaller);
    CHECK(pump(host, {&a, &b}, [&] { return b.props.size() == 1; }));

    // poses and voice pass between them
    Pose p;
    p.headPos = {1, 1.6f, 0};
    a.sendPose(p);
    a.sendVoice({1, 2, 3});
    int heard = 0;
    b.onVoice = [&](uint32_t from, const std::vector<uint8_t>& d) { heard += from == a.myId && d.size() == 3; };
    CHECK(pump(host, {&a, &b}, [&] { return b.peers[a.myId].posed && heard == 1; }));
    {   // tracked fingers (the right hand's only), and the mouth: as sent, and shown so once eased
        Pose f = p;
        f.flags = POSE_VR | POSE_RIGHT_TRACKED | POSE_FINGERS_R;
        f.visemes[V_AA] = 200;
        for (int g = 0; g < 5; ++g) f.digits[1][g][0] = uint8_t(40 * g + 10), f.digits[1][g][1] = 77, f.digits[1][g][2] = 250, f.digits[1][g][3] = uint8_t(100 + g);
        f.digits[0][2][0] = 99;   // (the left's: not tracked, not sent)
        a.sendPose(f);
        CHECK(pump(host, {&a, &b}, [&] { return b.peers[a.myId].pose.digits[1][4][0] == 170; }));
        const Pose& got = b.peers[a.myId].pose;
        CHECK((got.flags & POSE_FINGERS_R) && !(got.flags & POSE_FINGERS_L) && got.digits[1][0][3] == 100 && got.digits[1][3][2] == 250 && got.digits[0][2][0] == 0);
        CHECK(pump(host, {&a, &b}, [&] { const Pose& sh = b.peers[a.myId].shown; return sh.visemes[V_AA] == 200 && sh.digits[1][4][0] == 170; }));
    }
    {   // body trackers (Spatia OSC): the bones and the hips' height pass through the host as sent
        Pose t = p;
        t.flags = POSE_BODY;
        t.body = {{3, Quat{0, 0, 0.70710678f, 0.70710678f}}, {17, Quat{0.5f, 0.5f, 0.5f, 0.5f}}};
        t.bodyHips = 100;
        a.sendPose(t);
        CHECK(pump(host, {&a, &b}, [&] { return b.peers[a.myId].pose.body.size() == 2; }));
        const Pose& got = b.peers[a.myId].pose;
        CHECK((got.flags & POSE_BODY) && got.bodyHips == 100 && got.body[0].first == 3 && got.body[1].first == 17 &&
              std::fabs(got.body[0].second.z - 0.70710678f) < 1e-3f && std::fabs(got.body[1].second.w - 0.5f) < 1e-3f);
        CHECK(pump(host, {&a, &b}, [&] { return b.peers[a.myId].shown.body.size() == 2; }));
        a.sendPose(p);   // (trackers gone: the pose without them)
        CHECK(pump(host, {&a, &b}, [&] { return b.peers[a.myId].pose.body.empty() && !(b.peers[a.myId].pose.flags & POSE_BODY); }));
    }

    // a photo of Alice's: anyone may pick it up and move it
    uint32_t photoId = 0;
    {
        Image pic;
        pic.w = 64, pic.h = 48;
        pic.rgba.assign(size_t(64 * 48 * 4), 180);
        Transform px;
        px.pos = {-1, 1, -1};
        const size_t had = b.props.size();
        a.placeProp(photoProp(pic, 0.4f), px);
        CHECK(pump(host, {&a, &b}, [&] { return b.props.size() == had + 1; }));
        for (const auto& [id, pr] : b.props)
            if (pr.xf.pos.x == -1) photoId = id;
        CHECK(photoId != 0);
        Transform there = b.props[photoId].xf;
        there.pos.x = -3;
        b.moveProp(photoId, there, 2);
        b.moveProp(photoId, there, 0);
        CHECK(pump(host, {&a, &b}, [&] { return std::fabs(a.props[photoId].xf.pos.x + 3) < 1e-4f && a.props[photoId].holder == 0; }));
    }
    // a screen of each, put up for everyone: each sees both
    Screen pub;
    pub.kind = ScreenKind::Mirror, pub.xf.pos = {0, 1.5f, -3};
    a.placeScreen(pub);
    b.placeScreen(pub);
    CHECK(pump(host, {&a, &b}, [&] { return a.screens.size() == 2 && b.screens.size() == 2; }));
    const size_t propsBefore = b.props.size();

    // Bob blocks Alice: neither sees the other, nor her props; her voice no longer reaches him
    b.block(a.myUuid, true);
    auto noneOfHers = [&] {
        for (const auto& [id, pr] : b.props)
            if (pr.owner == a.myId) return false;
        return true;
    };
    CHECK(pump(host, {&a, &b}, [&] { return b.peers.empty() && a.peers.empty() && noneOfHers(); }));
    // nor each other's screens: Bob, who blocked, none of Alice's; Alice, blocked, none of Bob's
    CHECK(pump(host, {&a, &b}, [&] {
        return a.screens.size() == 1 && a.screens.begin()->second.owner == a.myId && b.screens.size() == 1 && b.screens.begin()->second.owner == b.myId;
    }));
    {   // one put up while blocked doesn't reach the other, nor its moving; Bob can't move Alice's photo
        a.placeScreen(pub);
        CHECK(pump(host, {&a, &b}, [&] { return a.screens.size() == 2; }));
        Screen moved = a.screens.begin()->second;
        moved.xf.pos.x = 5;
        a.updateScreen(moved);
        Transform there = a.props[photoId].xf;
        there.pos.x = 9;
        b.moveProp(photoId, there, 2);
        pump(host, {&a, &b}, [&] { return false; }, 0.2);
        CHECK(b.screens.size() == 1 && b.screens.begin()->second.owner == b.myId);
        CHECK(std::fabs(a.props[photoId].xf.pos.x + 3) < 1e-4f);
    }
    a.sendVoice({4, 5, 6});
    pump(host, {&a, &b}, [&] { return false; }, 0.2);
    CHECK(heard == 1);
    b.block(a.myUuid, false);
    CHECK(pump(host, {&a, &b}, [&] { return b.peers.size() == 1 && a.peers.size() == 1 && b.props.size() == propsBefore; }));
    CHECK(pump(host, {&a, &b}, [&] { return a.screens.size() == 3 && b.screens.size() == 3; }));   // (all of them again)

    // kick, then ban: Bob can't come back, under any name, with his signature
    CHECK(host.kick(b.myId, "testing"));
    CHECK(pump(host, {&a, &b}, [&] { return b.state() == Session::State::Closed && a.peers.empty(); }));
    CHECK(b.closedWhy.find("testing") != std::string::npos);
    Session b2;
    CHECK(b2.connect("127.0.0.1", port, "Robert", bob->keyPath(), "secret", err));
    CHECK(pump(host, {&a, &b2}, [&] { return b2.state() == Session::State::Joined; }));
    CHECK(host.ban(b2.myId, "for good"));
    pump(host, {&a, &b2}, [&] { return b2.state() == Session::State::Closed; });
    Session b3;
    CHECK(b3.connect("127.0.0.1", port, "Bobby", bob->keyPath(), "secret", err));
    pump(host, {&a, &b3}, [&] { return b3.state() == Session::State::Closed; });
    CHECK(b3.state() == Session::State::Closed && b3.closedWhy.find("banned") != std::string::npos);
    CHECK(host.unban(bob ? uuidFromKey([&] { Identity i; std::string e; i.loadOrCreate(bob->keyPath(), e); return i.publicKey(); }()) : ""));

    host.stop();
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("[ ok ] sessions\n");
}

static void testLipsync() {
    // a voice-like sound (a 140 Hz buzz shaped by formants), noise, and quiet: the visemes they should give
    auto voice = [](float f1, float f2, float amp) {
        std::vector<float> x(1024);
        for (size_t i = 0; i < x.size(); ++i) {
            const float t = float(i) / 48000;
            x[i] = amp * (0.25f * std::sin(2 * float(M_PI) * 140 * t) + 0.5f * std::sin(2 * float(M_PI) * f1 * t) + 0.35f * std::sin(2 * float(M_PI) * f2 * t));
        }
        return x;
    };
    auto settle = [](Lipsync& l, const std::vector<float>& x) {
        for (int k = 0; k < 30; ++k) l.update(x, 1.0f / 60);
        return l.weights();
    };
    auto top = [](const std::array<float, VISEME_COUNT>& w) { return int(std::max_element(w.begin(), w.end()) - w.begin()); };
    Lipsync l;
    CHECK(top(settle(l, std::vector<float>(1024, 0.0f))) == V_SIL);
    const auto aa = settle(l, voice(750, 1150, 0.3f));
    CHECK(top(aa) == V_AA && aa[V_AA] > 0.3f);
    const auto ee = settle(l, voice(320, 2300, 0.3f));
    CHECK(ee[V_E] + ee[V_IH] > ee[V_OU] && ee[V_E] + ee[V_IH] > 0.2f);
    const auto oo = settle(l, voice(400, 800, 0.3f));
    CHECK(oo[V_OH] + oo[V_OU] > oo[V_E] + oo[V_IH]);
    std::vector<float> hiss(1024);
    uint32_t r = 1;
    for (float& x : hiss) {   // (white noise, high-passed: an s)
        r = r * 1664525u + 1013904223u;
        x = (float(r >> 8) / 16777216.0f - 0.5f) * 0.4f;
    }
    for (size_t i = hiss.size() - 1; i > 0; --i) hiss[i] -= hiss[i - 1];
    const auto ss = settle(l, hiss);
    CHECK(ss[V_SS] + ss[V_CH] + ss[V_FF] > ss[V_AA]);
    std::printf("[ ok ] lipsync\n");
}

static void testPackaging() {
    // zip: as written, read back; a path out of it refused
    Files f{{"avatar.json", {'{', '}'}}, {"textures/a.png", {1, 2, 3}}};
    std::string err;
    Files back;
    CHECK(readZip(writeZip(f), back, err) && back == f);
    CHECK(cleanPath("../x") == "" && cleanPath("/etc/x") == "" && cleanPath("a/./b\\c") == "a/b/c");
    // the sample avatar and the test world: made, and nothing wrong with them (the sample has no mouth: only that warned of)
    std::vector<uint8_t> av, wd;
    const PackReport ra = buildAvatar("assets/avatars/sample", av);
    if (!ra.ok()) std::printf("%s", ra.text().c_str());
    CHECK(ra.ok() && ra.warnings.size() <= 1 && isZip(av));
    PackKind k;
    CHECK(checkPackage(av, &k).ok() && k == PackKind::Avatar);
    Model m;
    CHECK(loadModel(av, m, err) && m.format == "avatar" && m.avatar.scripts.size() == 1 && m.bone("head") >= 0);
    const PackReport rw = buildWorld("tests/worlds/test", wd);
    if (!rw.ok()) std::printf("%s", rw.text().c_str());
    CHECK(rw.ok() && isZip(wd));
    CHECK(loadModel(wd, m, err) && m.format == "world" && m.stats.triangles > 100);
    // a broken one: every fault named
    Files bad;
    CHECK(readZip(av, bad, err));
    const std::string j = R"({"model": "sample.forma", "materials": {"Body": {"texture": "nope.png"}}, "sliders": [{"name": "x", "shape": "NOPE"}],
                             "toggles": [{"name": "t", "parts": ["NoPart"]}], "scripts": ["scripts/bad.js"], "colour": 1,
                             "params": [{"default": 2}, {"name": "wave", "default": "x"}]})";
    bad["avatar.json"].assign(j.begin(), j.end());
    const std::string js = "function update() { this is not javascript }";
    bad["scripts/bad.js"].assign(js.begin(), js.end());
    const PackReport rb = checkPackage(writeZip(bad));
    auto says = [&](const char* what) { return std::any_of(rb.errors.begin(), rb.errors.end(), [&](const std::string& e) { return e.find(what) != std::string::npos; }); };
    CHECK(!rb.ok() && says("nope.png") && says("NOPE") && says("NoPart") && says("script"));
    CHECK(says("params[0]") && says("params[1]"));   // (a param needs a name; its default is a number)
    CHECK(std::any_of(rb.warnings.begin(), rb.warnings.end(), [](const std::string& w) { return w.find("colour") != std::string::npos; }));
    bad.erase("avatar.json");
    CHECK(!checkPackage(writeZip(bad)).ok());
    std::printf("[ ok ] packaging\n");
}

static void testWorldSession() {
    // the test world hosted: the button pressed by one player opens the door for both
    std::vector<uint8_t> wd;
    CHECK(buildWorld("tests/worlds/test", wd).ok());
    const std::string dir = (fs::temp_directory_path() / ("spatia-world-" + std::to_string(std::rand()))).string();
    fs::create_directories(dir);
    const std::string path = dir + "/test.world";
    CHECK(writeFileBytes(path, wd));
    setenv("SPATIA_DATA", dir.c_str(), 1);
    std::string err;
    auto a = characters::create("A", err), b = characters::create("B", err);
    HostConfig cfg;
    cfg.defaults = Abilities::unlimited();   // (these sessions are of other things: everyone may do anything)
    cfg.port = 0, cfg.lan = false, cfg.level = path;
    Host host;
    CHECK(host.start(cfg, err, "127.0.0.1"));
    Session sa, sb;
    CHECK(sa.connect("127.0.0.1", host.port(), "A", a->keyPath(), "", err) && sb.connect("127.0.0.1", host.port(), "B", b->keyPath(), "", err));
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.state() == Session::State::Joined && sb.state() == Session::State::Joined && !sb.worldPoses.empty(); }));
    WorldEntities w;
    CHECK(w.load(Files([&] { Files f; readZip(wd, f, err); return f; }())["world.forma"], err));
    int door = -1, button = -1;
    for (int i = 0; i < int(w.entities.size()); ++i) {
        if (w.entities[size_t(i)].props.targetname == "door") door = i;
        if (w.entities[size_t(i)].props.targetname == "button") button = i;
    }
    CHECK(door >= 0 && button >= 0 && !w.usable(door) && w.usable(button));   // (the door is the button's: only it opens it)
    sb.worldPoses.clear();
    sa.worldUse(door);   // (not pressable by hand: nothing)
    pump(host, {&sa, &sb}, [&] { return false; }, 0.3);
    bool doorMoved = false;
    for (auto& [i, p] : sb.worldPoses) doorMoved = doorMoved || int(i) == door;
    CHECK(!doorMoved);
    sa.worldUse(button);
    CHECK(pump(host, {&sa, &sb}, [&] {
        for (auto& [i, p] : sb.worldPoses)
            if (int(i) == door && p.b == 1) return true;   // (on its way to "open")
        return false;
    }));
    host.stop();
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("[ ok ] world session\n");
}

static void testPropSession() {
    // the button box: packed and checked; placed in the air it falls to the floor; its button, pressed by one player,
    // raises its flag for the other
    std::vector<uint8_t> pd;
    const PackReport pr = buildProp("assets/props/buttonbox", pd);
    CHECK(pr.ok());
    PackKind kind = PackKind::Unknown;
    CHECK(checkPackage(pd, &kind).ok() && kind == PackKind::Prop);
    PropConfig pc;
    std::vector<uint8_t> forma;
    std::vector<std::pair<std::string, std::string>> scripts;
    CHECK(readProp(pd, pc, forma, scripts) && pc.gravity && pc.mass == 2 && !forma.empty() && scripts.size() == 1);
    {   // a broken one: a mass out of range, a script that won't compile
        Files f;
        std::string e;
        CHECK(readZip(pd, f, e));
        std::string j(f["prop.json"].begin(), f["prop.json"].end());
        j.replace(j.find("\"mass\": 2"), 9, "\"mass\": -5");
        f["prop.json"].assign(j.begin(), j.end());
        const std::string bad = "on(\"start\", function ( {";
        f["scripts/box.js"].assign(bad.begin(), bad.end());
        const PackReport br = checkPackage(writeZip(f));
        bool massErr = false, scriptErr = false;
        for (const auto& er : br.errors) massErr = massErr || er.find("mass") != std::string::npos, scriptErr = scriptErr || er.find("box.js") != std::string::npos;
        CHECK(!br.ok() && massErr && scriptErr);
    }
    const std::string dir = (fs::temp_directory_path() / ("spatia-prop-" + std::to_string(std::rand()))).string();
    fs::create_directories(dir);
    setenv("SPATIA_DATA", dir.c_str(), 1);
    std::string err;
    auto a = characters::create("A", err), b = characters::create("B", err);
    HostConfig cfg;
    cfg.defaults = Abilities::unlimited();   // (these sessions are of other things: everyone may do anything)
    cfg.port = 0, cfg.lan = false;
    Host host;
    CHECK(host.start(cfg, err, "127.0.0.1"));
    Session sa, sb;
    CHECK(sa.connect("127.0.0.1", host.port(), "A", a->keyPath(), "", err) && sb.connect("127.0.0.1", host.port(), "B", b->keyPath(), "", err));
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.state() == Session::State::Joined && sb.state() == Session::State::Joined; }));
    Transform xf;
    xf.pos = {0, 1.5f, -1};
    sa.placeProp(pd, xf);
    CHECK(pump(host, {&sa, &sb}, [&] { return !sb.props.empty() && !sb.propPoses.empty(); }));
    // it falls, and comes to rest on the flat world's floor (its box's bottom at y 0)
    CHECK(pump(host, {&sa, &sb}, [&] { return !sb.props.empty() && std::fabs(sb.props.begin()->second.xf.pos.y) < 0.02f; }, 5));
    const uint32_t id = sb.props.begin()->first;
    WorldEntities w;
    CHECK(w.load(forma, err));
    int button = -1, flag = -1;
    for (int i = 0; i < int(w.entities.size()); ++i) {
        if (w.entities[size_t(i)].props.targetname == "button") button = i;
        if (w.entities[size_t(i)].props.targetname == "flag" && flag < 0) flag = i;
    }
    CHECK(button >= 0 && flag >= 0 && w.usable(button) && !w.usable(flag));
    sb.propPoses.clear();
    sa.propUse(id, button);
    CHECK(pump(host, {&sa, &sb}, [&] {
        for (const auto& p : sb.propPoses)
            if (p.prop == id && int(p.entity) == flag && p.pose.b == 1) return true;   // (on its way "up")
        return false;
    }));
    host.stop();
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("[ ok ] prop session\n");
}

static void testAvatarHeights() {
    // heights within the host's limits (100 .. 200 cm by default): asked too tall, it is the tallest; as made, the
    // default avatar's own height; the admin lowering the limit brings everyone within it, told to all
    Policy pol;
    CHECK(avatarHeightCm(pol, 170, 0) == 170 && avatarHeightCm(pol, 450, 0) == 200 && avatarHeightCm(pol, 30, 0) == 100 &&
          avatarHeightCm(pol, 170, 250) == 200 && avatarHeightCm(pol, 170, 120) == 120);
    const std::string dir = (fs::temp_directory_path() / ("spatia-height-" + std::to_string(std::rand()))).string();
    fs::create_directories(dir);
    setenv("SPATIA_DATA", dir.c_str(), 1);
    std::string err;
    auto a = characters::create("A", err), b = characters::create("B", err);
    HostConfig cfg;
    cfg.defaults = Abilities::unlimited();   // (these sessions are of other things: everyone may do anything)
    cfg.port = 0, cfg.lan = false;
    Host host;
    CHECK(host.start(cfg, err, "127.0.0.1"));
    Session sa, sb;
    CHECK(sa.connect("127.0.0.1", host.port(), "A", a->keyPath(), "", err) && sb.connect("127.0.0.1", host.port(), "B", b->keyPath(), "", err));
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.state() == Session::State::Joined && sb.state() == Session::State::Joined && sa.myHeightCm > 0; }));
    // (as tall as it stands, though the built-in one is a head and two hands in the air)
    const float made = loadDefaultAvatar("").stats.size.y * 100;
    CHECK(made > 150 && made < 190 && loadDefaultAvatar("/nowhere").stats.size.y * 100 == made);
    CHECK(std::fabs(sa.myHeightCm - made) < 0.5f);
    {   // the one the game ships: a whole body, its mouth and blink, its colour and what it wears; light enough for everyone
        std::vector<uint8_t> pack;
        Model robot;
        CHECK(packModelFile("assets/avatars/default/default.glb", pack, err) && loadModel(pack, robot, err));
        int mouths = 0;
        for (int v = 1; v < VISEME_COUNT; ++v) mouths += robot.avatar.visemes[v] >= 0;
        CHECK(mouths == 14 && robot.avatar.blink >= 0 && robot.stats.triangles < 16000 && robot.stats.size.y > 1.5f && robot.stats.size.y < 1.75f);
        CHECK(robot.avatar.sliders.size() == 1 && robot.avatar.sliders[0].hue.size() == 2);
        for (const char* b : {"Hips", "Head", "LeftEye", "LeftHand", "RightLittleDistal", "LeftToes"}) CHECK(robot.bone(b) >= 0);
        int worn = 0;
        for (const AvatarToggle& t : robot.avatar.toggles) worn += t.on && t.parts.size() == 1;
        CHECK(worn == 2);
    }
    sa.setHeight(250);
    CHECK(pump(host, {&sa, &sb}, [&] {
        for (auto& [id, p] : sb.peers)
            if (p.name == "A" && std::fabs(p.heightCm - 200) < 0.01f) return std::fabs(sa.myHeightCm - 200) < 0.01f;
        return false;
    }));
    // nobody hides by being a speck, whatever their game asks: the host holds them to its smallest, for everyone
    for (float cm : {0.00001f, 1.0f, 99.0f}) {
        sa.setHeight(cm);
        CHECK(pump(host, {&sa, &sb}, [&] {
            for (auto& [id, p] : sb.peers)
                if (p.name == "A" && std::fabs(p.heightCm - 100) < 0.01f) return std::fabs(sa.myHeightCm - 100) < 0.01f;
            return false;
        }));
        sa.setHeight(180);
        CHECK(pump(host, {&sa, &sb}, [&] { return std::fabs(sa.myHeightCm - 180) < 0.01f; }));
    }
    sa.setHeight(std::nanf("")), sa.setHeight(170);   // (not a height: nothing changes)
    CHECK(pump(host, {&sa, &sb}, [&] { return std::fabs(sa.myHeightCm - 170) < 0.01f; }));
    Policy lower = host.policy();
    lower.maxAvatarCm = 150;
    host.setPolicy(lower);
    CHECK(pump(host, {&sa, &sb}, [&] {
        for (auto& [id, p] : sa.peers)
            if (p.name == "B" && p.heightCm <= 150.01f) return sa.myHeightCm <= 150.01f && sa.policy.maxAvatarCm == 150;
        return false;
    }));
    host.stop();
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("[ ok ] avatar heights\n");
}

static void testCharacters() {
    // a character is one sealed .character file: made, changed, exported, imported elsewhere, refused when tampered with
    const std::string dir = (fs::temp_directory_path() / ("spatia-chars-" + std::to_string(std::rand()))).string();
    fs::create_directories(dir + "/one"), fs::create_directories(dir + "/two");
    setenv("SPATIA_DATA", (dir + "/one").c_str(), 1);
    std::string err;
    auto c = characters::create("Davy Jones", err);
    CHECK(c && fs::is_regular_file(c->file()) && !c->uuid.empty() && !c->hasAvatar());
    CHECK(characters::list().size() == 1);
    // an avatar put in it: an .avatar as it is
    std::vector<uint8_t> av;
    CHECK(buildAvatar("assets/avatars/sample", av).ok());
    CHECK(writeFileBytes(dir + "/Sample.avatar", av));
    CHECK(characters::setAvatar(*c, dir + "/Sample.avatar", err));
    CHECK(c->avatarName == "Sample.avatar" && c->hasAvatar());
    CHECK(characters::setHeight(*c, 150));
    {
        Files f;
        std::vector<uint8_t> bytes;
        CHECK(readFileBytes(c->file(), bytes, 300u << 20) && readZip(bytes, f, err, 300u << 20, 16));
        CHECK(f.count("character.json") && f.count("identity.key") && f.count("character.sig") && f.count("Sample.avatar"));
        CHECK(f["Sample.avatar"] == av);
    }
    const std::string uuid = c->uuid;
    // its file read again from scratch (the opened folder gone): the same
    fs::remove_all(dir + "/one/characters/.open");
    auto l = characters::list();
    CHECK(l.size() == 1 && l[0].name == "Davy Jones" && l[0].heightCm == 150 && l[0].avatarName == "Sample.avatar" && l[0].uuid == uuid && l[0].hasAvatar());
    CHECK(characters::exportTo(l[0], dir + "/davy.character", err));
    // imported on another machine: the same signature
    setenv("SPATIA_DATA", (dir + "/two").c_str(), 1);
    auto in = characters::importFile(dir + "/davy.character", err);
    CHECK(in && in->uuid == uuid && in->name == "Davy Jones" && in->hasAvatar());
    {
        Identity id;
        CHECK(in && id.loadOrCreate(in->keyPath(), err) && uuidFromKey(id.publicKey()) == uuid);
    }
    CHECK(!characters::importFile(dir + "/davy.character", err));   // (twice: it is here already)
    // tampered with: its name changed without its key's seal
    {
        Files f;
        std::vector<uint8_t> bytes;
        readFileBytes(dir + "/davy.character", bytes, 300u << 20);
        readZip(bytes, f, err, 300u << 20, 16);
        std::string m(f["character.json"].begin(), f["character.json"].end());
        m.replace(m.find("Davy Jones"), 10, "Evil Jones");
        f["character.json"] = std::vector<uint8_t>(m.begin(), m.end());
        writeFileBytes(dir + "/evil.character", writeZip(f));
        setenv("SPATIA_DATA", (dir + "/three").c_str(), 1);
        CHECK(!characters::importFile(dir + "/evil.character", err) && err.find("seal") != std::string::npos);
        CHECK(!characters::importFile(dir + "/Sample.avatar", err));   // (not a character at all)
    }
    // a character kept the old way (a folder) is made into a file, its signature kept
    setenv("SPATIA_DATA", (dir + "/four").c_str(), 1);
    {
        fs::create_directories(dir + "/four/characters/old");
        Identity id;
        CHECK(id.loadOrCreate(dir + "/four/characters/old/identity.key", err));
        writeFileBytes(dir + "/four/characters/old/character.json", std::vector<uint8_t>({'{', '"', 'n', 'a', 'm', 'e', '"', ':', '"', 'O', '"', '}'}));
        auto m = characters::list();
        CHECK(m.size() == 1 && m[0].name == "O" && m[0].uuid == uuidFromKey(id.publicKey()) && fs::is_regular_file(m[0].file()));
        CHECK(!fs::exists(dir + "/four/characters/old"));
        CHECK(characters::remove(m[0]) && characters::list().empty());
    }
    // the libraries: an avatar imported (checked), listed, found, deleted; the game's own kept
    {
        std::string out;
        CHECK(library::importFile(LibKind::Avatar, dir + "/Sample.avatar", out, err) && fs::is_regular_file(out));
        CHECK(library::list(LibKind::Avatar, "", "sam").size() == 1 && library::list(LibKind::Avatar, "", "zzz").empty());
        CHECK(!library::importFile(LibKind::Avatar, dir + "/davy.character", out, err));
        auto items = library::list(LibKind::Avatar, "");
        CHECK(items.size() == 1 && library::remove(items[0], err) && library::list(LibKind::Avatar, "").empty());
        LibItem builtIn{dir + "/Sample.avatar", "Sample", true};
        CHECK(!library::remove(builtIn, err) && fs::exists(dir + "/Sample.avatar"));
        // instances: saved, listed, removed
        Instance i;
        i.name = "My place", i.cfg.port = 4242, i.cfg.password = "pw", i.lastPlayed = nowText();
        CHECK(instances::save(i) && !i.id.empty());
        auto all = instances::list();
        CHECK(all.size() == 1 && all[0].name == "My place" && all[0].cfg.port == 4242 && all[0].cfg.password == "pw");
        CHECK(instances::remove(all[0]) && instances::list().empty());
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("[ ok ] characters, libraries, instances\n");
}

static void testLevelChange() {
    // the admin changes the world: everyone there is told the new level, and the host plays its entities
    std::vector<uint8_t> wd;
    CHECK(buildWorld("tests/worlds/test", wd).ok());
    const std::string dir = (fs::temp_directory_path() / ("spatia-level-" + std::to_string(std::rand()))).string();
    fs::create_directories(dir);
    CHECK(writeFileBytes(dir + "/test.world", wd));
    setenv("SPATIA_DATA", dir.c_str(), 1);
    std::string err;
    auto a = characters::create("A", err);
    HostConfig cfg;
    cfg.defaults = Abilities::unlimited();   // (these sessions are of other things: everyone may do anything)
    cfg.port = 0, cfg.lan = false;   // (the flat world first)
    Host host;
    CHECK(host.start(cfg, err, "127.0.0.1"));
    Session sa;
    CHECK(sa.connect("127.0.0.1", host.port(), "A", a->keyPath(), "", err));
    CHECK(pump(host, {&sa}, [&] { return sa.state() == Session::State::Joined; }));
    CHECK(sa.levelHash.empty());
    CHECK(!host.setLevel(dir + "/missing.world", err));   // (can't be read: nothing changes)
    CHECK(host.config().level.empty());
    CHECK(host.setLevel(dir + "/test.world", err));
    CHECK(pump(host, {&sa}, [&] { return !sa.levelHash.empty() && assets::has(sa.levelHash) && !sa.worldPoses.empty(); }));
    CHECK(sa.levelHash == sha256Hex(wd));
    CHECK(host.setLevel("", err));   // back to the flat world
    CHECK(pump(host, {&sa}, [&] { return sa.levelHash.empty(); }));
    host.stop();
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("[ ok ] the world changed\n");
}

static void testScreenAddress() {
    // a browser for everyone: anyone may take it to another page; only its owner moves it
    const std::string dir = (fs::temp_directory_path() / ("spatia-screen-" + std::to_string(std::rand()))).string();
    fs::create_directories(dir);
    setenv("SPATIA_DATA", dir.c_str(), 1);
    std::string err;
    auto a = characters::create("A", err), b = characters::create("B", err);
    HostConfig cfg;
    cfg.defaults = Abilities::unlimited();   // (these sessions are of other things: everyone may do anything)
    cfg.port = 0, cfg.lan = false;
    Host host;
    CHECK(host.start(cfg, err, "127.0.0.1"));
    Session sa, sb;
    CHECK(sa.connect("127.0.0.1", host.port(), "A", a->keyPath(), "", err) && sb.connect("127.0.0.1", host.port(), "B", b->keyPath(), "", err));
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.state() == Session::State::Joined && sb.state() == Session::State::Joined && sa.peers.size() == 1; }));
    Screen sc;
    sc.kind = ScreenKind::Browser, sc.url = "https://www.youtube.com/", sc.shared = true;
    sc.xf.pos = {1, 2, 3};
    sa.placeScreen(sc);
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.screens.size() == 1 && sa.screens.size() == 1; }));
    Screen theirs = sb.screens.begin()->second;
    theirs.url = "https://en.wikipedia.org/";
    theirs.xf.pos = {9, 9, 9};   // (B may not move it: only its address goes)
    sb.updateScreen(theirs);
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.screens.begin()->second.url == "https://en.wikipedia.org/"; }));
    pump(host, {&sa, &sb}, [&] { return false; }, 0.2);
    CHECK(sa.screens.begin()->second.xf.pos.x == 1 && sb.screens.begin()->second.xf.pos.x == 1);   // (B's own copy put back too)
    CHECK(sb.screens.begin()->second.url == "https://en.wikipedia.org/");
    // locked and pinned by its owner: everyone sees it so, and nobody else may take it to another page
    Screen mine = sa.screens.begin()->second;
    mine.locked = true, mine.pinned = true;
    sa.updateScreen(mine);
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.screens.begin()->second.locked && sb.screens.begin()->second.pinned; }));
    theirs = sb.screens.begin()->second;
    theirs.url = "https://www.google.com/";
    sb.updateScreen(theirs);
    pump(host, {&sa, &sb}, [&] { return false; }, 0.3);
    CHECK(sa.screens.begin()->second.url == "https://en.wikipedia.org/");
    CHECK(sb.screens.begin()->second.url == "https://en.wikipedia.org/");   // (B's own copy put back)
    mine = sa.screens.begin()->second;
    mine.locked = false;   // (unlocked: anyone's address bar again)
    sa.updateScreen(mine);
    CHECK(pump(host, {&sa, &sb}, [&] { return !sb.screens.begin()->second.locked; }));
    theirs = sb.screens.begin()->second;
    theirs.url = "https://www.google.com/";
    sb.updateScreen(theirs);
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.screens.begin()->second.url == "https://www.google.com/"; }));
    CHECK(sa.screens.begin()->second.pinned);
    {   // the flags on the wire
        Screen f;
        f.kind = ScreenKind::Mirror, f.pinned = true;
        Writer w;
        writeScreen(w, f);
        Reader r(w.buf);
        Screen g;
        CHECK(readScreen(r, g) && g.pinned && !g.locked);
    }
    host.stop();
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("[ ok ] a screen's address\n");
}

static std::string httpCall(uint16_t port, const std::string& text) {
    sock::startup();
    const int fd = int(socket(AF_INET, SOCK_STREAM, 0));
    sockaddr_in a{};
    a.sin_family = AF_INET, a.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    if (connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) < 0) return sock::closeSocket(fd), "";
    ::send(fd, text.data(), int(text.size()), sock::NO_SIGPIPE);
    std::string out;
    char buf[4096];
    for (int n; (n = int(::recv(fd, buf, sizeof buf, 0))) > 0;) out.append(buf, size_t(n));
    sock::closeSocket(fd);
    return out;
}

static void testApi() {
    // the local API: only with the token; only private callers; requests answered by the game's thread
    CHECK(privateAddress("127.0.0.1") && privateAddress("192.168.1.40") && privateAddress("10.0.0.7") && privateAddress("172.20.1.1"));
    CHECK(!privateAddress("8.8.8.8") && !privateAddress("172.32.0.1") && !privateAddress("192.169.0.1") && !privateAddress("nonsense"));
    ApiRequest r;
    std::string tok;
    CHECK(parseHttpRequest("POST /api/v1/emotion/?name=Big%20Smile&on=1 HTTP/1.1\r\nHost: x\r\nAuthorization: Bearer abc\r\nContent-Length: 2\r\n\r\n{}", r, tok));
    CHECK(r.method == "POST" && r.path == "/api/v1/emotion" && r.query["name"] == "Big Smile" && r.query["on"] == "1" && r.body == "{}" && tok == "abc");
    CHECK(!parseHttpRequest("POST /x HTTP/1.1\r\nContent-Length: 10\r\n\r\n{}", r, tok));   // (not all of it yet)
    ApiServer api;
    std::string err;
    CHECK(!api.start(0, false, "short", err));   // (a real token is needed)
    const std::string token = "0123456789abcdef0123456789abcdef";
    CHECK(api.start(0, false, token, err) && api.port() != 0);
    std::atomic<bool> stop{false};
    std::thread game([&] {   // (the game's side: answering between "frames")
        while (!stop) {
            api.serve([](const ApiRequest& q) {
                if (q.path == "/api/v1/echo") return ApiResponse{200, R"({"ok":true,"name":")" + q.query.at("name") + "\"}"};
                return ApiResponse{404, R"({"ok":false})"};
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });
    CHECK(httpCall(api.port(), "GET /api/v1/echo?name=a HTTP/1.1\r\n\r\n").rfind("HTTP/1.1 401", 0) == 0);   // (no token)
    CHECK(httpCall(api.port(), "GET /api/v1/echo?name=a&token=wrong HTTP/1.1\r\n\r\n").rfind("HTTP/1.1 401", 0) == 0);
    const std::string ok = httpCall(api.port(), "GET /api/v1/echo?name=Happy HTTP/1.1\r\nAuthorization: Bearer " + token + "\r\n\r\n");
    CHECK(ok.rfind("HTTP/1.1 200", 0) == 0 && ok.find(R"("name":"Happy")") != std::string::npos);
    CHECK(httpCall(api.port(), "GET /api/v1/echo?name=Q&token=" + token + " HTTP/1.1\r\n\r\n").rfind("HTTP/1.1 200", 0) == 0);
    CHECK(httpCall(api.port(), "GET /nope?token=" + token + " HTTP/1.1\r\n\r\n").rfind("HTTP/1.1 404", 0) == 0);
    CHECK(httpCall(api.port(), "garbage\r\n\r\n").rfind("HTTP/1.1 400", 0) == 0);
    stop = true;
    game.join();
    api.stop();
    CHECK(!api.running());
    std::printf("[ ok ] the local API\n");
}

static void testHostileJson() {
    // an avatar.json (or a character's manifest) with every value of the wrong kind: read, never a crash
    nlohmann::json box = nlohmann::json::parse([] { auto b = boxForma(0.5, 0.5, 1.7); return std::string(b.begin(), b.end()); }());
    box["avatar"] = nlohmann::json::parse(R"({
        "scale": "big", "rotate": [1, "x", 3], "blink": 5, "shapes": {"a": "b"},
        "physics": {"x": {"stiffness": "hard", "chain": "yes"}},
        "toggles": [{"name": 3, "default": "on", "expression": 1, "shapes": {"a": "b"}}, {"name": "t", "default": 1}],
        "sliders": [{"name": "s", "shape": 4, "default": "half", "hue": "Body"}],
        "choices": [{"name": "c", "default": "first", "options": [{"name": 1}, 7]}, {"name": "d", "default": 1e300, "options": [{}]}],
        "puppets": [{"name": "p", "right": {"bones": {"Hips": "x"}}}],
        "params": [{"default": "x"}, {"name": "q", "default": [1]}],
        "lights": [{"name": "l", "bone": 2, "intensity": "lots", "default": "on", "switch": 0}],
        "attachments": [{"name": "a", "model": 5, "scale": "huge", "center": "yes"}]})");
    const std::string text = box.dump();
    Model m;
    std::string err;
    bool threw = false;
    try {
        loadModel(std::vector<uint8_t>(text.begin(), text.end()), m, err);
    } catch (...) {
        threw = true;
    }
    CHECK(!threw);
    // a .character whose manifest names its key as a number
    Files f;
    const std::string man = R"({"format": "Spatia character", "name": "x", "publicKey": 12})";
    f["character.json"].assign(man.begin(), man.end());
    f["identity.key"] = {'k'};
    f["character.sig"] = {'s'};
    Character c;
    std::vector<uint8_t> key, avatar;
    threw = false;
    try {
        CHECK(!characters::read(writeZip(f), c, key, avatar, err));
    } catch (...) {
        threw = true;
    }
    CHECK(!threw);
    std::printf("[ ok ] files of the wrong kinds\n");
}

// finger tracking: hands built joint by joint as OpenXR gives them, bent by known angles, read back
static void testHandJoints() {
    struct Q { float x, y, z, w; };
    auto mul = [](Q a, Q b) {
        return Q{a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                 a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
    };
    auto rx = [](float a) { return Q{std::sin(a / 2), 0, 0, std::cos(a / 2)}; };
    auto ry = [](float a) { return Q{0, std::sin(a / 2), 0, std::cos(a / 2)}; };
    auto fwd = [&](Q q) {   // (-Z turned by q)
        const Q r = mul(mul(q, {0, 0, -1, 0}), {-q.x, -q.y, -q.z, q.w});
        return std::array<float, 3>{r.x, r.y, r.z};
    };
    auto set = [](HandJoint& j, std::array<float, 3> p, Q q) {
        j.p[0] = p[0], j.p[1] = p[1], j.p[2] = p[2], j.q[0] = q.x, j.q[1] = q.y, j.q[2] = q.z, j.q[3] = q.w;
    };
    // a hand palm down, the fingers ahead (-Z): each finger's knuckle bend, its two joints', its spread; the thumb's two
    auto make = [&](bool right, const float bends[5][3], const float spread[5], Q base) {
        HandJoint j[HAND_JOINTS];
        const float side = right ? 1.0f : -1.0f;   // (the little finger's side: +X on the right hand)
        auto place = [&](std::array<float, 3> p) {   // (the whole hand turned by base)
            const Q r = mul(mul(base, {p[0], p[1], p[2], 0}), {-base.x, -base.y, -base.z, base.w});
            return std::array<float, 3>{r.x, r.y, r.z};
        };
        set(j[0], place({0, 0, -0.04f}), base), set(j[1], place({0, 0, 0}), base);
        // the thumb: out on its side, pointing ahead and out
        Q q = mul(ry(0.6f * side), Q{0, 0, 0, 1});
        std::array<float, 3> at{-0.03f * side, 0, -0.01f};
        const float tl[3] = {0.04f, 0.035f, 0.03f};
        for (int k = 0; k < 4; ++k) {
            set(j[2 + k], place(at), mul(base, q));
            if (k < 3) {
                const auto d = fwd(q);
                at = {at[0] + d[0] * tl[k], at[1] + d[1] * tl[k], at[2] + d[2] * tl[k]};
                if (k < 2) q = mul(q, rx(-bends[0][k + 1]));   // (the bends at the proximal joint and the distal one)
            }
        }
        for (int f = 1; f < 5; ++f) {
            const float x = (-0.025f + 0.018f * float(f - 1)) * side, len[4] = {0.08f, 0.045f, 0.028f, 0.022f};
            std::array<float, 3> p{x, 0, 0};
            Q fq{0, 0, 0, 1};
            for (int k = 0; k < 5; ++k) {
                set(j[6 + (f - 1) * 5 + k], place(p), mul(base, fq));
                if (k == 4) break;
                const auto d = fwd(fq);
                p = {p[0] + d[0] * len[k], p[1] + d[1] * len[k], p[2] + d[2] * len[k]};
                if (k < 3) fq = mul(fq, mul(k == 0 ? ry(spread[f] * side) : Q{0, 0, 0, 1}, rx(-bends[f][k])));
            }
        }
        return readHand(j, right);
    };
    const float full[3] = {1.45f, 1.65f, 1.25f};
    for (bool right : {false, true})
        for (Q base : {Q{0, 0, 0, 1}, mul(ry(1.1f), rx(-0.7f))}) {   // (as held, and the whole hand turned about)
            const float none[5][3] = {}, nospread[5] = {};
            HandReading open = make(right, none, nospread, base);
            bool flat = true;
            for (int f = 0; f < 5; ++f)
                for (int k = 0; k < 3; ++k) flat = flat && open.curl[f][k] < 0.02f;
            CHECK(flat);
            CHECK(!open.pinch && !open.fist);
            // each joint bent by its own angle: read back as its share
            const float bends[5][3] = {{0, 0.45f, 0.6f}, {0.5f, 0.8f, 0.3f}, {1.0f, 1.2f, 0.9f}, {1.2f, 1.4f, 1.0f}, {1.3f, 1.5f, 1.1f}};
            HandReading r = make(right, bends, nospread, base);
            bool same = std::fabs(r.curl[0][1] - 0.45f / 0.9f) < 0.02f && std::fabs(r.curl[0][2] - 0.6f / 1.0f) < 0.02f;
            for (int f = 1; f < 5; ++f)
                for (int k = 0; k < 3; ++k) same = same && std::fabs(r.curl[f][k] - bends[f][k] / full[k]) < 0.02f;
            CHECK(same);
            CHECK(r.fist);
            // spread: the index finger towards the thumb, the little one away from it, on either hand
            const float sp[5] = {0, 0.2f, 0, 0, -0.2f};
            HandReading s = make(right, none, sp, base);
            CHECK(s.splay[1] > 0.4f && s.splay[4] < -0.4f && std::fabs(s.splay[2]) < 0.05f);
        }
    // the thumb folded across the palm (its tip at the ring finger's knuckle): its base curled, and pinching
    {
        HandJoint j[HAND_JOINTS];
        j[1].p[2] = 0;                                                    // wrist
        j[12].p[0] = -0.007f, j[12].p[2] = -0.08f;                         // middle knuckle
        j[17].p[0] = 0.011f, j[17].p[2] = -0.08f;                          // ring knuckle
        j[5].p[0] = 0.008f, j[5].p[1] = -0.02f, j[5].p[2] = -0.075f;        // thumb tip
        j[10].p[0] = 0.4f;                                                 // index tip far
        HandReading r = readHand(j, true);
        CHECK(r.curl[0][0] > 0.95f && !r.pinch);
        j[10].p[0] = 0.015f, j[10].p[1] = -0.02f, j[10].p[2] = -0.075f;
        CHECK(readHand(j, true).pinch);
    }
}

// signed packages (pack_sign): who made it, and that nothing in it changed since; the creator's project round trip
static void testSigning() {
    const std::string dir = (fs::temp_directory_path() / ("spatia-sign-" + std::to_string(std::rand()))).string();
    fs::create_directories(dir);
    setenv("SPATIA_DATA", dir.c_str(), 1);
    std::string err;
    std::vector<uint8_t> av;
    CHECK(buildAvatar("assets/avatars/sample", av).ok());
    Files f;
    CHECK(readZip(av, f, err));
    Identity id;
    CHECK(id.generate());
    signPackage(f, id, "Tester");
    PackSignature s = verifyPackage(f);
    CHECK(s.state == PackSignature::Valid && s.signer == "Tester" && s.uuid == uuidFromKey(id.publicKey()));
    PackReport r = checkPackage(writeZip(f));
    CHECK(r.ok() && std::any_of(r.info.begin(), r.info.end(), [](const std::string& i) { return i.find("signed by Tester") != std::string::npos; }));
    CHECK(std::none_of(r.warnings.begin(), r.warnings.end(), [](const std::string& w) { return w.find("signature") != std::string::npos; }));
    // changed after signing: a byte of a file, a file added, another name put on it: broken, and the package refused
    Files t = f;
    t["avatar.json"].push_back(' ');
    CHECK(verifyPackage(t).state == PackSignature::Broken && !checkPackage(writeZip(t)).ok());
    t = f;
    t["extra.txt"] = {'x'};
    CHECK(verifyPackage(t).state == PackSignature::Broken);
    t = f;
    {
        std::string js(t[SIGNATURE_FILE].begin(), t[SIGNATURE_FILE].end());
        js.replace(js.find("Tester"), 6, "Mallory");
        t[SIGNATURE_FILE].assign(js.begin(), js.end());
    }
    CHECK(verifyPackage(t).state == PackSignature::Broken);
    unsign(t);
    CHECK(verifyPackage(t).state == PackSignature::None && checkPackage(writeZip(t)).ok());
    // with a character's own key (its file): the same uuid it joins hosts with
    auto maker = characters::create("Maker", err);
    CHECK(maker.has_value());
    if (maker) {
        Files g = f;
        CHECK(signWithCharacter(g, maker->file(), err, &s) && s.state == PackSignature::Valid && s.signer == "Maker" && s.uuid == maker->uuid);
        CHECK(!signWithCharacter(g, dir + "/nope.character", err));
    }

    // the creator: an avatar made from a .forma, its manifest changed, saved signed, opened again
    const std::string model = dir + "/bot.forma";
    std::vector<uint8_t> forma = defaultAvatarForma();
    CHECK(writeFileBytes(model, forma));
    Project p;
    CHECK(Project::create(PackKind::Avatar, model, p, err));
    CHECK(p.kind == PackKind::Avatar && p.modelFile() == "bot.forma" && p.files.count("bot.forma") && p.check().ok());
    nlohmann::json m = p.manifest();
    m["scale"] = 1.1;
    p.setManifest(m);
    PackReport saved;
    CHECK(maker && p.save(dir + "/bot.avatar", maker->file(), saved, err) && saved.ok() && !p.dirty && p.signature.state == PackSignature::Valid);
    Project q;
    CHECK(Project::open(dir + "/bot.avatar", q, err) && q.kind == PackKind::Avatar && q.signature.signer == "Maker");
    CHECK(q.manifest().value("scale", 0.0) == 1.1 && !q.files.count(SIGNATURE_FILE));
    // Forma saved the model again: read again, the manifest kept
    q.modelSource = model;
    forma.insert(forma.end() - 1, ' ');   // (still the same model, other bytes)
    CHECK(writeFileBytes(model, forma) && q.reloadModel(err) && q.files.at("bot.forma") == forma);
    CHECK(q.manifest().value("scale", 0.0) == 1.1 && q.dirty && q.signature.state == PackSignature::None);
    // a world from a level; a prop from a model; files in and out
    Project w;
    CHECK(Project::create(PackKind::World, model, w, err) && w.modelFile() == "bot.forma" && w.check().ok());
    // its places, as the creator's view puts them: the spawn, objects added, moved and taken out again
    CHECK(!w.hasSpawn());
    w.setSpawn({1.5, -2, 0.25});
    CHECK(w.hasSpawn() && w.spawn()[0] == 1.5 && w.spawn()[1] == -2 && w.check().ok());
    size_t oi = 9;
    CHECK(w.addObject(model, {3, 4, 0}, err, &oi) && oi == 0 && w.objectCount() == 1 && w.files.count("models/bot.forma"));
    CHECK(w.addObject(model, {5, 0, 0}, err, &oi) && oi == 1 && w.files.count("models/bot.forma") && !w.files.count("models/bot-2.forma"));   // (the same: shared)
    CHECK(w.manifest().at("objects").at(0).at("position").at(1) == 4 && w.check().ok());
    {
        std::vector<uint8_t> other = forma;
        other.insert(other.end() - 1, ' ');
        fs::create_directories(dir + "/other");
        CHECK(writeFileBytes(dir + "/other/bot.forma", other));
        CHECK(w.addObject(dir + "/other/bot.forma", {0, 0, 0}, err, &oi) && oi == 2 && w.files.count("models/bot-2.forma"));   // (another: its own name)
    }
    w.removeObject(0);
    CHECK(w.objectCount() == 2 && w.files.count("models/bot.forma"));   // (still used by the other)
    w.removeObject(0);
    CHECK(w.objectCount() == 1 && !w.files.count("models/bot.forma") && w.files.count("bot.forma"));   // (the level kept)
    w.removeObject(0);
    CHECK(w.objectCount() == 0 && !w.files.count("models/bot-2.forma"));
    w.clearSpawn();
    CHECK(!w.hasSpawn() && w.check().ok() && w.check().warnings.empty());
    CHECK(!Project::create(PackKind::World, dir + "/bot.avatar", w, err));   // (a level is a .forma)
    Project pr;
    CHECK(Project::create(PackKind::Prop, model, pr, err) && pr.kind == PackKind::Prop && pr.check().ok());
    CHECK(writeFileBytes(dir + "/note.txt", {'h', 'i'}) && pr.addFile(dir + "/note.txt", "docs/note.txt", err) && pr.files.count("docs/note.txt"));
    CHECK(!pr.addFile(dir + "/note.txt", "../up.txt", err) && !pr.addFile(dir + "/note.txt", SIGNATURE_FILE, err));
    pr.removeFile("docs/note.txt");
    CHECK(!pr.files.count("docs/note.txt"));
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("[ ok ] signing\n");
}

// a player new to a host, with nothing in its cache: the host sends it the world, the other players' avatars and the
// props placed, and it keeps them in its own cache (each of the three here has a data folder, so a cache, of its own,
// as separate machines would: the cache's place is read from SPATIA_DATA at each call)

static void testRayPick() {
    // what a ray points at is what is drawn: a part met by its triangles, not its box; pressed only when nothing
    // solid is before it
    using namespace pick;
    auto box = [](std::vector<Tri>& out, vec3 a, vec3 b) {   // (a box's 12 triangles)
        const vec3 c[8] = {{a.x, a.y, a.z}, {b.x, a.y, a.z}, {a.x, b.y, a.z}, {b.x, b.y, a.z}, {a.x, a.y, b.z}, {b.x, a.y, b.z}, {a.x, b.y, b.z}, {b.x, b.y, b.z}};
        const int q[6][4] = {{0, 1, 3, 2}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 3, 7, 6}, {0, 2, 6, 4}, {1, 3, 7, 5}};
        for (auto& f : q)
            for (int k : {1, 2}) {
                Tri t;
                const vec3 p[3] = {c[f[0]], c[f[k]], c[f[k + 1]]};
                for (int i = 0; i < 3; ++i) t.a[i] = (&p[0].x)[i], t.b[i] = (&p[1].x)[i], t.c[i] = (&p[2].x)[i];
                out.push_back(t);
            }
    };
    // an L: a post (x 0..0.2, y 0..2) and a foot (x 0..1, y 0..0.2); its box holds the empty corner (1, 1)
    std::vector<Tri> L;
    box(L, {0, 0, 0}, {0.2f, 2, 0.2f});
    box(L, {0, 0, 0}, {1, 0.2f, 0.2f});
    const vec3 lo{0, 0, 0}, hi{1, 2, 0.2f};
    const mat4 id;
    CHECK(rayPart(L, lo, hi, id, {0.8f, 1.5f, 5}, {0, 0, -1}, 50) < 0);                      // (the empty corner: missed)
    CHECK(std::fabs(rayPart(L, lo, hi, id, {0.1f, 1.5f, 5}, {0, 0, -1}, 50) - 4.8f) < 1e-4f); // (the post: its face)
    CHECK(rayPart(L, lo, hi, id, {0.1f, 1.5f, 5}, {0, 0, -1}, 4) < 0);                       // (out of reach)
    // placed (moved 10 on x, twice as big): the world's ray, its distance in the world
    const mat4 xf = mat4::translate({10, 0, 0}) * mat4::scale(2.0f), inv = mat4::scale(0.5f) * mat4::translate({-10, 0, 0});
    CHECK(std::fabs(rayPart(L, lo, hi, inv, {10.2f, 3, 5}, {0, 0, -1}, 50) - 4.6f) < 1e-4f);
    CHECK(rayPart(L, lo, hi, inv, {11.6f, 3, 5}, {0, 0, -1}, 50) < 0);
    (void)xf;
    // pressing: the nearest usable part, nothing solid before it (a flush button still counts)
    float at = 0;
    CHECK(pressed({{1, true, 1.2f}, {2, true, 1.5f}}, -1, 4, &at) == 1 && std::fabs(at - 1.2f) < 1e-6f);
    CHECK(pressed({{1, true, 1.5f}}, 1.0f, 4) == -1);                 // (behind a wall)
    CHECK(pressed({{1, true, 1.02f}}, 1.0f, 4) == 1);                 // (flush on the wall)
    CHECK(pressed({{1, true, 1.0f}, {3, false, 0.8f}}, -1, 4) == -1); // (a door before it)
    CHECK(pressed({{1, true, 5.0f}}, -1, 4) == -1);                   // (out of reach)
    CHECK(pressed({{2, true, 2.0f}, {1, true, 1.9f}}, 2.5f, 4) == 1);
    {   // walls: a body walked into one is put back out of it, sideways; a floor and a low step aren't walls
        Tri wall;   // (x = 1, a metre either side, two metres high)
        const float W[9] = {1, 0, -1, 1, 2, -1, 1, 0, 1};
        std::copy(W, W + 3, wall.a), std::copy(W + 3, W + 6, wall.b), std::copy(W + 6, W + 9, wall.c);
        Tri floor;
        const float F[9] = {-5, 0, -5, 5, 0, -5, 0, 0, 5};
        std::copy(F, F + 3, floor.a), std::copy(F + 3, F + 6, floor.b), std::copy(F + 6, F + 9, floor.c);
        const vec3 in = wallPush({0.9f, 0, -0.5f}, 0.25f, 1.8f, {&wall, &floor});
        CHECK(std::fabs(in.x + 0.15f) < 1e-3f && std::fabs(in.y) < 1e-6f && std::fabs(in.z) < 1e-3f);   // (back to 25 cm from it)
        CHECK(length(wallPush({0.5f, 0, -0.5f}, 0.25f, 1.8f, {&wall, &floor})) < 1e-6f);                  // (clear of it)
        Tri step;   // (a step 20 cm high: walked up, not into)
        const float S[9] = {1, 0, -1, 1, 0.2f, -1, 1, 0, 1};
        std::copy(S, S + 3, step.a), std::copy(S + 3, S + 6, step.b), std::copy(S + 6, S + 9, step.c);
        CHECK(length(wallPush({0.9f, 0, -0.5f}, 0.25f, 1.8f, {&step})) < 1e-6f);
        Tri low;    // (a rock's side 50 cm high: too high to step onto, so a wall)
        const float R[9] = {1, 0, -1, 1, 0.5f, -1, 1, 0, 1};
        std::copy(R, R + 3, low.a), std::copy(R + 3, R + 6, low.b), std::copy(R + 6, R + 9, low.c);
        CHECK(wallPush({0.9f, 0, -0.5f}, 0.25f, 1.8f, {&low}).x < -0.1f);
        Tri kerb;   // (30 cm: stepped onto)
        const float K[9] = {1, 0, -1, 1, 0.3f, -1, 1, 0, 1};
        std::copy(K, K + 3, kerb.a), std::copy(K + 3, K + 6, kerb.b), std::copy(K + 6, K + 9, kerb.c);
        CHECK(length(wallPush({0.9f, 0, -0.5f}, 0.25f, 1.8f, {&kerb})) < 1e-6f);
        {   // a whole metre in one (slow) frame at a thin wall, moved as World::walk does: in steps of half the radius
            vec3 f{0.2f, 0, -0.5f};
            const int n = int(std::ceil(1.0f / 0.125f));
            for (int i = 0; i < n; ++i) f.x += 1.0f / float(n), f = f + wallPush(f, 0.25f, 1.8f, {&wall, &floor});
            CHECK(f.x < 0.76f);   // (stopped in front of it, never through)
        }
        const vec3 q = closestOnTri({3, 1, 0}, wall);
        CHECK(std::fabs(q.x - 1) < 1e-5f && std::fabs(q.y - 1) < 1e-5f);
    }
    std::printf("[ ok ] ray picking\n");
}


// one-sided unless flagged (Forma's Properties > Flags), and every triangle the way its normals say
static void testSides() {
    using json = nlohmann::json;
    auto side = [](bool flag, bool mirrored) {
        const json quad = json::parse(R"({"name": "Flag", "uid": "f", "vertices": [[0, 0, 0], [1, 0, 0], [1, 1, 0], [0, 1, 0]],
            "faces": [{"outer": [0, 1, 2, 3], "normal": [0, 0, 1]}]})");
        json in = {{"component", 0}};
        in["transform"] = json::array({mirrored ? -1 : 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
        if (flag) in["doubleSided"] = true;
        json j = {{"format", "Forma"}, {"version", 1}};
        for (const char* k : {"vertices", "faces", "materials"}) j[k] = json::array();
        j["components"] = json::array({quad}), j["instances"] = json::array({in});
        const std::string text = j.dump();
        Model m;
        std::string error;
        CHECK(loadModel(std::vector<uint8_t>(text.begin(), text.end()), m, error));
        return m;
    };
    for (const bool mirrored : {false, true})
        for (const bool flag : {false, true}) {
            Model m = side(flag, mirrored);
            CHECK(!m.batches.empty());
            if (m.batches.empty()) continue;
            for (const ModelBatch& b : m.batches) CHECK(b.doubleSided == flag);
            faceOutward(m);
            CHECK(faceOutward(m) == 0);   // (right after once)
            for (ModelBatch& b : m.batches)
                for (size_t t = 0; t + 2 < b.indices.size(); t += 3) {
                    const float *p = b.verts[b.indices[t]].pos, *q = b.verts[b.indices[t + 1]].pos, *r = b.verts[b.indices[t + 2]].pos;
                    CHECK(((q[2] - p[2]) * (r[0] - p[0]) - (q[0] - p[0]) * (r[2] - p[2])) * b.verts[b.indices[t]].normal[1] > 0);
                }
            std::swap(m.batches[0].indices[1], m.batches[0].indices[2]);
            CHECK(faceOutward(m) == 1);
        }
    std::printf("[ ok ] one-sided unless flagged\n");
}

static void testCollisionAndSpawns() {
    // a level from Forma: a component that doesn't collide (only seen: nothing stands on it), one that does; a spawn
    // point (where players come in, facing its target)
    const std::vector<uint8_t> boxBytes = boxForma(1, 1, 1);
    nlohmann::json box = nlohmann::json::parse(std::string(boxBytes.begin(), boxBytes.end()));
    nlohmann::json comp = {{"name", "Bush"}, {"uid", "b"}, {"vertices", box["vertices"]}, {"faces", box["faces"]}};
    auto xf = [](double x) { return nlohmann::json::array({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, 0, 0, 1}); };
    nlohmann::json level = {{"format", "Forma"}, {"version", 1}, {"vertices", nlohmann::json::array()}, {"faces", nlohmann::json::array()},
                            {"materials", nlohmann::json::array()}, {"components", {comp}},
                            {"instances", {{{"component", 0}, {"transform", xf(0)}, {"collision", false}}, {{"component", 0}, {"transform", xf(5)}}}},
                            {"objects", {{{"kind", "spawn"}, {"name", "Start"}, {"pos", {5.5, 0.5, 1}}, {"target", {5.5, 10, 1}}},
                                         {{"kind", "point"}, {"name", "Lamp"}, {"pos", {0, 0, 3}}}}}};
    const std::string text = level.dump();
    Model m;
    std::string err;
    CHECK(loadModel(std::vector<uint8_t>(text.begin(), text.end()), m, err));
    size_t solid = 0, seen = 0;
    for (const ModelBatch& b : m.batches) (b.solid ? solid : seen) += b.indices.size() / 3;
    CHECK(solid == 12 && seen == 12);   // (both drawn; one stood on)
    Ground g;
    g.build(m);
    CHECK(!std::isfinite(g.at(0.5f, -0.5f, 5)));                 // (the bush: walked through)
    CHECK(std::fabs(g.at(5.5f, -0.5f, 5) - 1) < 1e-4f);          // (the other: its top)
    CHECK(m.spawns.size() == 1 && m.lights.size() == 1);          // (a spawn point is no light)
    CHECK(std::fabs(m.spawns[0].pos.x - 5.5f) < 1e-5f && std::fabs(m.spawns[0].pos.y - 1) < 1e-5f && std::fabs(m.spawns[0].pos.z + 0.5f) < 1e-5f);
    CHECK(std::fabs(m.spawns[0].yaw) < 1e-5f);                    // (Forma's +Y, north: Spatia's -Z, yaw 0)
    std::printf("[ ok ] collision and spawn points from Forma\n");
    {   // a .forma of format 2: a zip, model.json naming its picture's file; a model (not a package), its picture with it
        nlohmann::json lv = level;
        lv["version"] = 2;
        lv["materials"] = {{{"name", "Painted"}, {"color", {1, 1, 1, 1}}, {"texture", {{"file", "textures/a.png"}, {"mime", "image/png"}, {"width", 1}, {"height", 1}}}}};
        Image px;
        px.w = px.h = 2, px.rgba.assign(16, 200);
        const std::string pngPath = (fs::temp_directory_path() / "spatia-forma-pack.png").string();
        CHECK(savePng(pngPath, px));
        std::vector<uint8_t> png;
        CHECK(readFileBytes(pngPath, png));
        const std::string mj = lv.dump();
        Files fz;
        fz["model.json"].assign(mj.begin(), mj.end());
        fz["textures/a.png"] = png;
        const std::vector<uint8_t> zipped = writeZip(fz);
        CHECK(isFormaPack(zipped) && !isPackage(zipped));
        Model zm;
        CHECK(loadModel(zipped, zm, err));
        CHECK(zm.materials.size() == 1 && zm.materials[0].texture == png && zm.spawns.size() == 1);
        fz["avatar.json"] = {'{', '}'};
        CHECK(!isFormaPack(writeZip(fz)));   // (a package's manifest: a package, not a .forma)
    }
    {   // a .scena (FORMATS.md): scene.json, the body (.forma), a material as a .materia (a zip of its own, its picture in
        // it), an entity by its instance's number; read as one model, the same as the level above
        nlohmann::json body = level, scene = {{"format", "Scena"}, {"version", 1}, {"body", "body.forma"}};
        for (const char* k : {"materials", "objects"}) body.erase(k);
        body["version"] = 3;
        scene["objects"] = level["objects"];
        scene["materials"] = {"materials/00-Painted.materia"};
        scene["entities"] = {{"1", {{"classname", "func_door"}, {"targetname", "door"}}}};
        Image px;
        px.w = px.h = 2, px.rgba.assign(16, 90);
        const std::string pngPath = (fs::temp_directory_path() / "spatia-scena.png").string();
        CHECK(savePng(pngPath, px));
        std::vector<uint8_t> png;
        CHECK(readFileBytes(pngPath, png));
        const std::string matj = nlohmann::json{{"format", "Materia"}, {"version", 1}, {"name", "Painted"}, {"color", {1, 1, 1, 1}},
                                                {"texture", {{"file", "textures/a.png"}, {"mime", "image/png"}, {"width", 1}, {"height", 1}}}}.dump();
        Files mz;
        mz["material.json"].assign(matj.begin(), matj.end());
        mz["textures/a.png"] = png;
        Files sz;
        const std::string sj = scene.dump(), bj = body.dump();
        sz["scene.json"].assign(sj.begin(), sj.end());
        sz["body.forma"].assign(bj.begin(), bj.end());
        sz["materials/00-Painted.materia"] = writeZip(mz);
        // a material made in Materia: a node graph, and the shader compiled from it (Animus' core/MaterialGraph, built in), which is all Spatia draws
        std::string glow;
        CHECK(forma::compileGraph(forma::graphTemplate("Glow Pulse"), glow));
        const std::string gj = nlohmann::json{{"format", "Materia"}, {"version", 1}, {"name", "Glow"}, {"color", {1, 1, 1, 1}}, {"pbr", true},
                                              {"shaderOn", true}, {"shaderFile", "shaders/g.glsl"}, {"shaderProps", {{"_Speed", {3, 0, 0, 1}}}},
                                              {"graph", {{"nodes", nlohmann::json::array()}, {"links", nlohmann::json::array()}}}}.dump();
        Files gz;
        gz["material.json"].assign(gj.begin(), gj.end());
        gz["shaders/g.glsl"].assign(glow.begin(), glow.end());
        sz["materials/01-Glow.materia"] = writeZip(gz);
        scene["materials"].push_back("materials/01-Glow.materia");
        { const std::string sj2 = scene.dump(); sz["scene.json"].assign(sj2.begin(), sj2.end()); }
        const std::vector<uint8_t> scena = writeZip(sz);
        CHECK(isFormaPack(scena) && !isPackage(scena) && isFormaName("Hall.SCENA") && isFormaName("a.forma") && !isFormaName("a.fbx"));
        Model sm;
        CHECK(loadModel(scena, sm, err));
        CHECK(sm.materials.size() == 2 && sm.materials[0].name == "Painted" && sm.materials[0].texture == png);
        CHECK(sm.materials[1].shaderOn && sm.materials[1].shader == glow && sm.materials[1].shaderProps.count("_Speed") && sm.stats.customShaders);
        CHECK(sm.spawns.size() == 1 && sm.lights.size() == 1);
        size_t tris = 0;
        for (const ModelBatch& b : sm.batches) tris += b.indices.size() / 3;
        CHECK(tris == 24);
        std::vector<uint8_t> js;
        CHECK(formaJson(scena, js, err));
        const nlohmann::json back = nlohmann::json::parse(js.begin(), js.end(), nullptr, false);
        CHECK(back.is_object() && back["instances"][1]["entity"]["classname"] == "func_door" && back["materials"].size() == 2);
        // the creator: an avatar, a prop and a world made from the .scena, kept as it is (its name, its bytes)
        const fs::path sdir = fs::temp_directory_path() / "spatia-scena-creator";
        fs::create_directories(sdir);
        const std::string scenaPath = (sdir / "Hall.scena").string();
        CHECK(writeFileBytes(scenaPath, scena));
        for (PackKind k : {PackKind::Avatar, PackKind::Prop, PackKind::World}) {
            Project sp;
            CHECK(Project::create(k, scenaPath, sp, err) && sp.modelFile() == "Hall.scena" && sp.files.count("Hall.scena") &&
                  sp.files.at("Hall.scena") == scena);
            CHECK(k == PackKind::Avatar || sp.check().ok());   // (an avatar of a box: no humanoid, warned of, not refused)
        }
        {   // spatia-pack given the .scena by its name alone, from its own folder
            std::error_code ec;
            const fs::path was = fs::current_path(ec);
            fs::current_path(sdir, ec);
            std::vector<uint8_t> pz;
            const PackReport pr = buildProp("Hall.scena", pz);
            fs::current_path(was, ec);
            CHECK(pr.ok() && !pz.empty());
        }
        fs::remove_all(sdir);
        // the body alone: its shape, no materials (white)
        Model bm;
        CHECK(loadModel(std::vector<uint8_t>(bj.begin(), bj.end()), bm, err) && bm.materials.empty());
    }
    // poses: the built-in ones; one of an avatar's own, through its JSON; a posture carried in a pose on the wire
    CHECK(builtinPoses().size() == 6 && builtinPoses()[0].name == "Crouch" && builtinPoses()[0].feet && builtinPoses()[3].pitch == -90);
    AvatarPose mine;
    mine.name = "Wave", mine.hips = 0.9f, mine.eye = 0.95f, mine.aims = {{"RightUpperArm", {1, 1, 0}}};
    AvatarPose back;
    CHECK(poseFromJson(poseToJson(mine), back) && back.name == "Wave" && back.aims.size() == 1 && back.aims[0].first == "RightUpperArm" &&
          std::fabs(back.hips - 0.9f) < 1e-6f && !back.feet);
    CHECK(!poseFromJson(R"({"hips": 2})", back));   // (no name)
    CHECK(poseFromJson(R"({"name": "x", "hips": "tall", "aims": {"Hips": [0, 0, 0], "LeftFoot": ["a", 1, 2], "RightFoot": [0, 1, 0]}})", back) &&
          back.hips == 1 && back.aims.size() == 1);   // (wrong kinds: defaults; a zero or broken aim left out)
    {   // a pose's own picture: kept through its JSON, checked in a package, and read with the avatar's icons
        AvatarPose iconed = mine;
        iconed.icon = "icons/wave.jpg";
        CHECK(poseFromJson(poseToJson(iconed), back) && back.icon == "icons/wave.jpg");
        Image pic;
        pic.w = pic.h = 16;
        pic.rgba.assign(16 * 16 * 4, 200);
        std::vector<uint8_t> jpg;
        CHECK(encodeJpg(pic, 80, jpg));
        Files f;
        f["model.forma"] = defaultAvatarForma();
        f["icons/wave.jpg"] = jpg;
        f["avatar.json"] = {};
        const std::string aj = R"({"model": "model.forma", "poses": [{"name": "Wave", "hips": 0.9, "icon": "icons/wave.jpg"}]})";
        f["avatar.json"].assign(aj.begin(), aj.end());
        const std::vector<uint8_t> pkg = writeZip(f);
        PackKind kind = PackKind::Unknown;
        const PackReport rep = checkPackage(pkg, &kind);
        CHECK(rep.ok() && kind == PackKind::Avatar);
        Model am;
        std::string e2;
        CHECK(loadModel(pkg, am, e2) && am.avatar.poses.size() == 1 && am.avatar.poses[0].icon == "icons/wave.jpg" &&
              am.avatar.icons.count("icons/wave.jpg"));
        {   // the Creator Companion: a picture chosen for the pose's tile, and taken off again (the file with it)
            const fs::path dir = fs::temp_directory_path() / "spatia_icon_test";
            fs::create_directories(dir);
            CHECK(writeFileBytes((dir / "Fox.forma").string(), defaultAvatarForma()) && writeFileBytes((dir / "wave.jpg").string(), jpg));
            CHECK(writeFileBytes((dir / "notes.txt").string(), {'h', 'i'}));
            Project pj;
            CHECK(Project::create(PackKind::Avatar, (dir / "Fox.forma").string(), pj, e2));
            nlohmann::json mj = pj.manifest();
            mj["poses"] = nlohmann::json::array({nlohmann::json::parse(poseToJson(mine))});
            pj.setManifest(mj);
            CHECK(!pj.setIcon("poses", "Nobody", (dir / "wave.jpg").string(), e2));
            CHECK(!pj.setIcon("poses", "Wave", (dir / "notes.txt").string(), e2));   // (not a picture)
            CHECK(pj.setIcon("poses", "Wave", (dir / "wave.jpg").string(), e2) && pj.iconOf("poses", "Wave") == "icons/wave.jpg" && pj.files.count("icons/wave.jpg"));
            CHECK(pj.check().ok());
            Model pm;
            CHECK(loadModel(pj.bytes(), pm, e2) && pm.avatar.poses.size() == 1 && pm.avatar.icons.count("icons/wave.jpg"));
            CHECK(pj.setIcon("poses", "Wave", "", e2) && pj.iconOf("poses", "Wave").empty() && !pj.files.count("icons/wave.jpg"));
            fs::remove_all(dir);
        }
        const std::string bad = R"({"model": "model.forma", "poses": [{"name": "Wave", "icon": "icons/none.png"}]})";
        f["avatar.json"].assign(bad.begin(), bad.end());
        CHECK(!checkPackage(writeZip(f)).ok());   // (a picture named and not there)
    }
    Pose ps;
    ps.posture = 66;
    Writer pw;
    writePose(pw, ps);
    Reader pr(pw.buf);
    CHECK(readPose(pr).posture == 66 && pr.ok);
    {   // body trackers on the wire: at most MAX_BODY_BONES, turns kept to 1e-4, a broken one (not a turn) left out
        Pose pb;
        pb.flags = POSE_BODY, pb.bodyHips = 150, pb.posture = 3;
        for (uint16_t k = 0; k < 70; ++k) pb.body.push_back({k, Quat{0, std::sin(0.01f * k), 0, std::cos(0.01f * k)}});
        Writer bw;
        writePose(bw, pb);
        Reader br(bw.buf);
        const Pose got = readPose(br);
        CHECK(br.ok && got.posture == 3 && got.bodyHips == 150 && got.body.size() == Pose::MAX_BODY_BONES &&
              got.body[63].first == 63 && std::fabs(got.body[63].second.y - std::sin(0.63f)) < 1e-4f);
        Writer zw;   // (a zero quaternion sent by hand)
        Pose pz;
        pz.flags = POSE_BODY;
        writePose(zw, pz);
        std::vector<uint8_t> zb = zw.buf;
        zb.back() = 1;   // (the count: one bone, then its number and a turn of zeros)
        zb.insert(zb.end(), 10, 0);
        Reader zr(zb);
        CHECK(readPose(zr).body.empty() && zr.ok);
        const std::vector<uint8_t> most(bw.buf.begin(), bw.buf.begin() + long(bw.buf.size() - 5));
        Reader cut(most);   // (a Reader only looks at the bytes: they must outlive it)
        readPose(cut);
        CHECK(!cut.ok);   // (cut short: refused)
    }
}

// Spatia OSC (docs/osc.md): messages and bundles read, what isn't OSC refused, the body's bones taken from them
static void testOsc() {
    std::vector<OscMessage> got;
    const std::vector<uint8_t> m = oscMessage("/spatia/body/bone", "LeftUpperLeg", {0, 0, 0.5f, 0.8660254f});
    CHECK(parseOsc(m.data(), m.size(), got) && got.size() == 1 && got[0].address == "/spatia/body/bone" && got[0].args.size() == 5 &&
          got[0].args[0].s == "LeftUpperLeg" && std::fabs(got[0].args[3].f - 0.5f) < 1e-6f);
    // a bundle of two (one nested)
    const std::vector<uint8_t> h = oscMessage("/spatia/body/hips", "", {0.5f});
    std::vector<uint8_t> inner = {'#', 'b', 'u', 'n', 'd', 'l', 'e', 0, 0, 0, 0, 0, 0, 0, 0, 1};
    auto put = [](std::vector<uint8_t>& b, const std::vector<uint8_t>& e) {
        const uint32_t n = uint32_t(e.size());
        for (int k = 3; k >= 0; --k) b.push_back(uint8_t(n >> (8 * k)));
        b.insert(b.end(), e.begin(), e.end());
    };
    put(inner, h);
    std::vector<uint8_t> bundle = {'#', 'b', 'u', 'n', 'd', 'l', 'e', 0, 0, 0, 0, 0, 0, 0, 0, 1};
    put(bundle, m), put(bundle, inner);
    got.clear();
    CHECK(parseOsc(bundle.data(), bundle.size(), got) && got.size() == 2 && got[1].address == "/spatia/body/hips");
    // refused: not padded, a size that runs past the end, an unknown type, no address
    got.clear();
    std::vector<uint8_t> bad = bundle;
    bad[19] = 200;   // (the first element's size: past the end)
    CHECK(!parseOsc(bad.data(), bad.size(), got) && got.empty());
    CHECK(!parseOsc(m.data(), m.size() - 1, got));
    const std::vector<uint8_t> blob = oscMessage("/x", "", {}), notOsc = {'h', 'i', 0, 0};
    std::vector<uint8_t> typed = blob;
    typed[4 + 1] = 'b';   // (",b": a blob)
    CHECK(!parseOsc(typed.data(), typed.size(), got) && !parseOsc(notOsc.data(), notOsc.size(), got));
    // the body: bones by name (either form), the hips, a stale bone dropped, clear
    BodyTracking bt;
    got.clear();
    parseOsc(bundle.data(), bundle.size(), got);
    for (const auto& msg : got) CHECK(bt.apply(msg, 10.0));
    OscMessage named;
    named.address = "/spatia/body/bone/Tail.003";
    for (float f : {0.0f, 0.0f, 0.0f, 2.0f}) named.args.push_back(OscArg{'f', f});
    CHECK(bt.apply(named, 10.5) && bt.bones.size() == 2 && std::fabs(bt.bones["Tail.003"].rot.w - 1) < 1e-6f &&
          std::fabs(bt.hips - 0.5f) < 1e-6f);
    OscMessage shortOne = named;
    shortOne.args.pop_back();
    OscMessage other;
    other.address = "/avatar/parameters/x";
    CHECK(!bt.apply(shortOne, 10.5) && !bt.apply(other, 10.5));
    bt.dropStale(11.2);   // (the leg and the hips heard at 10: gone; the tail at 10.5: kept)
    CHECK(bt.bones.size() == 1 && bt.bones.count("Tail.003") && bt.hips < 0);
    OscMessage clear;
    clear.address = "/spatia/body/clear";
    CHECK(bt.apply(clear, 11.3) && bt.empty());
    // the receiver: on this computer, a packet sent to it heard
    OscReceiver rx;
    std::string err;
    CHECK(rx.start(0, false, err) && rx.port() != 0);
    sock::startup();
    const int fd = int(::socket(AF_INET, SOCK_DGRAM, 0));
    sockaddr_in to{};
    to.sin_family = AF_INET, to.sin_port = htons(rx.port()), to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ::sendto(fd, reinterpret_cast<const char*>(m.data()), int(m.size()), 0, reinterpret_cast<sockaddr*>(&to), sizeof to);
    std::vector<OscMessage> heard;
    for (int k = 0; k < 100 && heard.empty(); ++k) {
        heard = rx.poll();
        if (heard.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(heard.size() == 1 && heard[0].args.size() == 5 && rx.packets() == 1);
    // the avatar asked for (/spatia/avatar/query): answered to the asker's address, the bones in one bundle
    CHECK(heard[0].fromIp == htonl(INADDR_LOOPBACK) && heard[0].fromPort != 0);
    const std::vector<OscAvatarBone> bones = {{"Hips", "", "Hips", {0, 0.9f, 0}, {0, 1.0f, 0}},
                                              {"Tail.003", "Hips", "", {0, 0.9f, 0.1f}, {0, 0.8f, 0.4f}}};
    const std::vector<uint8_t> reply = oscAvatarReply("Fox", {0, 1.6f, -0.05f}, bones);
    std::vector<OscMessage> back;
    CHECK(parseOsc(reply.data(), reply.size(), back) && back.size() == 3 && back[0].address == "/spatia/avatar" &&
          back[0].args.size() == 5 && back[0].args[0].s == "Fox" && back[0].args[1].i == 2 && std::fabs(back[0].args[3].f - 1.6f) < 1e-6f);
    CHECK(back[2].address == "/spatia/avatar/bone" && back[2].args.size() == 9 && back[2].args[0].s == "Tail.003" &&
          back[2].args[1].s == "Hips" && back[2].args[2].s.empty() && std::fabs(back[2].args[8].f - 0.4f) < 1e-6f);
    std::vector<OscAvatarBone> many(400, bones[1]);
    back.clear();
    const std::vector<uint8_t> big = oscAvatarReply("Fox", {}, many);
    CHECK(big.size() < 65000 && parseOsc(big.data(), big.size(), back) && back.size() == 1 + MAX_REPLY_BONES);
    CHECK(rx.send(heard[0].fromIp, heard[0].fromPort, reply));
    std::vector<uint8_t> got2(70000);
    sock::setNonBlocking(fd);
    int gotN = -1;
    for (int k = 0; k < 100 && gotN < 0; ++k) {
        gotN = int(::recv(fd, reinterpret_cast<char*>(got2.data()), int(got2.size()), 0));
        if (gotN < 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(gotN == int(reply.size()));
    sock::closeSocket(fd);
}

static void testFreshClientGetsAssets() {
    const std::string root = (fs::temp_directory_path() / ("spatia-fresh-" + std::to_string(std::rand()))).string();
    const std::string H = root + "/host", A = root + "/a", B = root + "/b";
    for (const auto& d : {H, A, B}) fs::create_directories(d);
    auto as = [](const std::string& d) { setenv("SPATIA_DATA", d.c_str(), 1); };
    std::vector<uint8_t> wd, av, pd;
    CHECK(buildWorld("tests/worlds/test", wd).ok() && buildAvatar("assets/avatars/sample", av).ok() && buildProp("assets/props/buttonbox", pd).ok());
    CHECK(writeFileBytes(H + "/test.world", wd));
    std::string err;
    as(A);
    auto ca = characters::create("A", err);
    as(B);
    auto cb = characters::create("B", err);
    as(H);
    HostConfig cfg;
    cfg.defaults = Abilities::unlimited();   // (these sessions are of other things: everyone may do anything)
    cfg.port = 0, cfg.lan = false, cfg.level = H + "/test.world";
    Host host;
    CHECK(host.start(cfg, err, "127.0.0.1"));
    // (its physics: the level as it stands, and its door and lift each a body of its own, moved as they move)
    CHECK(host.physics() && host.physics()->bodies() >= 3);
    Session sa, sb;
    as(A);
    CHECK(ca && sa.connect("127.0.0.1", host.port(), "A", ca->keyPath(), "", err));
    as(B);
    CHECK(cb && sb.connect("127.0.0.1", host.port(), "B", cb->keyPath(), "", err));
    // each one ticked as itself (its own cache)
    auto run = [&](const std::function<bool()>& done, double most = 10) {
        const double end = clock0() + most;
        while (clock0() < end) {
            const double now = clock0();
            as(H), host.tick(now);
            as(B), sb.tick(now);
            as(A), sa.tick(now);
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    };
    CHECK(run([&] { return sa.state() == Session::State::Joined && sb.state() == Session::State::Joined; }));
    as(B);
    sb.offerAvatar(av);
    Transform xf;
    xf.pos = {0, 0.5f, -1};
    sb.placeProp(pd, xf);
    const std::string avHash = sha256Hex(av), propHash = sha256Hex(pd);
    as(A);
    CHECK(!assets::has(sha256Hex(wd)) && !assets::has(avHash) && !assets::has(propHash));   // (A has none of them)
    // A wants what it sees: the level, B's avatar, the prop; asked of the host, sent in pieces, kept
    CHECK(run([&] {
        as(A);
        bool all = !sa.levelHash.empty() && sa.want(sa.levelHash);
        auto pb = std::find_if(sa.peers.begin(), sa.peers.end(), [](const auto& kv) { return kv.second.name == "B"; });
        all = pb != sa.peers.end() && pb->second.avatarHash == avHash && sa.want(avHash) && all;
        all = !sa.props.empty() && sa.props.begin()->second.hash == propHash && sa.want(propHash) && all;
        return all;
    }, 20));
    as(A);
    std::vector<uint8_t> got;
    CHECK(assets::get(sha256Hex(wd), got) && got == wd);
    CHECK(assets::get(avHash, got) && got == av);
    CHECK(assets::get(propHash, got) && got == pd);
    CHECK(fs::exists(A + "/cache/assets/" + avHash + ".forma"));   // (in A's own cache)
    // the button box (it has physics) fell onto the level's floor, and stays there: it didn't go through it
    CHECK(run([&] {
        if (sa.props.empty()) return false;
        const Session::Prop& p = sa.props.begin()->second;
        return p.movedAt > 0 && p.vel.x == 0 && p.vel.y == 0 && p.vel.z == 0 && p.xf.pos.y < 0.45f;
    }));
    CHECK(sa.props.begin()->second.xf.pos.y > -0.3f);
    as(H);
    host.stop();
    std::error_code ec;
    fs::remove_all(root, ec);
    std::printf("[ ok ] a new player gets the world, avatars and props from the host, into its cache\n");
}

// props the game makes itself: a picture made into a photo, and the camera; each a .prop the host takes as any other
static void testMadeProps() {
    Image pic;
    pic.w = 2000, pic.h = 1000;
    pic.rgba.assign(size_t(pic.w) * size_t(pic.h) * 4, 0);
    for (int y = 0; y < pic.h; ++y)
        for (int x = 0; x < pic.w; ++x) pic.px(x, y)[0] = uint8_t(x * 255 / pic.w), pic.px(x, y)[3] = 255;
    const std::vector<uint8_t> photo = photoProp(pic, 0.6f);
    CHECK(!photo.empty());
    PackKind kind = PackKind::Unknown;
    const PackReport rep = checkPackage(photo, &kind);
    CHECK(rep.ok() && kind == PackKind::Prop);
    Model m;
    std::string err;
    CHECK(loadModel(photo, m, err) && m.stats.triangles == 12 && m.stats.textures >= 1);
    CHECK(std::fabs(m.stats.size.x - 0.6f) < 1e-3f && std::fabs(m.stats.size.y - 0.3f) < 1e-3f && m.stats.size.z < 0.01f);
    Files f;
    CHECK(readZip(photo, f, err) && f.count("photo.jpg"));
    Image back;
    CHECK(decodePng(f.at("photo.jpg"), back) && back.w == 1000 && back.h == 500);   // (at most 1024 across)
    PropConfig cfg;
    std::vector<uint8_t> forma;
    std::vector<std::pair<std::string, std::string>> scripts;
    CHECK(readProp(photo, cfg, forma, scripts) && cfg.grab && !cfg.camera && !cfg.gravity);
    CHECK(photoProp(Image(), 1).empty());   // (no picture: no photo)
    const std::vector<uint8_t> cam = cameraProp();
    CHECK(checkPackage(cam, &kind).ok() && kind == PackKind::Prop);
    CHECK(readProp(cam, cfg, forma, scripts) && cfg.camera && cfg.grab);
    Model cm;
    CHECK(loadModel(cam, cm, err) && cm.stats.size.x < 0.2f && cm.min.z < CAMERA_LENS_Z + 0.01f && cm.max.z > CAMERA_SCREEN_Z - 0.01f);
    CHECK(checkProp(Policy(), cm.stats, 1).empty());
    // a camera that says so in a .prop of anyone's: checked as a true or false
    CHECK(readZip(cam, f, err));
    const std::string bad = R"({"model": "model.obj", "camera": "yes"})";
    f["prop.json"].assign(bad.begin(), bad.end());
    CHECK(!checkPackage(writeZip(f)).ok());
}


static void testPens() {
    // a pen: placed, held, drawn with (the other player sees the line grow), rubbed out by its back, cleared by three
    // clicks; the host's switches take pens, mirrors and browsers away
    const std::vector<uint8_t> pen = penProp();
    PropConfig pc;
    std::vector<uint8_t> forma;
    std::vector<std::pair<std::string, std::string>> scripts;
    CHECK(readProp(pen, pc, forma, scripts) && pc.pen && !pc.camera && pc.grab);
    CHECK(checkPackage(pen).ok());
    {   // the policy's new switches, over the wire
        Policy p;
        p.mirrors = false, p.pens = false;
        Writer w;
        p.write(w);
        Reader r(w.buf);
        Policy q;
        CHECK(q.read(r) && !q.mirrors && q.browsers && !q.pens);
    }
    const std::string dir = (fs::temp_directory_path() / ("spatia-pen-" + std::to_string(std::rand()))).string();
    fs::create_directories(dir);
    setenv("SPATIA_DATA", dir.c_str(), 1);
    std::string err;
    auto a = characters::create("A", err), b = characters::create("B", err);
    HostConfig cfg;
    cfg.defaults = Abilities::unlimited();   // (these sessions are of other things: everyone may do anything)
    cfg.port = 0, cfg.lan = false;
    Host host;
    CHECK(host.start(cfg, err, "127.0.0.1"));
    Session sa, sb;
    CHECK(sa.connect("127.0.0.1", host.port(), "A", a->keyPath(), "", err) && sb.connect("127.0.0.1", host.port(), "B", b->keyPath(), "", err));
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.state() == Session::State::Joined && sb.state() == Session::State::Joined; }));
    Transform xf;
    xf.pos = {0, 1.2f, -0.5f};
    sa.placeProp(pen, xf);
    CHECK(pump(host, {&sa, &sb}, [&] { return !sa.props.empty() && !sb.props.empty(); }));
    const uint32_t id = sa.props.begin()->first;
    // not in hand: drawing does nothing
    sa.drawStroke(id, 1, 0xff0000ffu, 0.01f, {{0, 1.2f, -0.5f}, {0.1f, 1.2f, -0.5f}});
    pump(host, {&sa, &sb}, [] { return false; }, 0.3);
    CHECK(sb.strokes.empty());
    sa.moveProp(id, xf, 2);
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.props[id].holder == sa.myId; }));
    sa.drawStroke(id, 1, 0xff0000ffu, 0.01f, {{0, 1.2f, -0.5f}, {0.1f, 1.2f, -0.5f}});
    sa.drawStroke(id, 1, 0xff0000ffu, 0.01f, {{0.2f, 1.25f, -0.5f}, {50, 1, 1}});   // (the last far from the pen: left out)
    sa.drawStroke(id, 2, 0x00ff00ffu, 0.004f, {{0, 1.4f, -0.5f}, {0, 1.5f, -0.5f}});
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.strokes.size() == 2; }));
    CHECK(pump(host, {&sa, &sb}, [&] {
        for (const auto& [sid, s] : sb.strokes)
            if (s.key == 1 && s.pts.size() == 3 && s.rgba == 0xff0000ffu && s.author == sa.myId) return true;
        return false;
    }));
    // B can't draw with a pen A holds, nor rub out with it
    sb.drawStroke(id, 7, 0xffffffffu, 0.01f, {{0, 1.2f, -0.4f}});
    uint32_t first = 0;
    for (const auto& [sid, s] : sa.strokes)
        if (s.key == 1) first = sid;
    sb.eraseStrokes(id, {first}, false);
    pump(host, {&sa, &sb}, [] { return false; }, 0.3);
    CHECK(sa.strokes.size() == 2 && host.strokeCount() == 2);
    // its back touched one: gone for both
    sa.eraseStrokes(id, {first}, false);
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.strokes.size() == 1 && sb.strokes.size() == 1; }));
    // three clicks: all it drew
    sa.drawStroke(id, 3, 0x0000ffffu, 0.01f, {{0, 1.0f, -0.5f}});
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.strokes.size() == 2; }));
    sa.eraseStrokes(id, {}, true);
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.strokes.empty() && sb.strokes.empty() && host.strokeCount() == 0; }));
    // a line, then pens switched off: the pen goes, its line with it; a new one is turned down
    sa.drawStroke(id, 4, 0x0000ffffu, 0.01f, {{0, 1.0f, -0.5f}});
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.strokes.size() == 1; }));
    Abilities pol = host.config().defaults;
    pol.pens = false;
    host.setDefaultAbilities(pol);
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.props.empty() && sb.props.empty() && sb.strokes.empty() && !sb.policy.pens; }));
    sa.placeProp(pen, xf);
    CHECK(pump(host, {&sa, &sb}, [&] {
        for (const auto& e : sa.events)
            if (e.text.find("pens") != std::string::npos) return true;
        return false;
    }));
    // mirrors switched off: a shared mirror comes down, a new one is turned down; a browser still goes up
    pol.pens = true;
    host.setDefaultAbilities(pol);
    Screen m;
    m.kind = ScreenKind::Mirror;
    sa.placeScreen(m);
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.screens.size() == 1; }));
    pol.mirrors = false;
    host.setDefaultAbilities(pol);
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.screens.empty() && !sb.policy.mirrors; }));
    sa.placeScreen(m);
    Screen br;
    br.kind = ScreenKind::Browser, br.url = "https://example.org";
    sa.placeScreen(br);
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.screens.size() == 1 && sb.screens.begin()->second.kind == ScreenKind::Browser; }));
    host.stop();
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("[ ok ] pens\n");
}

static void testAbilities() {
    // what each player may do: the host anything; whoever joins the defaults (3 models, 1000 triangles, 50 cm, no
    // editor, browsers or wand); one player set apart; interact off, only walking; the phys wand
    {
        Policy p;
        Abilities a;
        a.physWand = true, a.interact = false;
        a.applyTo(p);
        Writer w;
        p.write(w);
        Reader r(w.buf);
        Policy back;
        back.read(r);
        CHECK(r.ok && back.physWand && !back.interact && back.maxPropsPerPlayer == 3 && back.maxPropTriangles == 1000);
        CHECK(!back.editor && !back.browsers && std::fabs(back.maxPropSize.x - 0.5f) < 1e-6f);
        HostConfig hc, hb;
        hc.defaults.maxProps = 7;
        hc.players["abc"].name = "Davy";
        hc.players["abc"].abilities.editor = true;
        hc.players["abc"].abilities.interact = false;
        hb.fromJson(hc.toJson());
        CHECK(hb.defaults.maxProps == 7 && hb.players.count("abc") && hb.players["abc"].name == "Davy");
        CHECK(hb.players["abc"].abilities.editor && !hb.players["abc"].abilities.interact);
        CHECK(hb.abilitiesOf("abc").editor && !hb.abilitiesOf("xyz").editor && hb.abilitiesOf("xyz").maxProps == 7);
        HostConfig bad;
        bad.fromJson(nlohmann::json::parse(R"({"abilities": {"defaults": {"maxProps": "many", "editor": 1}, "players": [1, 2]}})"));
        CHECK(bad.defaults.maxProps == 3 && !bad.defaults.editor && bad.players.empty());   // (what isn't right: left as it was)
    }
    const std::string dir = (fs::temp_directory_path() / ("spatia-abilities-" + std::to_string(std::rand()))).string();
    fs::create_directories(dir);
    setenv("SPATIA_DATA", dir.c_str(), 1);
    std::string err;
    auto a = characters::create("A", err), b = characters::create("B", err);
    HostConfig cfg;
    cfg.port = 0, cfg.lan = false;
    Host host;
    CHECK(host.start(cfg, err, "127.0.0.1"));
    Session sa, sb;
    CHECK(sa.connect("127.0.0.1", host.port(), "A", a->keyPath(), "", err));
    CHECK(pump(host, {&sa}, [&] { return sa.state() == Session::State::Joined; }));
    host.setAdmin(sa.myUuid);
    CHECK(sb.connect("127.0.0.1", host.port(), "B", b->keyPath(), "", err));
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.state() == Session::State::Joined && sa.peers.size() == 1; }));
    // the host's own: unlimited (told again, as the admin); B's: the defaults
    sa.events.clear();
    host.setDefaultAbilities(host.config().defaults);
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.policy.editor && sa.policy.maxPropsPerPlayer > 100; }));
    CHECK(!sb.policy.editor && !sb.policy.browsers && !sb.policy.physWand && sb.policy.maxPropsPerPlayer == 3 && sb.policy.interact);
    // B: three small ones, then no more; one too big
    Transform xf;
    xf.pos = {0, 1, -1};
    for (int i = 0; i < 4; ++i) sb.placeProp(boxForma(0.1 + 0.01 * i, 0.1, 0.1), xf);
    CHECK(pump(host, {&sa, &sb}, [&] {
        for (const auto& e : sb.events)
            if (e.text.find("as many") != std::string::npos) return sa.props.size() == 3;
        return false;
    }));
    sb.events.clear();
    sb.placeProp(boxForma(0.6, 0.1, 0.1), xf);   // (over the 50 cm, and the count)
    CHECK(pump(host, {&sa, &sb}, [&] { return !sb.events.empty(); }));
    // A (the host) as many and as big as they like
    sa.placeProp(boxForma(2, 2, 2), xf);
    for (int i = 0; i < 3; ++i) sa.placeProp(boxForma(0.2 + 0.01 * i, 0.1, 0.1), xf);   // (4: more than B's 3)
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.props.size() == 7; }));
    // B no browsers by default; a browser of A's goes up
    Screen br;
    br.kind = ScreenKind::Browser, br.url = "https://example.org";
    sb.placeScreen(br);
    sa.placeScreen(br);
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.screens.size() == 1; }));
    pump(host, {&sa, &sb}, [] { return false; }, 0.2);
    CHECK(sa.screens.size() == 1 && sa.screens.begin()->second.owner == sa.myId);
    // B set apart: one model fewer (their newest goes); then interact off: B moves nothing, removes nothing, places nothing
    Abilities ab = host.config().defaults;
    ab.maxProps = 2;
    host.setAbilities(sb.myUuid, "B", ab);
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.props.size() == 6 && sb.policy.maxPropsPerPlayer == 2; }));
    CHECK(host.config().players.count(sb.myUuid) && host.abilitiesOf(sb.myUuid).maxProps == 2 && host.config().defaults.maxProps == 3);
    ab.interact = false;
    host.setAbilities(sb.myUuid, "B", ab);
    CHECK(pump(host, {&sa, &sb}, [&] { return !sb.policy.interact; }));
    uint32_t bs = 0, as = 0;
    for (const auto& [id, pr] : sb.props) (pr.owner == sb.myId ? bs : as) = id;
    CHECK(bs && as && sa.props.size() == 6);   // (theirs kept: only frozen)
    Transform moved = sb.props[as].xf;
    moved.pos = {5, 1, 5};
    sb.moveProp(as, moved, 2);
    sb.removeProp(bs);
    sb.placeProp(boxForma(0.1, 0.1, 0.1), xf);
    pump(host, {&sa, &sb}, [] { return false; }, 0.3);
    CHECK(sa.props.size() == 6 && std::fabs(sa.props[as].xf.pos.x - 5) > 1e-3f && std::fabs(sb.props[as].xf.pos.x - 5) > 1e-3f);
    // back to the defaults (forgotten): free again
    host.forgetAbilities(sb.myUuid);
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.policy.interact && sb.policy.maxPropsPerPlayer == 3; }));
    CHECK(!host.config().players.count(sb.myUuid));
    // the phys wand: B may not bring one; A's, in hand, makes A's box fall and collide
    sb.events.clear();
    sb.placeProp(wandProp(), xf);
    CHECK(pump(host, {&sa, &sb}, [&] {
        for (const auto& e : sb.events)
            if (e.text.find("phys wand") != std::string::npos) return true;
        return false;
    }));
    sa.placeProp(wandProp(), xf);
    const std::string wh = sha256Hex(wandProp());
    uint32_t wid = 0;
    CHECK(pump(host, {&sa, &sb}, [&] {
        for (const auto& [id, pr] : sa.props)
            if (pr.hash == wh) wid = id;
        return wid != 0;
    }));
    uint32_t target = 0;
    for (const auto& [id, pr] : sa.props)
        if (pr.owner == sa.myId && id != wid) target = id;
    sb.setPropPhysics(target, 3, true, true, 0.5f, 0.3f);   // (B: no wand, not theirs to change)
    sa.setPropPhysics(target, 3, true, true, 0.5f, 0.3f);   // (A: no wand in hand yet)
    pump(host, {&sa, &sb}, [] { return false; }, 0.2);
    CHECK(!sb.props[target].gravity && !sb.props[target].collide);
    sa.moveProp(wid, sa.props[wid].xf, 1);
    pump(host, {&sa, &sb}, [] { return false; }, 0.1);
    sa.setPropPhysics(target, 3, true, true, 0.5f, 0.3f);
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.props[target].gravity && sb.props[target].collide && std::fabs(sb.props[target].mass - 3) < 1e-4f; }));
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.props[target].xf.pos.y < 0.5f; }, 3));   // (it fell)
    // someone joining later is told its physics too
    Session sc;
    auto c = characters::create("C", err);
    CHECK(sc.connect("127.0.0.1", host.port(), "C", c->keyPath(), "", err));
    CHECK(pump(host, {&sa, &sb, &sc}, [&] { return sc.props.count(target) && sc.props[target].gravity && sc.props[target].collide; }));
    host.stop();
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("[ ok ] abilities\n");
}

// ---- the host's physics (server/physics, on Jolt) ----
static Model primitiveModel(int i) {
    forma::Mesh m;
    primitiveMesh(i, m);
    const float grey[3] = {0.8f, 0.8f, 0.8f};
    const std::string body = formaBodyJson(m, grey);
    Model out;
    std::string err;
    loadModel(std::vector<uint8_t>(body.begin(), body.end()), out, err);
    return out;
}

// a primitive as a prop with physics (it falls, bounces)
static std::vector<uint8_t> physicsProp(int primitive, float mass, float bounce) {
    forma::Mesh m;
    primitiveMesh(primitive, m);
    const float grey[3] = {0.8f, 0.8f, 0.8f};
    const std::string body = formaBodyJson(m, grey);
    const std::string cfg = nlohmann::json{{"model", "model.forma"}, {"name", "Ball"}, {"grab", true},
                                           {"physics", {{"mass", mass}, {"bounce", bounce}, {"friction", 0.5}}}}.dump();
    Files f;
    f["model.forma"] = std::vector<uint8_t>(body.begin(), body.end());
    f["prop.json"] = std::vector<uint8_t>(cfg.begin(), cfg.end());
    return writeZip(f);
}

static void testPhysics() {
    std::map<uint32_t, Physics::Moved> last;
    std::set<uint32_t> rested;
    double now = 0;
    auto run = [&](Physics& ph, double seconds, const std::function<void(double)>& each = {}) {
        std::vector<Physics::Moved> mv;
        for (double t = 0; t < seconds; t += Physics::STEP) {
            if (each) each(t);
            now += Physics::STEP;
            ph.step(Physics::STEP, now);
            ph.takeMoved(mv);
            for (const auto& m : mv) {
                last[m.id] = m;
                if (m.resting) rested.insert(m.id);
                else rested.erase(m.id);
            }
        }
    };
    auto body = [](V3 pos, bool gravity, bool collide, float mass = 1, float bounce = 0.2f, float scale = 1, uint32_t holder = 0) {
        Physics::PropBody b;
        b.xf.pos = pos, b.xf.scale = scale, b.gravity = gravity, b.collide = collide, b.mass = mass, b.bounce = bounce, b.holder = holder;
        return b;
    };
    const Model ballModel = primitiveModel(1), boxModel = primitiveModel(0);
    CHECK(!ballModel.batches.empty() && !boxModel.batches.empty());
    const float ballR = (ballModel.max.y - ballModel.min.y) / 2;
    {
        Physics ph(2);
        ph.addShape("ball", ballModel), ph.addShape("box", boxModel);
        // a ball dropped onto the flat world's floor: it comes to rest on it (standing on its base: y 0)
        ph.setProp(1, "ball", body({0, 2, 0}, true, false));
        CHECK(ph.inWorld(1));
        run(ph, 4);
        CHECK(last.count(1) && std::fabs(last[1].xf.pos.y) < 0.01f && rested.count(1));
        // pushed along the floor: a ball rolls on, a box slides to a stop (a sphere's shape, not a hull's flats)
        ph.setProp(2, "ball", body({0, 0.001f, 5}, true, false), {3, 0, 0});
        ph.setProp(3, "box", body({0, 0.001f, 8}, true, false), {3, 0, 0});
        run(ph, 3);
        CHECK(last[2].xf.pos.x > 2 && last[3].xf.pos.x > 0.3f && last[3].xf.pos.x < 2);
        // two thrown at each other: they meet in the air and bounce back (each would have flown past the other's start)
        ph.setProp(4, "ball", body({-2, 3, 12}, true, false, 1, 0.8f), {6, 2, 0});
        ph.setProp(5, "ball", body({2, 3, 12}, true, false, 1, 0.8f), {-6, 2, 0});
        run(ph, 0.8);
        CHECK(last[4].xf.pos.x < -0.2f && last[5].xf.pos.x > 0.2f);
        // golf: a little ball at rest, a club (a box that collides, held) swung through it: the ball goes
        ph.setProp(6, "ball", body({0, 0.001f, 20}, true, false, 0.05f, 0.5f, 0.12f));
        run(ph, 1);
        const float before = last.count(6) ? last[6].xf.pos.x : 0;
        ph.setProp(7, "box", body({-1, 0.003f, 20 - 0.18f}, false, true, 1, 0.2f, 1, 99));
        float fastest = 0;
        run(ph, 0.6, [&](double t) {
            static int k = 0;
            if (++k % 3 == 0) {   // (the hand's word, 20 times a second, as the holder sends it)
                Transform xf;
                xf.pos = {float(-1 + 4 * t), 0.003f, 20 - 0.18f};
                ph.holdAt(7, xf, now);
            }
            if (last.count(6)) fastest = std::max(fastest, last[6].vel.x);
        });
        ph.removeProp(7);
        run(ph, 3);
        CHECK(fastest > 3 && last[6].xf.pos.x > before + 2);
        // a player walking into a ball kicks it (their body pushes; nothing pushes them)
        ph.setProp(8, "ball", body({0, 0.001f, 30}, true, false));
        run(ph, 0.5);
        run(ph, 1, [&](double t) {
            Pose p;
            p.root = {float(-1.5 + 2.5 * t), 0, 30}, p.headPos = {p.root.x, 1.6f, 30};
            ph.setPlayer(7, p, now);
        });
        run(ph, 0.5);
        CHECK(last[8].xf.pos.x > 0.3f);
        ph.removePlayer(7);
        // one that falls out of the world comes back where it was put
        ph.setProp(9, "ball", body({0, 5, 40}, true, false));
        ph.setLevel({-1, 0, 39, 1, 0, 39, -1, 0, 41}, {});   // (a little floor elsewhere: nothing under it)
        ph.setProp(9, "ball", body({50, 5, 40}, true, false));
        run(ph, 8);
        CHECK(last.count(9) && last[9].xf.pos.y > -50);
        ph.removeProp(9);
        // a level's triangles: a floor at y 1, the ball rests on it
        const float y = 1;
        ph.setLevel({-5, y, -5, -5, y, 5, 5, y, 5, -5, y, -5, 5, y, 5, 5, y, -5}, {});
        ph.setProp(10, "ball", body({0, 3, 0}, true, false));
        run(ph, 3);
        CHECK(std::fabs(last[10].xf.pos.y - y) < 0.01f);
        // water (a pool from 0 up to 1, on the flat world): a light box floats, a heavy one sinks
        ModelWater w;
        w.flat = true, w.level = 1, w.min = {-10, -1, 50}, w.max = {10, 1, 70};
        ph.setLevel({}, {w});
        ph.setProp(11, "box", body({0, 0.6f, 55}, true, false, 1));
        ph.setProp(12, "box", body({3, 0.6f, 55}, true, false, 300));
        run(ph, 5);
        CHECK(last[11].xf.pos.y > 0.6f && last[12].xf.pos.y < 0.05f);
        // not in the world: no gravity, no collision (a model as it is); fixed: in it, and never moved
        ph.setProp(13, "box", body({0, 0, 80}, false, false));
        ph.setProp(14, "box", body({5, 0, 80}, false, true));
        CHECK(!ph.inWorld(13) && ph.inWorld(14));
    }
    {   // many at once: 400 boxes dropped in a heap, stepped on the threads (how long a step takes, at worst)
        Physics ph;
        ph.addShape("box", boxModel);
        for (uint32_t i = 0; i < 400; ++i) ph.setProp(100 + i, "box", body({float(i % 10) * 0.37f, 0.5f + float(i / 100) * 0.4f, float((i / 10) % 10) * 0.37f}, true, false));
        const auto t0 = std::chrono::steady_clock::now();
        run(ph, 4);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / (4 / Physics::STEP);
        std::printf("  physics: 400 boxes, %.2f ms a step\n", ms);
        CHECK(ms < 16);
        int resting = 0;
        for (uint32_t i = 0; i < 400; ++i) resting += rested.count(100 + i) ? 1 : 0;
        CHECK(resting > 300);   // (a heap settles: asleep, sent no more)
    }
    (void)ballR;
    std::printf("[ ok ] physics\n");
}

static void testPhysicsSession() {
    // two players throw a ball each at the other: the host has both, they meet in the air, and both players see them
    // bounce back (each as the host says, smoothed)
    const std::string dir = (fs::temp_directory_path() / ("spatia-physics-" + std::to_string(std::rand()))).string();
    fs::create_directories(dir);
    setenv("SPATIA_DATA", dir.c_str(), 1);
    std::string err;
    auto a = characters::create("A", err), b = characters::create("B", err);
    HostConfig cfg;
    cfg.port = 0, cfg.lan = false;
    cfg.defaults = Abilities::unlimited();
    Host host;
    CHECK(host.start(cfg, err, "127.0.0.1"));
    Session sa, sb;
    CHECK(sa.connect("127.0.0.1", host.port(), "A", a->keyPath(), "", err) && sb.connect("127.0.0.1", host.port(), "B", b->keyPath(), "", err));
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.state() == Session::State::Joined && sb.state() == Session::State::Joined; }));
    const std::vector<uint8_t> ballA = physicsProp(1, 0.5f, 0.8f), ballB = physicsProp(1, 0.6f, 0.8f);
    Transform xa, xb;
    xa.pos = {-1.5f, 2, 0}, xb.pos = {1.5f, 2, 0};
    sa.placeProp(ballA, xa), sb.placeProp(ballB, xb);
    uint32_t ia = 0, ib = 0;
    CHECK(pump(host, {&sa, &sb}, [&] {
        for (const auto& [id, pr] : sb.props) (pr.owner == sa.myId ? ia : ib) = id;
        return sb.props.size() == 2 && sa.props.size() == 2;
    }));
    // both take theirs in hand (it stays where held), then swing it at the other and let go together
    for (int k = 0; k < 4; ++k) {
        xa.pos = {-1.5f + 0.3f * float(k), 2, 0}, xb.pos = {1.5f - 0.3f * float(k), 2, 0};
        sa.moveProp(ia, xa, 1), sb.moveProp(ib, xb, 1);
        pump(host, {&sa, &sb}, [] { return false; }, 0.05);
    }
    sa.moveProp(ia, xa, 0), sb.moveProp(ib, xb, 0);
    bool flew = false;
    CHECK(pump(host, {&sa, &sb}, [&] {
        flew = flew || sb.props[ia].vel.y < -1;   // (falling, as the host's physics has it)
        return flew && sb.props[ia].vel.x == 0 && sa.props[ib].vel.x == 0 && sb.props[ia].vel.y == 0;
    }, 15));
    // they bounced off each other (else A's would be far past where B threw from) and came to rest on the floor
    CHECK(flew && sb.props[ia].xf.pos.x < 0 && sa.props[ib].xf.pos.x > 0);
    CHECK(sb.props[ia].xf.pos.y < 0.45f && std::fabs(sa.props[ia].xf.pos.x - sb.props[ia].xf.pos.x) < 1e-4f);   // (on the floor; its origin at its base, turned as it lies)
    // drawn there, smoothed
    for (int k = 0; k < 60; ++k) sb.smooth(clock0(), 1.0 / 60);
    CHECK(std::fabs(sb.props[ia].shown.pos.x - sb.props[ia].xf.pos.x) < 0.01f);
    host.stop();
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("[ ok ] physics in a session\n");
}

static void testEditor() {
    // Place > Models: the most used first, of as many the latest; forgotten when taken out; kept as JSON, what is
    // wrong in it skipped; never more than MAX
    {
        ModelHistory h;
        h.use("a.prop", 1), h.use("b.prop", 2), h.use("b.prop", 3), h.use("c.prop", 4);
        auto o = h.ordered();
        CHECK(o.size() == 3 && o[0].path == "b.prop" && o[0].uses == 2 && o[1].path == "c.prop" && o[2].path == "a.prop");
        CHECK(h.remove("c.prop") && !h.remove("c.prop") && !h.has("c.prop") && h.size() == 2);
        ModelHistory k;
        CHECK(k.fromJson(h.toJson()) && k.ordered().size() == 2 && k.ordered()[0].path == "b.prop" && k.ordered()[0].uses == 2);
        CHECK(k.fromJson(R"({"models": [{"path": 5}, {"path": "x.prop", "uses": -3}, {"path": "x.prop"}, "junk", {"path": "y.prop", "uses": 4}]})"));
        CHECK(k.size() == 2 && k.ordered()[0].path == "y.prop" && k.ordered()[1].uses == 0);
        CHECK(!k.fromJson("[1, 2]") && !k.fromJson("not json"));
        ModelHistory big;
        for (size_t i = 0; i < ModelHistory::MAX + 20; ++i) big.use("m" + std::to_string(i), double(i));
        CHECK(big.size() == ModelHistory::MAX && big.has("m219") && !big.has("m0"));
    }
    // Place > Primitives: each a prop that passes the packer's checks, drawn, small enough to hold, its .forma a
    // closed solid (so the editor's booleans take it)
    CHECK(primitiveCount() >= 10 && std::string(primitiveId(0)) == "box" && std::string(primitiveLabel(primitiveCount())).empty());
    for (int i = 0; i < primitiveCount(); ++i) {
        const std::vector<uint8_t> bytes = primitiveProp(i);
        Model m;
        std::string err;
        PropConfig pc;
        std::vector<uint8_t> forma;
        std::vector<std::pair<std::string, std::string>> scripts;
        forma::ModelState st;
        const bool ok = !bytes.empty() && checkPackage(bytes).ok() && loadModel(bytes, m, err) && m.stats.triangles > 0 && readProp(bytes, pc, forma, scripts) &&
                        !forma.empty() && readFormaState(forma, st, err) && forma::isSolid(st.mesh);
        CHECK(ok);
        if (!ok) std::printf("  primitive %s: %s\n", primitiveId(i), err.c_str());
        CHECK(m.max.y - m.min.y > 0.1f && m.max.y - m.min.y < 0.6f && std::fabs(m.min.y) < 1e-3f);   // (standing on its base, Y up)
    }
    // the editor's work: two boxes united (one solid, more than either, less than both), split (three pieces), a face
    // pulled out (more volume); each made a prop again that passes
    {
        forma::Mesh a, b, u, aOnly, both, bOnly;
        CHECK(primitiveMesh(0, a) && primitiveMesh(0, b));
        std::set<forma::Id> all;
        for (forma::Id i = 0; i < forma::Id(b.vertices.size()); ++i) all.insert(i);
        forma::Mat4 shift;
        shift.at(0, 3) = 0.18;
        b.transformVertices(all, shift, false);
        const double va = forma::solidVolume(a);
        std::string err;
        CHECK(forma::booleanMeshes(a, b, forma::BoolOp::Union, u, &err) && forma::isSolid(u));
        CHECK(forma::solidVolume(u) > va * 1.2 && forma::solidVolume(u) < va * 1.9);
        const float grey[3] = {0.5f, 0.5f, 0.5f};
        CHECK(checkPackage(meshProp(u, "Shape", grey)).ok());
        CHECK(forma::splitMeshes(a, b, aOnly, both, bOnly, &err) && aOnly.aliveFaceCount() > 0 && both.aliveFaceCount() > 0 && bOnly.aliveFaceCount() > 0);
        CHECK(std::fabs(forma::solidVolume(aOnly) + forma::solidVolume(both) - va) < va * 0.01);
        forma::Mesh p = a;
        forma::Id top = forma::kNone;
        for (forma::Id f = 0; f < forma::Id(p.faces.size()); ++f)
            if (p.faces[size_t(f)].alive && p.faces[size_t(f)].normal.z > 0.9) top = f;
        CHECK(top != forma::kNone && p.pushPull(top, 0.1) != forma::kNone && forma::solidVolume(p) > va * 1.2);
        CHECK(meshProp(forma::Mesh(), "Empty", grey).empty());
    }
    // the world's setting: off unless the host says so, over the wire and in its saved config
    {
        Policy p;
        CHECK(!p.editor);
        p.editor = true;
        Writer w;
        p.write(w);
        Reader r(w.buf);
        Policy q;
        CHECK(q.read(r) && q.editor);
        HostConfig hc, back;
        hc.policy.editor = true;
        back.fromJson(hc.toJson());
        CHECK(back.policy.editor);
    }
    // a session: the editor switched on by the host reaches the players; two primitives put up, then (as Union does)
    // taken away and their union put up where the first was: the other player sees the one shape; the editor switched
    // off, what it made stays (a prop like any)
    const std::string dir = (fs::temp_directory_path() / ("spatia-editor-" + std::to_string(std::rand()))).string();
    fs::create_directories(dir);
    setenv("SPATIA_DATA", dir.c_str(), 1);
    std::string err;
    auto a = characters::create("A", err), b = characters::create("B", err);
    HostConfig cfg;
    cfg.port = 0, cfg.lan = false;
    Host host;
    CHECK(host.start(cfg, err, "127.0.0.1"));
    Session sa, sb;
    CHECK(sa.connect("127.0.0.1", host.port(), "A", a->keyPath(), "", err) && sb.connect("127.0.0.1", host.port(), "B", b->keyPath(), "", err));
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.state() == Session::State::Joined && sb.state() == Session::State::Joined; }));
    CHECK(!sa.policy.editor);
    Abilities pol = host.config().defaults;
    pol.editor = true;
    host.setDefaultAbilities(pol);
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.policy.editor && sb.policy.editor; }));
    Transform x1, x2;
    x1.pos = {0, 0, -1}, x2.pos = {0.08f, 0, -1};   // (the union within the defaults' 50 cm)
    sa.placeProp(primitiveProp(0), x1), sa.placeProp(primitiveProp(0), x2);
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.props.size() == 2; }));
    forma::Mesh ma, mb, mu;
    primitiveMesh(0, ma), primitiveMesh(0, mb);
    std::set<forma::Id> all;
    for (forma::Id i = 0; i < forma::Id(mb.vertices.size()); ++i) all.insert(i);
    forma::Mat4 shift;
    shift.at(0, 3) = 0.08;
    mb.transformVertices(all, shift, false);
    CHECK(forma::booleanMeshes(ma, mb, forma::BoolOp::Union, mu, &err));
    const float grey[3] = {0.8f, 0.8f, 0.8f};
    const std::vector<uint8_t> united = meshProp(mu, "Shape", grey);
    std::vector<uint32_t> ids;
    for (const auto& [id, pr] : sa.props) ids.push_back(id);
    for (uint32_t id : ids) sa.removeProp(id);
    sa.placeProp(united, x1);
    const std::string uh = sha256Hex(united);
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.props.size() == 1 && sb.props.begin()->second.hash == uh; }));
    pol.editor = false;
    host.setDefaultAbilities(pol);
    CHECK(pump(host, {&sa, &sb}, [&] { return !sa.policy.editor && !sb.policy.editor; }));
    pump(host, {&sa, &sb}, [] { return false; }, 0.3);
    CHECK(sb.props.size() == 1);
    host.stop();
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("[ ok ] editor\n");
}

static void testQuickRing() {
    // the quick ring: a direction points at a place (0 up, clockwise); a spiral of more than a turn follows the
    // pointer round, the option under it always the one chosen, and stops at its ends
    using namespace ring;
    CHECK(std::fabs(slotOf(0, 1)) < 1e-4f && std::fabs(slotOf(1, 0) - 2) < 1e-4f && std::fabs(slotOf(0, -1) - 4) < 1e-4f &&
          std::fabs(slotOf(-1, 0) - 6) < 1e-4f);
    CHECK(at(slotOf(-0.1f, 1), 8) == 0);                       // (just left of the top: still the first)
    CHECK(at(slotOf(1, 0), 2) == -1 && at(slotOf(1, 0), 3) == 2);   // (a ring not full: its empty places choose nothing)
    CHECK(at(0, 0) == -1);
    float spin = 0;
    const int n = 20;
    for (int step = 1; step <= 8 * 3; ++step) spin = follow(spin, std::fmod(float(step) * 0.5f, 8.0f), n);   // three turns round
    CHECK(std::fabs(spin - 12) < 1e-4f && at(spin, n) == 12);
    spin = follow(spin, 3.0f, n);                              // (back a little: 11, not 3 or 19)
    CHECK(at(spin, n) == 11);
    for (int step = 0; step < 22; ++step) spin = follow(spin, std::fmod(3.0f + float(step) * 0.5f, 8.0f), n);
    CHECK(at(spin, n) == n - 1);                               // (on round, past the end: the last, no further)
    for (int step = 0; step < 48; ++step) spin = follow(spin, std::fmod(805.5f - float(step) * 0.5f, 8.0f), n);
    CHECK(at(spin, n) == 0);                                   // (and back round, past the start: the first)
    // in depth: this turn whole, the next half seen and further off, the one behind faint and nearer, then none
    CHECK(shown(12, 12, n) == 1 && shown(15, 12, n) == 1 && std::fabs(shown(16, 12, n) - 0.5f) < 1e-4f &&
          std::fabs(shown(8, 12, n) - 0.2f) < 1e-4f && shown(5, 12, n) == 0 && shown(19, 0, n) > 0 && shown(19, 0, n) < 0.5f);
    CHECK(scaleAt(0) == 1 && scaleAt(8) < scaleAt(4) && scaleAt(4) < 1 && scaleAt(-4) > 1);
    std::printf("[ ok ] quick ring\n");
}

static void testWallPaint() {
    // paint on a wall: each point with the wall's normal, kept one long; a line never both in the air and on a wall;
    // rubbed out from as far off as it is painted; a world's own pens: their paint stays when its painter goes, and is
    // there for whoever comes after
    const std::string dir = (fs::temp_directory_path() / ("spatia-wall-" + std::to_string(std::rand()))).string();
    fs::create_directories(dir);
    setenv("SPATIA_DATA", dir.c_str(), 1);
    std::string err;
    auto a = characters::create("A", err), b = characters::create("B", err), c = characters::create("C", err);
    CHECK(a && b && c);
    if (!a || !b || !c) return;
    Files f;
    f["level.forma"] = defaultAvatarForma();
    const std::string wj = R"({"level": "level.forma", "screens": [{"position": [0, 6, 3], "width": 6, "height": 3.4, "url": "https://www.youtube.com"}],
                              "pens": [{"position": [1, 2, 1]}, {"position": [1.2, 2, 1], "turn": 90}]})";
    f["world.json"] = std::vector<uint8_t>(wj.begin(), wj.end());
    const std::string world = dir + "/class.world";
    CHECK(writeFileBytes(world, writeZip(f)));
    HostConfig cfg;
    cfg.port = 0, cfg.lan = false, cfg.level = world, cfg.defaults.browsers = false;
    Host host;
    host.bansFile = dir + "/bans.json";
    CHECK(host.start(cfg, err, "127.0.0.1"));
    Session sa, sb, sc;
    CHECK(sa.connect("127.0.0.1", host.port(), "A", a->keyPath(), "", err) && sb.connect("127.0.0.1", host.port(), "B", b->keyPath(), "", err));
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.props.size() == 2 && sb.props.size() == 2 && sa.screens.size() == 1 && sb.screens.size() == 1; }));
    if (sa.props.empty() || sa.screens.empty()) return;
    const Screen& s0 = sa.screens.begin()->second;
    CHECK(s0.owner == 0 && s0.pinned && s0.shared && std::fabs(s0.w - 6) < 1e-4f && std::fabs(s0.xf.pos.z + 6) < 1e-4f && std::fabs(s0.xf.pos.y - 3) < 1e-4f);
    const uint32_t pen = sa.props.begin()->first;
    const Transform at = sa.props.begin()->second.xf;
    CHECK(sa.props.begin()->second.owner == 0);
    sa.moveProp(pen, at, 2);
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.props[pen].holder == sa.myId; }));
    const V3 p0{at.pos.x, at.pos.y, at.pos.z - 2}, p1{at.pos.x + 0.1f, at.pos.y, at.pos.z - 2};
    sa.drawStroke(pen, 1, 0xffffffffu, 0.02f, {p0, p1}, {{0, 0, 3}, {0, 0, 0.5f}});
    sa.drawStroke(pen, 1, 0xffffffffu, 0.02f, {p0});                    // (the same line in the air: not taken)
    sa.drawStroke(pen, 2, 0xffffffffu, 0.02f, {p0}, {{0, 0, 0}});        // (no way out of the wall: nothing)
    sa.drawStroke(pen, 3, 0xff0000ffu, 0.02f, {p1}, {{0, 1, 0}});
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.strokes.size() >= 2; }));
    pump(host, {&sa, &sb}, [] { return false; }, 0.2);
    uint32_t first = 0, red = 0;
    for (const auto& [id, s] : sb.strokes) {
        CHECK(s.wall && s.normals.size() == s.pts.size());
        if (s.key == 1) {
            first = id;
            CHECK(s.pts.size() == 2 && std::fabs(s.normals[0].z - 1) < 1e-5f && std::fabs(s.normals[1].z - 1) < 1e-5f);
        }
        if (s.key == 3) red = id;
    }
    CHECK(first && red && sb.strokes.size() == 2);
    sa.eraseStrokes(pen, {red}, false);   // (2 m from the pen: a wall's)
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.strokes.size() == 1 && sb.strokes.count(first); }));
    sa.close();
    CHECK(pump(host, {&sb}, [&] { return sb.peers.empty(); }));
    CHECK(pump(host, {&sb}, [&] { return sb.strokes.count(first) && sb.strokes[first].pts.size() == 2 && sb.strokes[first].author == 0; }));
    CHECK(sc.connect("127.0.0.1", host.port(), "C", c->keyPath(), "", err));
    CHECK(pump(host, {&sb, &sc}, [&] { return sc.strokes.count(first) && sc.strokes[first].wall && sc.props.size() == 2; }));
    // another world: this one's things go with it
    CHECK(host.setLevel("", err));
    CHECK(pump(host, {&sb, &sc}, [&] { return sc.props.empty() && sc.screens.empty() && sc.strokes.empty() && host.strokeCount() == 0; }));
    host.stop();
    // what a package may say of them: checked
    auto errorsOf = [](const std::string& j) {
        WorldExtras ex;
        std::vector<std::string> e;
        readWorldExtrasJson(j, ex, e);
        return e.size() * 100 + ex.screens.size() * 10 + ex.pens.size();
    };
    CHECK(errorsOf(wj) == 12);
    CHECK(errorsOf(R"({"screens": [{"position": [0, 0, 0], "url": "host://22/"}]})") == 100);   // (never the host's own computer)
    CHECK(errorsOf(R"({"screens": [{"position": [0, 0, 0], "url": "file:///etc/passwd"}, 7, {}, {"position": [0, 0, 1e30]}]})") == 400);
    CHECK(errorsOf(R"({"screens": {"a": 1}, "pens": [{"position": ["x", 0, 0]}, {"position": [1, 2, 3], "turn": "left"}]})") == 300);
    CHECK(errorsOf(R"({"screens": [{"position": [0, 0, 0], "width": 90, "locked": 1}]})") == 100);
    PackReport rep;
    f["world.json"] = [] { const std::string j = R"({"level": "level.forma", "screens": [{"position": [0, 0]}]})"; return std::vector<uint8_t>(j.begin(), j.end()); }();
    rep = checkPackage(writeZip(f));
    CHECK(!rep.ok());
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("[ ok ] paint on walls, a world's own screens and pens\n");
}

static void testStreams() {
    // a page on the host's localhost, seen by a player through the session's port alone: only one in the session, only a
    // port a screen shows, only the admin puts one up
    {
        uint16_t port = 0;
        std::string path;
        CHECK(parseStreamUrl("host://8080/a?b", port, path) && port == 8080 && path == "/a?b");
        CHECK(parseStreamUrl("host://80", port, path) && path == "/");
        for (const char* bad : {"host://", "host://0/", "host://65536/", "host://99999999999/", "host://8080evil/", "host://a:80/", "http://8080/"}) CHECK(!isStreamUrl(bad));
        CHECK(localToStreamUrl("localhost:8080/x") == "host://8080/x" && localToStreamUrl("http://127.0.0.1:81") == "host://81");
        CHECK(localToStreamUrl("localhost") == "host://80" && localToStreamUrl("localhost.example.org:80").empty() && localToStreamUrl("example.org").empty());
    }
    const std::string dir = (fs::temp_directory_path() / ("spatia-stream-" + std::to_string(std::rand()))).string();
    fs::create_directories(dir);
    setenv("SPATIA_DATA", dir.c_str(), 1);
    std::string err;
    auto a = characters::create("A", err), b = characters::create("B", err);
    CHECK(a && b);
    if (!a || !b) return;
    // the host's own page: 3 MB of it, to each who asks (and one more server, never shown)
    ApiServer page, secret;
    const std::string big(3u << 20, 'x'), tok = "0123456789abcdef0123456789abcdef";
    CHECK(page.start(0, false, tok, err) && secret.start(0, false, tok, err));
    auto serve = [&](ApiServer& s) {
        s.serve([&](const ApiRequest&) {
            ApiResponse r;
            r.body = big;
            return r;
        });
    };
    HostConfig cfg;
    cfg.port = 0, cfg.lan = false, cfg.defaults.browsers = true;
    Host host;
    host.bansFile = dir + "/bans.json";
    CHECK(host.start(cfg, err, "127.0.0.1"));
    Session sa, sb;
    CHECK(sa.connect("127.0.0.1", host.port(), "A", a->keyPath(), "", err) && sb.connect("127.0.0.1", host.port(), "B", b->keyPath(), "", err));
    host.setAdmin(sa.myUuid);
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.peers.size() == 1 && sb.peers.size() == 1; }));
    const std::string url = "host://" + std::to_string(page.port()) + "/film?token=" + tok;
    Screen s;
    s.kind = ScreenKind::Browser, s.url = url;
    sb.placeScreen(s);   // (not the admin: turned down)
    pump(host, {&sa, &sb}, [] { return false; }, 0.2);
    CHECK(host.screens().empty() && !host.streamPort(page.port()));
    // before any screen shows it, its door leads nowhere
    std::atomic<bool> stop{false};
    std::string got;
    auto fetch = [&](const std::string& address, bool& done) {
        const size_t c = address.rfind(':'), sl = address.find('/', c);
        const uint16_t port = uint16_t(std::atoi(address.substr(c + 1, sl - c - 1).c_str()));
        got = httpCall(port, "GET " + address.substr(sl) + " HTTP/1.1\r\nHost: x\r\n\r\n");
        done = true;
    };
    auto viaDoor = [&](const std::string& u) {
        const std::string address = sb.streamAddress(u);
        CHECK(address.rfind("http://127.0.0.1:", 0) == 0);
        std::atomic<bool> over{false};
        got.clear();
        std::thread t([&] {
            bool d = false;
            fetch(address, d);
            over = true;
        });
        pump(host, {&sa, &sb}, [&] { return serve(page), serve(secret), over.load(); }, 8);
        t.join();
        return got;
    };
    CHECK(viaDoor(url).empty());
    sa.placeScreen(s);
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.screens.size() == 1 && sb.screens.begin()->second.url == url; }));
    CHECK(host.streamPort(page.port()) && !host.streamPort(secret.port()));
    const std::string whole = viaDoor(url);
    CHECK(whole.rfind("HTTP/1.1 200", 0) == 0 && whole.size() > big.size() && whole.substr(whole.size() - big.size()) == big);
    CHECK(viaDoor("host://" + std::to_string(secret.port()) + "/film?token=" + tok).empty());   // (a port no screen shows)
    // someone else can't take the screen to another of the host's ports (to a site, they can)
    Screen other = sb.screens.begin()->second;
    const uint32_t id = other.id;
    other.url = "host://" + std::to_string(secret.port()) + "/";
    sb.updateScreen(other);
    pump(host, {&sa, &sb}, [] { return false; }, 0.2);
    CHECK(host.screens()[0].url == url && sb.screens[id].url == url);
    // no token, no door
    {
        StreamDoor door(htonl(INADDR_LOOPBACK), host.port(), page.port(), std::vector<uint8_t>(32, 7));
        std::atomic<bool> over{false};
        std::string r;
        std::thread t([&] { r = httpCall(door.port(), "GET /film?token=" + tok + " HTTP/1.1\r\n\r\n"), over = true; });
        pump(host, {&sa, &sb}, [&] { return serve(page), over.load(); }, 8);
        t.join();
        CHECK(r.empty());
    }
    // the screen shows a site again: the port is closed to them
    CHECK(host.setScreenUrl(id, "https://www.youtube.com"));
    CHECK(!host.streamPort(page.port()) && viaDoor(url).empty());
    CHECK(pump(host, {&sa, &sb}, [&] { return host.streamCount() == 0; }));
    host.stop();
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("[ ok ] streams from the host's computer\n");
}

// protected avatars: the host and the disk never have them in the clear, only those given the key see them
static void testAvatarSeal() {
    using namespace seal;
    const std::vector<uint8_t> av = defaultAvatarForma();
    Identity owner, other;
    CHECK(owner.generate() && other.generate());
    {   // sealed: opens with its key as its owner's, and in no other way
        const Key k = newKey(), k2 = newKey();
        std::vector<uint8_t> s = close(av, k, owner.publicKey()), out;
        CHECK(isSealed(s) && !isSealed(av) && s.size() == av.size() + OVERHEAD);
        CHECK(std::search(s.begin(), s.end(), av.begin(), av.begin() + 16) == s.end());
        CHECK(open(s, k, owner.publicKey(), out) && out == av);
        CHECK(!open(s, k2, owner.publicKey(), out) && out.empty());
        CHECK(!open(s, k, other.publicKey(), out));
        for (size_t at : {size_t(9), size_t(33), s.size() - 1}) {
            std::vector<uint8_t> bad = s;
            bad[at] ^= 1;
            CHECK(!open(bad, k, owner.publicKey(), out));
        }
        s.resize(20);
        CHECK(!open(s, k, owner.publicKey(), out));
        // its key, wrapped for one player: not for another, nor for another avatar, nor from someone else
        BoxKey a, b, c;
        a.make(), b.make(), c.make();
        const std::string h(64, 'a'), h2(64, 'b');
        const std::vector<uint8_t> w = wrap(k, h, a, b.pub);
        Key got{};
        CHECK(w.size() == WRAPPED && unwrap(w, h, a.pub, b, got) && got == k);
        CHECK(!unwrap(w, h, a.pub, c, got) && !unwrap(w, h2, a.pub, b, got) && !unwrap(w, h, c.pub, b, got));
        CHECK(wrap(k, h, a, PublicKey{}).empty());   // (a public key no secret comes of)
    }
    const std::string dir = (fs::temp_directory_path() / ("spatia-seal-" + toHex(randomBytes(8).data(), 8))).string();
    fs::create_directories(dir);
    std::string err;
    HostConfig cfg;
    cfg.defaults = Abilities::unlimited();
    cfg.port = 0, cfg.lan = false;
    Host host;
    host.bansFile = dir + "/bans.json";
    CHECK(host.start(cfg, err, "127.0.0.1"));
    // an avatar no other test has had: were it written to the asset cache, it would be found there
    std::vector<uint8_t> mine = av;
    for (uint8_t x : randomBytes(16)) mine.push_back(x % 2 ? ' ' : '\n');
    const std::string plain = sha256Hex(mine);
    Session a, b, c;
    std::string friendUuid;
    a.mayShow = [&](const std::string& u) { return u == friendUuid; };
    CHECK(a.connect("127.0.0.1", host.port(), "Fox", dir + "/a.pem", "", err));
    CHECK(b.connect("127.0.0.1", host.port(), "Davy", dir + "/b.pem", "", err));
    CHECK(c.connect("127.0.0.1", host.port(), "Otter", dir + "/c.pem", "", err));
    friendUuid = b.myUuid;
    a.offerAvatar(mine, true);
    const std::string first = a.myAvatarHash;
    auto of = [&](Session& s) -> const Session::Peer& { return s.peers[a.myId]; };
    CHECK(pump(host, {&a, &b, &c}, [&] { return a.myId && b.peers.count(a.myId) && c.peers.count(a.myId) && !b.avatarKey(of(b)).empty() && of(c).avatarSealed; }));
    std::vector<uint8_t> got;
    CHECK(b.avatarBytes(of(b), got) && got == mine && of(b).avatarStats.triangles == 72);
    pump(host, {&a, &b, &c}, [] { return false; }, 0.2);
    CHECK(c.avatarKey(of(c)).empty() && !c.avatarBytes(of(c), got) && c.avatarProgress(of(c)) == 1);   // (not chosen: the default)
    CHECK(first != plain && of(b).avatarHash == first);
    CHECK(!assets::has(plain) && !assets::has(first));   // (not on the disk, in the clear or sealed)
    for (const auto& pi : host.peers())
        if (pi.id == a.myId) CHECK(pi.sealed && pi.avatar.triangles == 0 && pi.avatar.bytes == mine.size() && pi.avatar.size.y > 0.1f);
    // the host's limits: what it couldn't count, each player does
    Policy pol = host.policy();
    pol.maxAvatarTriangles = 10;
    host.setPolicy(pol);
    CHECK(pump(host, {&a, &b, &c}, [&] { return b.avatarKey(of(b)).empty(); }));
    pol.maxAvatarTriangles = 1000;
    host.setPolicy(pol);
    CHECK(pump(host, {&a, &b, &c}, [&] { return !b.avatarKey(of(b)).empty(); }));
    // Fox chooses the other one: a new key, and the first no longer sees it
    friendUuid = c.myUuid;
    a.offerAvatar(mine, true);
    CHECK(a.myAvatarHash != first);
    CHECK(pump(host, {&a, &b, &c}, [&] { return !c.avatarKey(of(c)).empty() && of(b).avatarHash == a.myAvatarHash; }));
    CHECK(b.avatarKey(of(b)).empty() && !b.avatarBytes(of(b), got) && c.avatarBytes(of(c), got) && got == mine);
    // allowed later: the key alone is enough
    a.mayShow = nullptr;
    a.shareAvatar();
    CHECK(pump(host, {&a, &b, &c}, [&] { return !b.avatarKey(of(b)).empty(); }));
    // someone who joins now sees it too
    Session d;
    CHECK(d.connect("127.0.0.1", host.port(), "Heron", dir + "/d.pem", "", err));
    CHECK(pump(host, {&a, &b, &c, &d}, [&] { return d.peers.count(a.myId) && !d.avatarKey(of(d)).empty(); }));
    // those who don't get it: its stream, sealed, by way of the host (who has no key to it)
    friendUuid = b.myUuid;
    a.mayShow = [&](const std::string& u) { return u == friendUuid; };
    a.offerAvatar(mine, true, true);
    std::vector<uint8_t> heard;
    uint32_t heardFrom = 0, askedBy = 0;
    c.onStream = [&](uint32_t from, std::vector<uint8_t>&& s) { heardFrom = from, heard = std::move(s); };
    bool wrong = false;
    b.onStream = [&](uint32_t, std::vector<uint8_t>&&) { wrong = true; };
    a.onStreamAsk = [&](uint32_t from) { askedBy = from; };
    CHECK(pump(host, {&a, &b, &c, &d}, [&] { return !b.avatarKey(of(b)).empty() && of(c).streams && of(d).streams && of(c).avatarHash == a.myAvatarHash; }));
    CHECK(!of(b).streams && c.avatarKey(of(c)).empty() && a.peers[c.myId].seesStream && !a.peers[c.myId].seesMine && a.peers[b.myId].seesMine);
    const std::vector<uint8_t> said = {1, 2, 3, 4};
    CHECK(a.sendStream({c.myId, b.myId}, seal::close(said, a.myStreamKey(), a.myKey()), false));
    c.askStream(a.myId);
    CHECK(pump(host, {&a, &b, &c, &d}, [&] { return !heard.empty() && askedBy == c.myId; }));
    CHECK(heardFrom == a.myId && !wrong && seal::open(heard, of(c).streamKey, of(c).key, got) && got == said);
    // a host that takes no protected avatars: the default shows, and the model is never sent in the clear instead
    pol.protectedAvatars = false;
    host.setPolicy(pol);
    CHECK(pump(host, {&a, &b, &c, &d}, [&] { return !a.avatarProblem.empty() && of(b).avatarHash.empty(); }));
    CHECK(!b.policy.protectedAvatars && !assets::has(plain));
    a.offerAvatar(mine, true);
    CHECK(pump(host, {&a, &b, &c, &d}, [&] { return !a.avatarProblem.empty(); }) && of(b).avatarHash.empty());
    heard.clear();   // (and what it refused doesn't come as a stream instead)
    a.sendStream({c.myId}, seal::close(said, a.myStreamKey(), a.myKey()), false);
    CHECK(!pump(host, {&a, &b, &c, &d}, [&] { return !heard.empty(); }, 0.3));
    // protection off: as before, a file for everyone
    a.offerAvatar(mine);
    CHECK(pump(host, {&a, &b, &c, &d}, [&] { return of(b).avatarHash == plain && !of(b).avatarSealed; }));
    CHECK(assets::has(plain));
    fs::remove(assets::path(plain));
    host.stop();
    fs::remove_all(dir);
    std::printf("[ ok ] protected avatars\n");
}

// streamed avatars: only what a viewer can see is given, it comes out as it went in, and nothing broken gets through
static void testAvatarStream() {
    using namespace stream;
    auto m = std::make_shared<Model>();
    m->materials.resize(2);
    m->morphs = {"SecretSmile"};
    auto ball = [&](float r, int mat, int bone) {   // (a ball: 48 x 24)
        ModelBatch b;
        b.material = mat;
        for (int y = 0; y <= 24; ++y)
            for (int x = 0; x <= 48; ++x) {
                const float a = float(x % 48) * 6.2831853f / 48, e = float(y) * 3.1415927f / 24;
                ModelVertex v;
                v.normal[0] = std::sin(e) * std::cos(a), v.normal[1] = std::cos(e), v.normal[2] = std::sin(e) * std::sin(a);
                if (y == 0 || y == 24) v.normal[0] = v.normal[2] = 0;
                for (int k = 0; k < 3; ++k) v.pos[k] = v.normal[k] * r + (k == 1 ? 1.0f : 0.0f);
                v.uv[0] = float(x) / 48, v.uv[1] = float(y) / 24;
                v.bone[0] = uint16_t(bone), v.weight[0] = 1;
                b.verts.push_back(v);
            }
        for (uint32_t y = 0; y < 24; ++y)
            for (uint32_t x = 0; x < 48; ++x) {
                const uint32_t i = y * 49 + x;
                for (uint32_t q : {i, i + 49, i + 1, i + 1, i + 49, i + 50}) b.indices.push_back(q);
            }
        ModelMorphDelta d;
        d.morph = 0, d.delta.assign(b.verts.size() * 3, 0.0f);
        for (size_t i = 0; i < b.verts.size(); ++i) d.delta[i * 3 + 1] = 0.05f;
        b.morphs.push_back(d);
        m->batches.push_back(b);
    };
    ball(0.5f, 0, 0), ball(0.45f, 1, 0);   // (a coat, and the body under it)
    Surface sf;
    std::string err;
    CHECK(sf.make(m, 7, nullptr, nullptr, nullptr, err) && err.empty());
    const size_t each = sf.triangles() / 2;
    std::vector<mat4> bones = {mat4::translate({2, 0, 3}) * mat4::rotateY(0.7f)};
    const Stand st{{2, 0, 3}, 0.7f};
    std::vector<vec3> pts = sf.pose(bones, {0.0f}, mat4());
    const vec3 mid(2, 1, 3);
    auto eyeAt = [&](float a, float d) { return mid + vec3(std::sin(a) * d, 0.3f, std::cos(a) * d); };
    // the body under the coat is never given, whatever way it is looked at; the far side isn't either
    std::vector<uint8_t> ever(sf.triangles(), 0);
    for (int k = 0; k < 16; ++k) {
        const std::vector<uint8_t> see = sf.seenRound(pts, eyeAt(float(k) * 0.3927f, 2), 0.35f);
        size_t coat = 0, body = 0;
        for (size_t i = 0; i < see.size(); ++i) (i < each ? coat : body) += see[i], ever[i] |= see[i];
        CHECK(body == 0 && coat > each / 3 && coat < each * 4 / 5);
    }
    // nothing they see is missing, as they walk round it at 2 m/s and all comes a fifth of a second late
    size_t holes = 0, shown = 0;
    std::vector<uint8_t> have = sf.seenRound(pts, eyeAt(0, 2), 0.35f);
    for (int k = 0; k < 60; ++k) {
        const float a = float(k) * 0.05f;   // (1 radian a second at 2 m: 20 steps a second)
        const std::vector<uint8_t> need = sf.seenRound(pts, eyeAt(a, 2), 0.175f);
        const std::vector<uint8_t> now = sf.seen(pts, {eyeAt(a + 0.2f, 2)});
        for (size_t i = 0; i < now.size(); ++i) shown += now[i], holes += now[i] && !have[i];
        size_t miss = 0, all = 0;
        for (size_t i = 0; i < need.size(); ++i) all += need[i], miss += need[i] && !have[i];
        if (miss * 100 > all) have = sf.seenRound(pts, eyeAt(a, 2), 0.35f);
    }
    CHECK(double(holes) / double(shown) < 0.01);
    std::printf("       late by 0.2 s, walking round: %.2f %% of what shows is missing\n", 100.0 * double(holes) / double(shown));
    // to a viewer and back: the look in pieces, faces, a whole frame, then what moved
    Skin sk;
    std::vector<uint8_t> look;
    for (size_t at = 0; at < sf.look.size(); at += LOOK_PIECE) {
        Piece p;
        CHECK(readPiece(sf.piece(at), p) && p.offset == look.size() && p.total == sf.look.size());
        look.insert(look.end(), p.data.begin(), p.data.end());
    }
    CHECK(sk.readLook(look, 7) && sk.materials.size() == 3);
    Surface::Viewer v;
    const std::vector<uint8_t> see = sf.seenRound(pts, eyeAt(0.4f, 2), 0.35f);
    const std::vector<uint8_t> pt = sf.patch(see, v, 0.0005f), f0 = sf.frame(pts, st, 1.5, v, false);
    double at = 0;
    CHECK(sk.pose(f0, at) == Skin::Lost);
    CHECK(sk.readPatch(pt) && sk.model.stats.triangles == uint32_t(std::count(see.begin(), see.end(), 1)));
    CHECK(sk.pose(f0, at) == Skin::Moved && at == 1.5 && sk.points == v.order.size() && sk.points < sf.points() / 2);
    auto off = [&] {   // (how far any corner is from where it was)
        float most = 0;
        for (size_t b = 0; b < sk.model.batches.size(); ++b)
            for (size_t i = 0; i < sk.pointOf[b].size(); ++i) {
                const float* p = sk.model.batches[b].verts[i].pos;
                most = std::max(most, length(standMat(sk.stand).transformPoint({p[0], p[1], p[2]}) - pts[v.order[sk.pointOf[b][i]]]));
            }
        return most;
    };
    CHECK(off() < 0.001f);
    pts = sf.pose(bones, {1.0f}, mat4());   // (a face pulled: only where its points are is sent)
    const std::vector<uint8_t> f1 = sf.frame(pts, st, 1.6, v, false);
    CHECK(sk.pose(f1, at) == Skin::Moved && off() < 0.001f && f1.size() < f0.size() / 4);
    CHECK(sk.pose(f1, at) == Skin::Lost);   // (not twice; one missed: asked for)
    const std::vector<uint8_t> f2 = sf.frame(pts, st, 1.7, v, true);
    CHECK(sk.pose(f2, at) == Skin::Moved && off() < 0.001f);
    // the same faces given again: other numbers in another order
    Surface::Viewer v2;
    const std::vector<uint8_t> pt2 = sf.patch(see, v2, 0.0005f);
    size_t alike = 0;
    for (size_t i = 0; i < v.order.size(); ++i) alike += v.order[i] == v2.order[i];
    CHECK(v2.patch != v.patch && v2.order.size() == v.order.size() && alike < v.order.size() / 20);
    for (const std::vector<uint8_t>* b : std::initializer_list<const std::vector<uint8_t>*>{&look, &pt, &f0, &f1}) CHECK(std::search(b->begin(), b->end(), m->morphs[0].begin(), m->morphs[0].end()) == b->end());
    // pictures
    Picture p, q;
    p.at = 2, p.middle = mid, p.eye = eyeAt(0, 2), p.half = 0.8f;
    p.img.w = p.img.h = 96, p.img.rgba.assign(96 * 96 * 4, 0);
    for (int y = 20; y < 70; ++y)
        for (int x = 30; x < 60; ++x) p.img.px(x, y)[0] = 200, p.img.px(x, y)[3] = 255;
    const std::vector<uint8_t> pic = packPicture(p, 80);
    CHECK(readPicture(pic, q) && q.img.w == 96 && q.img.px(40, 40)[3] == 255 && q.img.px(5, 5)[3] == 0 && std::abs(q.img.px(45, 45)[0] - 200) < 12);
    // broken on the way, or made to break us: refused or harmless, never out of bounds (the sanitizers watch)
    std::srand(5);
    for (int n = 0; n < 3000; ++n) {
        std::vector<uint8_t> b = n % 5 == 0 ? pic : n % 5 == 1 ? look : n % 5 == 2 ? pt : n % 5 == 3 ? f0 : f1;
        for (int k = 0; k < 1 + n % 4; ++k) b[size_t(std::rand()) % b.size()] = uint8_t(std::rand());
        if (n % 7 == 0) b.resize(size_t(std::rand()) % b.size());
        Skin x = sk;
        Piece pc;
        readPicture(b, q), x.readLook(b, 7), x.readPatch(b), x.pose(b, at), readPiece(b, pc);
    }
    for (int n = 0; n < 3000; ++n) {   // (and what is inside, packed as it should be)
        Reader r(pt);
        r.u8(), r.u32(), r.u32();
        std::vector<uint8_t> in = r.bytes(1000 * 1024), raw;
        uint32_t size = 0;
        std::memcpy(&size, in.data(), 4);
        raw.resize(size);
        mz_ulong got = size;
        if (n == 0) CHECK(mz_uncompress(raw.data(), &got, in.data() + 4, mz_ulong(in.size() - 4)) == 0);
        else mz_uncompress(raw.data(), &got, in.data() + 4, mz_ulong(in.size() - 4));
        for (int k = 0; k < 1 + n % 3; ++k) raw[n % 2 ? size_t(std::rand()) % 12 : size_t(std::rand()) % raw.size()] = uint8_t(std::rand());
        std::vector<uint8_t> z(mz_compressBound(size));
        mz_ulong zn = mz_ulong(z.size());
        mz_compress2(z.data(), &zn, raw.data(), size, 1);
        z.resize(zn);
        Writer w;
        w.u8(PATCH), w.u32(7), w.u32(9), w.u32(uint32_t(z.size() + 4)), w.u32(size), w.fixed(z.data(), z.size());
        Skin x = sk;
        if (x.readPatch(w.buf))
            for (size_t b = 0; b < x.model.batches.size(); ++b) {
                for (uint32_t i : x.model.batches[b].indices) CHECK(i < x.model.batches[b].verts.size());
                for (uint32_t i : x.pointOf[b]) CHECK(i < x.points);
            }
    }
    std::printf("[ ok ] streamed avatars\n");
}

static void testLan() {
    // what a game on the network says of itself, there and back; and what isn't one
    LanGame g, r;
    g.motd = "Fox's; room\n", g.world = "classroom", g.port = 27770, g.protocol = PROTOCOL_VERSION, g.players = 3, g.most = 16, g.password = true;
    CHECK(readLanMessage(lanMessage(g), r));
    CHECK(r.motd == "Fox's room" && r.world == "classroom" && r.port == 27770 && r.protocol == PROTOCOL_VERSION && r.players == 3 && r.most == 16 && r.password);
    g.motd.assign(5000, 'x');
    CHECK(readLanMessage(lanMessage(g), r) && r.motd.size() == 64);
    for (const char* bad : {"", "SPATIA1;27770;x", "SPATIA2;", "SPATIA2;0;16;1;16;0;w;n", "SPATIA2;70000;16;1;16;0;w;n", "SPATIA2;27770;16;1;16;2;w;n", "SPATIA2;-1;16;1;16;0;w;n",
                            "SPATIA2;27770;16;99999999999;16;0;w;n", "SPATIA2;27770;16;1;16;0;w", "SPATIA2;27770;16;1;16;0;w;n;more", "SPATIA2;27770;16;1;16;0;w\x1b;n"})
        CHECK(!readLanMessage(bad, r));
    // two hosts on one computer: a port taken is an error, or the next one where that is allowed (the game's instances)
    Host a, b;
    HostConfig cfg;
    std::string err;
    cfg.port = 0, cfg.lan = false;
    CHECK(a.start(cfg, err, "127.0.0.1"));
    cfg.port = a.port();
    CHECK(!b.start(cfg, err, "127.0.0.1") && !err.empty());
    cfg.portMayMove = true;
    CHECK(b.start(cfg, err, "127.0.0.1") && b.port() > a.port() && b.port() <= a.port() + 20);
    std::printf("[ ok ] games on the network\n");
}

// the editor's shapes: holes cut by pushing a face through, as in Forma
static void testEditShape() {
    using namespace animus;
    auto box = [](double x, double y, double z) {
        Mesh m;
        m.drawPolyline({{0, 0, 0}, {x, 0, 0}, {x, y, 0}, {0, y, 0}}, true);
        for (Id f = 0; f < Id(m.faces.size()); ++f)
            if (m.faces[size_t(f)].alive) { m.pushPull(f, m.faces[size_t(f)].normal.z > 0 ? z : -z); break; }
        return m;
    };
    auto faceAt = [](const Mesh& m, Vec3 p, Vec3 n) {
        for (Id f = 0; f < Id(m.faces.size()); ++f)
            if (m.faces[size_t(f)].alive && m.faces[size_t(f)].normal.dot(n) > 0.999 && std::fabs(m.facePlane(f).distance(p)) < 1e-6 && m.pointInFace(f, p, false)) return f;
        return kNone;
    };
    auto ring = [](Vec3 c, double r, int n, bool upright) {
        std::vector<Vec3> p;
        for (int i = 0; i < n; ++i) {
            const double a = 2 * 3.14159265358979 * i / n;
            p.push_back(upright ? c + Vec3(r * std::cos(a), 0, r * std::sin(a)) : c + Vec3(r * std::cos(a), r * std::sin(a), 0));
        }
        return p;
    };
    Mesh b = box(1, 1, 0.2);
    CHECK(isSolid(b) && std::fabs(solidVolume(b) - 0.2) < 1e-9);
    // a rectangle drawn on its top by an unsteady hand (a hair off the face), pushed: a pocket; to the back, and past it: a hole
    std::vector<Vec3> rect;
    for (Vec3 p : {Vec3(0.3, 0.3, 0.20005), Vec3(0.7, 0.3, 0.19995), Vec3(0.7, 0.7, 0.20001), Vec3(0.3, 0.7, 0.2)}) rect.push_back(settle(b, p));
    Mesh cut = b;
    cut.drawPolyline(rect, true);
    const Id top = faceAt(cut, {0.5, 0.5, 0.2}, {0, 0, 1});
    CHECK(top != kNone && cut.aliveFaceCount() == 7 && std::fabs(throughDepth(cut, top) - 0.2) < 1e-9);
    Mesh pocket = cut;
    CHECK(pushFace(pocket, top, -0.1) == Pushed::Moved && isSolid(pocket) && std::fabs(solidVolume(pocket) - (0.2 - 0.016)) < 1e-9);
    for (double d : {-0.2, -0.20003, -0.19996, -0.5}) {
        Mesh hole = cut;
        CHECK(pushFace(hole, top, d) == Pushed::Through && isSolid(hole) && std::fabs(solidVolume(hole) - (0.2 - 0.032)) < 1e-9);
        CHECK(faceAt(hole, {0.5, 0.5, 0.2}, {0, 0, 1}) == kNone && faceAt(hole, {0.5, 0.5, 0}, {0, 0, -1}) == kNone && hole.aliveFaceCount() == 10);
    }
    CHECK(pushFace(pocket, faceAt(pocket, {0.5, 0.5, 0.1}, {0, 0, 1}), -0.1) == Pushed::Through && std::fabs(solidVolume(pocket) - (0.2 - 0.032)) < 1e-9);   // (the pocket on, through)
    Mesh up = cut;
    CHECK(pushFace(up, top, 0.1) == Pushed::Moved && std::fabs(solidVolume(up) - 0.216) < 1e-9);
    // a round hole; then it as the host's bytes give it back; and one crossing it from the side
    Mesh round = b;
    round.drawPolyline(ring({0.5, 0.5, 0.2}, 0.05, 32, false), true, round.newCurveId());
    CHECK(pushFace(round, faceAt(round, {0.5, 0.5, 0.2}, {0, 0, 1}), -1) == Pushed::Through && isSolid(round));
    const float grey[3] = {0.8f, 0.8f, 0.8f};
    const std::string body = formaBodyJson(round, grey);
    ModelState st;
    std::string err;
    CHECK(readFormaState(std::vector<uint8_t>(body.begin(), body.end()), st, err) && isSolid(st.mesh) && std::fabs(solidVolume(st.mesh) - solidVolume(round)) < 1e-9);
    Mesh cross = st.mesh;
    cross.drawPolyline(ring({0.5, 0, 0.1}, 0.03, 24, true), true, cross.newCurveId());
    CHECK(pushFace(cross, faceAt(cross, {0.5, 0, 0.1}, {0, -1, 0}), -1) == Pushed::Through && isSolid(cross) && solidVolume(cross) < solidVolume(round));
    CHECK(faceAt(cross, {0.5, 1, 0.1}, {0, 1, 0}) == kNone);
    // a back that isn't flat (a wedge's slope): cut all the same
    Mesh wedge;
    wedge.drawPolyline({{0, 0, 0}, {1, 0, 0}, {1, 0, 0.5}, {0, 0, 1}}, true);
    for (Id f = 0; f < Id(wedge.faces.size()); ++f)
        if (wedge.faces[size_t(f)].alive) { wedge.pushPull(f, wedge.faces[size_t(f)].normal.y > 0 ? 1 : -1); break; }
    CHECK(isSolid(wedge));
    const double whole = solidVolume(wedge);
    wedge.drawPolyline({{0.4, 0.4, 0}, {0.6, 0.4, 0}, {0.6, 0.6, 0}, {0.4, 0.6, 0}}, true);
    CHECK(pushFace(wedge, faceAt(wedge, {0.5, 0.5, 0}, {0, 0, -1}), -2) == Pushed::Through && isSolid(wedge) && std::fabs(whole - solidVolume(wedge) - 0.04 * 0.75) < 1e-6);
    // a whole box pushed away: no; a notch at its edge: cut through
    Mesh all = b;
    CHECK(pushFace(all, faceAt(all, {0.5, 0.5, 0.2}, {0, 0, 1}), -0.2) == Pushed::No && all.identicalTo(b));
    Mesh notch = b;
    notch.drawPolyline({{0, 0.4, 0.2}, {0.2, 0.4, 0.2}, {0.2, 0.6, 0.2}, {0, 0.6, 0.2}}, true);
    CHECK(pushFace(notch, faceAt(notch, {0.1, 0.5, 0.2}, {0, 0, 1}), -0.2) == Pushed::Through && isSolid(notch) && std::fabs(solidVolume(notch) - 0.192) < 1e-9);
    // a model's triangles: whole faces again
    Mesh tri;
    const Vec3 k[8] = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}, {0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}};
    for (const auto& t : {std::array{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7}, {0, 1, 5}, {0, 5, 4}, {1, 2, 6}, {1, 6, 5}, {2, 3, 7}, {2, 7, 6}, {3, 0, 4}, {3, 4, 7}}) {
        const Id c[3] = {tri.addVertex(k[t[0]]), tri.addVertex(k[t[1]]), tri.addVertex(k[t[2]])};
        for (int i = 0; i < 3; ++i) tri.addEdgeRaw(c[i], c[(i + 1) % 3]);
        tri.addFaceRaw({c[0], c[1], c[2]}, {});
    }
    CHECK(tri.aliveFaceCount() == 12);
    mergeFlat(tri);
    CHECK(tri.aliveFaceCount() == 6 && isSolid(tri));
    tri.drawPolyline(ring({0.5, 0.5, 1}, 0.2, 6, false), true);
    CHECK(pushFace(tri, faceAt(tri, {0.5, 0.5, 1}, {0, 0, 1}), -1.4) == Pushed::Through && isSolid(tri));
    // circles and polygons drawn: about where it was started, in whole steps
    snap::Query q;
    q.p.o = {0, 1, 0}, q.p.d = normalize(vec3(0.5f, -1, 0)), q.drawing = true, q.from = {0, 0, 0}, q.step = 0.1f;
    const snap::Round r = snap::round(q, {}, {0, 1, 0}, 6);
    CHECK(r.ok() && r.c.size() == 6 && std::fabs(r.radius - 0.5f) < 1e-5f && length(r.c[0] - vec3(0.5f, 0, 0)) < 1e-5f);
    for (const vec3& p : r.c) CHECK(std::fabs(length(p) - 0.5f) < 1e-5f && std::fabs(p.y) < 1e-6f);
}

// the OpenXR runtime: the one with a headset on it, whatever else runs or is installed
static void testXrRuntimes() {
    using S = XrRuntimeFound::State;
    auto names = [](const std::vector<XrRuntime>& rs) {
        std::string s;
        for (const auto& r : rs) s += (s.empty() ? "" : " ") + (r.manifest.empty() ? "active" : r.manifest);
        return s;
    };
    auto order = [&](S wivrn, S steam) { return names(xrRuntimeOrder({{"WiVRn", {"w"}, wivrn}, {"SteamVR", {"s"}, steam}, {"Monado", {}, S::Installed}})); };
    CHECK(order(S::Idle, S::Running) == "s active");          // (WiVRn left running, the headset on SteamVR)
    CHECK(order(S::Connected, S::Running) == "w s active");   // (and the other way about)
    CHECK(order(S::Running, S::Installed) == "w active s");
    CHECK(order(S::Installed, S::Running) == "s active w");
    CHECK(order(S::Idle, S::Installed) == "active s");
    CHECK(names(xrRuntimeOrder({{"SteamVR", {"s"}, S::Running}, {"WiVRn", {"w"}, S::Idle}}, false)) == "s");
    CHECK(xrRuntimeOrder({{"WiVRn", {"w"}, S::Idle}}, false).empty());   // (nobody has one: said at once, not waited for)
    CHECK(order(S::Installed, S::Installed) == "active w s");
    // running from a place unknown: as the active one, once, by its name
    const auto odd = xrRuntimeOrder({{"WiVRn", {}, S::Connected}, {"SteamVR", {"s", "s"}, S::Installed}});
    CHECK(names(odd) == "active s" && odd[0].name == "WiVRn");
    CHECK(names(xrRuntimeOrder({})) == "active");
}

// a world's game rules: read, confirmed by its host, and the host's own back with the next world
static void testGameRules() {
    std::vector<std::string> wrong;
    const GameRules r = readGameRules(nlohmann::json::parse(R"({"magnet": false, "physWand": false, "pens": true, "maxProps": 0, "minAvatarCm": 150, "maxAvatarCm": 190, "note": "Hide and seek"})"), wrong);
    CHECK(wrong.empty() && r.set.size() == 6 && r.note == "Hide and seek" && r.set.at("magnet") == 0 && r.set.at("maxAvatarCm") == 190);
    CHECK(readGameRules(r.toJson(), wrong) == r && wrong.empty());
    const GameRules bad = readGameRules(nlohmann::json::parse(R"({"magnet": "no", "fly": true, "maxProps": -4, "maxPlayers": 1e99, "minAvatarCm": 180, "maxAvatarCm": 120, "note": 5, "pens": false})"), wrong);
    CHECK(wrong.size() == 6 && bad.set.size() == 1 && bad.set.count("pens"));
    wrong.clear();
    CHECK(readGameRules(nlohmann::json::parse("[1]"), wrong).empty() && wrong.size() == 1);
    HostConfig c;
    c.defaults.physWand = true, c.defaults.maxProps = 9;
    applyGameRules(c, r, r);
    CHECK(!c.defaults.magnet && !c.defaults.physWand && c.defaults.pens && c.defaults.maxProps == 0 && c.policy.minAvatarCm == 150 && c.policy.maxAvatarCm == 190);
    HostConfig kept;   // (kept with the instance: not asked again)
    kept.fromJson(nlohmann::json::parse(c.toJson().dump()));
    CHECK(kept.rulesSeen == r && kept.ownRules == c.ownRules && !kept.defaults.magnet);
    GameRules other;
    other.set = {{"minAvatarCm", 250}};
    applyGameRules(kept, other, other);   // (another world: the first one's taken back, then its own)
    CHECK(kept.defaults.magnet && kept.defaults.physWand && kept.defaults.maxProps == 9 && kept.policy.minAvatarCm == 250 && kept.policy.maxAvatarCm == 250);
    applyGameRules(kept, {}, {});
    CHECK(kept.policy.minAvatarCm == 100 && kept.policy.maxAvatarCm == 200 && kept.ownRules.empty() && kept.rulesSeen.empty());
    // in a package: checked, and read from it
    std::vector<uint8_t> level;
    CHECK(readFileBytes("assets/worlds/classroom/world.scena", level));
    auto world = [&](const std::string& rules) {
        Files f;
        const std::string j = R"({"level": "world.scena", "rules": )" + rules + "}";
        f["world.json"] = std::vector<uint8_t>(j.begin(), j.end()), f["world.scena"] = level;
        return writeZip(f);
    };
    CHECK(worldRules(world(r.toJson().dump())) == r);
    CHECK(worldRules(world("7")).empty() && worldRules(std::vector<uint8_t>{1, 2, 3}).empty() && worldRules(std::string("/nowhere.world")).empty());
    CHECK(checkPackage(world(r.toJson().dump())).ok() && !checkPackage(world(R"({"magnet": 1})")).ok());
}

// the Magnet: what lies far off taken by whoever holds one, and by nobody else, however their game is changed
static void testMagnet() {
    const std::string dir = (fs::temp_directory_path() / ("spatia-magnet-" + std::to_string(std::rand()))).string();
    fs::create_directories(dir);
    setenv("SPATIA_DATA", dir.c_str(), 1);
    std::string err;
    auto a = characters::create("A", err), b = characters::create("B", err);
    HostConfig cfg;
    cfg.port = 0, cfg.lan = false;
    Host host;
    CHECK(host.start(cfg, err, "127.0.0.1"));
    Session sa, sb;
    CHECK(sa.connect("127.0.0.1", host.port(), "A", a->keyPath(), "", err));
    CHECK(pump(host, {&sa}, [&] { return sa.state() == Session::State::Joined; }));
    host.setAdmin(sa.myUuid);
    CHECK(sb.connect("127.0.0.1", host.port(), "B", b->keyPath(), "", err));
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.state() == Session::State::Joined && sa.peers.size() == 1; }) && sb.policy.magnet);
    Pose p;
    p.headPos = {0, 1.7f, 0};
    sb.sendPose(p);
    Transform far, near;
    far.pos = {8, 0, 0}, near.pos = {1, 0.5f, 0};
    const std::vector<uint8_t> thing = boxForma(0.1, 0.1, 0.1), close = boxForma(0.12, 0.1, 0.1);
    sa.placeProp(thing, far), sa.placeProp(close, near);
    uint32_t it = 0, by = 0, mag = 0;
    auto find = [&](Session& s, const std::vector<uint8_t>& bytes) {
        const std::string h = sha256Hex(bytes);
        for (const auto& [id, pr] : s.props)
            if (pr.hash == h) return id;
        return 0u;
    };
    CHECK(pump(host, {&sa, &sb}, [&] { return (it = find(sb, thing)) && (by = find(sb, close)); }));
    Transform here;
    here.pos = {0.5f, 1.2f, -0.3f};
    auto at = [&](Session& s, uint32_t id, float x) { return std::fabs(s.props[id].xf.pos.x - x) < 1e-3f; };
    sb.moveProp(by, here, 2);   // (within reach: by hand)
    CHECK(pump(host, {&sa, &sb}, [&] { return at(sa, by, 0.5f); }));
    sb.moveProp(by, here, 0);
    sb.moveProp(it, here, 2);   // (8 m off, no magnet: no, and told so)
    CHECK(pump(host, {&sa, &sb}, [&] { return at(sb, it, 8) && sb.props[it].refused; }) && at(sa, it, 8));
    sb.props[it].refused = false;
    sb.placeProp(magnetProp(), near);
    CHECK(pump(host, {&sa, &sb}, [&] { return (mag = find(sb, magnetProp())) != 0; }));
    sb.moveProp(it, here, 2);   // (one about, but in nobody's hand: no)
    CHECK(pump(host, {&sa, &sb}, [&] { return at(sb, it, 8); }));
    sb.moveProp(mag, near, 2), sb.moveProp(it, here, 2);
    CHECK(pump(host, {&sa, &sb}, [&] { return at(sa, it, 0.5f) && sa.props[it].holder == sb.myId; }));
    sb.moveProp(it, far, 2);
    CHECK(pump(host, {&sa, &sb}, [&] { return at(sa, it, 8); }));   // (held, it goes where it is taken)
    sb.moveProp(it, far, 0);
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.props[it].holder == 0; }));
    // the host's game rules: no magnets. Theirs is taken away, none comes back, nothing far moves
    GameRules no;
    no.set["magnet"] = 0;
    host.setRules(no, no);
    CHECK(pump(host, {&sa, &sb}, [&] { return !sb.policy.magnet && !find(sa, magnetProp()); }) && sa.policy.magnet);
    sb.events.clear();
    sb.placeProp(magnetProp(), near);
    CHECK(pump(host, {&sa, &sb}, [&] {
        for (const auto& e : sb.events)
            if (e.text.find("Magnet") != std::string::npos) return true;
        return false;
    }));
    sb.moveProp(it, here, 2);
    CHECK(pump(host, {&sa, &sb}, [&] { return at(sb, it, 8); }) && at(sa, it, 8));
    sa.placeProp(magnetProp(), near);   // (the host's own player: anything)
    CHECK(pump(host, {&sa, &sb}, [&] { return find(sb, magnetProp()) != 0; }));
    host.stop();
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// a player's home: what they place, draw and put up in it there again the next time; a guest's things not
static void testKeep() {
    const std::string dir = (fs::temp_directory_path() / ("spatia-keep-" + std::to_string(std::rand()))).string();
    fs::create_directories(dir);
    setenv("SPATIA_DATA", dir.c_str(), 1);
    std::string err;
    auto a = characters::create("A", err), b = characters::create("B", err);
    const std::string home = a->homeDir() + "/own";
    const std::vector<uint8_t> thing = boxForma(0.1, 0.1, 0.1), theirs = boxForma(0.12, 0.1, 0.1);
    auto idOf = [](Session& s, const std::vector<uint8_t>& bytes) {
        const std::string h = sha256Hex(bytes);
        for (const auto& [id, pr] : s.props)
            if (pr.hash == h) return id;
        return 0u;
    };
    HostConfig cfg;
    cfg.port = 0, cfg.lan = false;
    // each time: the player in, and what they do there
    auto visit = [&](const std::function<void(Host&, Session&)>& f) {
        Host host;
        host.keepIn(home);
        CHECK(host.start(cfg, err, "127.0.0.1"));
        Session sa;
        CHECK(sa.connect("127.0.0.1", host.port(), "A", a->keyPath(), "", err));
        host.setAdmin(a->uuid);
        CHECK(pump(host, {&sa}, [&] { return sa.state() == Session::State::Joined; }));
        f(host, sa);
        host.stop();
    };
    visit([&](Host& host, Session& sa) {
        Session sb;
        CHECK(sb.connect("127.0.0.1", host.port(), "B", b->keyPath(), "", err));
        CHECK(pump(host, {&sa, &sb}, [&] { return sb.state() == Session::State::Joined; }));
        Transform at;
        at.pos = {1, 0.5f, -2}, at.scale = 1.5f;
        sa.placeProp(thing, at);
        sb.placeProp(theirs, at);
        Transform penAt;
        penAt.pos = {0, 1.2f, -0.4f};
        sa.placeProp(penProp(), penAt);
        uint32_t pen = 0;
        CHECK(pump(host, {&sa, &sb}, [&] { return idOf(sa, thing) && idOf(sa, theirs) && (pen = idOf(sa, penProp())); }));
        sa.moveProp(pen, penAt, 2);
        CHECK(pump(host, {&sa, &sb}, [&] { return sb.props[pen].holder == sa.myId; }));
        sa.drawStroke(pen, 1, 0xff0000ffu, 0.01f, {{0, 1.2f, -0.5f}, {0.1f, 1.2f, -0.5f}});
        Screen sc;
        sc.kind = ScreenKind::Browser, sc.xf.pos = {2, 1, 0}, sc.w = 1.6f, sc.h = 0.9f, sc.url = "https://example.org/", sc.shared = true;
        sa.placeScreen(sc);
        CHECK(pump(host, {&sa, &sb}, [&] { return sb.strokes.size() == 1 && sb.screens.size() == 1; }));
        sa.moveProp(pen, penAt, 0);
        CHECK(pump(host, {&sa, &sb}, [&] { return sb.props[pen].holder == 0; }));
    });
    CHECK(fs::exists(home + "/things.json") && fs::exists(home + "/models/" + sha256Hex(thing)) && !fs::exists(home + "/models/" + sha256Hex(theirs)));
    std::error_code ec;
    fs::remove(assets::path(sha256Hex(thing)), ec);   // (the shared cache may be emptied: home has its own copy)
    visit([&](Host& host, Session& sa) {
        CHECK(pump(host, {&sa}, [&] { return sa.props.size() == 2 && sa.strokes.size() == 1 && sa.screens.size() == 1; }));
        const uint32_t id = idOf(sa, thing);
        CHECK(id && sa.props[id].owner == sa.myId && std::fabs(sa.props[id].xf.pos.z + 2) < 1e-3f && std::fabs(sa.props[id].xf.scale - 1.5f) < 1e-3f);
        CHECK(sa.strokes.begin()->second.pts.size() == 2 && sa.strokes.begin()->second.author == sa.myId && sa.screens.begin()->second.url == "https://example.org/");
        sa.removeProp(id);
        CHECK(pump(host, {&sa}, [&] { return sa.props.size() == 1; }));
    });
    CHECK(!fs::exists(home + "/models/" + sha256Hex(thing)));   // (taken away: gone the next time too)
    // the character's file changed (its folder made again): home stands
    CHECK(writeFileBytes(a->dir() + "/stamp", {'x'}));
    CHECK(characters::list().size() == 2 && fs::exists(home + "/things.json"));
    // left before what was kept came back: it stands
    {
        Host host;
        host.keepIn(home);
        CHECK(host.start(cfg, err, "127.0.0.1"));
        host.stop();
    }
    visit([&](Host& host, Session& sa) { CHECK(pump(host, {&sa}, [&] { return sa.props.size() == 1 && sa.strokes.size() == 1; })); });
    // spoilt: set aside, never written over; nonsense in it: left out
    CHECK(writeFileBytes(home + "/things.json", {'{', 'x'}));
    visit([&](Host& host, Session& sa) { CHECK(!pump(host, {&sa}, [&] { return !sa.props.empty(); }, 0.3)); });
    CHECK(fs::exists(home + "/things.spoilt.json"));
    const std::string odd = R"({"props": [5, {"model": "../../etc/passwd", "at": [0,0,0,0,0,0,1,1]}, {"model": 3}], "strokes": [{"pen": 99, "points": [0,0,0]}, {"pen": -1}, 7], "screens": [{"kind": "door"}, null], "more": 1})";
    CHECK(writeFileBytes(home + "/things.json", std::vector<uint8_t>(odd.begin(), odd.end())));
    visit([&](Host& host, Session& sa) { CHECK(!pump(host, {&sa}, [&] { return !sa.props.empty() || !sa.strokes.empty(); }, 0.3)); });
    CHECK(characters::remove(*a) && !fs::exists(a->homeDir()));   // (deleted: its home with it)
    fs::remove_all(dir, ec);
}

// the Mop: it takes away our own lines whatever pen drew them, the host's player's anyone's, and only when held
static void testMop() {
    const std::string dir = (fs::temp_directory_path() / ("spatia-mop-" + std::to_string(std::rand()))).string();
    fs::create_directories(dir);
    setenv("SPATIA_DATA", dir.c_str(), 1);
    std::string err;
    auto a = characters::create("A", err), b = characters::create("B", err);
    HostConfig cfg;
    cfg.port = 0, cfg.lan = false;
    Host host;
    CHECK(host.start(cfg, err, "127.0.0.1"));
    Session sa, sb;
    CHECK(sa.connect("127.0.0.1", host.port(), "A", a->keyPath(), "", err));
    CHECK(pump(host, {&sa}, [&] { return sa.state() == Session::State::Joined; }));
    host.setAdmin(sa.myUuid);
    CHECK(sb.connect("127.0.0.1", host.port(), "B", b->keyPath(), "", err));
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.state() == Session::State::Joined; }));
    Pose p;
    p.headPos = {0, 1.7f, 0};
    sa.sendPose(p), sb.sendPose(p);
    Transform at;
    at.pos = {0, 1.2f, -0.4f};
    auto owned = [](Session& s, const std::vector<uint8_t>& bytes, uint32_t by) {
        for (const auto& [id, pr] : s.props)
            if (pr.hash == sha256Hex(bytes) && pr.owner == by) return id;
        return 0u;
    };
    uint32_t pa = 0, pb = 0, ma = 0, mb = 0;
    sa.placeProp(penProp(), at), sb.placeProp(penProp(), at), sa.placeProp(mopProp(), at), sb.placeProp(mopProp(), at);
    CHECK(pump(host, {&sa, &sb}, [&] {
        return (pa = owned(sb, penProp(), sa.myId)) && (pb = owned(sb, penProp(), sb.myId)) && (ma = owned(sb, mopProp(), sa.myId)) && (mb = owned(sb, mopProp(), sb.myId)) && sa.props.size() == 4;
    }));
    sa.moveProp(pa, at, 1), sb.moveProp(pb, at, 1), sa.moveProp(ma, at, 2);
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.props[pa].holder && sa.props[pb].holder && sa.props[ma].holder; }));
    for (uint32_t k = 1; k <= 2; ++k) {
        sa.drawStroke(pa, k, 0xffffffffu, 0.01f, {{0, 1.2f, -0.5f}});
        sb.drawStroke(pb, k, 0xffffffffu, 0.01f, {{0.1f, 1.2f, -0.5f}});
    }
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.strokes.size() == 4 && sb.strokes.size() == 4; }));
    std::vector<uint32_t> ofA, ofB;
    for (const auto& [id, s] : sa.strokes) (s.author == sa.myId ? ofA : ofB).push_back(id);
    CHECK(ofA.size() == 2 && ofB.size() == 2);
    sb.eraseStrokes(mb, ofB, false);                   // (theirs, but the mop is in nobody's hand)
    CHECK(!pump(host, {&sa, &sb}, [&] { return sa.strokes.size() < 4; }, 0.3));
    sb.moveProp(mb, at, 2);
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.props[mb].holder == sb.myId; }));
    sb.eraseStrokes(mb, {ofA[0], ofB[0]}, false);      // (one of the host's: that one stays)
    CHECK(pump(host, {&sa, &sb}, [&] { return sa.strokes.size() == 3; }) && sa.strokes.count(ofA[0]) && !sa.strokes.count(ofB[0]));
    sb.eraseStrokes(mb, {}, true);                     // ("all" is a pen's: a mop's says which)
    CHECK(!pump(host, {&sa, &sb}, [&] { return sa.strokes.size() < 3; }, 0.3));
    sa.eraseStrokes(ma, {ofA[0], ofB[1]}, false);      // (the host's player: anyone's)
    CHECK(pump(host, {&sa, &sb}, [&] { return sb.strokes.size() == 1 && sb.strokes.count(ofA[1]); }));
    // models: their own by the player, anyone's by the host's
    sb.removeProp(pa);
    CHECK(!pump(host, {&sa, &sb}, [&] { return !sa.props.count(pa); }, 0.3));
    sa.removeProp(pb);
    CHECK(pump(host, {&sa, &sb}, [&] { return !sb.props.count(pb); }));
    host.stop();
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// a package's own picture and a world's parts that open windows
static void testPreviewsAndMenus() {
    std::vector<uint8_t> level, png;
    CHECK(readFileBytes("assets/worlds/home/world.scena", level) && readFileBytes("assets/textures/icon.png", png));
    auto world = [&](const std::string& more, const std::vector<uint8_t>& pic) {
        Files f;
        const std::string j = R"({"level": "world.scena", "preview": "p.png")" + more + "}";
        f["world.json"] = std::vector<uint8_t>(j.begin(), j.end()), f["world.scena"] = level, f["p.png"] = pic;
        return writeZip(f);
    };
    Image img;
    const auto good = world(R"(, "menus": {"Closet": "avatars", "Door": "play"})", png);
    CHECK(checkPackage(good).ok() && packagePicture(good, img) && img.w > 0);
    CHECK(!checkPackage(world(R"(, "menus": {"Closet": "format my disk"})", png)).ok());
    CHECK(!checkPackage(world(R"(, "menus": {"Nothing": "play"})", png)).ok());
    CHECK(!checkPackage(world(R"(, "menus": 3)", png)).ok());
    const auto broken = world("", {1, 2, 3});
    CHECK(!checkPackage(broken).ok() && !packagePicture(broken, img));
    CHECK(!packagePicture({1, 2, 3}, img));
    auto config = [](const std::vector<uint8_t>& bytes) {
        Files f;
        std::string e;
        PropConfig c;
        CHECK(readZip(bytes, f, e) && readPropConfig(f, c));
        return c;
    };
    const PropConfig mop = config(mopProp());
    CHECK(mop.mop && mop.grab && !mop.magnet && !mop.pen && !config(magnetProp()).mop && checkPackage(mopProp()).ok());
}

// the graphics eased by themselves: only for the graphics card's sake, DLSS first, back when there is time to spare
static void testEase() {
    float res = 0;
    Settings s;
    s.setProfile(3);
    const Settings same = eased(s, 0, true, res);
    CHECK(same.antialias == s.antialias && same.shadows == 3 && res == 1);
    CHECK(eased(s, 1, true, res).antialias == 7 && res == 1 && eased(s, 1, true, res).shadows == 3);   // (DLSS, and nothing taken out)
    CHECK(eased(s, 1, false, res).antialias == 6 && res < 1);
    Settings ss = s;
    ss.antialias = 3;
    CHECK(eased(ss, 1, false, res).antialias == 5);   // (four times the pixels: no more)
    for (bool dlss : {false, true}) {   // never richer than the step before, nor than the settings
        Settings was = s;
        float r0 = 1;
        for (int k = 1; k <= EASE_STEPS; ++k) {
            const Settings e = eased(s, k, dlss, res);
            CHECK(e.shadows <= was.shadows && e.globalIllumination <= was.globalIllumination && e.reflections <= was.reflections && e.textureQuality <= was.textureQuality &&
                  e.mirrorQuality <= was.mirrorQuality && e.lighting <= was.lighting && res <= r0 && res >= 0.5f);
            CHECK(!dlss || (res == 1 && e.antialias >= 7 && e.antialias <= 10));
            was = e, r0 = res;
        }
        CHECK(was.shadows == 0 && was.globalIllumination == 0);
    }
    Settings low;
    low.setProfile(0);
    CHECK(eased(low, 9, true, res).shadows == 0 && low.profile() == 0);
    low.setProfile(1, true);
    CHECK(low.antialias == 8 && low.profile(true) == 1 && low.profile() == -1);
    // frames: `secs` of them at so many ms, the graphics card busy for so many
    double t = 10;
    EaseControl c;
    c.reset(t);
    auto run = [&](double secs, double ms, double gpu) {
        for (const double end = t + secs; t < end;) t += ms / 1000, c.frame(t, ms, 11.1, gpu);
        return c.step();
    };
    CHECK(run(30, 11.1, 8) == 0);
    CHECK(run(30, 22, 4) == 0);        // (slow, but not by the graphics card: left alone)
    const int down = run(20, 22, 18);
    CHECK(down >= 3 && down <= EASE_STEPS);
    CHECK(run(60, 11.1, 8) == down);   // (it keeps up now, with little to spare: stays)
    CHECK(run(400, 11.1, 3) == 0);     // (plenty to spare: all of it back)
    run(8, 22, 18);
    const int bad = c.step();
    CHECK(bad > 0);
    CHECK(run(200, 22, 18) == EASE_STEPS && run(20, 22, 18) == EASE_STEPS);
    // made richer and too slow again: the tries grow rarer
    int changes = 0;
    c.reset(t);
    for (int k = 0, at = 0; k < 90 * 600; ++k) {
        const bool heavy = c.step() < 2;
        t += heavy ? 0.022 : 0.0111, c.frame(t, heavy ? 22 : 11.1, 11.1, heavy ? 18 : 5);
        if (c.step() != at) ++changes, at = c.step();
    }
    CHECK(changes < 24);
    // memory short: lowered at once, and again only after a while; back when there is plenty
    c.reset(t);
    CHECK(c.memory(t, 100, 8000, 9000, 32000) && c.step() == 2 && c.forMemory());
    CHECK(!c.memory(t + 1, 100, 8000, 9000, 32000) && c.memory(t + 9, 100, 8000, 9000, 32000) && c.step() == 4);
    CHECK(!c.memory(t + 20, 1000, 8000, 9000, 32000) && c.step() == 4);
    CHECK(c.memory(t + 80, 4000, 8000, 9000, 32000) && c.step() == 3);
    c.reset(t);
    CHECK(c.memory(t, 0, 0, 200, 16000) && !c.memory(t + 9, 0, 0, 0, 0));   // (the computer's own; not known: left alone)
    int f = 0, all = 0;
    CHECK(memoryNow(f, all) && f > 0 && f <= all);
}

static void testEditSnap() {
    // the editor's inferences: a unit square on the floor (y 0), looked at from above
    using namespace snap;
    auto near3 = [](vec3 a, vec3 b, float e = 1e-3f) { return length(a - b) < e; };
    Scene s;
    const vec3 c[4] = {{0, 0, 0}, {1, 0, 0}, {1, 0, -1}, {0, 0, -1}};
    for (int k = 0; k < 4; ++k) {
        s.points.push_back({c[k], 7, Kind::Endpoint}), s.points.push_back({(c[k] + c[(k + 1) % 4]) * 0.5f, 7, Kind::Midpoint});
        s.edges.push_back({c[k], c[(k + 1) % 4], 7});
    }
    const vec3 eye{0.5f, 2, 1};
    auto look = [&](vec3 at) {
        Query q;
        q.p.o = eye, q.p.d = normalize(at - eye);
        q.surface = true, q.surfaceAt = at, q.surfaceN = {0, 1, 0}, q.surfaceOn = 7;
        return q;
    };
    Result r = find(s, look({0.01f, 0, -0.01f}));
    CHECK(r.kind == Kind::Endpoint && near3(r.at, c[0]) && r.on == 7);
    r = find(s, look({0.51f, 0, -0.01f}));
    CHECK(r.kind == Kind::Midpoint && near3(r.at, {0.5f, 0, 0}));
    r = find(s, look({0.25f, 0, -0.005f}));
    CHECK(r.kind == Kind::OnEdge && std::fabs(r.at.z) < 1e-4f && std::fabs(r.at.x - 0.25f) < 0.01f);
    r = find(s, look({0.4f, 0, -0.4f}));
    CHECK(r.kind == Kind::OnFace && near3(r.at, {0.4f, 0, -0.4f}));
    // from a point inside: along the axes, in whole steps; straight up too; free: the length alone stepped
    Query q = look({0.63f, 0, -0.302f});
    q.drawing = true, q.from = {0.2f, 0, -0.3f}, q.step = 0.05f;
    r = find(s, q);
    CHECK(r.kind == Kind::AxisRed && near3(r.at, {0.65f, 0, -0.3f}) && r.on == 7);
    q = look({0.203f, 0, -0.71f}), q.drawing = true, q.from = {0.2f, 0, -0.3f}, q.step = 0.05f;
    r = find(s, q);
    CHECK(r.kind == Kind::AxisGreen && near3(r.at, {0.2f, 0, -0.7f}));
    q = look({0, 0, 0}), q.surface = false, q.drawing = true, q.from = {0.2f, 0, -0.3f}, q.step = 0.1f;
    q.p.d = normalize(vec3(0.2f, 0.52f, -0.3f) - eye);
    r = find(s, q);
    CHECK(r.kind == Kind::AxisBlue && near3(r.at, {0.2f, 0.5f, -0.3f}));
    q = look({0.55f, 0, -0.62f}), q.drawing = true, q.from = {0.2f, 0, -0.3f}, q.step = 0.1f;
    r = find(s, q);
    CHECK(r.kind == Kind::OnFace && std::fabs(length(r.at - q.from) - 0.5f) < 1e-4f);
    // where the red axis meets the far edge; level with another corner; the edges at a corner: along, square to them
    q = look({0.998f, 0, -0.3f}), q.drawing = true, q.from = {0.2f, 0, -0.3f}, q.step = 0.07f;
    r = find(s, q);
    CHECK(r.kind == Kind::Intersection && near3(r.at, {1, 0, -0.3f}));
    s.points.push_back({{0.62f, 0, -0.9f}, 9, Kind::Endpoint});
    q = look({0.618f, 0, -0.3f}), q.drawing = true, q.from = {0.2f, 0, -0.3f}, q.step = 0.1f;
    r = find(s, q);
    CHECK(r.kind == Kind::FromPoint && r.guide && near3(r.at, {0.62f, 0, -0.3f}) && near3(r.guideFrom, {0.62f, 0, -0.9f}));
    s.points.pop_back();
    s.edges.push_back({{0.3f, 0, -0.3f}, {0.5f, 0, -0.5f}, 7});   // (a slanted one)
    q = look({0.45f, 0, -0.15f}), q.drawing = true, q.from = {0.3f, 0, -0.3f};
    r = find(s, q);
    CHECK(r.kind == Kind::Perpendicular && std::fabs(dot(r.at - q.from, vec3(0.2f, 0, -0.2f))) < 1e-4f);
    s.edges.pop_back();
    // what is behind the surface looked at isn't snapped to; VR goes by the tip alone
    q = look({0, 0, 0}), q.surfaceAt = eye + q.p.d * 0.5f;
    CHECK(find(s, q).kind == Kind::OnFace);
    q = {}, q.p.vr = true, q.p.tip = {1.01f, 0.01f, 0.01f}, q.p.d = {0, 0, -1};
    CHECK(find(s, q).kind == Kind::Endpoint);
    q.p.tip = {1.2f, 0.1f, 0.3f};
    r = find(s, q);
    CHECK(r.kind == Kind::None && near3(r.at, q.p.tip));
    // the rectangle: on a face, its sides stepped; ending on a corner: there exactly; as good as square: square
    q = look({0.63f, 0, -0.52f}), q.drawing = true, q.from = {0.2f, 0, -0.3f}, q.step = 0.05f;
    Rect b = rectangle(q, find({}, q), {0, 1, 0});
    CHECK(b.ok() && std::fabs(b.w - 0.45f) < 1e-4f && std::fabs(b.h - 0.2f) < 1e-4f && near3(b.c[2], {0.65f, 0, -0.5f}) && !b.square);
    Result corner;
    corner.at = c[2], corner.kind = Kind::Endpoint;
    b = rectangle(q, corner, {0, 1, 0});
    CHECK(near3(b.c[2], c[2], 1e-5f));
    q = look({0.6f, 0, -0.705f}), q.step = 0, q.from = {0.2f, 0, -0.3f};
    b = rectangle(q, find({}, q), {0, 1, 0});
    CHECK(b.ok() && b.square);
    q = {}, q.p.o = {0, 1.6f, 2}, q.p.d = {0, 0, -1}, q.from = {-0.5f, 1, 0}, q.step = 0.1f;   // (in the air, looked at level: upright)
    b = rectangle(q, find({}, q), {});
    CHECK(b.ok() && std::fabs(b.c[2].z) < 1e-5f && std::fabs(b.w - 0.5f) < 1e-4f && std::fabs(b.h - 0.6f) < 1e-4f);
    float t;
    CHECK(alongLine({0, 0, 5}, normalize(vec3(0, 2, -5)), {0, 0, 0}, {0, 1, 0}, t) && std::fabs(t - 2) < 1e-4f && !alongLine({0, 0, 0}, {0, 1, 0}, {1, 0, 0}, {0, 1, 0}, t));
    // what the tools do with them: a rectangle in the air pushed is a solid as big as it says; one cut into its top,
    // then rubbed out again: the top one face as before; rub an edge of the box out: its two faces with it
    forma::Mesh m;
    m.drawPolyline({{0, 0, 0}, {0.4, 0, 0}, {0.4, 0.3, 0}, {0, 0.3, 0}}, true);
    CHECK(m.aliveFaceCount() == 1 && checkPackage(meshProp(m, "Shape", std::array<float, 3>{0.5f, 0.5f, 0.5f}.data())).ok());
    CHECK(m.pushPull(0, 0.25) != forma::kNone && forma::isSolid(m) && std::fabs(std::fabs(forma::solidVolume(m)) - 0.03) < 1e-9);
    const int faces = m.aliveFaceCount();
    double top = -1e9;
    for (const auto& v : m.vertices) if (v.alive) top = std::max(top, v.p.z);
    const auto cut = m.drawPolyline({{0.1, 0.1, top}, {0.2, 0.1, top}, {0.2, 0.2, top}, {0.1, 0.2, top}}, true);
    CHECK(cut.size() == 4 && m.aliveFaceCount() == faces + 1);
    for (forma::Id e : cut) if (m.edges[size_t(e)].alive) m.eraseEdge(e, true);
    m.removeOrphanVertices();
    CHECK(m.aliveFaceCount() == faces && forma::isSolid(m));
    for (forma::Id e = 0; e < forma::Id(m.edges.size()); ++e)
        if (m.edges[size_t(e)].alive) { m.eraseEdge(e, true); break; }
    CHECK(m.aliveFaceCount() == faces - 2);
    std::printf("[ ok ] the editor's snapping\n");
}

// Every test, by name: `spatia_tests` runs them all, `spatia_tests testPens testEditor` those, `--list` names them
// (ctest runs each in a program of its own, several at once: each has its own temporary folder).
int main(int argc, char** argv) {
#define T(f) {#f, f}
    static const std::pair<const char*, void (*)()> all[] = {
        T(testQuickRing),
        T(testEditor),
        T(testEditSnap),
        T(testEditShape),
        T(testEase),
        T(testGameRules),
        T(testXrRuntimes),
        T(testSides),
        T(testMagnet),
        T(testKeep),
        T(testMop),
        T(testPreviewsAndMenus),
        T(testAvatarSeal),
        T(testAvatarStream),
        T(testAbilities),
        T(testPhysics),
        T(testPhysicsSession),
        T(testRayPick),
        T(testCollisionAndSpawns),
        T(testFreshClientGetsAssets),
        T(testSigning),
        T(testHostileJson),
        T(testHandJoints),
        T(testApi),
        T(testOsc),
        T(testScreenAddress),
        T(testCharacters),
        T(testLevelChange),
        T(testAvatarHeights),
        T(testPackaging),
        T(testWorldSession),
        T(testPropSession),
        T(testPens),
        T(testWallPaint),
        T(testStreams),
        T(testLan),
        T(testMadeProps),
        T(testLipsync),
        T(testModels),
        T(testFormaLook),
        T(testFormaMasks),
        T(testFormaMaterials),
        T(testPolicy),
        T(testSessions),
    };
#undef T
    std::vector<std::string> want(argv + 1, argv + argc);
    if (want.size() == 1 && want[0] == "--list") {
        for (const auto& [name, f] : all) std::puts(name);
        return 0;
    }
    std::error_code ec;
    fs::path tmp;
    if (!want.empty()) {   // (their temporary folders apart from other runs')
        tmp = fs::temp_directory_path() / ("spatia-tests-" + want[0] + "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(tmp, ec);
        for (const char* v : {"TMPDIR", "TMP", "TEMP"}) setenv(v, tmp.string().c_str(), 1);
    }
    size_t ran = 0;
    for (const auto& [name, f] : all)
        if (want.empty() || std::find(want.begin(), want.end(), name) != want.end()) f(), ++ran;
    if (!tmp.empty()) fs::remove_all(tmp, ec);
    if (ran == 0 || (!want.empty() && ran != want.size())) return std::printf("no such test (--list names them)\n"), 1;
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
