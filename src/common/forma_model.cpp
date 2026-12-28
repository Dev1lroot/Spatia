#include "common/forma_pack.hpp"
#include "common/model.hpp"
#include "common/forma_state.hpp"
#include "core/Parallel.h"
#include "core/SurfaceGen.h"
#include "engine/image.hpp"
#include <memory>
#include <unordered_set>
#ifdef _WIN32
#include <windows.h>
#endif
#include <mapbox/earcut.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <array>
#include <cmath>
#include <fstream>
#include <functional>
#include <set>
#include <optional>
#include <tuple>
#include <climits>
#include <unordered_map>

namespace spatia {

using json = nlohmann::json;

namespace {

// ---- small double maths, in Forma's own coordinates (Z up) until the end ----
struct D3 {
    double x = 0, y = 0, z = 0;
    D3 operator+(const D3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    D3 operator-(const D3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    D3 operator*(double s) const { return {x * s, y * s, z * s}; }
    D3& operator+=(const D3& o) { return x += o.x, y += o.y, z += o.z, *this; }
    double dot(const D3& o) const { return x * o.x + y * o.y + z * o.z; }
    D3 cross(const D3& o) const { return {y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x}; }
    double len() const { return std::sqrt(dot(*this)); }
    D3 norm() const {
        const double l = len();
        return l > 1e-300 ? D3{x / l, y / l, z / l} : D3{0, 0, 1};
    }
};
struct M4 {   // column-major
    double m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    double at(int r, int c) const { return m[c * 4 + r]; }
    double& at(int r, int c) { return m[c * 4 + r]; }
    M4 operator*(const M4& o) const {
        M4 r;
        for (int c = 0; c < 4; ++c)
            for (int rr = 0; rr < 4; ++rr) {
                double s = 0;
                for (int k = 0; k < 4; ++k) s += at(rr, k) * o.at(k, c);
                r.at(rr, c) = s;
            }
        return r;
    }
    bool mirrored() const {
        return at(0, 0) * (at(1, 1) * at(2, 2) - at(1, 2) * at(2, 1)) - at(0, 1) * (at(1, 0) * at(2, 2) - at(1, 2) * at(2, 0)) +
                   at(0, 2) * (at(1, 0) * at(2, 1) - at(1, 1) * at(2, 0)) < 0;
    }
    D3 point(const D3& p) const {
        return {at(0, 0) * p.x + at(0, 1) * p.y + at(0, 2) * p.z + at(0, 3), at(1, 0) * p.x + at(1, 1) * p.y + at(1, 2) * p.z + at(1, 3),
                at(2, 0) * p.x + at(2, 1) * p.y + at(2, 2) * p.z + at(2, 3)};
    }
    D3 dir(const D3& p) const {
        return {at(0, 0) * p.x + at(0, 1) * p.y + at(0, 2) * p.z, at(1, 0) * p.x + at(1, 1) * p.y + at(1, 2) * p.z,
                at(2, 0) * p.x + at(2, 1) * p.y + at(2, 2) * p.z};
    }
};

// Forma's Z up to Spatia's Y up
D3 toSpatia(const D3& p) { return {p.x, p.z, -p.y}; }
V3 v3(const D3& p) { return {float(p.x), float(p.y), float(p.z)}; }

const json& at(const json& o, const char* key) {   // (a key not there, or not an object: null, never an assertion)
    static const json none;
    if (!o.is_object()) return none;
    auto it = o.find(key);
    return it == o.end() ? none : *it;
}
bool num(const json& j, double& out) {
    if (!j.is_number()) return false;
    out = j.get<double>();
    return std::isfinite(out);
}
D3 vec(const json& j) {
    D3 v;
    if (j.is_array() && j.size() >= 3) num(j[0], v.x), num(j[1], v.y), num(j[2], v.z);
    return v;
}
double dbl(const json& o, const char* key, double def) {
    double v;
    auto it = o.find(key);
    return it != o.end() && num(*it, v) ? v : def;
}
int integer(const json& o, const char* key, int def) {
    auto it = o.find(key);
    return it != o.end() && it->is_number_integer() ? it->get<int>() : def;
}
std::string text(const json& o, const char* key) {
    auto it = o.find(key);
    return it != o.end() && it->is_string() ? it->get<std::string>() : std::string();
}
bool flag(const json& o, const char* key) {
    auto it = o.find(key);
    return it != o.end() && it->is_boolean() && it->get<bool>();
}
M4 mat(const json& j) {
    M4 m;
    if (j.is_array() && j.size() == 16)
        for (int i = 0; i < 16; ++i) {
            double v;
            if (num(j[size_t(i)], v)) m.m[i] = v;
        }
    return m;
}

std::vector<uint8_t> base64(const std::string& s) { return fromBase64(s); }

struct Side {
    int material = -1;
    bool uv = false;
    D3 origin, u, v;
    D3 axis;   // (the default projection's direction, when not the side's normal: a terrain's faces share one)
};
Side side(const json& o, int materials) {
    Side s;
    if (!o.is_object()) return s;
    s.material = integer(o, "material", -1);
    if (s.material < 0 || s.material >= materials) s.material = -1;
    auto it = o.find("uv");
    if (it != o.end() && it->is_object()) s.uv = true, s.origin = vec(at((*it), "origin")), s.u = vec(at((*it), "u")), s.v = vec(at((*it), "v"));
    if (const D3 a = vec(at(o, "axis")); a.len() > 0.5) s.axis = a.norm();
    return s;
}

struct Face {
    std::vector<int> outer;
    std::vector<std::vector<int>> holes;
    D3 normal;
    bool hidden = false;
    Side front, back;
    int file = -1;   // (its number in the file: what the bake's charts name)
    std::shared_ptr<const forma::FaceMask> mask;   // (the Material Brush's paint on it)
};
struct MeshData {
    std::vector<D3> verts;
    std::vector<Face> faces;
    std::vector<std::pair<int, int>> smoothEdges;                  // (soft or smooth edges: shaded smoothly across)
    std::vector<std::vector<std::pair<int, float>>> paint;         // by vertex: painted materials and their weights
    std::vector<std::vector<std::pair<int, float>>> paintScale;    // by vertex (or empty): a surface's painted size, where not 1
    std::unordered_map<uint64_t, D3> smoothN;                      // (vertex, face): its normal there, smoothed
    void smooth();                                                 // smoothN from the edges, as Forma's renderer does
    D3 normalAt(int v, int f, const D3& flat) const {
        auto it = smoothN.find(uint64_t(uint32_t(v)) << 32 | uint32_t(f));
        return it == smoothN.end() ? flat : it->second;
    }
};

// around each vertex, its faces joined through soft or smooth edges share one normal (their normals, by area)
void MeshData::smooth() {
    smoothN.clear();
    if (smoothEdges.empty()) return;
    const int nv = int(verts.size());
    std::vector<std::vector<int>> vertFaces(static_cast<size_t>(nv)), smoothAt(static_cast<size_t>(nv));
    std::unordered_map<uint64_t, std::vector<int>> pairFaces;
    auto pk = [](int a, int b) { return a < b ? uint64_t(uint32_t(a)) << 32 | uint32_t(b) : uint64_t(uint32_t(b)) << 32 | uint32_t(a); };
    std::vector<double> area(faces.size());
    for (size_t f = 0; f < faces.size(); ++f) {
        const Face& F = faces[f];
        if (F.hidden) continue;
        auto loopOf = [&](const std::vector<int>& L) {
            for (size_t i = 0; i < L.size(); ++i) {
                const int a = L[i], b = L[(i + 1) % L.size()];
                auto& v = vertFaces[size_t(a)];
                if (v.empty() || v.back() != int(f)) v.push_back(int(f));
                auto& pf = pairFaces[pk(a, b)];
                if (pf.size() < 3) pf.push_back(int(f));
            }
        };
        loopOf(F.outer);
        for (const auto& h : F.holes) loopOf(h);
        D3 n;   // (Newell: twice the area along the normal)
        for (size_t i = 0; i < F.outer.size(); ++i) {
            const D3 &a = verts[size_t(F.outer[i])], &b = verts[size_t(F.outer[(i + 1) % F.outer.size()])];
            n.x += (a.y - b.y) * (a.z + b.z), n.y += (a.z - b.z) * (a.x + b.x), n.z += (a.x - b.x) * (a.y + b.y);
        }
        area[f] = n.len() / 2;
    }
    for (const auto& [a, b] : smoothEdges)
        if (a >= 0 && b >= 0 && a < nv && b < nv && a != b) smoothAt[size_t(a)].push_back(b), smoothAt[size_t(b)].push_back(a);
    for (int v = 0; v < nv; ++v) {
        if (smoothAt[size_t(v)].empty()) continue;
        std::vector<int>& fs = vertFaces[size_t(v)];
        std::sort(fs.begin(), fs.end());
        fs.erase(std::unique(fs.begin(), fs.end()), fs.end());
        if (fs.size() < 2 || fs.size() > 256) continue;
        std::vector<int> parent(fs.size());
        for (size_t i = 0; i < fs.size(); ++i) parent[i] = int(i);
        std::function<int(int)> find = [&](int x) { return parent[size_t(x)] == x ? x : parent[size_t(x)] = find(parent[size_t(x)]); };
        auto idx = [&](int f) { return int(std::lower_bound(fs.begin(), fs.end(), f) - fs.begin()); };
        for (int o : smoothAt[size_t(v)]) {
            auto it = pairFaces.find(pk(v, o));
            if (it == pairFaces.end() || it->second.size() != 2) continue;
            const int f0 = it->second[0], f1 = it->second[1];
            if (f0 == f1 || faces[size_t(f0)].normal.dot(faces[size_t(f1)].normal) < -0.2) continue;   // (not turned the same way)
            parent[size_t(find(idx(f0)))] = find(idx(f1));
        }
        std::unordered_map<int, D3> sum;
        for (size_t i = 0; i < fs.size(); ++i) sum[find(int(i))] += faces[size_t(fs[i])].normal * (area[size_t(fs[i])] + 1e-9);
        for (size_t i = 0; i < fs.size(); ++i) {
            const D3 s = sum[find(int(i))];
            if (s.len() > 1e-12) smoothN[uint64_t(uint32_t(v)) << 32 | uint32_t(fs[i])] = s.norm();
        }
    }
}

bool readMesh(const json& o, MeshData& m, int materials, const ModelLimits& lim, size_t& vertsSoFar, forma::MaskBudget& masks, std::string& error) {
    auto vs = o.find("vertices");
    if (vs != o.end() && vs->is_array()) {
        if (vertsSoFar + vs->size() > lim.maxVertices) return error = "too many vertices", false;
        vertsSoFar += vs->size();
        m.verts.reserve(vs->size());
        for (const json& v : *vs) m.verts.push_back(vec(v));
    }
    auto fs = o.find("faces");
    if (fs == o.end() || !fs->is_array()) return true;
    const int nv = int(m.verts.size());
    auto loop = [&](const json& j, std::vector<int>& out) {
        if (!j.is_array() || j.size() < 3 || j.size() > 100000) return false;
        for (const json& x : j) {
            if (!x.is_number_integer()) return false;
            const int i = x.get<int>();
            if (i < 0 || i >= nv) return false;
            out.push_back(i);
        }
        return true;
    };
    int fileFace = -1;
    std::vector<std::pair<size_t, const json*>> maskJson;   // (the faces' paint: read all at once, after them)
    for (const json& fj : *fs) {
        ++fileFace;
        if (!fj.is_object()) continue;
        Face f;
        f.file = fileFace;
        if (!loop(at(fj, "outer"), f.outer)) continue;
        if (auto h = fj.find("holes"); h != fj.end() && h->is_array())
            for (const json& hj : *h) {
                std::vector<int> hole;
                if (loop(hj, hole)) f.holes.push_back(std::move(hole));
            }
        f.normal = vec(at(fj, "normal"));
        f.hidden = flag(fj, "hidden");
        f.front = side(at(fj, "front"), materials);
        f.back = side(at(fj, "back"), materials);
        if (const json& mj = at(fj, "mask"); mj.is_object()) maskJson.push_back({m.faces.size(), &mj});
        m.faces.push_back(std::move(f));
    }
    forma::parallelFor(maskJson.size(), [&](size_t i) {
        Face& f = m.faces[maskJson[i].first];
        std::vector<forma::Vec3> corners;
        for (int v : f.outer) corners.emplace_back(m.verts[size_t(v)].x, m.verts[size_t(v)].y, m.verts[size_t(v)].z);
        f.mask = readFormaMask(*maskJson[i].second, materials, corners, masks);
    });
    if (auto es = o.find("edges"); es != o.end() && es->is_array())
        for (const json& ej : *es) {
            if (!ej.is_object() || !(flag(ej, "smooth") || flag(ej, "soft"))) continue;
            const json& v = at(ej, "v");
            if (v.is_array() && v.size() == 2 && v[0].is_number_integer() && v[1].is_number_integer())
                m.smoothEdges.push_back({v[0].get<int>(), v[1].get<int>()});
        }
    if (auto ps = o.find("paint"); ps != o.end() && ps->is_array() && ps->size() <= lim.maxVertices * 4)
        for (const json& pj : *ps) {   // [vertex, material, weight (, scale)]
            if (!pj.is_array() || (pj.size() != 3 && pj.size() != 4) || !pj[0].is_number_integer() || !pj[1].is_number_integer()) continue;
            const int v = pj[0].get<int>(), mat = pj[1].get<int>();
            double w, sc = 1;
            if (v < 0 || v >= nv || mat < 0 || mat >= materials || !num(pj[2], w) || w <= 0) continue;
            if (pj.size() == 4 && !num(pj[3], sc)) continue;
            if (m.paint.empty()) m.paint.resize(size_t(nv));
            if (m.paint[size_t(v)].size() >= 16) continue;
            m.paint[size_t(v)].push_back({mat, float(std::min(w, 1.0))});
            if (sc != 1) {
                if (m.paintScale.empty()) m.paintScale.resize(size_t(nv));
                m.paintScale[size_t(v)].push_back({mat, float(std::clamp(sc, 0.05, 20.0))});
            }
        }
    m.smooth();
    return true;
}

// a painted layer's cover at a vertex: layers lie over each other in material order, so its weight among those up
// to it (and what isn't painted) is how much of it shows over them (Forma's renderer: the same)
float layerAlpha(const std::vector<std::pair<int, float>>& P, int layer) {
    double rest = 1;
    for (const auto& [m, w] : P) rest -= w;
    double cum = std::max(rest, 0.0);
    for (int mat = -1;;) {
        int next = INT_MAX;
        float wn = 0;
        for (const auto& [m, w] : P)
            if (m > mat && m < next) next = m, wn = w;
        if (next == INT_MAX) return 0;
        cum += wn;
        if (next == layer) return cum > 1e-9 ? float(wn / cum) : 0.0f;
        mat = next;
    }
}

// a face's triangles (indices into its mesh), by ear clipping in its own plane (holes and all)
void triangulate(const MeshData& m, const Face& f, std::vector<int>& out) {
    D3 n = f.normal;
    if (n.len() < 1e-9) {   // Newell's normal
        for (size_t i = 0; i < f.outer.size(); ++i) {
            const D3 &a = m.verts[size_t(f.outer[i])], &b = m.verts[size_t(f.outer[(i + 1) % f.outer.size()])];
            n.x += (a.y - b.y) * (a.z + b.z), n.y += (a.z - b.z) * (a.x + b.x), n.z += (a.x - b.x) * (a.y + b.y);
        }
    }
    n = n.norm();
    const D3 ref = std::fabs(n.x) < 0.9 ? D3{1, 0, 0} : D3{0, 1, 0};
    const D3 u = (ref - n * ref.dot(n)).norm(), v = n.cross(u);
    using P = std::array<double, 2>;
    std::vector<std::vector<P>> poly;
    std::vector<int> ids;
    auto add = [&](const std::vector<int>& l) {
        std::vector<P> ring;
        for (int i : l) ring.push_back({m.verts[size_t(i)].dot(u), m.verts[size_t(i)].dot(v)}), ids.push_back(i);
        poly.push_back(std::move(ring));
    };
    add(f.outer);
    for (const auto& h : f.holes) add(h);
    const std::vector<uint32_t> tri = mapbox::earcut<uint32_t>(poly);
    for (size_t k = 0; k + 2 < tri.size(); k += 3) {
        const int a = ids[tri[k]], b = ids[tri[k + 1]], c = ids[tri[k + 2]];
        // wound to face along the normal
        const D3 t = (m.verts[size_t(b)] - m.verts[size_t(a)]).cross(m.verts[size_t(c)] - m.verts[size_t(a)]);
        if (t.dot(n) >= 0) out.push_back(a), out.push_back(b), out.push_back(c);
        else out.push_back(a), out.push_back(c), out.push_back(b);
    }
}

// A func_mirror's glass: its largest flat face, and any other nearly as large (a pane's back), where they stand.
void addMirrors(const MeshData& m, const M4& xf, Model& out) {
    struct Glass { const Face* f; V3 n; float area; };
    std::vector<Glass> faces;
    auto sub = [](const V3& a, const V3& b) { return V3{a.x - b.x, a.y - b.y, a.z - b.z}; };
    auto dot3 = [](const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
    auto cross3 = [](const V3& a, const V3& b) { return V3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; };
    auto place = [&](int v) { return v3(toSpatia(xf.point(m.verts[size_t(v)]))); };
    float most = 0;
    for (const Face& f : m.faces) {
        if (f.hidden || f.outer.size() < 3 || std::any_of(f.outer.begin(), f.outer.end(), [&](int v) { return v < 0 || v >= int(m.verts.size()); })) continue;
        V3 n{0, 0, 0};   // (twice its area along its normal: counter-clockwise from the side it faces)
        const V3 o = place(f.outer[0]);
        for (size_t i = 1; i + 1 < f.outer.size(); ++i) {
            const V3 c = cross3(sub(place(f.outer[i]), o), sub(place(f.outer[i + 1]), o));
            n = {n.x + c.x, n.y + c.y, n.z + c.z};
        }
        const float len = std::sqrt(dot3(n, n));
        if (!(len > 1e-4f) || !std::isfinite(len)) continue;
        const float way = xf.mirrored() ? -1.0f : 1.0f;   // (a mirroring transform winds it the other way)
        n = {n.x / len * way, n.y / len * way, n.z / len * way};
        if (std::any_of(f.outer.begin(), f.outer.end(), [&](int v) { return std::fabs(dot3(sub(place(v), o), n)) > 0.01f; })) continue;   // (not flat)
        faces.push_back({&f, n, len / 2});
        most = std::max(most, len / 2);
    }
    for (const Glass& g : faces) {
        if (g.area < most * 0.9f || out.mirrors.size() >= MAX_LEVEL_MIRRORS) continue;
        ModelMirror r;
        r.normal = g.n;
        r.right = std::fabs(g.n.y) > 0.99f ? V3{1, 0, 0} : cross3({0, 1, 0}, g.n);   // (upright; lying down: along x)
        const float along = dot3(r.right, g.n);
        r.right = {r.right.x - g.n.x * along, r.right.y - g.n.y * along, r.right.z - g.n.z * along};
        const float l = std::sqrt(dot3(r.right, r.right));
        r.right = {r.right.x / l, r.right.y / l, r.right.z / l};
        r.up = cross3(g.n, r.right);
        const V3 o = place(g.f->outer[0]);
        float x0 = 0, x1 = 0, y0 = 0, y1 = 0;
        for (int v : g.f->outer) {
            const V3 d = sub(place(v), o);
            const float x = dot3(d, r.right), y = dot3(d, r.up);
            x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
        }
        r.w = x1 - x0, r.h = y1 - y0;
        if (!(r.w > 0.01f) || !(r.h > 0.01f)) continue;
        const float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
        r.at = {o.x + r.right.x * cx + r.up.x * cy, o.y + r.right.y * cx + r.up.y * cy, o.z + r.right.z * cx + r.up.z * cy};
        std::vector<int> t;
        triangulate(m, *g.f, t);
        for (int v : t) {
            if (v < 0 || v >= int(m.verts.size()) || r.shape.size() >= 30000) continue;
            const V3 d = sub(place(v), r.at);
            r.shape.push_back({dot3(d, r.right) / r.w, dot3(d, r.up) / r.h, 0});
        }
        r.shape.resize(r.shape.size() / 3 * 3);
        if (!r.shape.empty()) out.mirrors.push_back(std::move(r));
    }
}

// Forma's texture coordinates run up from the picture's bottom row; Spatia's pictures are uploaded top row first
// (as glTF and FBX have them): a Forma model's v is turned over as its vertices are made (not in uvOf, whose
// numbers Forma's surface generator needs as Forma has them).
inline void toSpatiaUv(float uv[2]) { uv[1] = 1.0f - uv[1]; }

void uvOf(const Side& s, const D3& p, const D3& n, const ModelMaterial* mat, float out[2]) {
    if (s.uv) {
        const D3 d = p - s.origin;
        out[0] = float(d.dot(s.u)), out[1] = float(d.dot(s.v));
        return;
    }
    // the default world-aligned projection (Forma's planeBasis): along the side's axis or its normal, a tile its
    // texture's real size
    const D3 a = s.axis.len() > 0.5 ? s.axis : n.norm();
    D3 u = std::fabs(a.z) > 0.999 ? (D3{1, 0, 0} - a * a.x).norm() : D3{0, 0, 1}.cross(a).norm();
    D3 v = a.cross(u).norm();
    const double tw = mat ? std::max(1e-6f, mat->texWorld[0]) : 1, th = mat ? std::max(1e-6f, mat->texWorld[1]) : 1;
    out[0] = float(p.dot(u) / tw), out[1] = float(p.dot(v) / th);
}

// Forma's "surface" (NativeFormat's surfaceFromJson: the same keys, defaults and bounds)
forma::SurfaceSpec readSurface(const json& o) {
    forma::SurfaceSpec s;
    if (!o.is_object()) return s;
    auto bounded = [](const json& j, const char* k, double def, double lo, double hi) { return std::clamp(dbl(j, k, def), lo, hi); };
    auto seed = [&](const json& j, const char* k) { return uint32_t(bounded(j, k, 1, 0, 4294967295.0)); };
    if (const json& r = at(o, "relief"); r.is_object() && !r.empty()) {
        s.relief = bounded(r, "amount", 0, 0, 10);
        s.midlevel = bounded(r, "midlevel", 0.5, 0, 1);
        s.detail = bounded(r, "detail", 0.1, 0.01, 10);
        const std::string p = text(r, "pattern");
        s.pattern = p == "noise" ? forma::SurfaceSpec::Noise : p == "stones" ? forma::SurfaceSpec::Stones : p == "ripples" ? forma::SurfaceSpec::Ripples : forma::SurfaceSpec::HeightMap;
        s.patternScale = bounded(r, "scale", 0.6, 0.005, 100);
        s.seed = seed(r, "seed");
    }
    if (const json& l = at(o, "layers"); l.is_object() && !l.empty()) {
        s.layers = int(bounded(l, "count", 0, 0, 64));
        s.layerHeight = bounded(l, "height", 0.06, 0.001, 5);
        s.layerDensity = bounded(l, "density", 90, 1, 1000);
    }
    if (const json& sc = at(o, "scatter"); sc.is_array())
        for (const json& t : sc) {
            if (s.scatter.size() >= 8) break;
            if (!t.is_object()) continue;
            forma::SurfaceScatter c;
            const std::string shape = text(t, "shape");
            c.shape = shape == "pebble" ? forma::SurfaceScatter::Pebble : shape == "tuft" ? forma::SurfaceScatter::Tuft : shape == "grass" ? forma::SurfaceScatter::Grass : forma::SurfaceScatter::Rock;
            c.density = bounded(t, "density", 1.5, 0, 400);
            if (const json& sz = at(t, "size"); sz.is_array() && sz.size() == 2) {
                double a = 0.08, b = 0.3;
                num(sz[0], a), num(sz[1], b);
                c.sizeMin = std::clamp(a, 0.001, 20.0), c.sizeMax = std::clamp(b, 0.001, 20.0);
            }
            c.sink = bounded(t, "sink", 0.35, 0, 0.95);
            c.clump = bounded(t, "clump", 0, 0, 1);
            c.clumpScale = bounded(t, "clumpScale", 4, 0.05, 1000);
            c.seed = seed(t, "seed");
            if (const json& ti = at(t, "tint"); ti.is_array() && ti.size() >= 3) {
                double r = 1, g = 1, b = 1;
                num(ti[0], r), num(ti[1], g), num(ti[2], b);
                c.tint = forma::Color(float(r), float(g), float(b));
            }
            s.scatter.push_back(c);
        }
    if (const json& va = at(o, "variation"); va.is_object() && !va.empty()) {
        s.vary = flag(va, "tiles");
        s.varySeed = seed(va, "seed");
        s.varyTint = bounded(va, "tint", 0, 0, 1);
        s.varyScale = bounded(va, "scale", 6, 0.05, 10000);
    }
    return s;
}

ModelMaterial readMaterial(const json& o) {
    ModelMaterial mt;
    mt.name = text(o, "name");
    if (auto c = o.find("color"); c != o.end() && c->is_array() && c->size() >= 3)
        for (size_t i = 0; i < std::min<size_t>(4, c->size()); ++i) {
            double v;
            if (num((*c)[i], v)) mt.color[i] = float(std::clamp(v, 0.0, 1.0));
        }
    mt.opacity = float(std::clamp(dbl(o, "opacity", 1), 0.0, 1.0));
    mt.blend = flag(o, "blend");
    mt.cutout = flag(o, "cutout");
    mt.foliage = flag(o, "foliage");
    mt.surfaceOnly = flag(o, "surfaceOnly");
    mt.baseStrength = flag(o, "pbr") ? float(std::clamp(dbl(o, "baseStrength", 1), 0.0, 1.0)) : 1.0f;   // (plain: the picture alone, as Forma draws it)
    mt.surface = readSurface(at(o, "surface"));
    if (auto e = o.find("emission"); e != o.end() && e->is_array())
        for (size_t i = 0; i < std::min<size_t>(4, e->size()); ++i) {
            double v;
            if (num((*e)[i], v)) mt.emission[i] = float(std::max(0.0, v));
        }
    if (auto t = o.find("texture"); t != o.end() && t->is_object()) {
        mt.texture = base64(text(*t, "data"));
        mt.texWorld[0] = float(dbl(*t, "width", 1)), mt.texWorld[1] = float(dbl(*t, "height", 1));
    }
    // its PBR maps (Forma's "maps"): normal, roughness, metallic, occlusion (height, emission, opacity aside)
    if (const json& maps = at(o, "maps"); maps.is_object()) {
        mt.roughness = 0.6f, mt.metallic = 0;   // (Forma's own, where it doesn't say)
        bool sized = !mt.texture.empty();
        auto take = [&](const char* key, std::vector<uint8_t>& bytes, float& strength) {
            const json& mj = at(maps, key);
            if (!mj.is_object()) return;
            strength = float(std::clamp(dbl(mj, "strength", strength), 0.0, 8.0));
            const json& t = at(mj, "texture");
            if (!t.is_object()) return;
            bytes = base64(text(t, "data"));
            if (!sized && !bytes.empty()) mt.texWorld[0] = float(dbl(t, "width", 1)), mt.texWorld[1] = float(dbl(t, "height", 1)), sized = true;
        };
        take("normal", mt.normalMap, mt.normalStrength);
        take("roughness", mt.roughnessMap, mt.roughness);
        take("metallic", mt.metallicMap, mt.metallic);
        take("occlusion", mt.occlusionMap, mt.occlusionStrength);
        if (mt.surface.hasRelief() && mt.surface.pattern == forma::SurfaceSpec::HeightMap) {   // (only what the relief needs)
            float unused = 1;
            take("height", mt.heightMap, unused);
        }
    }
    mt.shader = text(o, "shader");
    mt.shaderOn = !mt.shader.empty() && flag(o, "shaderOn");
    if (auto p = o.find("shaderProps"); p != o.end() && p->is_object())
        for (auto& [k, v] : p->items()) {
            std::array<float, 4> a{0, 0, 0, 0};
            if (v.is_array())
                for (size_t i = 0; i < std::min<size_t>(4, v.size()); ++i) {
                    double x;
                    if (num(v[i], x)) a[i] = float(x);
                }
            if (mt.shaderProps.size() < 64) mt.shaderProps[k] = a;
        }
    bool anyMap = false;   // (any of its maps with a picture, used or not: as Forma's Material::advanced())
    if (const json& maps = at(o, "maps"); maps.is_object())
        for (const auto& [k, m] : maps.items()) anyMap = anyMap || (m.is_object() && at(m, "texture").is_object());
    mt.pbr = flag(o, "pbr") || anyMap || mt.surface.any() || mt.cutout || (mt.shaderOn && !mt.shader.empty());
    return mt;
}

} // namespace

void boneFrame(const V3& head, const V3& tail, float roll, float out[16]) {
    D3 y{tail.x - head.x, tail.y - head.y, tail.z - head.z};
    if (y.len() < 1e-9) y = {0, 1, 0};
    y = y.norm();
    const D3 ref = std::fabs(y.x) < 0.9 ? D3{1, 0, 0} : D3{0, 0, -1};
    D3 x = (ref - y * ref.dot(y)).norm();
    if (roll != 0) {   // turned about y by the roll (Rodrigues)
        const double c = std::cos(roll), s = std::sin(roll);
        x = x * c + y.cross(x) * s + y * (y.dot(x) * (1 - c));
    }
    const D3 z = x.cross(y);
    const float f[16] = {float(x.x), float(x.y), float(x.z), 0, float(y.x), float(y.y), float(y.z), 0,
                         float(z.x), float(z.y), float(z.z), 0, head.x, head.y, head.z, 1};
    std::copy(f, f + 16, out);
}

int Model::morph(const std::string& name) const {
    for (size_t i = 0; i < morphs.size(); ++i)
        if (morphs[i] == name) return int(i);
    return -1;
}

int Model::part(const std::string& name) const {
    for (size_t i = 0; i < parts.size(); ++i)
        if (parts[i] == name) return int(i);
    return -1;
}

int Model::bone(const std::string& name) const {
    for (size_t i = 0; i < bones.size(); ++i)
        if (bones[i].name == name) return int(i);
    return -1;
}

// How far detail is drawn (metres from the eye): grass and layers, strewn things, and a func_detail by its size (so
// many metres a metre of it: what would be a few pixels is not drawn), in steps (a batch each)
constexpr float kGrassReach = 70, kThingsReach = 35, kDetailReach = 55;
float detailReach(const MeshData& m, const M4& xf) {
    D3 lo{1e300, 1e300, 1e300}, hi{-1e300, -1e300, -1e300};
    for (const D3& v : m.verts) {
        const D3 w = xf.point(v);
        lo = {std::min(lo.x, w.x), std::min(lo.y, w.y), std::min(lo.z, w.z)};
        hi = {std::max(hi.x, w.x), std::max(hi.y, w.y), std::max(hi.z, w.z)};
    }
    if (m.verts.empty()) return 0;
    const double size = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z});
    const float want = float(std::clamp(size * kDetailReach, 20.0, 2400.0));
    float step = 25;
    while (step < want) step *= 2;   // (25, 50, 100 ... 3200 m)
    return step;
}

bool loadForma(const std::vector<uint8_t>& bytes, Model& out, std::string& error, const ModelLimits& lim, bool statsOnly) {
    out = Model();
    if (bytes.size() > lim.maxBytes) return error = "the file is too big", false;
    json root;   // (a zipped or binary .forma: its files and meshes in it)
    if (!formaRoot(bytes, root, error)) return false;
    if (root.is_discarded() || !root.is_object()) return error = "not a Forma model (unreadable JSON)", false;
    const std::string format = text(root, "format");
    if (format != "Forma" && format != "GNUSketch") return error = "not a Forma model", false;
    out.stats.bytes = bytes.size();

    // materials
    if (auto ms = root.find("materials"); ms != root.end() && ms->is_array())
        for (const json& mj : *ms)
            if (mj.is_object() && out.materials.size() < 4096) out.materials.push_back(readMaterial(mj));
    const int nmat = int(out.materials.size());
    for (const ModelMaterial& m : out.materials) {
        out.stats.textures += !m.texture.empty();
        out.stats.customShaders = out.stats.customShaders || m.shaderOn;
    }

    // geometry: the loose mesh, the component definitions
    size_t vertsSoFar = 0;
    MeshData loose;
    forma::MaskBudget masks;   // (the Material Brush's paint, all told: as forma_state's)
    if (!readMesh(root, loose, nmat, lim, vertsSoFar, masks, error)) return false;
    std::vector<MeshData> defs;
    if (auto cs = root.find("components"); cs != root.end() && cs->is_array()) {
        if (cs->size() > lim.maxInstances) return error = "too many components", false;
        defs.resize(cs->size());
        for (size_t i = 0; i < cs->size(); ++i)
            if ((*cs)[i].is_object() && !readMesh((*cs)[i], defs[i], nmat, lim, vertsSoFar, masks, error)) return false;
    }
    if (masks.over) std::fprintf(stderr, "model: its Material Brush paint is more than %zu MB: what did not fit is left out\n", forma::kMaxMaskBytes >> 20);
    struct Inst {
        int def = -1, parent = -1;
        M4 xf;
        bool hidden = false, collides = true, doubleSided = false;
        bool water = false;   // (func_water: plain geometry, walked into, swum in)
        std::string waterShader, name;   // (its look from inside; its targetname)
        bool mirror = false;  // (func_mirror: its largest flat face reflects)
        bool detail = false;  // (func_detail: drawn only while big enough on screen)
    };
    std::vector<Inst> insts;
    if (auto is = root.find("instances"); is != root.end() && is->is_array()) {
        if (is->size() > lim.maxInstances) return error = "too many instances", false;
        for (const json& ij : *is) {
            Inst in;
            if (ij.is_object()) {
                in.def = integer(ij, "component", -1);
                in.parent = integer(ij, "parent", -1);
                in.xf = mat(at(ij, "transform"));
                in.hidden = flag(ij, "hidden"), in.doubleSided = flag(ij, "doubleSided");
                in.collides = !(ij.contains("collision") && ij.at("collision").is_boolean() && !ij.at("collision").get<bool>());
                if (const json& e = at(ij, "entity"); e.is_object() && text(e, "classname") == "func_water") {
                    in.water = true, in.collides = false;
                    in.waterShader = text(e, "shader").substr(0, 64 * 1024), in.name = text(e, "targetname").substr(0, 64);
                }
                if (const json& e = at(ij, "entity"); e.is_object() && text(e, "classname") == "func_detail") in.detail = true;
                if (const json& e = at(ij, "entity"); e.is_object() && text(e, "classname") == "func_mirror") in.mirror = true;
            }
            if (in.def < 0 || in.def >= int(defs.size())) in.def = -1;
            if (in.parent < 0 || in.parent >= int(defs.size())) in.parent = -1;
            insts.push_back(in);
        }
    }

    // skeletons: the model's own, and each component's (in its own coordinates, placed with every copy of it)
    struct Rig {
        struct B {
            std::string name;
            int parent = -1;
            D3 head, tail;   // (Forma's coordinates, in what holds the skeleton)
            float roll = 0;
            BonePhysics physics;
        };
        std::vector<B> bones;
        std::vector<int> instBone;   // instance (file number) -> its bone here, the rigid parts
        std::vector<std::array<std::pair<int, float>, 4>> weights;   // vertex -> up to four (bone here, weight)
    };
    auto readRig = [&](const json& sk, size_t nverts, Rig& rig) {
        rig.instBone.assign(insts.size(), -1);
        rig.weights.resize(nverts);
        for (auto& w : rig.weights) w.fill({-1, 0.0f});
        if (!sk.is_object()) return true;
        if (auto bs = sk.find("bones"); bs != sk.end() && bs->is_array()) {
            if (bs->size() > lim.maxBones) return error = "too many bones (at most " + std::to_string(lim.maxBones) + ")", false;
            for (const json& bj : *bs) {
                Rig::B b;
                if (bj.is_object()) {
                    b.name = text(bj, "name").substr(0, 64);
                    b.parent = integer(bj, "parent", -1);
                    b.head = vec(at(bj, "head"));
                    b.tail = vec(at(bj, "tail"));
                    b.roll = float(dbl(bj, "roll", 0));
                    const json& ph = at(bj, "physics");
                    if (ph.is_object()) {
                        b.physics.on = flag(ph, "on") || !ph.contains("on");
                        b.physics.stiffness = float(std::clamp(dbl(ph, "stiffness", 0.35), 0.0, 1.0));
                        b.physics.damping = float(std::clamp(dbl(ph, "damping", 0.25), 0.0, 1.0));
                        b.physics.gravity = float(std::clamp(dbl(ph, "gravity", 0.3), -1.0, 1.0));
                    }
                }
                if (b.parent < 0 || b.parent >= int(rig.bones.size())) b.parent = -1;   // parents come first (as Forma writes them): else none
                rig.bones.push_back(b);
            }
        }
        const int nb = int(rig.bones.size());
        if (auto xs = sk.find("bindings"); xs != sk.end() && xs->is_array())
            for (const json& xj : *xs) {
                if (!xj.is_object()) continue;
                const int i = integer(xj, "instance", -1), b = integer(xj, "bone", -1);
                if (i >= 0 && i < int(insts.size()) && b >= 0 && b < nb) rig.instBone[size_t(i)] = b;
            }
        if (auto ws = sk.find("weights"); ws != sk.end() && ws->is_array())
            for (const json& wj : *ws) {
                if (!wj.is_object()) continue;
                const int v = integer(wj, "v", -1);
                if (v < 0 || v >= int(nverts)) continue;
                const json &bs = at(wj, "bones"), &w = at(wj, "weights");
                if (!bs.is_array() || !w.is_array()) continue;
                float sum = 0;
                auto& slot = rig.weights[size_t(v)];
                for (size_t k = 0, n = 0; k < bs.size() && k < w.size() && n < 4; ++k) {
                    double x;
                    if (!bs[k].is_number_integer() || !num(w[k], x) || !(x > 0)) continue;
                    const int b = bs[k].get<int>();
                    if (b < 0 || b >= nb) continue;
                    slot[n++] = {b, float(x)}, sum += float(x);
                }
                for (auto& [b, x] : slot)
                    if (b >= 0) x /= sum;
            }
        return true;
    };
    // a rig's bones into the model's list, placed by xf (Forma's coordinates); its roots hang from `under`.
    // Returns the number of its first bone there
    auto addRig = [&](const Rig& rig, const M4& xf, int under) {
        const int offset = int(out.bones.size());
        for (const Rig::B& rb : rig.bones) {
            ModelBone b;
            b.name = rb.name;
            b.parent = rb.parent >= 0 ? offset + rb.parent : under;
            b.head = v3(toSpatia(xf.point(rb.head)));
            b.tail = v3(toSpatia(xf.point(rb.tail)));
            b.roll = rb.roll;
            b.physics = rb.physics;
            boneFrame(b.head, b.tail, b.roll, b.rest);
            out.bones.push_back(b);
        }
        return offset;
    };
    Rig modelRig;
    if (!readRig(at(root, "skeleton"), loose.verts.size(), modelRig)) return false;
    addRig(modelRig, M4(), -1);
    std::vector<Rig> defRigs(defs.size());
    if (auto cs = root.find("components"); cs != root.end() && cs->is_array())
        for (size_t i = 0; i < cs->size() && i < defs.size(); ++i)
            if (!readRig(at((*cs)[i], "skeleton"), defs[i].verts.size(), defRigs[i])) return false;
    const std::vector<int>& instBone = modelRig.instBone;
    const auto& looseWeights = modelRig.weights;

    // every placement of every definition: the top-level instances, and inside each the instances whose parent is its
    // definition (depth and count capped: a file can't make this loop for ever)
    std::vector<std::vector<int>> kids(defs.size());
    for (size_t i = 0; i < insts.size(); ++i)
        if (insts[i].def >= 0 && insts[i].parent >= 0) kids[size_t(insts[i].parent)].push_back(int(i));
    struct Placed {
        const MeshData* mesh;
        M4 xf;
        int bone;   // the bone it follows (its own binding, else the one of what it is in)
        int part;   // the top-level component it is (in): what a toggle shows and hides
        const std::vector<std::array<std::pair<int, float>, 4>>* weights = nullptr;   // its vertices skinned (by a rig)
        int boneOffset = 0;                                                            // ...whose bones start here
        bool solid = true;                                                             // (it and all it is in collide)
        int root = -1, inst = -1;                                                      // (its top-level instance, and its own: the bake's charts' keys)
        float reach = 0;                                                                 // (func_detail: how far it is drawn, by its size; 0 always)
        bool both = false;                                                               // (seen from behind too: it or what it is in is flagged so)
    };
    std::vector<Placed> placed;
    // the baked shadows (Forma's Bake Shadows): each page's picture, and each face's chart, by (top-level instance,
    // instance, face) as numbered in the file (-1, -1: the loose geometry); its sun, the level's sun
    struct Chart { int page; D3 o, u, v; };
    std::optional<ModelLight> bakedSun;
    std::map<std::tuple<int, int, int>, Chart> charts;
    if (const json& bj = at(root, "bake"); bj.is_object() && !statsOnly) {
        const json& pages = at(bj, "pages");
        for (size_t i = 0; pages.is_array() && i < pages.size() && i < 64; ++i) {
            const std::string data = pages[i].is_object() ? text(pages[i], "data") : std::string();
            out.lightmaps.push_back(base64(data));
        }
        const json& cs = at(bj, "charts");
        for (size_t i = 0; cs.is_array() && i < cs.size() && i < 4000000; ++i) {
            const json& c = cs[i];
            if (!c.is_array() || c.size() != 13) continue;
            double v[13];
            bool ok = true;
            for (size_t k = 0; k < 13; ++k) ok = ok && num(c[k], v[k]);
            if (!ok || v[3] < 0 || v[3] >= double(out.lightmaps.size())) continue;
            charts[{int(v[0]), int(v[1]), int(v[2])}] = {int(v[3]), {v[4], v[5], v[6]}, {v[7], v[8], v[9]}, {v[10], v[11], v[12]}};
        }
        if (const D3 sun = vec(at(bj, "sun")); sun.len() > 0.1 && !out.lightmaps.empty()) {   // (lit by the sun it was baked for)
            ModelLight l;
            l.kind = ModelLight::Directional;
            const D3 d = toSpatia(sun.norm());
            l.pos = v3(d * 100.0), l.target = {0, 0, 0};
            bakedSun = l;
        }
    }
    placed.push_back({&loose, M4(), -1, -1, &looseWeights, 0});
    std::vector<std::string> defNames(defs.size());
    if (auto cs = root.find("components"); cs != root.end() && cs->is_array())
        for (size_t i = 0; i < cs->size() && i < defs.size(); ++i) defNames[i] = text((*cs)[i], "name").substr(0, 64);
    size_t expanded = 0;
    std::vector<int> bindingOf = instBone;   // (an instance inside a rigged component: bound to that copy's bones)
    std::function<bool(int, const M4&, int, int, int, bool, int, bool)> place = [&](int inst, const M4& outer, int bone, int part, int depth, bool solid, int top, bool both) {
        if (depth > 16 || ++expanded > lim.maxInstances) return error = "components nested too deep or too many", false;
        const Inst& in = insts[size_t(inst)];
        if (in.hidden || in.def < 0) return true;
        solid = solid && in.collides, both = both || in.doubleSided;
        const M4 xf = outer * in.xf;
        const int b = bindingOf[size_t(inst)] >= 0 ? bindingOf[size_t(inst)] : bone;
        if (part < 0) {   // (a top-level part: by its component's name)
            const std::string& n = defNames[size_t(in.def)];
            part = out.part(n);
            if (part < 0) part = int(out.parts.size()), out.parts.push_back(n);
        }
        // its own rig: a copy of its bones for this copy of it, hanging from the bone it follows
        const Rig& rig = defRigs[size_t(in.def)];
        int offset = -1;
        if (!rig.bones.empty()) {
            if (out.bones.size() + rig.bones.size() > lim.maxBones) return error = "too many bones (at most " + std::to_string(lim.maxBones) + ")", false;
            offset = addRig(rig, xf, b);
        }
        if (top < 0) top = inst;
        placed.push_back({&defs[size_t(in.def)], xf, b, part, offset >= 0 ? &rig.weights : nullptr, std::max(offset, 0), solid, top, inst, 0.0f, both});
        if (in.detail) placed.back().reach = detailReach(defs[size_t(in.def)], xf);
        if (in.mirror) addMirrors(defs[size_t(in.def)], xf, out);
        if (in.water && out.water.size() < 64) {   // (the volume: its faces' triangles, where they are)
            const MeshData& wm = defs[size_t(in.def)];
            ModelWater w;
            w.shader = in.waterShader, w.name = in.name;
            float best = -1e30f;
            int colourFrom = -1;
            std::vector<int> t;
            for (const Face& f : wm.faces) {
                if (f.outer.size() < 3) continue;
                float y = 0;
                for (int v : f.outer)
                    if (v >= 0 && v < int(wm.verts.size())) y += v3(toSpatia(xf.point(wm.verts[size_t(v)]))).y;
                y /= float(f.outer.size());
                if (y > best) best = y, colourFrom = f.front.material >= 0 ? f.front.material : f.back.material;   // (the top's)
                t.clear();
                triangulate(wm, f, t);
                for (int v : t)
                    if (v >= 0 && v < int(wm.verts.size()) && w.tris.size() < 300000) w.tris.push_back(v3(toSpatia(xf.point(wm.verts[size_t(v)]))));
            }
            w.tris.resize(w.tris.size() / 3 * 3);
            if (!w.tris.empty()) {
                w.min = w.max = w.tris[0];
                for (const V3& p : w.tris)
                    w.min = {std::min(w.min.x, p.x), std::min(w.min.y, p.y), std::min(w.min.z, p.z)},
                    w.max = {std::max(w.max.x, p.x), std::max(w.max.y, p.y), std::max(w.max.z, p.z)};
                w.level = w.max.y;
                w.flat = w.max.y - w.min.y < 0.02f;   // (a face alone, as older files have it: the water under it)
                if (colourFrom >= 0 && colourFrom < int(out.materials.size()))
                    for (int c = 0; c < 3; ++c) w.color[c] = out.materials[size_t(colourFrom)].color[c];
                out.water.push_back(std::move(w));
            }
        }
        for (int k : kids[size_t(in.def)]) {
            bindingOf[size_t(k)] = offset >= 0 && rig.instBone[size_t(k)] >= 0 ? offset + rig.instBone[size_t(k)] : -1;
            if (!place(k, xf, b, part, depth + 1, solid, top, both)) return false;
        }
        return true;
    };
    for (size_t i = 0; i < insts.size(); ++i)
        if (insts[i].def >= 0 && insts[i].parent < 0 && !place(int(i), M4(), -1, -1, 0, true, -1, false)) return false;

    // what the materials' surfaces make (Forma's SurfaceGen: relief, layers, strewn things), once a mesh, in its own
    // coordinates: the same triangles Forma makes, wherever the file is opened (here and on the server, which walks
    // on the relief and bumps into the rocks)
    bool anySurface = false;
    for (const ModelMaterial& mm : out.materials)
        if (mm.surface.geometry() || (mm.shaderOn && forma::shaderDisplaces(mm.shader))) anySurface = true;
    std::vector<std::unique_ptr<forma::HeightImage>> heights(out.materials.size());
    std::vector<char> heightTried(out.materials.size(), 0);
    auto heightOf = [&](int i) -> const forma::HeightImage* {
        if (i < 0 || i >= int(out.materials.size()) || out.materials[size_t(i)].heightMap.empty()) return nullptr;
        if (!heightTried[size_t(i)]) {
            heightTried[size_t(i)] = 1;
            Image img;
            if (decodePng(out.materials[size_t(i)].heightMap, img) && img.w > 0 && img.h > 0) {
                // (as Forma reads it: at most 1024 across, its grey, rows from the bottom)
                const int step = std::max(1, std::max((img.w + 1023) / 1024, (img.h + 1023) / 1024));
                auto h = std::make_unique<forma::HeightImage>();
                h->w = img.w / step, h->h = img.h / step;
                h->v.resize(size_t(h->w) * size_t(h->h));
                for (int y = 0; y < h->h; ++y)
                    for (int x = 0; x < h->w; ++x) {
                        double sum = 0;
                        for (int yy = 0; yy < step; ++yy)
                            for (int xx = 0; xx < step; ++xx) {
                                const uint8_t* q = img.px(x * step + xx, (h->h - 1 - y) * step + yy);
                                sum += 0.299 * q[0] + 0.587 * q[1] + 0.114 * q[2];
                            }
                        h->v[size_t(y) * size_t(h->w) + size_t(x)] = float(sum / (step * step) / 255.0);
                    }
                heights[size_t(i)] = std::move(h);
            }
            std::vector<uint8_t>().swap(out.materials[size_t(i)].heightMap);   // (read: not needed again)
        }
        return heights[size_t(i)].get();
    };
    std::unordered_map<const MeshData*, std::unique_ptr<forma::SurfaceOut>> surfaces;
    auto surfaceOf = [&](const MeshData& m) -> const forma::SurfaceOut* {
        if (!anySurface || statsOnly) return nullptr;
        if (auto it = surfaces.find(&m); it != surfaces.end()) return it->second.get();
        std::unique_ptr<forma::SurfaceOut>& slot = surfaces[&m];
        forma::SurfaceMeshIn in;
        in.verts.reserve(m.verts.size());
        for (const D3& v : m.verts) in.verts.push_back(forma::Vec3(v.x, v.y, v.z));
        in.paint = m.paint;
        in.paintScale = m.paintScale;
        in.faces.resize(m.faces.size());
        std::unordered_set<uint64_t> loopEdges, smoothSet;
        auto pk = [](int a, int b) { return a < b ? uint64_t(uint32_t(a)) << 32 | uint32_t(b) : uint64_t(uint32_t(b)) << 32 | uint32_t(a); };
        for (const auto& [a, b] : m.smoothEdges) smoothSet.insert(pk(a, b));
        std::vector<int> t;
        for (size_t fi = 0; fi < m.faces.size(); ++fi) {
            const Face& f = m.faces[fi];
            in.faces[fi] = {forma::Vec3(f.normal.x, f.normal.y, f.normal.z), f.front.material, f.back.material};
            auto loop = [&](const std::vector<int>& L) {
                for (size_t i = 0; i < L.size(); ++i) loopEdges.insert(pk(L[i], L[(i + 1) % L.size()]));
            };
            loop(f.outer);
            for (const auto& h : f.holes) loop(h);
            if (f.hidden) continue;
            t.clear();
            triangulate(m, f, t);
            for (size_t k = 0; k + 2 < t.size(); k += 3) in.tris.push_back({{t[k], t[k + 1], t[k + 2]}, int(fi)});
        }
        in.edgeKind = [&](int a, int b) {
            const uint64_t k = pk(a, b);
            return !loopEdges.count(k) ? 0 : smoothSet.count(k) ? 1 : 2;
        };
        in.normal = [&](int v, int f) {
            const D3 n = m.normalAt(v, f, m.faces[size_t(f)].normal);
            return forma::Vec3(n.x, n.y, n.z);
        };
        forma::SurfaceMaterials sm;
        sm.spec = [&](int i) -> const forma::SurfaceSpec* {
            return i >= 0 && i < int(out.materials.size()) ? &out.materials[size_t(i)].surface : nullptr;
        };
        sm.height = heightOf;
        sm.uv = [&](int fi, bool front, int i, bool painted, const forma::Vec3& p) {
            const Face& f = m.faces[size_t(fi)];
            Side sd = front ? f.front : f.back;
            if (painted) sd = f.front, sd.uv = false;   // (a painted material lies by the default projection)
            float uv[2];
            uvOf(sd, D3{p.x, p.y, p.z}, front ? f.normal : f.normal * -1.0, i >= 0 && i < int(out.materials.size()) ? &out.materials[size_t(i)] : nullptr, uv);
            return forma::Vec2(uv[0], uv[1]);
        };
        sm.tile = [&](int i) {
            if (i < 0 || i >= int(out.materials.size())) return forma::Vec2(1, 1);
            return forma::Vec2(out.materials[size_t(i)].texWorld[0], out.materials[size_t(i)].texWorld[1]);
        };
        sm.overlay = [&](int i) { return i >= 0 && i < int(out.materials.size()) && out.materials[size_t(i)].surfaceOnly; };
        sm.displace = [&](int i) {   // (its own shader moves it: cut finely for that, as Forma cuts it)
            if (i < 0 || i >= int(out.materials.size())) return 0.0;
            const ModelMaterial& mt = out.materials[size_t(i)];
            return mt.shaderOn ? forma::shaderDisplaceDetail(mt.shader, mt.shaderProps) : 0.0;
        };
        if (!forma::surfaceNeeded(in, sm)) return nullptr;
        slot = std::make_unique<forma::SurfaceOut>();
        forma::generateSurface(in, sm, *slot);
        return slot.get();
    };

    // triangles, batched by material; the box
    // (material, part, solid, a painted layer, lightmap page, reach, mask page, the mask's colour)
    std::map<std::tuple<int, int, bool, bool, int, int, int, bool, bool>, size_t> batchOf;
    std::map<std::tuple<int, int, bool, bool, int, int, int, bool, bool>, size_t> shellOf;   // (the same, for layers over surfaces)
    bool any = false;
    D3 mn{1e300, 1e300, 1e300}, mx{-1e300, -1e300, -1e300};
    size_t tris = 0;
    for (const Placed& p : placed) {
        const forma::SurfaceOut* so = surfaceOf(*p.mesh);
        // a vertex the surface made (relief, a layer, a thing), with its side's mapping taken where it was on the face
        auto surfVertex = [&](const forma::SurfaceVertex& sv, bool flip, const Side& sd, const D3& uvNormal, const ModelMaterial* mat,
                              float cover, const forma::Color& tint, const Chart* chart) {
            const D3 local{sv.p.x, sv.p.y, sv.p.z}, rest{sv.rest.x, sv.rest.y, sv.rest.z};
            const D3 w = toSpatia(p.xf.point(local));
            const D3 nWorld = p.xf.dir(D3{sv.n.x, sv.n.y, sv.n.z}).norm();
            const D3 n = toSpatia(flip ? nWorld * -1.0 : nWorld);
            ModelVertex mv;
            mv.pos[0] = float(w.x), mv.pos[1] = float(w.y), mv.pos[2] = float(w.z);
            mv.normal[0] = float(n.x), mv.normal[1] = float(n.y), mv.normal[2] = float(n.z);
            uvOf(sd, rest, uvNormal, mat, mv.uv);
            toSpatiaUv(mv.uv);
            mv.paint = cover;
            if (chart) {
                const D3 pf = p.xf.point(rest) - chart->o;
                mv.uv2[0] = float(pf.dot(chart->u)), mv.uv2[1] = float(pf.dot(chart->v));
            }
            if (p.bone >= 0) mv.bone[0] = uint16_t(p.bone), mv.weight[0] = 1;
            mv.surf[0] = sv.layer, mv.surf[1] = sv.part, mv.surf[2] = sv.seed, mv.surf[3] = sv.height;
            mv.tint[0] = tint.r, mv.tint[1] = tint.g, mv.tint[2] = tint.b;
            return mv;
        };
        for (size_t fi = 0; fi < p.mesh->faces.size(); ++fi) {
            const Face& f = p.mesh->faces[fi];
            if (f.hidden) continue;
            if (so)
                if (auto rf = so->faceTris.find(int(fi)); rf != so->faceTris.end()) {   // (moved by its relief: its cut triangles)
                    const auto& tl = rf->second;
                    const bool twoSided = f.back.material >= 0 && f.back.material != f.front.material;
                    std::vector<int> layers;
                    for (const auto& tr : tl)
                        for (uint32_t k : tr)
                            if (k < so->paint.size())
                                for (const auto& [lm, w] : so->paint[k])
                                    if (!out.materials[size_t(lm)].surfaceOnly && std::find(layers.begin(), layers.end(), lm) == layers.end()) layers.push_back(lm);
                    std::sort(layers.begin(), layers.end());
                    tris += tl.size() * (twoSided ? 2 : 1);   // (and each painted layer's, where it is painted: below)
                    if (tris > lim.maxTriangles) return error = "too many triangles", false;
                    for (const auto& tr : tl)
                        for (uint32_t k : tr) {
                            const D3 w = toSpatia(p.xf.point(D3{so->verts[k].p.x, so->verts[k].p.y, so->verts[k].p.z}));
                            mn = {std::min(mn.x, w.x), std::min(mn.y, w.y), std::min(mn.z, w.z)};
                            mx = {std::max(mx.x, w.x), std::max(mx.y, w.y), std::max(mx.z, w.z)};
                            any = true;
                        }
                    const Chart* chart = nullptr;
                    if (!charts.empty())
                        if (auto ci = charts.find({p.root, p.inst, f.file}); ci != charts.end()) chart = &ci->second;
                    const int page = chart ? chart->page : -1;
                    const forma::Color white(1, 1, 1);
                    for (int s = 0; s < (twoSided ? 2 : 1); ++s) {
                        const Side& sd = s == 0 ? f.front : f.back;
                        auto [it, fresh] = batchOf.try_emplace({sd.material, p.part, p.solid, false, page, int(p.reach), -1, false, p.both}, out.batches.size());
                        if (fresh) {
                            out.batches.emplace_back();
                            ModelBatch& nb = out.batches.back();
                            nb.material = sd.material, nb.part = p.part, nb.solid = p.solid, nb.lightmap = page, nb.farCut = p.reach, nb.doubleSided = p.both;
                        }
                        ModelBatch& batch = out.batches[it->second];
                        const ModelMaterial* mat = sd.material >= 0 ? &out.materials[size_t(sd.material)] : nullptr;
                        for (const auto& tr : tl)
                            for (int c = 0; c < 3; ++c) {
                                const forma::SurfaceVertex& sv = so->verts[tr[size_t(s == 0 ? c : 2 - c)]];
                                batch.indices.push_back(uint32_t(batch.verts.size()));
                                batch.verts.push_back(surfVertex(sv, s != 0, sd, s == 0 ? f.normal : f.normal * -1.0, mat, 1, white, chart));
                            }
                    }
                    for (int L : layers) {
                        Side ls = f.front;
                        ls.uv = false, ls.material = L;
                        const ModelMaterial* mat = &out.materials[size_t(L)];
                        auto [it, fresh] = batchOf.try_emplace({L, p.part, p.solid, true, page, int(p.reach), -1, false, p.both}, out.batches.size());
                        if (fresh) {
                            out.batches.emplace_back();
                            ModelBatch& nb = out.batches.back();
                            nb.material = L, nb.part = p.part, nb.solid = p.solid, nb.layer = true, nb.lightmap = page, nb.farCut = p.reach, nb.doubleSided = p.both;
                        }
                        ModelBatch& batch = out.batches[it->second];
                        for (const auto& tr : tl) {
                            float a[3];
                            for (int c = 0; c < 3; ++c) a[c] = tr[size_t(c)] < so->paint.size() ? layerAlpha(so->paint[tr[size_t(c)]], L) : 0.0f;
                            if (a[0] <= 0 && a[1] <= 0 && a[2] <= 0) continue;
                            if (++tris > lim.maxTriangles) return error = "too many triangles", false;
                            for (int c = 0; c < 3; ++c) {
                                batch.indices.push_back(uint32_t(batch.verts.size()));
                                batch.verts.push_back(surfVertex(so->verts[tr[size_t(c)]], false, ls, f.normal, mat, a[c], white, chart));
                            }
                        }
                    }
                    continue;
                }
            std::vector<int> t;
            triangulate(*p.mesh, f, t);
            const bool twoSided = f.back.material >= 0 && f.back.material != f.front.material;
            // its painted layers (Forma's Material Brush): the materials painted on its corners, each a layer over it
            std::vector<int> layers;
            if (!p.mesh->paint.empty())
                for (int i : t)
                    for (const auto& [lm, w] : p.mesh->paint[size_t(i)])
                        if (!out.materials[size_t(lm)].surfaceOnly && std::find(layers.begin(), layers.end(), lm) == layers.end()) layers.push_back(lm);
            std::sort(layers.begin(), layers.end());
            tris += t.size() / 3 * ((twoSided ? 2 : 1) + layers.size());
            if (tris > lim.maxTriangles) return error = "too many triangles", false;
            for (int i : t) {
                const D3 w = toSpatia(p.xf.point(p.mesh->verts[size_t(i)]));
                mn = {std::min(mn.x, w.x), std::min(mn.y, w.y), std::min(mn.z, w.z)};
                mx = {std::max(mx.x, w.x), std::max(mx.y, w.y), std::max(mx.z, w.z)};
                any = true;
            }
            if (statsOnly) continue;
            // its baked shadows' chart (both sides show it)
            const Chart* chart = nullptr;
            if (!charts.empty())
                if (auto ci = charts.find({p.root, p.inst, f.file}); ci != charts.end()) chart = &ci->second;
            const int page = chart ? chart->page : -1;
            // a corner's vertex, on a side (0 front, 1 back), with its material's mapping; a layer's cover (else 1)
            auto vertex = [&](int vi, int s, const Side& sd, const ModelMaterial* mat, float cover) {
                const D3 local = p.mesh->verts[size_t(vi)];
                const D3 w = toSpatia(p.xf.point(local));
                const D3 nLocal = p.mesh->normalAt(vi, int(fi), f.normal);   // (smoothed across soft and smooth edges)
                const D3 nWorld = p.xf.dir(nLocal).norm();
                const D3 n = toSpatia(s == 0 ? nWorld : nWorld * -1.0);
                ModelVertex mv;
                mv.pos[0] = float(w.x), mv.pos[1] = float(w.y), mv.pos[2] = float(w.z);
                mv.normal[0] = float(n.x), mv.normal[1] = float(n.y), mv.normal[2] = float(n.z);
                const D3 fn = p.xf.dir(f.normal).norm();
                uvOf(sd, local, s == 0 ? f.normal : f.normal * -1.0, mat, mv.uv);   // (in its mesh's own coordinates, as Forma lays it)
                toSpatiaUv(mv.uv);
                mv.paint = cover;
                if (chart) {   // (where it is on its lightmap: in Forma's coordinates, as baked)
                    const D3 pf = p.xf.point(local) - chart->o;
                    mv.uv2[0] = float(pf.dot(chart->u)), mv.uv2[1] = float(pf.dot(chart->v));
                }
                bool skinned = false;
                if (p.weights && size_t(vi) < p.weights->size())
                    for (int q = 0; q < 4; ++q) {
                        const auto& [b, x] = (*p.weights)[size_t(vi)][size_t(q)];
                        if (b >= 0) mv.bone[q] = uint16_t(p.boneOffset + b), mv.weight[q] = x, skinned = true;
                    }
                if (!skinned && p.bone >= 0) mv.bone[0] = uint16_t(p.bone), mv.weight[0] = 1;
                return mv;
            };
            auto batchFor = [&](int material, bool layer, int maskPage = -1, bool colour = false) -> ModelBatch& {
                auto [it, fresh] = batchOf.try_emplace({material, p.part, p.solid, layer, page, int(p.reach), maskPage, colour, p.both}, out.batches.size());
                if (fresh) {
                    out.batches.emplace_back();
                    ModelBatch& nb = out.batches.back();
                    nb.material = material, nb.part = p.part, nb.solid = p.solid, nb.layer = layer, nb.lightmap = page, nb.farCut = p.reach, nb.doubleSided = p.both;
                    nb.maskPage = maskPage, nb.maskColour = colour;
                }
                return out.batches[it->second];
            };
            for (int s = 0; s < (twoSided ? 2 : 1); ++s) {
                const Side& sd = s == 0 ? f.front : f.back;
                ModelBatch& batch = batchFor(sd.material, false);
                const ModelMaterial* mat = sd.material >= 0 ? &out.materials[size_t(sd.material)] : nullptr;
                for (size_t k = 0; k + 2 < t.size(); k += 3)
                    for (int c = 0; c < 3; ++c) {
                        const int vi = t[k + size_t(s == 0 ? c : 2 - c)];   // (the back: wound the other way)
                        batch.indices.push_back(uint32_t(batch.verts.size()));
                        batch.verts.push_back(vertex(vi, s, sd, mat, 1));
                    }
            }
            for (int L : layers) {   // (on its front, by the default projection: as Forma lays a painted texture)
                Side ls = f.front;
                ls.uv = false, ls.material = L;
                const ModelMaterial* mat = &out.materials[size_t(L)];
                ModelBatch* batch = nullptr;
                for (size_t k = 0; k + 2 < t.size(); k += 3) {
                    float a[3];
                    for (int c = 0; c < 3; ++c) a[c] = layerAlpha(p.mesh->paint[size_t(t[k + size_t(c)])], L);
                    if (a[0] <= 0 && a[1] <= 0 && a[2] <= 0) continue;
                    if (!batch) batch = &batchFor(L, true);
                    for (int c = 0; c < 3; ++c) {
                        batch->indices.push_back(uint32_t(batch->verts.size()));
                        batch->verts.push_back(vertex(t[k + size_t(c)], 0, ls, mat, a[c]));
                    }
                }
            }
            // the paint on its mask (the Material Brush's now): its layers over its front, by the default projection
            if (f.mask) {
                const size_t added = appendMaskLayers(
                    out, *f.mask, t.size() - t.size() % 3,
                    [&](size_t k) {
                        const D3& q = p.mesh->verts[size_t(t[k])];
                        return forma::Vec3(q.x, q.y, q.z);
                    },
                    [&](size_t k, int L) {
                        Side ls = f.front;
                        ls.uv = false, ls.material = L;
                        return vertex(t[k], 0, ls, L >= 0 ? &out.materials[size_t(L)] : nullptr, 1);
                    },
                    [&](int L, int maskPage, bool colour) -> ModelBatch& { return batchFor(L, true, maskPage, colour); });
                if ((tris += added) > lim.maxTriangles) return error = "too many triangles", false;
            }
        }
        // the layers and things the surface made: seen (layers, tufts) or solid too (rocks, pebbles)
        if (so)
            for (const forma::SurfacePiece& pc : so->pieces) {
                if (pc.face < 0 || pc.face >= int(p.mesh->faces.size()) || pc.material < 0 || pc.material >= int(out.materials.size())) continue;
                const Face& f = p.mesh->faces[size_t(pc.face)];
                if (f.hidden) continue;
                tris += pc.tris.size() / 3;
                if (tris > lim.maxTriangles) return error = "too many triangles", false;
                Side sd = pc.front ? f.front : f.back;
                if (pc.painted) sd = f.front, sd.uv = false;
                sd.material = pc.material;
                const D3 uvN = pc.front ? f.normal : f.normal * -1.0;
                const bool solid = p.solid && pc.solid;
                const bool shell = pc.kind == forma::SurfacePiece::Layers || pc.cards;   // (grass cards: only seen, no shadow)
                const Chart* chart = nullptr;
                if (!charts.empty())
                    if (auto ci = charts.find({p.root, p.inst, f.file}); ci != charts.end()) chart = &ci->second;
                const int page = chart ? chart->page : -1;
                auto& keyed = shell ? shellOf : batchOf;
                // (detail: grass and layers seen to kGrassReach, strewn things to kThingsReach)
                const float reach = pc.kind == forma::SurfacePiece::Things && !pc.cards ? kThingsReach : kGrassReach;
                auto [it, fresh] = keyed.try_emplace({pc.material, p.part, solid, false, page, int(reach), -1, false, p.both}, out.batches.size());
                if (fresh) {
                    out.batches.emplace_back();
                    ModelBatch& nb = out.batches.back();
                    nb.material = pc.material, nb.part = p.part, nb.solid = solid, nb.lightmap = page, nb.shell = shell, nb.farCut = reach;
                }
                ModelBatch& batch = out.batches[it->second];
                const ModelMaterial* mat = &out.materials[size_t(pc.material)];
                if (pc.cards) {   // (a card's two triangles share their diagonal: four vertices, not six)
                    for (size_t k = 0; k + 5 < pc.tris.size(); k += 6) {
                        const uint32_t base = uint32_t(batch.verts.size());
                        for (const size_t c : {k, k + 1, k + 2, k + 5})
                            batch.verts.push_back(surfVertex(pc.tris[c], false, sd, uvN, mat, pc.tris[c].cover, pc.tint, chart));
                        for (const uint32_t c : {0u, 1u, 2u, 0u, 2u, 3u}) batch.indices.push_back(base + c);
                    }
                    continue;
                }
                for (const forma::SurfaceVertex& sv : pc.tris) {
                    batch.indices.push_back(uint32_t(batch.verts.size()));
                    batch.verts.push_back(surfVertex(sv, false, sd, uvN, mat, sv.cover, pc.tint, chart));
                }
            }
    }
    out.stats.triangles = uint32_t(tris);
    out.stats.bones = uint32_t(out.bones.size());
    if (any) {
        out.min = v3(mn), out.max = v3(mx);
        out.stats.size = {float(mx.x - mn.x), float(mx.y - mn.y), float(mx.z - mn.z)};
        out.stats.lo = {float(mn.x), float(mn.y), float(mn.z)};
    }

    // lights (levels)
    if (auto os = root.find("objects"); os != root.end() && os->is_array())
        for (const json& oj : *os) {
            if (!oj.is_object() || out.lights.size() >= 256) continue;
            const std::string kind = text(oj, "kind");
            if (kind == "spawn") {   // (where players come in: facing its target, level)
                if (out.spawns.size() >= 256) continue;
                ModelSpawn sp;
                const D3 p = toSpatia(vec(at(oj, "pos"))), t = oj.contains("target") ? toSpatia(vec(at(oj, "target"))) : p;
                if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) continue;
                sp.pos = v3(p);
                const double dx = t.x - p.x, dz = t.z - p.z;
                sp.yaw = dx * dx + dz * dz > 1e-12 ? float(std::atan2(-dx, -dz)) : 0.0f;
                out.spawns.push_back(sp);
                continue;
            }
            if (kind == "camera" || flag(oj, "hidden") || (oj.contains("enabled") && !flag(oj, "enabled"))) continue;
            ModelLight l;
            l.kind = kind == "spot" ? ModelLight::Spot : kind == "directional" ? ModelLight::Directional : ModelLight::Point;
            l.pos = v3(toSpatia(vec(at(oj, "pos"))));
            l.target = v3(toSpatia(vec(at(oj, "target"))));
            if (auto c = oj.find("color"); c != oj.end() && c->is_array() && c->size() >= 3)
                for (size_t i = 0; i < 3; ++i) {
                    double v;
                    if (num((*c)[i], v)) l.color[i] = float(v);
                }
            l.intensity = float(dbl(oj, "intensity", 3));
            l.range = float(dbl(oj, "range", 15));
            l.cone = float(dbl(oj, "coneAngle", 50));
            l.softness = float(std::clamp(dbl(oj, "softness", 0.3), 0.0, 1.0));
            out.lights.push_back(l);
        }
    if (bakedSun) out.lights.push_back(*bakedSun);   // (last: the sun the shadows were baked for is the level's)
    if (const json& st = at(at(root, "view"), "style"); st.is_object() && !st.empty()) {   // its sun and sky, as Forma shows them
        out.sky.set = true;
        if (const json& on = at(st, "sun"); on.is_boolean()) out.sky.sun = on.get<bool>();
        out.sky.azimuth = float(std::clamp(dbl(st, "sunAzimuth", 207), -720.0, 720.0));
        out.sky.altitude = float(std::clamp(dbl(st, "sunAltitude", 48), -90.0, 90.0));
        out.sky.intensity = float(std::clamp(dbl(st, "sunIntensity", 1), 0.0, 10.0));
        auto colour = [&](const char* key, float* c) {
            if (auto j = st.find(key); j != st.end() && j->is_array() && j->size() >= 3)
                for (size_t i = 0; i < 3; ++i) {
                    double v;
                    if (num((*j)[i], v)) c[i] = float(std::clamp(v, 0.0, 1.0));
                }
        };
        colour("skyColor", out.sky.sky);
        // (the sky's former default, 166 205 236, kept by the file: today's default, as Forma reads it)
        if (std::fabs(out.sky.sky[0] * 255 - 166) < 0.6f && std::fabs(out.sky.sky[1] * 255 - 205) < 0.6f && std::fabs(out.sky.sky[2] * 255 - 236) < 0.6f)
            out.sky.sky[0] = 98 / 255.f, out.sky.sky[1] = 160 / 255.f, out.sky.sky[2] = 232 / 255.f;
        colour("groundColor", out.sky.ground);
        auto flag = [&](const char* key, bool& v) {
            if (const json& b = at(st, key); b.is_boolean()) v = b.get<bool>();
        };
        flag("sky", out.sky.showSky), flag("ground", out.sky.showGround), flag("ambientOcclusion", out.sky.ambientOcclusion);
        flag("cinematic", out.sky.cinematic), flag("backfaceCulling", out.sky.backfaceCulling);
        flag("colors", out.sky.colors), flag("textures", out.sky.textures), flag("shaders", out.sky.shaders);
        out.sky.lightRays = float(std::clamp(dbl(st, "lightRays", 0.5), 0.0, 1.0));
    }
    // an avatar's menu and wiring, kept in the file (the same keys as a package's avatar.json)
    if (const json& av = at(root, "avatar"); av.is_object() && !statsOnly) applyAvatarJson(av.dump(), {}, out);
    if (!statsOnly) findVisemes(out);
    out.format = "forma";
    if (statsOnly) out.materials.clear();
    return true;
}

Model loadDefaultAvatar(const std::string& assetsDir) {
    Model m;
    std::string err;
    std::vector<uint8_t> bytes;
    bool ok = false;
    for (const char* f : {"/avatars/default.avatar", "/avatars/default.forma"})
        if (!ok && !assetsDir.empty() && readFileBytes(assetsDir + f, bytes)) m = Model(), ok = loadModel(bytes, m, err);
    if (!ok) m = Model(), loadModel(defaultAvatarForma(), m, err);
    m.stats.size.y = std::max(m.stats.size.y, m.max.y);
    return m;
}

bool readFileBytes(const std::string& path, std::vector<uint8_t>& out, size_t maxBytes) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamoff n = f.tellg();
    if (n < 0 || size_t(n) > maxBytes) return false;
    out.resize(size_t(n));
    f.seekg(0);
    return bool(f.read(reinterpret_cast<char*>(out.data()), n)) || n == 0;
}

