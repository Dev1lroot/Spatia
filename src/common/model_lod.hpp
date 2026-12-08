#pragma once
// A level cut into chunks for drawing: each batch's triangles split by where they are (cells of the ground, x and z),
// so the renderer draws only the chunks in view and, of detail (ModelBatch::farCut), only those near enough. What
// moves (morphs, bones) stays whole. Collision and rays use the level as it was: this is for drawing only.
#include "common/model.hpp"

namespace spatia {

// cell: metres a chunk across (detail: half that, it is cut off nearer). Batches smaller than a chunk stay as they are.
void chunkModel(Model& m, float cell = 32);

} // namespace spatia
