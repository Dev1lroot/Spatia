#pragma once
// What a ray points at, the way the player sees it: a moving part (a world's or a prop's entity: a button, a door, a
// lift) is met by the triangles it is drawn with, never by its box (a lift's box would take a button beside it), and
// a part is pressed only when nothing solid comes before it. The laser's colour, the VR trigger and the desktop's E
// all go by this, so what shows as pressable is what is pressed.
#include "engine/math.hpp"
#include <vector>

namespace spatia::pick {

struct Tri { float a[3], b[3], c[3]; };

// where a ray (o + d t) meets a triangle, either side (-1: never); where it enters a box (0: it starts in it; -1 never)
float rayTri(vec3 o, vec3 d, const float* A, const float* B, const float* C);
float rayBox(vec3 o, vec3 d, vec3 lo, vec3 hi);

// a part: its triangles in its own coordinates and their box; inv: the world -> its coordinates. How far along the
// world's ray it is first met (t in the world's ray: o + d t), within reach; -1 not
float rayPart(const std::vector<Tri>& tris, vec3 lo, vec3 hi, const mat4& inv, vec3 o, vec3 d, float reach);

// a part met along the ray: its entity, whether it can be pressed, how far
struct Met {
    int entity = -1;
    bool usable = false;
    float t = -1;
};
constexpr float PRESS_SLACK = 0.03f;   // (a button flush on its panel, or on a wall, is still pressed)
// which entity a press along the ray takes: the nearest usable part with nothing solid before it (the level at
// `wall`, -1 none; a part that can't be pressed) by more than PRESS_SLACK; -1 none. at: how far
int pressed(const std::vector<Met>& parts, float wall, float reach, float* at = nullptr);

// the point of a triangle nearest to p
vec3 closestOnTri(vec3 p, const Tri& t);
// the highest a walker steps up (onto a stair, a kerb); anything higher in its way is a wall (wallPush)
constexpr float WALL_STEP = 0.35f;
// a body walking (a stack of spheres up it, from a step's height to its head) kept out of the triangles near it: how
// far its feet must go, sideways only (floors and ceilings are the ground's business), to leave every wall it is in.
// Run it again after a move; walls met at an angle slide it along them
vec3 wallPush(vec3 feet, float radius, float height, const std::vector<const Tri*>& near);

} // namespace spatia::pick