bool writeFileBytes(const std::string& path, const std::vector<uint8_t>& data) {
    const std::string tmp = path + ".part";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f || !f.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()))) return false;
    }
    return replaceFile(tmp, path);
}

bool replaceFile(const std::string& from, const std::string& to) {
#ifdef _WIN32
    auto wide = [](const std::string& u) {
        std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, u.c_str(), -1, nullptr, 0)), L'\0');
        if (!w.empty()) MultiByteToWideChar(CP_UTF8, 0, u.c_str(), -1, w.data(), int(w.size())), w.pop_back();
        return w;
    };
    return MoveFileExW(wide(from).c_str(), wide(to).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED) != 0;
#else
    return std::rename(from.c_str(), to.c_str()) == 0;
#endif
}

// ---- the default avatar ----
namespace {
// a box as a Forma mesh (Z up): centre c, size s; faces wound outward, with their edges
json boxMesh(D3 c, D3 s, int material) {
    json verts = json::array(), edges = json::array(), faces = json::array();
    for (int i = 0; i < 8; ++i)
        verts.push_back({c.x + ((i & 1) ? 0.5 : -0.5) * s.x, c.y + ((i & 2) ? 0.5 : -0.5) * s.y, c.z + ((i & 4) ? 0.5 : -0.5) * s.z});
    const int F[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}};
    const double N[6][3] = {{0, 0, -1}, {0, 0, 1}, {0, -1, 0}, {0, 1, 0}, {-1, 0, 0}, {1, 0, 0}};
    std::set<std::pair<int, int>> seen;
    for (int f = 0; f < 6; ++f) {
        faces.push_back({{"outer", {F[f][0], F[f][1], F[f][2], F[f][3]}},
                         {"normal", {N[f][0], N[f][1], N[f][2]}},
                         {"front", {{"material", material}}},
                         {"back", {{"material", -1}}}});
        for (int k = 0; k < 4; ++k) {
            int a = F[f][k], b = F[f][(k + 1) % 4];
            if (a > b) std::swap(a, b);
            if (seen.insert({a, b}).second) edges.push_back({{"v", {a, b}}});
        }
    }
    return {{"vertices", verts}, {"edges", edges}, {"faces", faces}};
}
} // namespace

