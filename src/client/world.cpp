#include "client/world.hpp"
#include "common/model_lod.hpp"
#include "client/avatar.hpp"
#include "common/archive.hpp"
#include "common/pack_check.hpp"
#include "common/forma_state.hpp"
#include "common/level_shape.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <functional>
#include <limits>

namespace spatia {

namespace {
// Spatia's (Y up) back to Forma's (Z up): (x, y, z) -> (x, -z, y)
mat4 spatiaToForma() {
    mat4 m;
    m(1, 1) = 0, m(1, 2) = -1, m(2, 1) = 1, m(2, 2) = 0;
    return m;
}
mat4 placed(const forma::Mat4& xf) {   // a Forma placement, for a mesh already turned to Spatia's axes
    mat4 a;
    formaToSpatia(xf, a.m);
    return a * spatiaToForma();
}
} // namespace

void World::flat() {
    menus_.clear();
    gpu_.reset();
    pending_ = Model();
    loaded_ = false;
    tris_.clear();
    cells_.clear();
    solid_ = Grid();
    parts_.clear();
    water_.clear();
    mirrors_.clear();
    ents_ = WorldEntities();
    formaOk_ = false;
    ++formaRev_, ++shapeRev_, ++levelId_;
    materials_.clear();
    sky_ = ModelSky();
    name.clear();
    spawn_ = {0, 0, 2};
    spawns_.clear();
}

void World::addTris(const Model& m, std::vector<Tri>& out, bool all) const {
    for (const ModelBatch& b : m.batches)
        for (size_t i = 0; i + 2 < b.indices.size() && b.solid; i += 3) {   // (what doesn't collide: only seen)
            Tri t;
            std::copy(b.verts[b.indices[i]].pos, b.verts[b.indices[i]].pos + 3, t.a);
            std::copy(b.verts[b.indices[i + 1]].pos, b.verts[b.indices[i + 1]].pos + 3, t.b);
            std::copy(b.verts[b.indices[i + 2]].pos, b.verts[b.indices[i + 2]].pos + 3, t.c);
            // only what can be stood on: facing up more than 50 degrees from upright
            const vec3 e1{t.b[0] - t.a[0], t.b[1] - t.a[1], t.b[2] - t.a[2]}, e2{t.c[0] - t.a[0], t.c[1] - t.a[1], t.c[2] - t.a[2]};
            const vec3 n = normalize(cross(e1, e2));
            if (all || std::fabs(n.y) > 0.64f) out.push_back(t);
        }
}

std::shared_ptr<GpuModel> World::partModel(Renderer& r, const forma::Mesh& mesh, Part& p) {
    Model m;
    m.materials = materials_;   // (their colours: the pictures are the level's, shared)
    for (ModelMaterial& mt : m.materials) dropPictures(mt);
    appendFormaMesh(mesh, forma::Mat4(), -1, m);
    p.local.clear();
    if (p.solid) addTris(m, p.local);
    p.all.clear();
    addTris(m, p.all, true);
    bool any = false;
    for (const ModelBatch& b : m.batches)
        for (const ModelVertex& v : b.verts) {
            if (!any) p.min = p.max = {v.pos[0], v.pos[1], v.pos[2]}, any = true;
            p.min = {std::min(p.min.x, v.pos[0]), std::min(p.min.y, v.pos[1]), std::min(p.min.z, v.pos[2])};
            p.max = {std::max(p.max.x, v.pos[0]), std::max(p.max.y, v.pos[1]), std::max(p.max.z, v.pos[2])};
        }
    auto g = r.upload(std::move(m));
    if (gpu_) g->textures = gpu_->textures, g->emissionMaps = gpu_->emissionMaps, g->pbrMaps = gpu_->pbrMaps, g->ownsTextures = false;
    return g;
}

void World::placePart(Part& p) { p.xf = placed(ents_.state.instances[size_t(p.instance)].xf); }

bool World::prop(Renderer& r, const std::vector<uint8_t>& bytes, std::string& error) {
    asProp_ = true;
    const bool ok = level(r, bytes, error);
    asProp_ = false;
    return ok;
}

bool World::level(Renderer& r, const std::vector<uint8_t>& bytes, std::string& error, Model* read) {
    const bool asProp = asProp_;
    flat();
    Model full;
    if (read) full = std::move(*read);
    else if (!loadModel(bytes, full, error)) return false;
    const std::vector<ModelSpawn> spawnPoints = full.spawns;   // (full is taken apart below)
    water_ = full.water;
    mirrors_ = full.mirrors;
    // the level itself: the archive's, or the .forma as it is
    Files files;
    std::string levelName;
    std::vector<uint8_t> levelForma = bytes;
    nlohmann::json wj;
    if (isPackage(bytes) && readPackage(bytes, files, levelName, error)) {
        levelForma = files[levelName];
        if (auto w = files.find("world.json"); w != files.end()) wj = nlohmann::json::parse(w->second.begin(), w->second.end(), nullptr, false);
    }
    if (wj.is_object() && wj.contains("name") && wj["name"].is_string()) name = wj["name"].get<std::string>();
    if (wj.is_object() && wj.contains("menus") && wj["menus"].is_object())
        for (const auto& [part, menu] : wj["menus"].items())
            if (menu.is_string() && menus_.size() < 64 && std::find(worldMenus().begin(), worldMenus().end(), menu.get<std::string>()) != worldMenus().end())
                menus_[part] = menu.get<std::string>();
    std::string eerr;
    Model shown;
    const bool formaRead = ents_.load(levelForma, eerr, !asProp);   // (a level's materials whole: Animus draws it)
    formaOk_ = formaRead && !asProp;   // (a prop's scene is drawn as Spatia draws props)
    ++formaRev_, ++shapeRev_, ++levelId_;
    const bool entities = formaRead && !ents_.entities.empty();
    if (entities) materials_ = full.materials;
    // what doesn't move (common/level_shape: the host's physics takes the level apart the same way)
    static const WorldEntities none;
    if (!staticLevel(entities ? ents_ : none, files, std::move(full), shown, error)) return false;
    addTris(shown, tris_);
    solid_ = Grid();
    addTris(shown, solid_.tris, true);
    solid_.build();
    // the grid
    float mn[2] = {1e30f, 1e30f}, mx[2] = {-1e30f, -1e30f};
    for (const Tri& t : tris_)
        for (const float* p : {t.a, t.b, t.c}) mn[0] = std::min(mn[0], p[0]), mn[1] = std::min(mn[1], p[2]), mx[0] = std::max(mx[0], p[0]), mx[1] = std::max(mx[1], p[2]);
    if (tris_.empty()) mn[0] = mn[1] = 0, mx[0] = mx[1] = 1;
    cellMin_[0] = mn[0], cellMin_[1] = mn[1];
    cell_ = std::max({2.0f, (mx[0] - mn[0]) / 2047, (mx[1] - mn[1]) / 2047});
    nx_ = std::clamp(int((mx[0] - mn[0]) / cell_) + 1, 1, 2048);
    nz_ = std::clamp(int((mx[1] - mn[1]) / cell_) + 1, 1, 2048);
    cells_.assign(size_t(nx_) * size_t(nz_), {});
    for (uint32_t i = 0; i < tris_.size(); ++i) {
        const Tri& t = tris_[i];
        const float x0 = std::min({t.a[0], t.b[0], t.c[0]}), x1 = std::max({t.a[0], t.b[0], t.c[0]});
        const float z0 = std::min({t.a[2], t.b[2], t.c[2]}), z1 = std::max({t.a[2], t.b[2], t.c[2]});
        const int i0 = std::clamp(int((x0 - cellMin_[0]) / cell_), 0, nx_ - 1), i1 = std::clamp(int((x1 - cellMin_[0]) / cell_), 0, nx_ - 1);
        const int k0 = std::clamp(int((z0 - cellMin_[1]) / cell_), 0, nz_ - 1), k1 = std::clamp(int((z1 - cellMin_[1]) / cell_), 0, nz_ - 1);
        for (int k = k0; k <= k1; ++k)
            for (int j = i0; j <= i1; ++j) cells_[size_t(k) * size_t(nx_) + size_t(j)].push_back(i);
    }
    const float cx = (mn[0] <= 0 && mx[0] >= 0) ? 0 : (mn[0] + mx[0]) / 2, cz = (mn[1] <= 0 && mx[1] >= 0) ? 0 : (mn[1] + mx[1]) / 2;
    sky_ = shown.sky;
    if (!asProp) r.setLights(shown.lights, shown.sky);
    if (!asProp && !std::getenv("SPATIA_NO_LOD")) chunkModel(shown);   // (drawn by chunks: those out of view, and far detail, left out)
    loaded_ = true;
    if (deferGpu && formaOk_) pending_ = std::move(shown);   // (Animus draws it: Spatia's copy only if ever asked for)
    else gpu_ = r.upload(std::move(shown));
    // its entities' parts, each drawn on its own, where its entity's pose puts it
    if (entities)
        for (int e = 0; e < int(ents_.entities.size()); ++e)
            for (const forma::AnimPart& ap : ents_.entities[size_t(e)].parts) {
                Part p;
                p.entity = e, p.instance = ap.instance, p.def = ap.def;
                p.solid = ents_.state.instances[size_t(ap.instance)].collides;
                p.gpu = partModel(r, ents_.state.defs[size_t(ap.def)].mesh, p);
                placePart(p);
                parts_.push_back(std::move(p));
            }
    // where to start: world.json's "spawn" (Forma's: Z up), else the level's spawn points (Forma's), else over the
    // middle, on what is there
    if (!(wj.is_object() && wj.contains("spawn")) && !spawnPoints.empty()) {
        for (ModelSpawn sp : spawnPoints) {
            const float g = groundAt(sp.pos.x, sp.pos.z, sp.pos.y + 0.5f);
            if (std::isfinite(g) && g > sp.pos.y - 2) sp.pos.y = g;   // (on what is there: never through a floor far below)
            spawns_.push_back(sp);
        }
        spawn_ = spawns_.front().pos;
    } else if (wj.is_object() && wj.contains("spawn") && wj["spawn"].is_array() && wj["spawn"].size() == 3) {
        const auto& s = wj["spawn"];
        spawn_ = {s[0].is_number() ? s[0].get<float>() : 0, s[2].is_number() ? s[2].get<float>() : 0, s[1].is_number() ? -s[1].get<float>() : 0};
        const float g = groundAt(spawn_.x, spawn_.z, spawn_.y + 0.5f);
        if (std::isfinite(g)) spawn_.y = g;
    } else {
        const float g = groundAt(cx, cz, 1e6f);
        spawn_ = {cx, std::isfinite(g) ? g : 0, cz};
    }
    return true;
}

void World::pose(Renderer& r, int entity, const EntityPose& p) {
    std::vector<int> moved;
    const bool shape = ents_.pose(entity, p, &moved);
    ++formaRev_;
    if (shape) ++shapeRev_;
    for (Part& pt : parts_) {
        if (std::find(moved.begin(), moved.end(), pt.entity) == moved.end()) continue;
        placePart(pt);
        if (shape && pt.entity == entity) pt.gpu = partModel(r, ents_.state.defs[size_t(pt.def)].mesh, pt);   // (it changed shape)
    }
}

void World::draw(Renderer& r, const mat4& base) const {
    if (!loaded_) {
        r.floor();
        return;
    }
    if (!gpu_) {   // (deferred: a mirror, or the fallback, asks for it now; its parts take its pictures)
        gpu_ = r.upload(std::move(pending_));
        pending_ = Model();
        for (const Part& p : parts_)
            if (p.gpu) p.gpu->textures = gpu_->textures, p.gpu->emissionMaps = gpu_->emissionMaps, p.gpu->pbrMaps = gpu_->pbrMaps, p.gpu->ownsTextures = false;
    }
    r.draw(*gpu_, base, nullptr, true);
    for (const Part& p : parts_) r.draw(*p.gpu, base * p.xf, nullptr, true);
}

void World::Grid::build() {
    float mn[2] = {1e30f, 1e30f}, mx[2] = {-1e30f, -1e30f};
    for (const Tri& t : tris)
        for (const float* p : {t.a, t.b, t.c}) mn[0] = std::min(mn[0], p[0]), mn[1] = std::min(mn[1], p[2]), mx[0] = std::max(mx[0], p[0]), mx[1] = std::max(mx[1], p[2]);
    if (tris.empty()) mn[0] = mn[1] = 0, mx[0] = mx[1] = 1;
    min[0] = mn[0], min[1] = mn[1];
    cell = std::max({2.0f, (mx[0] - mn[0]) / 1023, (mx[1] - mn[1]) / 1023});
    nx = std::clamp(int((mx[0] - mn[0]) / cell) + 1, 1, 1024);
    nz = std::clamp(int((mx[1] - mn[1]) / cell) + 1, 1, 1024);
    cells.assign(size_t(nx) * size_t(nz), {});
    for (uint32_t i = 0; i < tris.size(); ++i) {
        const Tri& t = tris[i];
        const float x0 = std::min({t.a[0], t.b[0], t.c[0]}), x1 = std::max({t.a[0], t.b[0], t.c[0]});
        const float z0 = std::min({t.a[2], t.b[2], t.c[2]}), z1 = std::max({t.a[2], t.b[2], t.c[2]});
        const int i0 = std::clamp(int((x0 - min[0]) / cell), 0, nx - 1), i1 = std::clamp(int((x1 - min[0]) / cell), 0, nx - 1);
        const int k0 = std::clamp(int((z0 - min[1]) / cell), 0, nz - 1), k1 = std::clamp(int((z1 - min[1]) / cell), 0, nz - 1);
        for (int k = k0; k <= k1; ++k)
            for (int j = i0; j <= i1; ++j) cells[size_t(k) * size_t(nx) + size_t(j)].push_back(i);
    }
}

using pick::rayBox;
using pick::rayTri;

float World::levelHit(vec3 o, vec3 d, float reach, vec3* normal) const {
    float best = reach;
    if (normal) *normal = {0, 1, 0};
    if (!loaded_) {   // (the flat world: its floor)
        if (d.y < -1e-9f && o.y >= 0) best = std::min(best, -o.y / d.y);
        return best < reach ? best : -1;
    }
    // the level: the cells the ray crosses (on x, z), nearest first, until what it met is nearer than the next
    const Grid& g = solid_;
    if (g.nx > 0 && g.nz > 0) {
        const vec3 lo{g.min[0], -1e30f, g.min[1]}, hi{g.min[0] + float(g.nx) * g.cell, 1e30f, g.min[1] + float(g.nz) * g.cell};
        const float tIn = rayBox(o, d, lo, hi);
        if (tIn >= 0 && tIn < best) {
            const vec3 at = o + d * tIn;
            int j = std::clamp(int((at.x - g.min[0]) / g.cell), 0, g.nx - 1), k = std::clamp(int((at.z - g.min[1]) / g.cell), 0, g.nz - 1);
            const int sj = d.x > 0 ? 1 : -1, sk = d.z > 0 ? 1 : -1;
            const float inf = 1e30f;
            float nextX = std::fabs(d.x) < 1e-12f ? inf : (g.min[0] + float(j + (sj > 0)) * g.cell - o.x) / d.x;
            float nextZ = std::fabs(d.z) < 1e-12f ? inf : (g.min[1] + float(k + (sk > 0)) * g.cell - o.z) / d.z;
            const float stepX = std::fabs(d.x) < 1e-12f ? inf : g.cell / std::fabs(d.x), stepZ = std::fabs(d.z) < 1e-12f ? inf : g.cell / std::fabs(d.z);
            for (int n = 0; n < g.nx + g.nz + 2; ++n) {
                for (uint32_t i : g.cells[size_t(k) * size_t(g.nx) + size_t(j)]) {
                    const float t = rayTri(o, d, g.tris[i].a, g.tris[i].b, g.tris[i].c);
                    if (t < 0 || t >= best) continue;
                    best = t;
                    if (normal) {
                        const float *a = g.tris[i].a, *b = g.tris[i].b, *c = g.tris[i].c;
                        const vec3 n = cross(vec3(b[0] - a[0], b[1] - a[1], b[2] - a[2]), vec3(c[0] - a[0], c[1] - a[1], c[2] - a[2]));
                        const float l = length(n);
                        if (l > 0) *normal = n * ((dot(n, d) > 0 ? -1.0f : 1.0f) / l);
                    }
                }
                const float leave = std::min(nextX, nextZ);
                if (best <= leave || leave >= reach) break;
                if (nextX < nextZ) j += sj, nextX += stepX;
                else k += sk, nextZ += stepZ;
                if (j < 0 || k < 0 || j >= g.nx || k >= g.nz) break;
            }
        }
    }
    return best < reach ? best : -1;
}

float World::partHit(const Part& p, vec3 o, vec3 d, float reach) const {
    return pick::rayPart(p.all, {p.min.x, p.min.y, p.min.z}, {p.max.x, p.max.y, p.max.z}, inverseMat(p.xf), o, d, reach);
}

float World::rayHit(vec3 o, vec3 d, float reach) const {
    float best = levelHit(o, d, reach);
    if (best < 0) best = reach;
    for (const Part& p : parts_)   // (the moving parts, where they are now)
        if (const float t = partHit(p, o, d, best); t >= 0 && t < best) best = t;
    return best < reach ? best : -1;
}

float World::surfaceAt(vec3 o, vec3 d, float reach, vec3& normal) const {
    const float t = levelHit(o, d, reach, &normal);
    if (t < 0) return -1;
    for (const Part& p : parts_)
        if (const float m = partHit(p, o, d, t); m >= 0 && m < t) return -1;
    return t;
}

V3 World::spawn(float* yaw) const {
    if (spawns_.empty()) {
        if (yaw) *yaw = 0;
        return spawn_;
    }
    const ModelSpawn& s = spawns_[size_t(std::rand()) % spawns_.size()];
    if (yaw) *yaw = s.yaw;
    return s.pos;
}

float World::groundAt(float x, float z, float fromY) const {
    if (!loaded_) return 0;   // (the flat world's floor)
    float best = -std::numeric_limits<float>::infinity();
    auto test = [&](const float* a, const float* b, const float* c) {
        const float d = (b[2] - c[2]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[2] - c[2]);
        if (std::fabs(d) < 1e-12f) return;
        const float u = ((b[2] - c[2]) * (x - c[0]) + (c[0] - b[0]) * (z - c[2])) / d;
        const float v = ((c[2] - a[2]) * (x - c[0]) + (a[0] - c[0]) * (z - c[2])) / d;
        const float w = 1 - u - v;
        if (u < -1e-4f || v < -1e-4f || w < -1e-4f) return;
        const float y = u * a[1] + v * b[1] + w * c[1];
        if (y <= fromY + pick::WALL_STEP && y > best) best = y;   // (a step up of 35 cm at most: as walls go, ray_pick)
    };
    const int j = int((x - cellMin_[0]) / cell_), k = int((z - cellMin_[1]) / cell_);
    if (j >= 0 && k >= 0 && j < nx_ && k < nz_)
        for (uint32_t i : cells_[size_t(k) * size_t(nx_) + size_t(j)]) test(tris_[i].a, tris_[i].b, tris_[i].c);
    for (const Part& p : parts_) {   // the moving parts, where they are now
        const mat4 inv = inverseMat(p.xf);
        const vec3 lp = inv.transformPoint({x, fromY, z});
        if (lp.x < p.min.x - 0.01f || lp.x > p.max.x + 0.01f || lp.z < p.min.z - 0.01f || lp.z > p.max.z + 0.01f) continue;
        for (const Tri& t : p.local) {
            const vec3 a = p.xf.transformPoint({t.a[0], t.a[1], t.a[2]}), b = p.xf.transformPoint({t.b[0], t.b[1], t.b[2]}),
                       c = p.xf.transformPoint({t.c[0], t.c[1], t.c[2]});
            const float A[3] = {a.x, a.y, a.z}, B[3] = {b.x, b.y, b.z}, C[3] = {c.x, c.y, c.z};
            test(A, B, C);
        }
    }
    return best;
}

int World::entityAt(vec3 o, vec3 d, float reach, bool usable, float* at) const {
    std::vector<pick::Met> met;
    for (const Part& p : parts_)
        if (const float t = partHit(p, o, d, reach); t >= 0) met.push_back({p.entity, ents_.usable(p.entity), t});
    if (usable) return pick::pressed(met, levelHit(o, d, reach), reach, at);
    int best = -1;   // (any entity: the nearest part)
    float bestT = reach;
    for (const pick::Met& m : met)
        if (m.t < bestT) bestT = m.t, best = m.entity;
    if (at) *at = best >= 0 ? bestT : -1;
    return best;
}

void World::keepOutOfWalls(V3& feet, float radius, float height) const {
    if (!loaded_) return;   // (the flat world: nothing to walk into)
    std::vector<const Tri*> near;
    const Grid& g = solid_;
    if (g.nx > 0 && g.nz > 0) {
        const float r = radius + 0.05f;
        const int j0 = std::clamp(int((feet.x - r - g.min[0]) / g.cell), 0, g.nx - 1), j1 = std::clamp(int((feet.x + r - g.min[0]) / g.cell), 0, g.nx - 1);
        const int k0 = std::clamp(int((feet.z - r - g.min[1]) / g.cell), 0, g.nz - 1), k1 = std::clamp(int((feet.z + r - g.min[1]) / g.cell), 0, g.nz - 1);
        for (int k = k0; k <= k1; ++k)
            for (int j = j0; j <= j1; ++j)
                for (uint32_t i : g.cells[size_t(k) * size_t(g.nx) + size_t(j)]) {
                    const Tri& t = g.tris[i];
                    if (std::max({t.a[1], t.b[1], t.c[1]}) < feet.y || std::min({t.a[1], t.b[1], t.c[1]}) > feet.y + height) continue;
                    near.push_back(&t);
                }
    }
    std::vector<Tri> moving;   // (the moving parts' triangles, where they are now)
    for (const Part& p : parts_) {
        if (!p.solid) continue;
        const vec3 lo = p.xf.transformPoint({p.min.x, p.min.y, p.min.z}), hi = p.xf.transformPoint({p.max.x, p.max.y, p.max.z});
        const float x0 = std::min(lo.x, hi.x), x1 = std::max(lo.x, hi.x), z0 = std::min(lo.z, hi.z), z1 = std::max(lo.z, hi.z);
        if (feet.x + radius < x0 - 0.5f || feet.x - radius > x1 + 0.5f || feet.z + radius < z0 - 0.5f || feet.z - radius > z1 + 0.5f) continue;
        for (const Tri& t : p.all) {
            Tri w;
            const vec3 a = p.xf.transformPoint({t.a[0], t.a[1], t.a[2]}), b = p.xf.transformPoint({t.b[0], t.b[1], t.b[2]}), c = p.xf.transformPoint({t.c[0], t.c[1], t.c[2]});
            w.a[0] = a.x, w.a[1] = a.y, w.a[2] = a.z, w.b[0] = b.x, w.b[1] = b.y, w.b[2] = b.z, w.c[0] = c.x, w.c[1] = c.y, w.c[2] = c.z;
            moving.push_back(w);
        }
    }
    for (const Tri& t : moving) near.push_back(&t);
    if (near.empty()) return;
    const vec3 d = pick::wallPush({feet.x, feet.y, feet.z}, radius, height, near);
    feet.x += d.x, feet.z += d.z;
}

void World::walk(V3& feet, vec3 mv, float radius, float height) const {
    mv.y = 0;
    const float len = length(mv);
    if (len <= 0) return;
    const int n = std::min(64, std::max(1, int(std::ceil(len / (radius * 0.5f)))));
    for (int i = 0; i < n; ++i) {
        feet.x += mv.x / float(n), feet.z += mv.z / float(n);
        keepOutOfWalls(feet, radius, height);
    }
}

std::set<int> World::touching(V3 feet, float height, float radius) const {
    std::set<int> out;
    for (const Part& p : parts_) {
        const mat4 inv = inverseMat(p.xf);
        // the body: a few points up it, each with its radius
        for (float h : {0.05f, height * 0.5f, height}) {
            const vec3 lp = inv.transformPoint({feet.x, feet.y + h, feet.z});
            if (lp.x > p.min.x - radius && lp.x < p.max.x + radius && lp.y > p.min.y - 0.1f && lp.y < p.max.y + 0.1f && lp.z > p.min.z - radius &&
                lp.z < p.max.z + radius) {
                out.insert(p.entity);
                break;
            }
        }
    }
    return out;
}

} // namespace spatia
