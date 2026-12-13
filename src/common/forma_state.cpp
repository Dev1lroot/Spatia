#include "common/forma_pack.hpp"
#include "core/Bake.h"
#include "common/forma_state.hpp"
#include "core/Components.h"
#include "core/Triangulate.h"
#include "engine/image.hpp"
#include <tuple>
#include <limits>
#include <functional>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <map>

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
constexpr size_t kMaxMaskTiles = 8192;   // a model's Texture Brush paint: 2048 m² at 128 px/m (8 pages of each)

// (fileFaces: each face's id by its number in the file, kNone where it couldn't be read: the bake's charts name them so)
void mesh(const json& root, Mesh& m, Id materials, std::vector<Id>* fileFaces = nullptr, size_t* maskTiles = nullptr) {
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
    for (const json& fj : at(root, "faces").is_array() ? at(root, "faces") : json::array()) {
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
        if (maskTiles && at(fj, "mask").is_object()) f.mask = readFormaMask(at(fj, "mask"), int(materials), *maskTiles);
        m.faces.push_back(std::move(f));
    }
    m.compact();
    for (Id f = 0; f < Id(m.faces.size()); ++f)
        if (m.faces[f].normal.length2() < 0.5) m.recomputeNormal(f);
    m.touch();
}
} // namespace

