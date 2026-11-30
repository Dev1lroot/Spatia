#pragma once
// What can be stood on: a model's triangles that face up enough (more than 50 degrees from upright), in a grid over
// x, z for quick finding. The host lets props fall onto it; the game walks on it.
#include "common/model.hpp"
#include <cstdint>
#include <vector>

namespace spatia {

class Ground {
public:
    struct Tri { float a[3], b[3], c[3]; };
    static void standable(const Model& m, std::vector<Tri>& out);   // (a model's triangles that can be stood on)
    void build(const Model& m);
    bool empty() const { return tris_.empty(); }
    // the highest ground under (x, z) no higher than fromY + step; -inf when there is none
    float at(float x, float z, float fromY, float step = 0.35f) const;
    static float onTri(const float* a, const float* b, const float* c, float x, float z, bool& inside);
    float centreX() const { return cx_; }
    float centreZ() const { return cz_; }

private:
    std::vector<Tri> tris_;
    std::vector<std::vector<uint32_t>> cells_;
    float min_[2] = {0, 0}, cell_ = 2, cx_ = 0, cz_ = 0;
    int nx_ = 0, nz_ = 0;
};

} // namespace spatia
