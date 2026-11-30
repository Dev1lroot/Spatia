#pragma once
// A .forma read into Forma's own model (forma::ModelState, Forma/src/core: no Qt), as Forma's NativeFormat reads it,
// for what only Forma's kernel can do with it: a world's entities (doors, buttons, actors) split into moving parts and
// posed between their states as Forma's Game Mode does (core/Animation.h). And Forma's meshes into Spatia's batches,
// Y up, to draw them.
#include "common/model.hpp"
#include "core/Bake.h"
#include "core/Document.h"
#include <functional>
#include <string>
#include <vector>

namespace spatia {

bool readFormaState(const std::vector<uint8_t>& bytes, forma::ModelState& out, std::string& error);

// a Forma mesh (Z up) as batches of `out` (Y up), placed by xf (Forma's), its faces' materials as they are (they index
// the same materials as out's, read from the same file); part: the batches' part. Returns its triangles.
// (solid: walked on and into; chartOf: a face's baked-shadow chart, if the level is baked. Its faces as Forma shows
// them: smoothed across soft and smooth edges, textured as Forma lays them, their painted layers over them)
size_t appendFormaMesh(const forma::Mesh& mesh, const forma::Mat4& xf, int part, Model& out, bool solid = true,
                       const std::function<const forma::BakeChart*(forma::Id face)>& chartOf = {});
// Forma's coordinates (Z up) to Spatia's (Y up), for a matrix: C * m (C: (x, y, z) -> (x, z, -y))
void formaToSpatia(const forma::Mat4& m, float out[16]);

} // namespace spatia
