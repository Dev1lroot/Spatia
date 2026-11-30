#include "common/forma_state.hpp"
#include "core/Components.h"
#include "core/Triangulate.h"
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
void mesh(const json& root, Mesh& m, Id materials) {
    m = Mesh();
    for (const json& v : at(root, "vertices").is_array() ? at(root, "vertices") : json::array()) {
        Vertex vx;
        vx.p = vec(v);
        m.vertices.push_back(vx);
    }
    const Id nv = Id(m.vertices.size());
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
    for (const json& fj : at(root, "faces").is_array() ? at(root, "faces") : json::array()) {
        Face f;
        bool ok = true;
        f.outer = ids(at(fj, "outer"), nv, ok);
        for (const json& h : at(fj, "holes").is_array() ? at(fj, "holes") : json::array()) f.holes.push_back(ids(h, nv, ok));
        if (!ok || f.outer.size() < 3) continue;
        f.normal = vec(at(fj, "normal")).normalized();
        f.hidden = at(fj, "hidden").is_boolean() && at(fj, "hidden").get<bool>();
        f.front = side(at(fj, "front"));
        f.back = side(at(fj, "back"));
        if (f.front.material >= materials) f.front.material = kNone;
        if (f.back.material >= materials) f.back.material = kNone;
        m.faces.push_back(std::move(f));
    }
    m.compact();
    for (Id f = 0; f < Id(m.faces.size()); ++f)
        if (m.faces[f].normal.length2() < 0.5) m.recomputeNormal(f);
    m.touch();
}
} // namespace

bool readFormaState(const std::vector<uint8_t>& bytes, ModelState& st, std::string& error) {
    const json root = json::parse(bytes.begin(), bytes.end(), nullptr, false);
    if (!root.is_object() || (str(at(root, "format")) != "Forma" && str(at(root, "format")) != "GNUSketch")) return error = "not a Forma model", false;
    st = ModelState();
    for (const json& mj : at(root, "materials").is_array() ? at(root, "materials") : json::array()) {
        Material m;   // (their names, for their numbers: Spatia draws them from its own reading of the file)
        m.name = str(at(mj, "name"));
        st.materials.push_back(m);
    }
    const Id nm = Id(st.materials.size());
    mesh(root, st.mesh, nm);
    const json& comps = at(root, "components");
    if (comps.is_array() && comps.size() > 100000) return error = "too many components", false;
    for (const json& cj : comps.is_array() ? comps : json::array()) {
        ComponentDef d;
        mesh(cj, d.mesh, nm);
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

size_t appendFormaMesh(const Mesh& m, const Mat4& xf, int part, Model& out, bool solid) {
    std::map<int, size_t> batchOf;
    size_t tris = 0;
    auto toS = [](const Vec3& p) { return std::array<float, 3>{float(p.x), float(p.z), float(-p.y)}; };
    for (const Face& f : m.faces) {
        if (!f.alive || f.hidden || f.outer.size() < 3) continue;
        // the face flat in its own plane, its loops triangulated by Forma's own
        const Vec3 n = f.normal.length2() > 0.5 ? f.normal : Vec3(0, 0, 1);
        const Vec3 ref = std::fabs(n.x) < 0.9 ? Vec3(1, 0, 0) : Vec3(0, 1, 0);
        const Vec3 u = (ref - n * ref.dot(n)).normalized(), v = n.cross(u);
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
        const Vec3 nw = xf.transformDir(n).normalized();
        for (int s = 0; s < 2; ++s) {
            const FaceSide& sd = s == 0 ? f.front : f.back;
            if (s == 1 && (sd.material == kNone || sd.material == f.front.material)) break;
            const int mat = sd.material >= 0 && sd.material < Id(out.materials.size()) ? int(sd.material) : -1;
            auto [it, fresh] = batchOf.try_emplace(mat, out.batches.size());
            if (fresh) {
                out.batches.emplace_back();
                out.batches.back().material = mat, out.batches.back().part = part, out.batches.back().solid = solid;
            }
            ModelBatch& b = out.batches[it->second];
            const ModelMaterial* mm = mat >= 0 ? &out.materials[size_t(mat)] : nullptr;
            for (const auto& tri : t) {
                for (int c = 0; c < 3; ++c) {
                    const int k = s == 0 ? c : 2 - c;
                    const Vec3 lp = m.vertices[size_t(ids[size_t(tri[size_t(k)])])].p;
                    const Vec3 wp = xf.transformPoint(lp);
                    ModelVertex mv{};
                    const auto P = toS(wp);
                    const Vec3 nn = s == 0 ? nw : nw * -1.0;
                    const auto N = toS(nn);
                    std::copy(P.begin(), P.end(), mv.pos), std::copy(N.begin(), N.end(), mv.normal);
                    if (sd.tex.valid) {
                        const Vec3 d = wp - sd.tex.origin;
                        mv.uv[0] = float(d.dot(sd.tex.u)), mv.uv[1] = float(d.dot(sd.tex.v));
                    } else {   // (Forma's default projection: along the side, a tile its texture's size)
                        const Vec3 nd = s == 0 ? nw : nw * -1.0;
                        const Vec3 r2 = std::fabs(nd.z) < 0.9 ? Vec3(0, 0, 1) : Vec3(0, 1, 0);
                        const Vec3 vv = (r2 - nd * r2.dot(nd)).normalized(), uu = vv.cross(nd).normalized();
                        mv.uv[0] = float(wp.dot(uu) / (mm ? std::max(1e-6f, mm->texWorld[0]) : 1.0f));
                        mv.uv[1] = float(wp.dot(vv) / (mm ? std::max(1e-6f, mm->texWorld[1]) : 1.0f));
                    }
                    b.indices.push_back(uint32_t(b.verts.size()));
                    b.verts.push_back(mv);
                }
                ++tris;
            }
        }
    }
    return tris;
}

} // namespace spatia
