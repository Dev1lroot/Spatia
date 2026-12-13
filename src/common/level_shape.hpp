#pragma once
// A level taken apart as Forma's Game Mode takes it: what never moves (its loose geometry, every instance not an
// entity's part, world.json's objects), and its entities' moving parts (doors, lifts, buttons), each where its
// entity's pose puts it. The game draws them (client/world); the host's physics collides with them (server/physics).
// No GPU here: the same on both sides, from the same bytes.
#include "common/archive.hpp"
#include "common/model.hpp"
#include "common/world_scripts.hpp"

namespace spatia {

// what doesn't move: full (as loadModel read the level; taken from) less its entities' parts. ents: the level's
// entities, loaded from the same bytes (none: shown is all of full). files: the level's package's (world.json's
// objects placed too), empty for a bare .forma
bool staticLevel(const WorldEntities& ents, const Files& files, Model&& full, Model& shown, std::string& error);

// one moving part: its triangles in its own frame (Spatia's axes; solidOnly: none unless its component collides), and
// where it is now (column-major 4 x 4, Spatia's)
struct LevelPart {
    int entity = -1;
    forma::Id instance = forma::kNone, def = forma::kNone;
    bool solid = true;
};
std::vector<LevelPart> levelParts(const WorldEntities& ents);
void partTriangles(const WorldEntities& ents, const LevelPart& p, std::vector<float>& out);   // (9 floats a triangle)
void partPlacement(const WorldEntities& ents, const LevelPart& p, float out[16]);

// a model's solid triangles, 9 floats each (what doesn't collide, Forma's "collision" off, left out)
void solidTriangles(const Model& m, std::vector<float>& out);

} // namespace spatia