std::vector<uint8_t> defaultAvatarForma() {
    // In Forma's coordinates (Z up): the avatar looks along +Y (Spatia's ahead, -Z), its head 1.6 m up, its hands
    // before its chest. Each hand's bone runs from the wrist ahead; the head's up through it.
    json root = {{"format", "Forma"}, {"version", 1}, {"units", "meter"}, {"up", "Z"}};
    root["materials"] = json::array({
        {{"name", "Shell"}, {"color", {0.86, 0.88, 0.93, 1.0}}, {"opacity", 1.0}},
        {{"name", "Visor"}, {"color", {0.10, 0.62, 0.95, 1.0}}, {"opacity", 1.0}, {"emission", {0.05, 0.35, 0.6, 1.0}}},
    });
    root["vertices"] = json::array();
    root["edges"] = json::array();
    root["faces"] = json::array();
    json comps = json::array(), insts = json::array();
    auto part = [&](const char* name, std::vector<json> meshes, D3 at) {
        json c = {{"name", name}, {"uid", std::string("spatia-default-") + name}, {"vertices", json::array()}, {"edges", json::array()},
                  {"faces", json::array()}};
        // the meshes put together (vertex numbers moved on)
        for (json& m : meshes) {
            const int base = int(c["vertices"].size());
            for (auto& v : m["vertices"]) c["vertices"].push_back(v);
            for (auto& e : m["edges"]) c["edges"].push_back({{"v", {e["v"][0].get<int>() + base, e["v"][1].get<int>() + base}}});
            for (auto& f : m["faces"]) {
                json g = f;
                for (auto& i : g["outer"]) i = i.get<int>() + base;
                c["faces"].push_back(g);
            }
        }
        comps.push_back(c);
        json xf = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, at.x, at.y, at.z, 1};
        insts.push_back({{"component", int(comps.size()) - 1}, {"transform", xf}});
    };
    // (each part about its own origin: placed where its bone is)
    part("head", {boxMesh({0, 0, 0}, {0.20, 0.22, 0.24}, 0), boxMesh({0, 0.105, 0.02}, {0.16, 0.03, 0.07}, 1)}, {0, 0, 1.6});
    part("hand.L", {boxMesh({0, 0.02, 0}, {0.05, 0.12, 0.09}, 0), boxMesh({0.03, 0.0, 0.03}, {0.02, 0.05, 0.02}, 1)}, {-0.22, 0.30, 1.2});
    part("hand.R", {boxMesh({0, 0.02, 0}, {0.05, 0.12, 0.09}, 0), boxMesh({-0.03, 0.0, 0.03}, {0.02, 0.05, 0.02}, 1)}, {0.22, 0.30, 1.2});
    root["components"] = comps;
    root["instances"] = insts;
    root["skeleton"] = {
        {"bones",
         json::array({{{"name", "head"}, {"head", {0, 0, 1.48}}, {"tail", {0, 0, 1.72}}},
                      {{"name", "hand.L"}, {"head", {-0.22, 0.24, 1.2}}, {"tail", {-0.22, 0.38, 1.2}}},
                      {{"name", "hand.R"}, {"head", {0.22, 0.24, 1.2}}, {"tail", {0.22, 0.38, 1.2}}}})},
        {"bindings", json::array({{{"instance", 0}, {"bone", 0}}, {{"instance", 1}, {"bone", 1}}, {{"instance", 2}, {"bone", 2}}})},
    };
    root["view"] = json::object();
    const std::string s = root.dump();
    return std::vector<uint8_t>(s.begin(), s.end());
}

