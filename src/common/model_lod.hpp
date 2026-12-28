#pragma once
// A level cut into chunks for drawing: each batch's triangles split by where they are (cells of the ground, x and z),
// so the renderer draws only the chunks in view and, of detail (ModelBatch::farCut), only those near enough. What
// moves (morphs, bones) stays whole. Collision and rays use the level as it was: this is for drawing only.
#include "common/model.hpp"

namespace spatia {

// cell: metres a chunk across (detail: half that, it is cut off nearer). Batches smaller than a chunk stay as they are.
void chunkModel(Model& m, float cell = 32);
// Each triangle's corners in the order its normals say (counter-clockwise from its front): a part placed mirrored, or a
// file that didn't care, has them the other way round, and would be seen only from behind. Returns those turned.
size_t faceOutward(Model& m);

} // namespace spatia
