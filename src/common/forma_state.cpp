#include "common/forma_pack.hpp"
#include "core/Bake.h"
#include "common/forma_state.hpp"
#include "render/MeshDraw.h"
#include "core/Components.h"
#include "core/Parallel.h"
#include "engine/image.hpp"
#include <cstdio>
#include <tuple>
#include <limits>
#include <functional>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_map>

namespace spatia {

using json = nlohmann::json;
using namespace forma;

namespace {
const json& at(const json& o, const char* k) {
    static const json none;
    if (!o.is_object()) return none;
    auto it = o.find(k);
    return it == o.end() ? none : *it;
}
double num(const json& j, double def = 0) { return j.is_number() && std::isfinite(j.get<double>()) ? j.get<double>() : def; }
Vec3 vec(const json& j) { return j.is_array() && j.size() >= 3 ? Vec3(num(j[0]), num(j[1]), num(j[2])) : Vec3(); }
std::string str(const json& j) { return j.is_string() ? j.get<std::string>() : std::string(); }
std::vector<Id> ids(const json& j, Id n, bool& ok) {
    std::vector<Id> out;
    if (!j.is_array() || j.size() > 100000) return ok = false, out;
    for (const json& x : j) {
        const Id v = x.is_number_integer() ? Id(x.get<int>()) : kNone;
        if (v < 0 || v >= n) ok = false;
        out.push_back(v);
    }
    return out;
}
FaceSide side(const json& o) {
    FaceSide s;
    s.material = at(o, "material").is_number_integer() ? Id(at(o, "material").get<int>()) : kNone;
    const json& uv = at(o, "uv");
    if (uv.is_object()) s.tex.valid = true, s.tex.origin = vec(at(uv, "origin")), s.tex.u = vec(at(uv, "u")), s.tex.v = vec(at(uv, "v"));
    if (at(o, "axis").is_array()) s.axis = vec(at(o, "axis")).normalized();
    return s;
}

// (fileFaces: each face's id by its number in the file, kNone where it couldn't be read: the bake's charts name them so)
void mesh(const json& root, Mesh& m, Id materials, std::vector<Id>* fileFaces = nullptr, MaskBudget* masks = nullptr) {
    m = Mesh();
    for (const json& v : at(root, "vertices").is_array() ? at(root, "vertices") : json::array()) {
        Vertex vx;
        vx.p = vec(v);
        m.vertices.push_back(vx);
    }
    const Id nv = Id(m.vertices.size());
    for (const json& pj : at(root, "paint").is_array() ? at(root, "paint") : json::array()) {   // [vertex, material, weight]
        if (!pj.is_array() || pj.size() < 3 || pj.size() > 4 || !pj[0].is_number_integer() || !pj[1].is_number_integer() || !pj[2].is_number()) continue;   // (a 4th: a surface's size)
        const Id v = Id(pj[0].get<int>()), mat = Id(pj[1].get<int>());
        const float w = std::min(1.0f, float(pj[2].get<double>()));
        if (v < 0 || v >= nv || mat < 0 || mat >= materials || !(w > 0) || m.vertices[size_t(v)].paint.size() >= 16) continue;
        m.vertices[size_t(v)].paint.push_back({mat, w});
    }
    for (const json& ej : at(root, "edges").is_array() ? at(root, "edges") : json::array()) {
        const json& va = at(ej, "v");
        if (!va.is_array() || va.size() != 2 || !va[0].is_number_integer() || !va[1].is_number_integer()) continue;
        Edge e;
        e.v[0] = va[0].get<int>(), e.v[1] = va[1].get<int>();
        if (e.v[0] < 0 || e.v[1] < 0 || e.v[0] >= nv || e.v[1] >= nv || e.v[0] == e.v[1]) continue;
        e.soft = at(ej, "soft").is_boolean() && at(ej, "soft").get<bool>();
        e.smooth = at(ej, "smooth").is_boolean() && at(ej, "smooth").get<bool>();
        e.hidden = at(ej, "hidden").is_boolean() && at(ej, "hidden").get<bool>();
        m.edges.push_back(e);
    }
    if (fileFaces) fileFaces->clear();
    std::vector<std::pair<Id, const json*>> maskJson;   // (the faces' paint: read all at once, after them)
    static const json noFaces = json::array();
    // (by reference, never a copy: the masks are read from it after the loop)
    const json& faces = at(root, "faces").is_array() ? at(root, "faces") : noFaces;
    for (const json& fj : faces) {
        Face f;
        bool ok = true;
        f.outer = ids(at(fj, "outer"), nv, ok);
        for (const json& h : at(fj, "holes").is_array() ? at(fj, "holes") : json::array()) f.holes.push_back(ids(h, nv, ok));
        if (fileFaces) fileFaces->push_back(ok && f.outer.size() >= 3 ? Id(m.faces.size()) : kNone);
        if (!ok || f.outer.size() < 3) continue;
        f.normal = vec(at(fj, "normal")).normalized();
        f.hidden = at(fj, "hidden").is_boolean() && at(fj, "hidden").get<bool>();
        f.front = side(at(fj, "front"));
        f.back = side(at(fj, "back"));
        if (f.front.material >= materials) f.front.material = kNone;
        if (f.back.material >= materials) f.back.material = kNone;
        if (masks && at(fj, "mask").is_object()) maskJson.push_back({Id(m.faces.size()), &at(fj, "mask")});
        m.faces.push_back(std::move(f));
    }
    parallelFor(maskJson.size(), [&](size_t i) {
        Face& f = m.faces[size_t(maskJson[i].first)];
        std::vector<Vec3> corners;
        for (Id v : f.outer) corners.push_back(m.vertices[size_t(v)].p);
        f.mask = readFormaMask(*maskJson[i].second, int(materials), corners, *masks);
    });
    m.compact();
    for (Id f = 0; f < Id(m.faces.size()); ++f)
        if (m.faces[f].normal.length2() < 0.5) m.recomputeNormal(f);
    m.touch();
}
} // namespace

std::shared_ptr<const FaceMask> readFormaMask(const json& o, int materials, const std::vector<Vec3>& corners, MaskBudget& budget) {
    if (budget.left.load() == 0) return nullptr;   // (spent: not even read)
    std::array<int, kMaskSlots> mats{-1, -1, -1, -1};
    const json& ma = at(o, "mats");
    for (int i = 0; i < kMaskSlots; ++i)
        if (ma.is_array() && size_t(i) < ma.size() && ma[size_t(i)].is_number_integer()) mats[size_t(i)] = ma[size_t(i)].get<int>();
    auto mk = maskFromFrame(vec(at(o, "origin")), vec(at(o, "u")), vec(at(o, "v")), mats, materials);
    const json& ka = at(o, "tiles");
    const json& pictures = at(o, "pictures");
    if (!mk || !ka.is_array() || ka.empty() || !pictures.is_array() || pictures.size() != maskPictureCount(ka.size())) return nullptr;
    std::vector<MaskTileKey> keys;
    keys.reserve(ka.size());
    for (const json& k : ka)
        keys.push_back(k.is_array() && k.size() == 2 && k[0].is_number_integer() && k[1].is_number_integer() ? MaskTileKey{k[0].get<int>(), k[1].get<int>()}
                                                                                                           : kNoMaskKey);
    for (size_t p = 0; p < pictures.size(); ++p) {
        const json& data = at(pictures[p], "data");
        Image img;
        if (!data.is_string() || !decodePng(fromBase64(data.get_ref<const std::string&>()), img)) return nullptr;
        if (!readMaskPicture(*mk, keys, p, img.rgba.data(), img.w, img.h, size_t(img.w) * 4)) return nullptr;
    }
    std::vector<Vec3> outline = corners;
    if (outline.size() < 3) outline.clear();   // (kept as it is)
    return finishedMask(mk, outline, budget);
}

size_t appendMaskLayers(Model& out, const FaceMask& mask, size_t corners, const std::function<Vec3(size_t)>& pointAt,
                        const std::function<ModelVertex(size_t, int)>& corner, const std::function<ModelBatch&(int, int, bool)>& batchFor) {
    size_t tris = 0;
    for (const MaskAtlas::Region& r : out.masks.add(mask)) {
        auto layer = [&](int material, bool colour, float info) {
            ModelBatch& b = batchFor(material, r.page, colour);
            for (size_t k = 0; k < corners; ++k) {
                b.indices.push_back(uint32_t(b.verts.size()));
                b.verts.push_back(corner(k, material));
                float t[2];
                maskCornerTexel(mask, r, pointAt(k), t);
                b.maskVerts.push_back({t[0], t[1], float(r.base), float(r.w), float(r.h), info});
            }
            tris += corners / 3;
        };
        for (int k = 0; k < kMaskSlots; ++k) {   // (each material's, in id order as drawn: its slot, and those up to it)
            const int L = mask.mats[k];
            if (L < 0 || L >= int(out.materials.size()) || !r.has[k] || out.materials[size_t(L)].surfaceOnly) continue;
            int below = 0;
            for (int j = 0; j < kMaskSlots; ++j)
                if (mask.mats[j] >= 0 && mask.mats[j] <= L) below |= 1 << j;
            layer(L, false, float(k + 4 * below));
        }
        if (r.colour) layer(-1, true, 0);
    }
    return tris;
}

bool readFormaState(const std::vector<uint8_t>& bytes, ModelState& st, std::string& error, bool materials) {
    json root;   // (a zipped or binary .forma: its files and meshes in it)
    if (!formaRoot(bytes, root, error)) return false;
    if (!root.is_object() || (str(at(root, "format")) != "Forma" && str(at(root, "format")) != "GNUSketch")) return error = "not a Forma model", false;
    st = ModelState();
    for (const json& mj : at(root, "materials").is_array() ? at(root, "materials") : json::array()) {
        if (st.materials.size() >= 4096) break;
        if (materials) st.materials.push_back(readFormaMaterial(mj));   // (whole: Animus' renderer draws with them, as Forma does)
        else {
            Material m;   // (their names, for their numbers)
            m.name = str(at(mj, "name"));
            st.materials.push_back(m);
        }
    }
    const Id nm = Id(st.materials.size());
    std::vector<Id> looseFaces;
    std::vector<std::vector<Id>> defFaces;
    MaskBudget masks;   // (its Material Brush paint, all told)
    mesh(root, st.mesh, nm, &looseFaces, &masks);
    const json& comps = at(root, "components");
    if (comps.is_array() && comps.size() > 100000) return error = "too many components", false;
    for (const json& cj : comps.is_array() ? comps : json::array()) {
        ComponentDef d;
        defFaces.emplace_back();
        mesh(cj, d.mesh, nm, &defFaces.back(), &masks);
        d.name = str(at(cj, "name"));
        d.uid = str(at(cj, "uid"));
        if (d.uid.empty()) d.uid = newComponentUid();
        for (const json& sj : at(cj, "states").is_array() ? at(cj, "states") : json::array()) {
            AnimState as;
            as.name = str(at(sj, "name"));
            const json &vs = at(sj, "vertices"), &ps = at(sj, "positions");
            if (vs.is_array() && ps.is_array() && ps.size() == vs.size() * 3)
                for (size_t k = 0; k < vs.size(); ++k) {
                    const Id v = vs[k].is_number_integer() ? Id(vs[k].get<int>()) : kNone;
                    if (v < 0 || v >= Id(d.mesh.vertices.size())) continue;
                    as.verts.push_back(v);
                    as.pos.emplace_back(num(ps[k * 3]), num(ps[k * 3 + 1]), num(ps[k * 3 + 2]));
                }
            for (const json& kj : at(sj, "children").is_array() ? at(sj, "children") : json::array()) {
                const json& t = at(kj, "transform");
                if (!t.is_array() || t.size() != 16 || !at(kj, "instance").is_number_integer()) continue;
                Mat4 xf;
                for (int i = 0; i < 16; ++i) xf.m[i] = num(t[size_t(i)], xf.m[i]);
                as.children.push_back({Id(at(kj, "instance").get<int>()), xf});   // (the file's numbers: made ours below)
            }
            d.states.push_back(std::move(as));
        }
        st.defs.push_back(std::move(d));
    }
    const Id nd = Id(st.defs.size());
    std::map<int, Id> fileInstance;
    int fileIndex = -1;
    for (const json& ij : at(root, "instances").is_array() ? at(root, "instances") : json::array()) {
        ++fileIndex;
        Instance in;
        in.def = at(ij, "component").is_number_integer() ? Id(at(ij, "component").get<int>()) : kNone;
        if (in.def < 0 || in.def >= nd) continue;
        in.parent = at(ij, "parent").is_number_integer() ? Id(at(ij, "parent").get<int>()) : kNone;
        if (in.parent != kNone && (in.parent < 0 || in.parent >= nd)) continue;
        const json& t = at(ij, "transform");
        if (t.is_array() && t.size() == 16)
            for (int i = 0; i < 16; ++i) in.xf.m[i] = num(t[size_t(i)], in.xf.m[i]);
        in.hidden = at(ij, "hidden").is_boolean() && at(ij, "hidden").get<bool>();
        in.collides = !(at(ij, "collision").is_boolean() && !at(ij, "collision").get<bool>());
        in.doubleSided = at(ij, "doubleSided").is_boolean() && at(ij, "doubleSided").get<bool>();
        const json& e = at(ij, "entity");
        if (e.is_object()) {
            in.entity.classname = str(at(e, "classname"));
            if (in.entity.classname == "func_water") in.entity.classname.clear(), in.collides = false;   // (water: not a moving part)
            // (func_detail stays: still, as Animus has it, and drawn only while near enough: SceneRenderer's reach)
            in.entity.targetname = str(at(e, "targetname"));
            for (const json& tj : at(e, "targets").is_array() ? at(e, "targets") : json::array())
                in.entity.targets.push_back({str(at(tj, "name")), std::max(0.0, num(at(tj, "delay")))});
            if (!str(at(e, "target")).empty()) in.entity.targets.push_back({str(at(e, "target")), 0});
            in.entity.startState = str(at(e, "startState"));
            in.entity.script = str(at(e, "script"));
            in.entity.physics = at(e, "physics").is_boolean() && at(e, "physics").get<bool>();
            in.entity.mass = num(at(e, "mass"), in.entity.mass);
            in.entity.friction = num(at(e, "friction"), in.entity.friction);
            in.entity.bounce = num(at(e, "bounce"), in.entity.bounce);
        }
        st.instances.push_back(in);
        fileInstance[fileIndex] = Id(st.instances.size()) - 1;
    }
    for (ComponentDef& d : st.defs)
        for (AnimState& as : d.states)
            for (auto& [id, xf] : as.children) {
                auto it = fileInstance.find(int(id));
                id = it == fileInstance.end() ? kNone : it->second;
            }
    // its baked shadows' charts (their pictures are Model::lightmaps: forma_model reads those), by our ids
    if (const json& bj = at(root, "bake"); bj.is_object() && at(bj, "charts").is_array()) {
        auto b = std::make_shared<BakeData>();
        for (const json& c : at(bj, "charts")) {
            if (!c.is_array() || c.size() != 13 || b->charts.size() >= 4000000) continue;
            double v[13];
            bool ok = true;
            for (size_t k = 0; k < 13; ++k) ok = ok && c[k].is_number() && std::isfinite(v[k] = c[k].get<double>());
            if (!ok) continue;
            BakeChart ch;
            const int r = int(v[0]), i = int(v[1]), f = int(v[2]);
            const std::vector<Id>* faces = &looseFaces;
            if (i >= 0) {
                auto ri = fileInstance.find(r), ii = fileInstance.find(i);
                if (ri == fileInstance.end() || ii == fileInstance.end()) continue;
                ch.root = ri->second, ch.instance = ii->second;
                const Id def = st.instances[size_t(ch.instance)].def;
                if (def < 0 || size_t(def) >= defFaces.size()) continue;
                faces = &defFaces[size_t(def)];
            }
            if (f < 0 || size_t(f) >= faces->size() || (*faces)[size_t(f)] == kNone) continue;
            ch.face = (*faces)[size_t(f)], ch.page = int(v[3]);
            ch.origin = Vec3(v[4], v[5], v[6]), ch.u = Vec3(v[7], v[8], v[9]), ch.v = Vec3(v[10], v[11], v[12]);
            b->charts.push_back(ch);
        }
        st.bake = b;
    }
    // its lamps (forma_model reads them for Spatia's own renderer: these are for Animus', which draws the level)
    for (const json& oj : at(root, "objects").is_array() ? at(root, "objects") : json::array()) {
        const std::string kind = str(at(oj, "kind"));
        if (!oj.is_object() || st.objects.size() >= 256 || kind == "camera" || kind == "spawn") continue;
        SceneObject o;
        o.kind = kind == "spot" ? SceneObject::SpotLight : kind == "directional" ? SceneObject::DirectionalLight : SceneObject::PointLight;
        auto place = [&](const char* k, Vec3& v) {
            const json& p = at(oj, k);
            if (!p.is_array() || p.size() < 3) return false;
            v = Vec3(num(p.at(0)), num(p.at(1)), num(p.at(2)));
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        };
        if (!place("pos", o.pos)) continue;
        if (!place("target", o.target)) o.target = o.pos;
        o.hidden = at(oj, "hidden").is_boolean() && at(oj, "hidden").get<bool>();
        o.enabled = !(at(oj, "enabled").is_boolean() && !at(oj, "enabled").get<bool>());
        if (const json& c = at(oj, "color"); c.is_array() && c.size() >= 3)
            o.color = Color(float(std::clamp(num(c.at(0)), 0.0, 1.0)), float(std::clamp(num(c.at(1)), 0.0, 1.0)), float(std::clamp(num(c.at(2)), 0.0, 1.0)));
        o.intensity = std::clamp(num(at(oj, "intensity"), 3), 0.0, 1e5), o.range = std::clamp(num(at(oj, "range"), 15), 0.01, 1e5);
        o.coneAngle = std::clamp(num(at(oj, "coneAngle"), 50), 1.0, 179.0), o.softness = std::clamp(num(at(oj, "softness"), 0.3), 0.0, 1.0);
        st.objects.push_back(o);
    }
    if (masks.over) std::fprintf(stderr, "model: its Material Brush paint is more than %zu MB: what did not fit is left out\n", kMaxMaskBytes >> 20);
    return true;
}

void formaToSpatia(const Mat4& m, float out[16]) {
    // C = rows (1 0 0), (0 0 1), (0 -1 0): C * m
    for (int c = 0; c < 4; ++c) {
        out[c * 4 + 0] = float(m.at(0, c));
        out[c * 4 + 1] = float(m.at(2, c));
        out[c * 4 + 2] = float(-m.at(1, c));
        out[c * 4 + 3] = float(m.at(3, c));
    }
}

// Spatia's materials as Animus' builder reads them: their colours, their tiles' size, how they are drawn
std::vector<Material> drawMaterials(const std::vector<ModelMaterial>& in) {
    static const auto picture = std::make_shared<const std::vector<uint8_t>>(1, uint8_t(0));   // (its tiles are texWorld's)
    std::vector<Material> out;
    out.reserve(in.size());
    for (const ModelMaterial& mt : in) {
        Material m;
        m.name = mt.name;
        m.color = Color(mt.color[0], mt.color[1], mt.color[2], 1);
        m.opacity = mt.color[3] * mt.opacity;
        m.texture.data = picture;
        m.texture.worldWidth = std::max(1e-6, double(mt.texWorld[0])), m.texture.worldHeight = std::max(1e-6, double(mt.texWorld[1]));
        m.pbr = mt.pbr, m.blend = mt.blend, m.cutout = mt.cutout, m.foliage = mt.foliage, m.surfaceOnly = mt.surfaceOnly;
        out.push_back(std::move(m));
    }
    return out;
}

size_t appendFormaMesh(const Mesh& m, const Mat4& xf, int part, Model& out, bool solid, const std::function<const BakeChart*(Id face)>& chartOf, bool doubleSided) {
    // its faces as Forma draws them (Animus' render/MeshDraw), turned Y up and put in batches by material
    const std::vector<Material> mats = drawMaterials(out.materials);
    MeshDrawSource src;
    src.mesh = &m;
    src.materials = &mats;
    src.surfaces = false;   // (what surfaces make: forma_model, as the file is read)
    src.placeMask = [&](Id, const FaceMask& mk) { return out.masks.add(mk); };
    const MeshDraw drawn = buildMeshDraw(src);

    std::map<std::tuple<int, int, bool, int, bool>, size_t> batchOf;   // (material, lightmap page, a painted layer, mask page, colour)
    auto batchFor = [&](int mat, int page, bool layer, int maskPage = -1, bool colour = false) -> ModelBatch& {
        auto [it, fresh] = batchOf.try_emplace({mat, page, layer, maskPage, colour}, out.batches.size());
        if (fresh) {
            out.batches.emplace_back();
            ModelBatch& nb = out.batches.back();
            nb.material = mat, nb.part = part, nb.solid = solid, nb.layer = layer, nb.lightmap = page, nb.doubleSided = doubleSided;
            nb.maskPage = maskPage, nb.maskColour = colour;
        }
        return out.batches[it->second];
    };
    auto materialOf = [&](Id id) { return id >= 0 && id < Id(out.materials.size()) ? int(id) : -1; };
    auto toS = [](const Vec3& p) { return std::array<float, 3>{float(p.x), float(p.z), float(-p.y)}; };
    std::unordered_map<Id, const BakeChart*> charts;
    auto chartFor = [&](Id f) -> const BakeChart* {
        if (!chartOf) return nullptr;
        auto [it, fresh] = charts.try_emplace(f, nullptr);
        if (fresh) it->second = chartOf(f);
        return it->second;
    };
    // a corner: placed, its normal, its picture's place (Spatia's pictures are top row first), its baked shadows'
    auto corner = [&](const DrawVertex& v, bool back, float cover) {
        ModelVertex mv{};
        const Vec3 wp = xf.transformPoint(v.p);
        const Vec3 nw = transformCovector(xf, back ? v.n * -1.0 : v.n).normalized();
        const auto P = toS(wp), N = toS(nw);
        std::copy(P.begin(), P.end(), mv.pos), std::copy(N.begin(), N.end(), mv.normal);
        const Vec2 uv = back ? v.uvB : v.uvF;
        mv.uv[0] = float(uv.x), mv.uv[1] = 1.0f - float(uv.y);
        mv.paint = cover;
        if (const BakeChart* ch = chartFor(v.face)) {
            const Vec3 d = wp - ch->origin;
            mv.uv2[0] = float(d.dot(ch->u)), mv.uv2[1] = float(d.dot(ch->v));
        }
        return mv;
    };
    size_t tris = 0;
    for (const DrawBatch& db : drawn.batches) {
        for (size_t t = 0; t + 2 < db.verts.size(); t += 3) {
            const DrawVertex* v = &db.verts[t];
            const Face& F = m.faces[size_t(v[0].face)];
            const BakeChart* ch = chartFor(v[0].face);
            const int page = ch ? ch->page : -1;
            if (db.mask) {   // a mask's layer: its material's (its slot, and those up to it), or the colour's
                int k = 0, below = 0;
                for (int j = 0; j < kMaskSlots; ++j) {
                    if (v[0].maskSel[j] > 0.5f) k = j;
                    if (v[0].maskBelow[j] > 0.5f) below |= 1 << j;
                }
                const int L = db.maskColour ? -1 : materialOf(db.matFront);
                if (!db.maskColour && L < 0) continue;
                ModelBatch& b = batchFor(L, page, true, db.maskPage, db.maskColour);
                const float info = db.maskColour ? 0.0f : float(k + 4 * below);
                for (int c = 0; c < 3; ++c) {
                    b.indices.push_back(uint32_t(b.verts.size()));
                    b.verts.push_back(corner(v[c], false, 1));
                    b.maskVerts.push_back({v[c].maskUv[0], v[c].maskUv[1], v[c].maskRegion[0], v[c].maskRegion[1], v[c].maskRegion[2], info});
                }
                ++tris;
                continue;
            }
            if (db.paint) {   // a painted layer over the face: how much of it shows at each corner
                const int L = materialOf(db.matFront);
                if (L < 0) continue;   // (a material the file doesn't have)
                ModelBatch& b = batchFor(L, page, true);
                for (int c = 0; c < 3; ++c) {
                    b.indices.push_back(uint32_t(b.verts.size()));
                    b.verts.push_back(corner(v[c], false, v[c].cover));
                }
                ++tris;
                continue;
            }
            // the face: its front in its front's material; its back, where it has a material of its own, turned round
            const int front = materialOf(F.front.material);
            ModelBatch& b = batchFor(front, page, false);
            for (int c = 0; c < 3; ++c) {
                b.indices.push_back(uint32_t(b.verts.size()));
                b.verts.push_back(corner(v[c], false, 1));
            }
            ++tris;
            if (F.back.material != kNone && F.back.material != F.front.material) {
                ModelBatch& bb = batchFor(materialOf(F.back.material), page, false);
                for (int c = 2; c >= 0; --c) {
                    bb.indices.push_back(uint32_t(bb.verts.size()));
                    bb.verts.push_back(corner(v[c], true, 1));
                }
                ++tris;
            }
        }
    }
    return tris;
}

} // namespace spatia
