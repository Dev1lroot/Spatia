#pragma once
// The editor's work on a shape's mesh (Forma's coordinates), as Forma's own tools do it: a face pushed or pulled, right
// through too (a hole); points drawn settled onto what they are drawn on (a player's hand and the world's floats leave
// them a hair off it, and Forma cuts a face only by lines lying in it); a model's triangles made whole faces again.
#include "core/Mesh.h"
#include <vector>

namespace spatia {

// How far face f may go inwards before it comes out the other side: to the flat facing it straight behind (positive;
// 0: nothing behind, or its back isn't flat there)
double throughDepth(const animus::Mesh& m, animus::Id f);

enum class Pushed { No, Moved, Through };   // (Through: a hole cut, or a part cut off)
// f moved along its way out by dist (inwards: less than 0). As far as its back or past it, in a solid: through it,
// leaving a hole. No: it can't be (m as it was)
Pushed pushFace(animus::Mesh& m, animus::Id f, double dist);

// p put exactly on the corner, else the edge, else the face within tol of it (else as it is)
animus::Vec3 settle(const animus::Mesh& m, const animus::Vec3& p, double tol = 3e-4);

// The edges between two flat faces of one plane taken out (a cube of twelve triangles: six squares again)
void mergeFlat(animus::Mesh& m);

} // namespace spatia
