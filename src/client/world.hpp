#pragma once
// Where a session takes place: the flat world (a floor without end), or a level: a .forma, or a .world (its level,
// the models its world.json places, its scripts). A level's entities (Forma's doors, buttons, actors) are drawn as
// moving parts where the host's scripts put them (WorldEntities: Forma's own kernel poses them); what is solid
// underfoot is its triangles that face up enough to stand on, the moving parts' too (a lift carries you).
#include "client/render.hpp"
#include "common/ray_pick.hpp"
#include "common/world_scripts.hpp"
#include <limits>
#include <memory>
#include <set>
#include <vector>

namespace spatia {

class World {
public:
    void flat();
    // (read: the model loadModel made of these bytes already, on another thread: only the rest is done here)
    bool level(Renderer& r, const std::vector<uint8_t>& bytes, std::string& error, Model* read = nullptr);
    // a .prop's model with its entities (drawn where the prop is, its lights its own business: none set)
    bool prop(Renderer& r, const std::vector<uint8_t>& bytes, std::string& error);
    bool isFlat() const { return !gpu_; }
    void draw(Renderer& r, const mat4& base = mat4()) const;
    // the ground under (x, z), the highest no higher than `fromY` (+ a step); -inf if nothing
    float groundAt(float x, float z, float fromY) const;
    // the top of the water at (x, z) (the level's func_water: swum in), -inf where there is none
    float waterAt(float x, float z) const {
        float best = -std::numeric_limits<float>::infinity();
        for (const ModelWater& w : water_)
            if (w.level > best && w.contains(x, z)) best = w.level;
        return best;
    }
    // where a player comes in (one of the level's spawn points, at random, or its one place), and the way they face
    V3 spawn(float* yaw = nullptr) const;
    size_t spawnCount() const { return spawns_.empty() ? 1 : spawns_.size(); }
    const std::vector<ModelSpawn>& spawnPoints() const { return spawns_; }   // (the level's, if it has them and no "spawn" overrides them)
    std::string name;
    // the entities: posed as the host says (a mesh that changed shape drawn again)
    void pose(Renderer& r, int entity, const EntityPose& p);
    // the entity a ray meets first within reach (-1: none), by the triangles it is drawn with (not its box); usable:
    // only those that can be pressed, and only when nothing solid is before it (a wall, a part that can't be pressed;
    // one flush on a panel, within PRESS_SLACK, still counts). at: how far along the ray
    int entityAt(vec3 from, vec3 dir, float reach, bool usable, float* at = nullptr) const;
    static constexpr float PRESS_SLACK = pick::PRESS_SLACK;
    // how far along a ray (from + dir * t; dir need not be of unit length) it first meets anything solid: the
    // level's triangles, walls too, its moving parts (their triangles), the flat world's floor. -1: nothing within reach
    float rayHit(vec3 from, vec3 dir, float reach) const;
    // a walking body (its feet, radius, height) moved out of the walls it is in (the level's, its moving parts'):
    // sideways, so it slides along them. Steps (lower than 40 cm) and what doesn't collide are not walls
    void keepOutOfWalls(V3& feet, float radius, float height) const;
    // the entities a body (its feet, its height, its radius) stands in or touches
    std::set<int> touching(V3 feet, float height, float radius) const;
    bool hasEntities() const { return !parts_.empty(); }
    int entityNamed(const std::string& n) const {
        for (int i = 0; i < int(ents_.entities.size()); ++i)
            if (ents_.entities[size_t(i)].props.targetname == n) return i;
        return -1;
    }

private:
    using Tri = pick::Tri;
    void addTris(const Model& m, std::vector<Tri>& out, bool all = false) const;
    // every triangle (walls too) over its own grid on x, z: for rays
    struct Grid {
        std::vector<Tri> tris;
        std::vector<std::vector<uint32_t>> cells;
        float min[2] = {0, 0}, cell = 2;
        int nx = 0, nz = 0;
        void build();
    };
    Grid solid_;
    std::shared_ptr<GpuModel> gpu_;
    std::vector<Tri> tris_;
    std::vector<std::vector<uint32_t>> cells_;   // (a grid over x, z: the triangles over each cell)
    float cellMin_[2] = {0, 0}, cell_ = 2;
    int nx_ = 0, nz_ = 0;
    V3 spawn_{0, 0, 2};
    std::vector<ModelSpawn> spawns_;   // (Forma's spawn points, on the ground)
    std::vector<ModelWater> water_;    // (its bodies of water)
    bool asProp_ = false;
    // the moving parts
    WorldEntities ents_;
    std::vector<ModelMaterial> materials_;
    struct Part {
        int entity = -1;
        forma::Id instance = forma::kNone, def = forma::kNone;
        std::shared_ptr<GpuModel> gpu;
        std::vector<Tri> local;   // its triangles where it stands up (its own coordinates, Spatia's axes)
        std::vector<Tri> all;     // all of its triangles (for rays: what is pointed at is what is drawn)
        bool solid = true;        // walked on (its component's collision): else only seen, and pressed
        V3 min, max;
        mat4 xf;                  // where it is now (Spatia's)
    };
    std::vector<Part> parts_;
    void placePart(Part& p);
    float partHit(const Part& p, vec3 o, vec3 d, float reach) const;   // (-1: missed)
    float levelHit(vec3 o, vec3 d, float reach) const;                 // (the level alone, its parts aside)
    std::shared_ptr<GpuModel> partModel(Renderer& r, const forma::Mesh& mesh, Part& p);
};

} // namespace spatia