// One of Forma's materials whole, as Animus has it (Forma's NativeFormat's materialFromJson, without Qt): what
// Animus' renderer draws a Forma level with (client/level_renderer), so that it looks as it does in Forma. Its
// pictures' bytes are only kept (decoded when drawn, by stb_image: a bad picture is none); revision tells the
// renderer's cache one picture from another.
forma::Material readFormaMaterial(const json& o) {
    static std::atomic<uint64_t> revisions{1};
    forma::Material m;
    if (!o.is_object()) return m;
    m.name = text(o, "name");
    if (auto c = o.find("color"); c != o.end() && c->is_array() && c->size() >= 3) {
        float v4[4] = {1, 1, 1, 1};
        for (size_t i = 0; i < std::min<size_t>(4, c->size()); ++i) {
            double v;
            if (num((*c)[i], v)) v4[i] = float(std::clamp(v, 0.0, 1.0));
        }
        m.color = forma::Color(v4[0], v4[1], v4[2], v4[3]);
    }
    m.opacity = float(std::clamp(dbl(o, "opacity", 1), 0.0, 1.0));
    auto picture = [&](const json& t, forma::Texture& out) {
        if (!t.is_object()) return;
        std::vector<uint8_t> bytes = base64(text(t, "data"));
        if (bytes.empty() || bytes.size() > (64u << 20)) return;
        out.data = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
        const std::string mime = text(t, "mime");
        out.mime = mime.empty() ? "image/png" : mime;
        out.worldWidth = std::clamp(dbl(t, "width", 1), 1e-4, 1e5), out.worldHeight = std::clamp(dbl(t, "height", 1), 1e-4, 1e5);
        out.revision = revisions++;
    };
    picture(at(o, "texture"), m.texture);
    m.pbr = flag(o, "pbr");
    m.baseStrength = float(std::clamp(dbl(o, "baseStrength", 1), 0.0, 1.0));
    if (auto e = o.find("emission"); e != o.end() && e->is_array() && e->size() >= 3) {
        float v4[4] = {0, 0, 0, 1};
        for (size_t i = 0; i < std::min<size_t>(4, e->size()); ++i) {
            double v;
            if (num((*e)[i], v)) v4[i] = float(std::clamp(v, 0.0, 1000.0));
        }
        m.emission = forma::Color(v4[0], v4[1], v4[2], v4[3]);
    }
    m.flipNormalY = flag(o, "flipNormalY");
    m.blend = flag(o, "blend");
    if (const json& maps = at(o, "maps"); maps.is_object())
        for (int i = 0; i < forma::MapSlotCount; ++i) {
            const json& mj = at(maps, forma::mapSlotKey(forma::MapSlot(i)));
            if (!mj.is_object()) continue;
            m.maps[size_t(i)].strength = float(std::clamp(dbl(mj, "strength", m.maps[size_t(i)].strength), 0.0, 100.0));
            picture(at(mj, "texture"), m.maps[size_t(i)].tex);
        }
    m.shader = text(o, "shader");
    if (m.shader.size() > (1u << 20)) m.shader.clear();
    m.shaderOn = !m.shader.empty() && flag(o, "shaderOn");
    if (const json& p = at(o, "shaderProps"); p.is_object())
        for (auto& [k, v] : p.items()) {
            std::array<float, 4> a{0, 0, 0, 0};
            if (v.is_array())
                for (size_t i = 0; i < std::min<size_t>(4, v.size()); ++i) {
                    double x;
                    if (num(v[i], x)) a[i] = float(x);
                }
            if (m.shaderProps.size() < 64) m.shaderProps[k] = a;
        }
    m.surface = readSurface(at(o, "surface"));
    m.cutout = flag(o, "cutout");
    m.foliage = flag(o, "foliage");
    m.surfaceOnly = flag(o, "surfaceOnly");
    return m;
}

} // namespace spatia
