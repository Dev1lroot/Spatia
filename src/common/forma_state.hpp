#pragma once
// A .forma read into Forma's own model (animus::ModelState, Animus/src/core: no Qt), as Forma's NativeFormat reads it,
// for what only Forma's kernel (Animus) can do with it: a world's entities (doors, buttons, actors) split into moving parts and
// posed between their states as Forma's Game Mode does (core/Animation.h). And Forma's meshes into Spatia's batches,
// Y up, to draw them.
#include "common/model.hpp"
#include "core/Bake.h"
#include "core/Document.h"
#include <functional>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <vector>

namespace spatia {

// materials: whole (colours, pictures, maps, surfaces, shaders: to draw it, client/level_renderer), else only their
// names (what geometry and physics need)
bool readFormaState(const std::vector<uint8_t>& bytes, forma::ModelState& out, std::string& error, bool materials = false);
// one of Forma's materials (its JSON) whole: its colours, pictures, maps, surface and shader (common/forma_model.cpp)
forma::Material readFormaMaterial(const nlohmann::json& material);

// a Forma mesh (Z up) as batches of `out` (Y up), placed by xf (Forma's), its faces' materials as they are (they index
// the same materials as out's, read from the same file); part: the batches' part. Returns its triangles.
// (solid: walked on and into; chartOf: a face's baked-shadow chart, if the level is baked. Its faces as Forma shows
// them: smoothed across soft and smooth edges, textured as Forma lays them, their painted layers over them)
size_t appendFormaMesh(const forma::Mesh& mesh, const forma::Mat4& xf, int part, Model& out, bool solid = true,
                       const std::function<const forma::BakeChart*(forma::Id face)>& chartOf = {}, bool doubleSided = false);
// Forma's coordinates (Z up) to Spatia's (Y up), for a matrix: C * m (C: (x, y, z) -> (x, z, -y))
void formaToSpatia(const forma::Mat4& m, float out[16]);

// A face's Material Brush paint (its "mask": core/PaintMask.h) as Forma writes it, its pictures inlined ("data"),
// read as Forma reads it (Animus: readMaskPicture, finishedMask): made as small as it can be for its face (corners:
// its outline; fewer than 3, kept as it is) and taken from the model's budget (kMaxMaskBytes, all its meshes' paint
// together: what does not fit is left out, and budget.over says so). Null if there is none, it can't be read, or it
// does not fit. Safe to run on several threads at once (one budget for them all).
std::shared_ptr<const forma::FaceMask> readFormaMask(const nlohmann::json& o, int materials, const std::vector<forma::Vec3>& corners,
                                                     forma::MaskBudget& budget);
// A face's mask as layers over it (laid out on out.masks): over its triangles' corners, three a triangle, each made by
// corner(k, material) (its place, normal, uv ...: as the face's own) at pointAt(k) (the mesh's own coordinates, as
// the mask's); batchFor(material, page, colour) the batch each layer goes in (material -1: the colour's). Returns
// its triangles.
size_t appendMaskLayers(Model& out, const forma::FaceMask& mask, size_t corners, const std::function<forma::Vec3(size_t)>& pointAt,
                        const std::function<ModelVertex(size_t, int)>& corner, const std::function<ModelBatch&(int, int, bool)>& batchFor);

} // namespace spatia
