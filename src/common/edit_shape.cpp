#include "common/edit_shape.hpp"
#include "core/Solids.h"
#include <algorithm>
#include <cmath>

namespace spatia {

using animus::Id;
using animus::Mesh;
using animus::Vec3;

double throughDepth(const Mesh& m, Id f) {
    if (f < 0 || size_t(f) >= m.faces.size() || !m.faces[size_t(f)].alive || !m.solidBehind(f)) return 0;
    const Vec3 n = m.faces[size_t(f)].normal, from = m.faceInteriorPoint(f);
    double near = 1e18;
    bool flat = false;
    for (Id g = 0; g < Id(m.faces.size()); ++g) {   // (the first face met going in)
        const animus::Face& G = m.faces[size_t(g)];
        if (!G.alive || g == f) continue;
        const double along = G.normal.dot(n);
        if (std::fabs(along) < 1e-9) continue;
        const double s = (m.facePlane(g).d - G.normal.dot(from)) / along;   // (how far out along n)
        if (s > -1e-5 || -s >= near || !m.pointInFace(g, from + n * s, true)) continue;
        near = -s, flat = along < -1 + 1e-6;
    }
    return flat ? near : 0;
}

namespace {
// what face f sweeps going in by `deep`, taken out of the solid; false: it can't be worked out
bool cutOut(const Mesh& was, Id f, double deep, bool through, Mesh& cut) {
    Vec3 lo, hi;
    bool any = false;
    was.bounds(lo, hi, any);
    const animus::Face& F = was.faces[size_t(f)];
    const double out = 1e-3 * std::max(0.01, (hi - lo).length());   // (the cutter stands a little out of the face, and of the back)
    Mesh cutter;
    std::vector<Id> outer;
    std::vector<std::vector<Id>> holes;
    for (Id i : F.outer) outer.push_back(cutter.addVertexRaw(was.pos(i) + F.normal * out));
    for (const auto& h : F.holes) {
        holes.push_back({});
        for (Id i : h) holes.back().push_back(cutter.addVertexRaw(was.pos(i) + F.normal * out));
    }
    auto ring = [&](const std::vector<Id>& to, const std::vector<Id>& from) {
        for (size_t i = 0; i < to.size(); ++i) {
            const size_t j = (i + 1) % to.size();
            const Id e = cutter.addEdgeRaw(to[i], to[j]), o = was.findEdge(from[i], from[j]);
            if (e != animus::kNone && o != animus::kNone) cutter.edges[size_t(e)].curve = was.edges[size_t(o)].curve;
        }
    };
    ring(outer, F.outer);
    for (size_t k = 0; k < holes.size(); ++k) ring(holes[k], F.holes[k]);
    const Id cap = cutter.addFaceRaw(outer, holes, F.normal);
    if (cap == animus::kNone || cutter.pushPull(cap, -(deep + out + (through ? out : 0))) == animus::kNone) return false;
    return animus::isSolid(cutter) && animus::booleanMeshes(was, cutter, animus::BoolOp::Difference, cut) && animus::isSolid(cut);
}
} // namespace

Pushed pushFace(Mesh& m, Id f, double dist) {
    if (f < 0 || size_t(f) >= m.faces.size() || !m.faces[size_t(f)].alive || !std::isfinite(dist) || std::fabs(dist) < 1e-5) return Pushed::No;
    const Mesh was = m;
    const bool solid = animus::isSolid(m);
    const double volume = solid ? animus::solidVolume(m) : 0, area = m.faceArea(f);
    const double depth = dist < 0 ? throughDepth(m, f) : 0;
    const bool through = depth > 0 && -dist > depth - 1e-4;
    if (through) dist = -depth;   // (exactly to the back: the kernel takes both away, a hole)
    const Id moved = m.pushPull(f, dist);
    m.removeDegenerateFaces(), m.removeOrphanVertices();
    bool ok = m.aliveFaceCount() > 0 && (through || moved != animus::kNone || !m.identicalTo(was));
    if (!solid) {
        if (!ok) m = was;
        return !ok ? Pushed::No : through ? Pushed::Through : Pushed::Moved;
    }
    ok = ok && animus::isSolid(m) && animus::solidVolume(m) > 1e-12;
    if (dist < 0) {   // (going in, it may meet what isn't flat, or another hole: then what it sweeps cut out of the solid instead)
        Mesh cut;
        if (cutOut(was, f, -dist, through, cut)) {
            const double gone = volume - animus::solidVolume(cut), swept = area * -dist;
            if (gone > 1e-12 && animus::solidVolume(cut) > 1e-12 && (!ok || std::fabs(gone - swept) > 1e-6 * std::max(1e-6, swept) + 1e-9)) {
                m = std::move(cut);
                return Pushed::Through;
            }
        }
    }
    if (!ok) m = was;
    return !ok ? Pushed::No : through ? Pushed::Through : Pushed::Moved;
}

Vec3 settle(const Mesh& m, const Vec3& p, double tol) {
    Vec3 best = p;
    double d = tol;
    for (const animus::Vertex& v : m.vertices)
        if (v.alive && (v.p - p).length() < d) d = (v.p - p).length(), best = v.p;
    if (d < tol) return best;
    for (const animus::Edge& e : m.edges) {
        if (!e.alive || e.v[0] < 0 || e.v[1] < 0) continue;
        const Vec3 a = m.pos(e.v[0]), ab = m.pos(e.v[1]) - a;
        const double l2 = ab.length2();
        if (l2 < 1e-16) continue;
        const Vec3 q = a + ab * std::clamp((p - a).dot(ab) / l2, 0.0, 1.0);
        if ((q - p).length() < d) d = (q - p).length(), best = q;
    }
    if (d < tol) return best;
    for (Id f = 0; f < Id(m.faces.size()); ++f) {
        if (!m.faces[size_t(f)].alive) continue;
        const double off = m.facePlane(f).distance(p);
        if (std::fabs(off) >= d) continue;
        const Vec3 q = p - m.faces[size_t(f)].normal * off;
        if (m.pointInFace(f, q, true)) d = std::fabs(off), best = q;
    }
    return best;
}

void mergeFlat(Mesh& m) {
    std::vector<Id> flat;
    for (Id e = 0; e < Id(m.edges.size()); ++e) {
        if (!m.edges[size_t(e)].alive) continue;
        std::vector<Id> fs;
        for (Id f : m.edgeFaces(e))
            if (m.faces[size_t(f)].alive) fs.push_back(f);
        if (fs.size() == 2 && fs[0] != fs[1] && m.faces[size_t(fs[0])].normal.dot(m.faces[size_t(fs[1])].normal) > 1 - 1e-7 &&
            m.facePlane(fs[0]).coincident(m.facePlane(fs[1]), 1e-5))
            flat.push_back(e);
    }
    for (Id e : flat)
        if (m.edges[size_t(e)].alive) m.eraseEdge(e, true);
    m.removeDegenerateFaces(), m.removeOrphanVertices();
}

} // namespace spatia
