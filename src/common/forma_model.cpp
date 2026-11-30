#include "common/model.hpp"
#ifdef _WIN32
#include <windows.h>
#endif
#include <mapbox/earcut.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <functional>
#include <set>

namespace spatia {

using json = nlohmann::json;

namespace {

// ---- small double maths, in Forma's own coordinates (Z up) until the end ----
struct D3 {
    double x = 0, y = 0, z = 0;
    D3 operator+(const D3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    D3 operator-(const D3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    D3 operator*(double s) const { return {x * s, y * s, z * s}; }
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

std::vector<uint8_t> base64(const std::string& s) {
    static int8_t T[256];
    static bool made = false;
    if (!made) {
        std::fill(T, T + 256, int8_t(-1));
        const char* A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i) T[uint8_t(A[i])] = int8_t(i);
        made = true;
    }
    std::vector<uint8_t> out;
    out.reserve(s.size() * 3 / 4);
    uint32_t acc = 0;
    int bits = 0;
    for (unsigned char c : s) {
        if (T[c] < 0) continue;
        acc = acc << 6 | uint32_t(T[c]);
        bits += 6;
        if (bits >= 8) bits -= 8, out.push_back(uint8_t(acc >> bits & 0xFF));
    }
    return out;
}

struct Side {
    int material = -1;
    bool uv = false;
    D3 origin, u, v;
};
Side side(const json& o, int materials) {
    Side s;
    if (!o.is_object()) return s;
    s.material = integer(o, "material", -1);
    if (s.material < 0 || s.material >= materials) s.material = -1;
    auto it = o.find("uv");
    if (it != o.end() && it->is_object()) s.uv = true, s.origin = vec(at((*it), "origin")), s.u = vec(at((*it), "u")), s.v = vec(at((*it), "v"));
    return s;
}

struct Face {
    std::vector<int> outer;
    std::vector<std::vector<int>> holes;
    D3 normal;
    bool hidden = false;
    Side front, back;
};
struct MeshData {
    std::vector<D3> verts;
    std::vector<Face> faces;
};

bool readMesh(const json& o, MeshData& m, int materials, const ModelLimits& lim, size_t& vertsSoFar, std::string& error) {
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
    for (const json& fj : *fs) {
        if (!fj.is_object()) continue;
        Face f;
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
        m.faces.push_back(std::move(f));
    }
    return true;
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

void uvOf(const Side& s, const D3& p, const D3& n, const ModelMaterial* mat, float out[2]) {
    if (s.uv) {
        const D3 d = p - s.origin;
        out[0] = float(d.dot(s.u)), out[1] = float(d.dot(s.v));
        return;
    }
    // the default world-aligned projection: along the side's normal, a tile its texture's real size
    const D3 ref = std::fabs(n.z) < 0.9 ? D3{0, 0, 1} : D3{0, 1, 0};
    D3 v = (ref - n * ref.dot(n)).norm();
    D3 u = v.cross(n).norm();
    const double tw = mat ? std::max(1e-6f, mat->texWorld[0]) : 1, th = mat ? std::max(1e-6f, mat->texWorld[1]) : 1;
    out[0] = float(p.dot(u) / tw), out[1] = float(p.dot(v) / th);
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
    if (auto e = o.find("emission"); e != o.end() && e->is_array())
        for (size_t i = 0; i < std::min<size_t>(4, e->size()); ++i) {
            double v;
            if (num((*e)[i], v)) mt.emission[i] = float(std::max(0.0, v));
        }
    if (auto t = o.find("texture"); t != o.end() && t->is_object()) {
        mt.texture = base64(text(*t, "data"));
        mt.texWorld[0] = float(dbl(*t, "width", 1)), mt.texWorld[1] = float(dbl(*t, "height", 1));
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

bool loadForma(const std::vector<uint8_t>& bytes, Model& out, std::string& error, const ModelLimits& lim, bool statsOnly) {
    out = Model();
    if (bytes.size() > lim.maxBytes) return error = "the file is too big", false;
    json root = json::parse(bytes.begin(), bytes.end(), nullptr, false);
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
    if (!readMesh(root, loose, nmat, lim, vertsSoFar, error)) return false;
    std::vector<MeshData> defs;
    if (auto cs = root.find("components"); cs != root.end() && cs->is_array()) {
        if (cs->size() > lim.maxInstances) return error = "too many components", false;
        defs.resize(cs->size());
        for (size_t i = 0; i < cs->size(); ++i)
            if ((*cs)[i].is_object() && !readMesh((*cs)[i], defs[i], nmat, lim, vertsSoFar, error)) return false;
    }
    struct Inst {
        int def = -1, parent = -1;
        M4 xf;
        bool hidden = false;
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
                in.hidden = flag(ij, "hidden");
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
    };
    std::vector<Placed> placed;
    placed.push_back({&loose, M4(), -1, -1, &looseWeights, 0});
    std::vector<std::string> defNames(defs.size());
    if (auto cs = root.find("components"); cs != root.end() && cs->is_array())
        for (size_t i = 0; i < cs->size() && i < defs.size(); ++i) defNames[i] = text((*cs)[i], "name").substr(0, 64);
    size_t expanded = 0;
    std::vector<int> bindingOf = instBone;   // (an instance inside a rigged component: bound to that copy's bones)
    std::function<bool(int, const M4&, int, int, int)> place = [&](int inst, const M4& outer, int bone, int part, int depth) {
        if (depth > 16 || ++expanded > lim.maxInstances) return error = "components nested too deep or too many", false;
        const Inst& in = insts[size_t(inst)];
        if (in.hidden || in.def < 0) return true;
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
        placed.push_back({&defs[size_t(in.def)], xf, b, part, offset >= 0 ? &rig.weights : nullptr, std::max(offset, 0)});
        for (int k : kids[size_t(in.def)]) {
            bindingOf[size_t(k)] = offset >= 0 && rig.instBone[size_t(k)] >= 0 ? offset + rig.instBone[size_t(k)] : -1;
            if (!place(k, xf, b, part, depth + 1)) return false;
        }
        return true;
    };
    for (size_t i = 0; i < insts.size(); ++i)
        if (insts[i].def >= 0 && insts[i].parent < 0 && !place(int(i), M4(), -1, -1, 0)) return false;

    // triangles, batched by material; the box
    std::map<std::pair<int, int>, size_t> batchOf;   // (material, part)
    bool any = false;
    D3 mn{1e300, 1e300, 1e300}, mx{-1e300, -1e300, -1e300};
    size_t tris = 0;
    for (const Placed& p : placed) {
        for (const Face& f : p.mesh->faces) {
            if (f.hidden) continue;
            std::vector<int> t;
            triangulate(*p.mesh, f, t);
            const bool twoSided = f.back.material >= 0 && f.back.material != f.front.material;
            tris += t.size() / 3 * (twoSided ? 2 : 1);
            if (tris > lim.maxTriangles) return error = "too many triangles", false;
            for (int i : t) {
                const D3 w = toSpatia(p.xf.point(p.mesh->verts[size_t(i)]));
                mn = {std::min(mn.x, w.x), std::min(mn.y, w.y), std::min(mn.z, w.z)};
                mx = {std::max(mx.x, w.x), std::max(mx.y, w.y), std::max(mx.z, w.z)};
                any = true;
            }
            if (statsOnly) continue;
            const D3 nf = toSpatia(p.xf.dir(f.normal).norm());
            for (int s = 0; s < (twoSided ? 2 : 1); ++s) {
                const Side& sd = s == 0 ? f.front : f.back;
                auto [it, fresh] = batchOf.try_emplace({sd.material, p.part}, out.batches.size());
                if (fresh) {
                    out.batches.emplace_back();
                    out.batches.back().material = sd.material, out.batches.back().part = p.part;
                }
                ModelBatch& batch = out.batches[it->second];
                const ModelMaterial* mat = sd.material >= 0 ? &out.materials[size_t(sd.material)] : nullptr;
                for (size_t k = 0; k + 2 < t.size(); k += 3)
                    for (int c = 0; c < 3; ++c) {
                        const int vi = t[k + size_t(s == 0 ? c : 2 - c)];   // (the back: wound the other way)
                        const D3 local = p.mesh->verts[size_t(vi)];
                        const D3 w = toSpatia(p.xf.point(local));
                        const D3 n = s == 0 ? nf : nf * -1.0;
                        ModelVertex mv;
                        mv.pos[0] = float(w.x), mv.pos[1] = float(w.y), mv.pos[2] = float(w.z);
                        mv.normal[0] = float(n.x), mv.normal[1] = float(n.y), mv.normal[2] = float(n.z);
                        uvOf(sd, p.xf.point(local), s == 0 ? p.xf.dir(f.normal).norm() : p.xf.dir(f.normal).norm() * -1.0, mat, mv.uv);
                        bool skinned = false;
                        if (p.weights && size_t(vi) < p.weights->size())
                            for (int q = 0; q < 4; ++q) {
                                const auto& [b, x] = (*p.weights)[size_t(vi)][size_t(q)];
                                if (b >= 0) mv.bone[q] = uint16_t(p.boneOffset + b), mv.weight[q] = x, skinned = true;
                            }
                        if (!skinned && p.bone >= 0) mv.bone[0] = uint16_t(p.bone), mv.weight[0] = 1;
                        batch.indices.push_back(uint32_t(batch.verts.size()));
                        batch.verts.push_back(mv);
                    }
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
            out.lights.push_back(l);
        }
    // an avatar's menu and wiring, kept in the file (the same keys as a package's avatar.json)
    if (const json& av = at(root, "avatar"); av.is_object() && !statsOnly) applyAvatarJson(av.dump(), {}, out);
    if (!statsOnly) findVisemes(out);
    out.format = "forma";
    if (statsOnly) out.materials.clear();
    return true;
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

} // namespace spatia