std::shared_ptr<const FaceMask> readFormaMask(const json& o, int materials, size_t& tilesLeft) {
    auto mk = std::make_shared<FaceMask>();
    mk->origin = vec(at(o, "origin")), mk->u = vec(at(o, "u")), mk->v = vec(at(o, "v"));
    const double du = mk->u.length(), dv = mk->v.length();
    if (!(du > 1e-3 && du < 1e5 && dv > 1e-3 && dv < 1e5)) return nullptr;
    const json& mats = at(o, "mats");
    for (int i = 0; i < kMaskSlots; ++i)
        if (mats.is_array() && size_t(i) < mats.size() && mats[size_t(i)].is_number_integer()) {
            const int m = mats[size_t(i)].get<int>();
            mk->mats[i] = m >= 0 && m < materials ? m : -1;
        }
    // its tiles, in pictures of up to 1024 (32 a row; a tile: its materials' channels above its colour, 64 x 128)
    constexpr int across = 32, perPicture = 1024;
    const json& keys = at(o, "tiles");
    const json& pictures = at(o, "pictures");
    if (!keys.is_array() || keys.empty() || keys.size() > tilesLeft || !pictures.is_array() ||
        pictures.size() != (keys.size() + perPicture - 1) / perPicture)
        return nullptr;
    for (size_t p = 0; p < pictures.size(); ++p) {
        const json& data = at(pictures[p], "data");
        Image img;
        if (!data.is_string() || !decodePng(fromBase64(data.get_ref<const std::string&>()), img)) return nullptr;
        const int first = int(p) * perPicture, n = std::min(perPicture, int(keys.size()) - first);
        if (img.w != kMaskTile * std::min(n, across) || img.h != 2 * kMaskTile * ((n + across - 1) / across)) return nullptr;
        for (int i = 0; i < n; ++i) {
            const json& k = keys[size_t(first + i)];
            if (!k.is_array() || k.size() != 2 || !k[0].is_number_integer() || !k[1].is_number_integer()) continue;
            auto t = std::make_shared<MaskTile>();
            const int x = (i % across) * kMaskTile, y = (i / across) * 2 * kMaskTile;
            for (int r = 0; r < kMaskTile; ++r) {
                std::copy_n(img.px(x, y + r), kMaskTile * 4, t->cover.data() + size_t(r) * kMaskTile * 4);
                std::copy_n(img.px(x, y + kMaskTile + r), kMaskTile * 4, t->color.data() + size_t(r) * kMaskTile * 4);
            }
            t->revision = 1;
            mk->tiles[{k[0].get<int>(), k[1].get<int>()}] = std::move(t);
        }
    }
    tilesLeft -= mk->tiles.size();
    return mk->tiles.empty() ? nullptr : mk;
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

bool readFormaState(const std::vector<uint8_t>& bytes, ModelState& st, std::string& error) {
    std::vector<uint8_t> text;   // (a zipped .forma: its JSON, its files in it)
    if (!formaJson(bytes, text, error)) return false;
    const json root = json::parse(text.begin(), text.end(), nullptr, false);
    if (!root.is_object() || (str(at(root, "format")) != "Forma" && str(at(root, "format")) != "GNUSketch")) return error = "not a Forma model", false;
    st = ModelState();
    for (const json& mj : at(root, "materials").is_array() ? at(root, "materials") : json::array()) {
        Material m;   // (their names, for their numbers: Spatia draws them from its own reading of the file)
        m.name = str(at(mj, "name"));
        st.materials.push_back(m);
    }
    const Id nm = Id(st.materials.size());
    std::vector<Id> looseFaces;
    std::vector<std::vector<Id>> defFaces;
    size_t maskTiles = kMaxMaskTiles;   // (its Texture Brush paint, all told)
    mesh(root, st.mesh, nm, &looseFaces, &maskTiles);
    const json& comps = at(root, "components");
    if (comps.is_array() && comps.size() > 100000) return error = "too many components", false;
    for (const json& cj : comps.is_array() ? comps : json::array()) {
        ComponentDef d;
        defFaces.emplace_back();
        mesh(cj, d.mesh, nm, &defFaces.back(), &maskTiles);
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
        const json& e = at(ij, "entity");
        if (e.is_object()) {
            in.entity.classname = str(at(e, "classname"));
            if (in.entity.classname == "func_water") in.entity.classname.clear(), in.collides = false;   // (water: not a moving part)
            if (in.entity.classname == "func_detail") in.entity.classname.clear();                      // (detail: nor that)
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

size_t appendFormaMesh(const Mesh& m, const Mat4& xf, int part, Model& out, bool solid, const std::function<const BakeChart*(Id face)>& chartOf) {
    std::map<std::tuple<int, int, bool, int, bool>, size_t> batchOf;   // (material, lightmap page, a painted layer, mask page, colour)
    size_t tris = 0;
    auto toS = [](const Vec3& p) { return std::array<float, 3>{float(p.x), float(p.z), float(-p.y)}; };
    // smooth normals as Forma's renderer makes them: round each vertex, the faces joined through soft or smooth edges
    // (turned the same way) share one, their normals by area
    std::map<std::pair<Id, Id>, Vec3> smoothN;
    {
        std::vector<char> smoothV(m.vertices.size(), 0);
        for (const Edge& e : m.edges)
            if (e.alive && (e.soft || e.smooth) && e.v[0] >= 0 && e.v[1] >= 0) smoothV[size_t(e.v[0])] = smoothV[size_t(e.v[1])] = 1;
        for (Id v = 0; v < Id(m.vertices.size()); ++v) {
            if (!smoothV[size_t(v)] || !m.vertices[size_t(v)].alive) continue;
            std::vector<Id> fs;
            for (Id e : m.vertexEdges(v))
                for (Id f : m.edgeFaces(e))
                    if (m.faces[size_t(f)].alive && std::find(fs.begin(), fs.end(), f) == fs.end()) fs.push_back(f);
            if (fs.size() < 2 || fs.size() > 256) continue;
            std::vector<int> parent(fs.size());
            for (size_t i = 0; i < fs.size(); ++i) parent[i] = int(i);
            std::function<int(int)> find = [&](int x) { return parent[size_t(x)] == x ? x : parent[size_t(x)] = find(parent[size_t(x)]); };
            auto idx = [&](Id f) { return int(std::find(fs.begin(), fs.end(), f) - fs.begin()); };
            for (Id e : m.vertexEdges(v)) {
                const Edge& E = m.edges[size_t(e)];
                if (!E.alive || !(E.soft || E.smooth)) continue;
                const auto& ef = m.edgeFaces(e);
                if (ef.size() != 2 || m.faces[size_t(ef[0])].normal.dot(m.faces[size_t(ef[1])].normal) < -0.2) continue;
                parent[size_t(find(idx(ef[0])))] = find(idx(ef[1]));
            }
            std::map<int, Vec3> sum;
            for (size_t i = 0; i < fs.size(); ++i) sum[find(int(i))] += m.faces[size_t(fs[i])].normal * (m.faceArea(fs[i]) + 1e-9);
            for (size_t i = 0; i < fs.size(); ++i) smoothN[{v, fs[i]}] = sum[find(int(i))].normalized();
        }
    }
    for (Id fid = 0; fid < Id(m.faces.size()); ++fid) {
        const Face& f = m.faces[size_t(fid)];
        if (!f.alive || f.hidden || f.outer.size() < 3) continue;
        // the face flat in its own plane, its loops triangulated by Forma's own
        const Vec3 n = f.normal.length2() > 0.5 ? f.normal : Vec3(0, 0, 1);
        Vec3 u, v;
        planeBasis(n, u, v);
        std::vector<std::vector<Vec2>> loops;
        std::vector<Id> ids;
        auto add = [&](const std::vector<Id>& L) {
            std::vector<Vec2> l;
            for (Id i : L) l.push_back({m.vertices[size_t(i)].p.dot(u), m.vertices[size_t(i)].p.dot(v)}), ids.push_back(i);
            loops.push_back(std::move(l));
        };
        add(f.outer);
        for (const auto& h : f.holes) add(h);
        const std::vector<std::array<int, 3>> t = triangulatePolygon(loops);
        const BakeChart* chart = chartOf ? chartOf(fid) : nullptr;
        const int page = chart ? chart->page : -1;
        // a corner (a vertex of the face): placed, its normal (smoothed), its texture's place as Forma lays it (in
        // the mesh's own coordinates), its baked shadows' place (in the world's, as baked)
        auto corner = [&](Id vid, int s, const FaceSide& sd, const ModelMaterial* mm, float cover) {
            const Vec3 lp = m.vertices[size_t(vid)].p;
            const Vec3 wp = xf.transformPoint(lp);
            auto sn = smoothN.find({vid, fid});
            const Vec3 ln = sn != smoothN.end() ? sn->second : n;
            const Vec3 nw = transformCovector(xf, s == 0 ? ln : ln * -1.0).normalized();
            ModelVertex mv{};
            const auto P = toS(wp), N = toS(nw);
            std::copy(P.begin(), P.end(), mv.pos), std::copy(N.begin(), N.end(), mv.normal);
            if (sd.tex.valid) {
                const Vec3 d = lp - sd.tex.origin;
                mv.uv[0] = float(d.dot(sd.tex.u)), mv.uv[1] = float(d.dot(sd.tex.v));
            } else {   // (Forma's default projection: along the side's axis, else its normal; a tile its texture's size)
                Vec3 pu, pv;
                planeBasis(sd.axis.length2() > 0.5 ? sd.axis : (s == 0 ? n : n * -1.0), pu, pv);
                mv.uv[0] = float(lp.dot(pu) / (mm ? std::max(1e-6f, mm->texWorld[0]) : 1.0f));
                mv.uv[1] = float(lp.dot(pv) / (mm ? std::max(1e-6f, mm->texWorld[1]) : 1.0f));
            }
            mv.uv[1] = 1.0f - mv.uv[1];   // (Forma's v runs up from the picture's bottom row; Spatia's pictures are top row first)
            mv.paint = cover;
            if (chart) {
                const Vec3 d = wp - chart->origin;
                mv.uv2[0] = float(d.dot(chart->u)), mv.uv2[1] = float(d.dot(chart->v));
            }
            return mv;
        };
        auto batchFor = [&](int mat, bool layer, int maskPage = -1, bool colour = false) -> ModelBatch& {
            auto [it, fresh] = batchOf.try_emplace({mat, page, layer, maskPage, colour}, out.batches.size());
            if (fresh) {
                out.batches.emplace_back();
                ModelBatch& nb = out.batches.back();
                nb.material = mat, nb.part = part, nb.solid = solid, nb.layer = layer, nb.lightmap = page;
                nb.maskPage = maskPage, nb.maskColour = colour;
            }
            return out.batches[it->second];
        };
        for (int s = 0; s < 2; ++s) {
            const FaceSide& sd = s == 0 ? f.front : f.back;
            if (s == 1 && (sd.material == kNone || sd.material == f.front.material)) break;
            const int mat = sd.material >= 0 && sd.material < Id(out.materials.size()) ? int(sd.material) : -1;
            ModelBatch& b = batchFor(mat, false);
            const ModelMaterial* mm = mat >= 0 ? &out.materials[size_t(mat)] : nullptr;
            for (const auto& tri : t) {
                for (int c = 0; c < 3; ++c) {
                    const int k = s == 0 ? c : 2 - c;
                    b.indices.push_back(uint32_t(b.verts.size()));
                    b.verts.push_back(corner(ids[size_t(tri[size_t(k)])], s, sd, mm, 1));
                }
                ++tris;
            }
        }
        // its painted layers (the Texture Brush): each material painted on its corners a layer over it, in material order
        std::vector<Id> layers;
        for (Id vid : ids)
            for (const PaintWeight& w : m.vertices[size_t(vid)].paint)
                if (std::find(layers.begin(), layers.end(), w.material) == layers.end()) layers.push_back(w.material);
        std::sort(layers.begin(), layers.end());
        for (Id L : layers) {
            if (L < 0 || L >= Id(out.materials.size()) || out.materials[size_t(L)].surfaceOnly) continue;
            auto alphaAt = [&](Id vid) {
                const auto& P = m.vertices[size_t(vid)].paint;
                double rest = 1;
                for (const PaintWeight& w : P) rest -= w.weight;
                double cum = std::max(rest, 0.0);
                for (Id mat = -1;;) {
                    Id next = std::numeric_limits<Id>::max();
                    float wn = 0;
                    for (const PaintWeight& w : P)
                        if (w.material > mat && w.material < next) next = w.material, wn = w.weight;
                    if (next == std::numeric_limits<Id>::max()) return 0.0f;
                    cum += wn;
                    if (next == L) return cum > 1e-9 ? float(wn / cum) : 0.0f;
                    mat = next;
                }
            };
            FaceSide ls = f.front;
            ls.tex.valid = false, ls.material = L;
            const ModelMaterial* mm = &out.materials[size_t(L)];
            ModelBatch* b = nullptr;
            for (const auto& tri : t) {
                float a[3];
                for (int c = 0; c < 3; ++c) a[c] = alphaAt(ids[size_t(tri[size_t(c)])]);
                if (a[0] <= 0 && a[1] <= 0 && a[2] <= 0) continue;
                if (!b) b = &batchFor(int(L), true);
                for (int c = 0; c < 3; ++c) {
                    b->indices.push_back(uint32_t(b->verts.size()));
                    b->verts.push_back(corner(ids[size_t(tri[size_t(c)])], 0, ls, mm, a[c]));
                }
                ++tris;
            }
        }
        // and the paint on its mask (the Texture Brush's now): its layers over its front, by the default projection
        if (f.mask && !f.mask->tiles.empty()) {
            auto vid = [&](size_t k) { return ids[size_t(t[k / 3][k % 3])]; };
            tris += appendMaskLayers(
                out, *f.mask, t.size() * 3, [&](size_t k) { return m.vertices[size_t(vid(k))].p; },
                [&](size_t k, int L) {
                    FaceSide ls = f.front;
                    ls.tex.valid = false, ls.material = L;
                    return corner(vid(k), 0, ls, L >= 0 ? &out.materials[size_t(L)] : nullptr, 1);
                },
                [&](int L, int maskPage, bool colour) -> ModelBatch& { return batchFor(L, true, maskPage, colour); });
        }
    }
    return tris;
}

} // namespace spatia
