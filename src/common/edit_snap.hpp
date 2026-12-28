#pragma once
// Where the editor's pointer draws: Forma's inferences (Forma/src/app/Inference: endpoints, midpoints, on an edge, on a
// face, along the red, green and blue axes from the point a line starts at, parallel and square to the edges there,
// level with another point), for a ray (the desktop's eye) or a pen's tip (VR), without a screen to measure on. And
// its rectangle, its lengths kept to whole steps. All in the world, Y up; Forma's axes: red x, green -z, blue y.
#include "engine/math.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace spatia::snap {

enum class Kind { None, Endpoint, Midpoint, Center, Intersection, OnEdge, AxisRed, AxisGreen, AxisBlue, Parallel, Perpendicular, FromPoint, OnFace };
const char* label(Kind k);            // "Endpoint", "On Red Axis" ... ("" None)
inline bool isPoint(Kind k) { return k == Kind::Endpoint || k == Kind::Midpoint || k == Kind::Center || k == Kind::Intersection; }

struct Point { vec3 at; uint32_t on = 0; Kind kind = Kind::Endpoint; };
struct Line { vec3 a, b; uint32_t on = 0; };

struct Scene {
    std::vector<Point> points;
    std::vector<Line> edges;
};

struct Pointer {
    vec3 o, d;                        // its ray (d one long)
    vec3 tip;                         // VR: the pen's tip
    bool vr = false;
};

struct Query {
    Pointer p;
    bool drawing = false;             // a line is under way, from `from`
    vec3 from;
    vec3 axes[3] = {{1, 0, 0}, {0, 0, -1}, {0, 1, 0}};   // red, green, blue (the shape's own, drawn on one)
    float step = 0;                   // lengths from `from` in whole steps of this (metres; 0: any)
    bool surface = false;             // what the pointer meets: where, its way out, whose
    vec3 surfaceAt, surfaceN;
    uint32_t surfaceOn = 0;
    float free = 1.5f;                // (the desktop, nothing met, nothing started: this far off)
};

struct Result {
    vec3 at;
    Kind kind = Kind::None;
    uint32_t on = 0;                  // (the shape it is on: 0 the air)
    bool guide = false;               // FromPoint: level with this one
    vec3 guideFrom;
};

Result find(const Scene& s, const Query& q);

float stepped(float length, float step);   // (to the nearest whole step; step 0: as it is)

// A rectangle from `from` to where the pointer is: on the plane with the way out n (the face's it began on), else
// (n nought) on the one of the axes' planes it is best seen on (VR: the flattest through both corners). Its sides in
// whole steps, unless it ends on a point; as good as square: square.
struct Rect {
    vec3 c[4];                        // round it, from `from`
    float w = 0, h = 0;               // c0-c1, c1-c2
    bool square = false;
    bool ok() const { return w > 1e-3f && h > 1e-3f; }
};
Rect rectangle(const Query& q, const Result& aim, vec3 n);

// A circle or an even polygon about `from`, its first corner towards the pointer; the plane as a rectangle's, its
// radius (to the corners) in whole steps, unless it goes through a point
struct Round {
    std::vector<vec3> c;
    float radius = 0;
    bool ok() const { return radius > 1e-3f && c.size() >= 3; }
};
Round round(const Query& q, const Result& aim, vec3 n, int sides);

// The desktop: how far along the line (at, along; one long) the point nearest the ray is; false: looked along it
bool alongLine(vec3 o, vec3 d, vec3 at, vec3 along, float& t);

} // namespace spatia::snap
