#include "common/primitives.hpp"
#include "common/archive.hpp"
#include "core/Primitives.h"
#include <cmath>
#include <nlohmann/json.hpp>

namespace spatia {

using json = nlohmann::json;

namespace {
struct Kind {
    const char* id;
    const char* label;
    forma::PrimitiveKind kind;
};
// in the ring's order: the usual first, the Platonic solids after
constexpr Kind KINDS[] = {
    {"box", "Box", forma::PrimitiveKind::Box},
    {"sphere", "Sphere", forma::PrimitiveKind::Sphere},
    {"cylinder", "Cylinder", forma::PrimitiveKind::Cylinder},
    {"spike", "Spike", forma::PrimitiveKind::Cone},
    {"torus", "Torus", forma::PrimitiveKind::Torus},
    {"geosphere", "Geosphere", forma::PrimitiveKind::GeoSphere},
    {"tetrahedron", "Tetrahedron", forma::PrimitiveKind::Tetrahedron},
    {"octahedron", "Octahedron", forma::PrimitiveKind::Octahedron},
    {"dodecahedron", "Dodecahedron", forma::PrimitiveKind::Dodecahedron},
    {"icosahedron", "Icosahedron", forma::PrimitiveKind::Icosahedron},
};
constexpr int COUNT = int(sizeof KINDS / sizeof KINDS[0]);
constexpr float GREY[3] = {0.80f, 0.81f, 0.84f};
} // namespace

int primitiveCount() { return COUNT; }
const char* primitiveId(int i) { return i >= 0 && i < COUNT ? KINDS[i].id : ""; }
const char* primitiveLabel(int i) { return i >= 0 && i < COUNT ? KINDS[i].label : ""; }

bool primitiveMesh(int i, forma::Mesh& out) {
    if (i < 0 || i >= COUNT) return false;
    forma::PrimitiveParams p;
    p.kind = KINDS[i].kind;
    // the size of something held in the hands: about 30 to 40 cm
    p.width = p.depth = p.height = 0.36;
    p.radius = 0.18;
    switch (p.kind) {
    case forma::PrimitiveKind::Cylinder: p.radius = 0.15, p.height = 0.36; break;
    case forma::PrimitiveKind::Cone: p.radius = 0.15, p.radius2 = 0, p.height = 0.4; break;
    case forma::PrimitiveKind::Torus: p.radius = 0.15, p.radius2 = 0.055, p.segments = 24, p.rings = 12; break;
    case forma::PrimitiveKind::Sphere: p.segments = 24, p.rings = 12; break;
    case forma::PrimitiveKind::GeoSphere: p.frequency = 2; break;
    default: p.radius = 0.2; break;
    }
    out = forma::Mesh();
    return forma::buildPrimitive(p, out);
}

std::string formaBodyJson(const forma::Mesh& src, const float rgb[3]) {
    forma::Mesh m = src;
    m.compact();
    json verts = json::array(), edges = json::array(), faces = json::array();
    for (const forma::Vertex& v : m.vertices) verts.push_back({v.p.x, v.p.y, v.p.z});
    for (const forma::Edge& e : m.edges) {
        if (!e.alive) continue;
        json o = {{"v", {e.v[0], e.v[1]}}};
        if (e.soft) o["soft"] = true;
        if (e.smooth) o["smooth"] = true;
        if (e.hidden) o["hidden"] = true;
        if (e.curve != forma::kNone) o["curve"] = e.curve;   // (a circle stays one: pulled, its side is smooth)
        edges.push_back(std::move(o));
    }
    for (const forma::Face& f : m.faces) {
        if (!f.alive || f.outer.size() < 3) continue;
        json holes = json::array();
        for (const auto& h : f.holes) holes.push_back(h);
        faces.push_back({{"outer", f.outer}, {"holes", holes}, {"normal", {f.normal.x, f.normal.y, f.normal.z}},
                         {"front", {{"material", 0}}}, {"back", {{"material", -1}}}});
    }
    json root = {{"format", "Forma"}, {"version", 1}, {"units", "meter"}, {"up", "Z"}};
    root["materials"] = json::array({{{"name", "Surface"}, {"color", {rgb[0], rgb[1], rgb[2], 1.0}}, {"opacity", 1.0}}});
    root["vertices"] = verts, root["edges"] = edges, root["faces"] = faces;
    return root.dump();
}

std::vector<uint8_t> meshProp(const forma::Mesh& m, const std::string& name, const float rgb[3]) {
    if (m.aliveFaceCount() == 0) return {};
    const std::string body = formaBodyJson(m, rgb);
    const std::string cfg = json{{"model", "model.forma"}, {"name", name}, {"grab", true}}.dump();
    Files f;
    f["model.forma"] = std::vector<uint8_t>(body.begin(), body.end());
    f["prop.json"] = std::vector<uint8_t>(cfg.begin(), cfg.end());
    return writeZip(f);
}

std::vector<uint8_t> primitiveProp(int i) {
    forma::Mesh m;
    if (!primitiveMesh(i, m)) return {};
    return meshProp(m, primitiveLabel(i), GREY);
}

} // namespace spatia
