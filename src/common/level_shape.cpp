#include "common/level_shape.hpp"
#include "common/forma_state.hpp"
#include <functional>
#include <map>
#include <set>
#include <tuple>

namespace spatia {

bool staticLevel(const WorldEntities& ents, const Files& files, Model&& full, Model& shown, std::string& error) {
    if (ents.entities.empty()) {
        shown = std::move(full);
        return true;
    }
    // (Forma's own model: its entities split out, their originals hidden): its loose geometry, every instance not an
    // entity's part (nested ones placed inside theirs), then world.json's objects
    shown = Model();
    shown.materials = full.materials;
    shown.lights = full.lights;
    shown.sky = full.sky;
    shown.spawns = full.spawns;
    shown.water = full.water;
    shown.mirrors = full.mirrors;
    std::set<forma::Id> partInstances;
    for (const forma::AnimEntity& e : ents.entities)
        for (const forma::AnimPart& ap : e.parts) partInstances.insert(ap.instance);
    const forma::ModelState& st = ents.state;
    // (its baked shadows: each face's chart, by its top-level instance, its instance and the face; their pages)
    std::map<std::tuple<forma::Id, forma::Id, forma::Id>, const forma::BakeChart*> chartAt;
    if (st.bake)
        for (const forma::BakeChart& c : st.bake->charts) chartAt[{c.root, c.instance, c.face}] = &c;
    shown.lightmaps = full.lightmaps;
    auto chartsOf = [&](forma::Id root, forma::Id inst) -> std::function<const forma::BakeChart*(forma::Id)> {
        if (chartAt.empty()) return {};
        return [&chartAt, root, inst](forma::Id f) -> const forma::BakeChart* {
            auto it = chartAt.find({root, inst, f});
            return it == chartAt.end() ? nullptr : it->second;
        };
    };
    appendFormaMesh(st.mesh, forma::Mat4(), -1, shown, true, chartsOf(forma::kNone, forma::kNone));
    std::function<void(forma::Id, const forma::Mat4&, int, bool, forma::Id, bool)> place = [&](forma::Id inst, const forma::Mat4& outer, int depth, bool solid,
                                                                                          forma::Id root, bool both) {
        const forma::Instance& in = st.instances[size_t(inst)];
        if (depth > 16 || !in.alive || in.hidden || partInstances.count(inst) || in.def < 0) return;
        const forma::Mat4 xf = outer * in.xf;
        solid = solid && in.collides, both = both || in.doubleSided;
        if (root == forma::kNone) root = inst;
        appendFormaMesh(st.defs[size_t(in.def)].mesh, xf, -1, shown, solid, chartsOf(root, inst), both);
        for (forma::Id k = 0; k < forma::Id(st.instances.size()); ++k)
            if (st.instances[size_t(k)].parent == in.def) place(k, xf, depth + 1, solid, root, both);
    };
    for (forma::Id k = 0; k < forma::Id(st.instances.size()); ++k)
        if (st.instances[size_t(k)].parent == forma::kNone) place(k, forma::Mat4(), 0, true, forma::kNone, false);
    if (files.count("world.json") && !placeWorldObjects(files, shown, error)) return false;
    return true;
}

std::vector<LevelPart> levelParts(const WorldEntities& ents) {
    std::vector<LevelPart> out;
    for (int e = 0; e < int(ents.entities.size()); ++e)
        for (const forma::AnimPart& ap : ents.entities[size_t(e)].parts) {
            LevelPart p;
            p.entity = e, p.instance = ap.instance, p.def = ap.def;
            p.solid = ents.state.instances[size_t(ap.instance)].collides;
            out.push_back(p);
        }
    return out;
}

void solidTriangles(const Model& m, std::vector<float>& out) {
    for (const ModelBatch& b : m.batches) {
        if (!b.solid) continue;
        for (size_t i = 0; i + 2 < b.indices.size(); i += 3)
            for (int k = 0; k < 3; ++k) {
                const uint32_t v = b.indices[i + size_t(k)];
                if (v >= b.verts.size()) {   // (a broken index: the triangle left out)
                    out.resize(out.size() - size_t(k) * 3);
                    break;
                }
                out.insert(out.end(), b.verts[v].pos, b.verts[v].pos + 3);
            }
    }
}

void partTriangles(const WorldEntities& ents, const LevelPart& p, std::vector<float>& out) {
    if (!p.solid || p.def < 0 || size_t(p.def) >= ents.state.defs.size()) return;
    Model m;
    appendFormaMesh(ents.state.defs[size_t(p.def)].mesh, forma::Mat4(), -1, m);
    solidTriangles(m, out);
}

void partPlacement(const WorldEntities& ents, const LevelPart& p, float out[16]) {
    // a Forma placement, for a mesh already turned to Spatia's axes: formaToSpatia(xf) * (Spatia's to Forma's)
    float a[16];
    formaToSpatia(ents.state.instances[size_t(p.instance)].xf, a);
    // (Spatia's (Y up) back to Forma's (Z up): (x, y, z) -> (x, -z, y): column 1 is (0, 0, 1), column 2 (0, -1, 0))
    for (int r = 0; r < 4; ++r) {
        out[0 * 4 + r] = a[0 * 4 + r];
        out[1 * 4 + r] = a[2 * 4 + r];
        out[2 * 4 + r] = -a[1 * 4 + r];
        out[3 * 4 + r] = a[3 * 4 + r];
    }
}

} // namespace spatia
