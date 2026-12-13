#include "common/model_lod.hpp"

#include <cmath>
#include <map>
#include <unordered_map>

namespace spatia {

void chunkModel(Model& m, float cell) {
    std::vector<ModelBatch> out;
    out.reserve(m.batches.size());
    for (ModelBatch& b : m.batches) {
        bool moves = !b.morphs.empty();
        for (size_t i = 0; i < b.verts.size() && !moves; ++i)
            moves = b.verts[i].weight[0] + b.verts[i].weight[1] + b.verts[i].weight[2] + b.verts[i].weight[3] > 0;
        float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};
        for (const ModelVertex& v : b.verts)
            lo[0] = std::min(lo[0], v.pos[0]), hi[0] = std::max(hi[0], v.pos[0]), lo[1] = std::min(lo[1], v.pos[2]), hi[1] = std::max(hi[1], v.pos[2]);
        const float c = b.farCut > 0 ? std::max(4.0f, std::min(cell * 0.5f, b.farCut * 0.25f)) : cell;
        if (moves || b.indices.size() < 3 || (hi[0] - lo[0] <= c && hi[1] - lo[1] <= c)) {
            out.push_back(std::move(b));
            continue;
        }
        // each triangle to the chunk its middle is in; its vertices copied there (shared within the chunk)
        std::map<std::pair<int, int>, size_t> chunkOf;
        std::vector<std::unordered_map<uint32_t, uint32_t>> remap;
        const size_t first = out.size();
        for (size_t t = 0; t + 2 < b.indices.size(); t += 3) {
            float mx = 0, mz = 0;
            for (int k = 0; k < 3; ++k) mx += b.verts[b.indices[t + size_t(k)]].pos[0], mz += b.verts[b.indices[t + size_t(k)]].pos[2];
            const std::pair<int, int> key{int(std::floor(mx / 3 / c)), int(std::floor(mz / 3 / c))};
            auto [it, fresh] = chunkOf.try_emplace(key, out.size());
            if (fresh) {
                ModelBatch nb;
                nb.material = b.material, nb.part = b.part, nb.solid = b.solid, nb.layer = b.layer, nb.shell = b.shell;
                nb.lightmap = b.lightmap, nb.farCut = b.farCut, nb.maskPage = b.maskPage, nb.maskColour = b.maskColour;
                out.push_back(std::move(nb));
                remap.emplace_back();
            }
            ModelBatch& nb = out[it->second];
            auto& rm = remap[it->second - first];
            for (int k = 0; k < 3; ++k) {
                const uint32_t v = b.indices[t + size_t(k)];
                auto [r, added] = rm.try_emplace(v, uint32_t(nb.verts.size()));
                if (added) {
                    nb.verts.push_back(b.verts[v]);
                    if (v < b.maskVerts.size()) nb.maskVerts.push_back(b.maskVerts[v]);   // (a mask layer's: beside it)
                }
                nb.indices.push_back(r->second);
            }
        }
    }
    m.batches = std::move(out);
}

} // namespace spatia
