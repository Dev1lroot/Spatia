#include "common/ground.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace spatia {

void Ground::standable(const Model& m, std::vector<Tri>& out) {
    for (const ModelBatch& b : m.batches)
        for (size_t i = 0; i + 2 < b.indices.size() && b.solid; i += 3) {
            if (b.indices[i] >= b.verts.size() || b.indices[i + 1] >= b.verts.size() || b.indices[i + 2] >= b.verts.size()) continue;
            Tri t;
            std::copy(b.verts[b.indices[i]].pos, b.verts[b.indices[i]].pos + 3, t.a);
            std::copy(b.verts[b.indices[i + 1]].pos, b.verts[b.indices[i + 1]].pos + 3, t.b);
            std::copy(b.verts[b.indices[i + 2]].pos, b.verts[b.indices[i + 2]].pos + 3, t.c);
            const float e1[3] = {t.b[0] - t.a[0], t.b[1] - t.a[1], t.b[2] - t.a[2]}, e2[3] = {t.c[0] - t.a[0], t.c[1] - t.a[1], t.c[2] - t.a[2]};
            const float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
            const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (len > 1e-12f && std::fabs(n[1] / len) > 0.64f) out.push_back(t);
        }
}

void Ground::build(const Model& m) {
    tris_.clear(), cells_.clear();
    standable(m, tris_);
    float mn[2] = {1e30f, 1e30f}, mx[2] = {-1e30f, -1e30f};
    for (const Tri& t : tris_)
        for (const float* p : {t.a, t.b, t.c}) mn[0] = std::min(mn[0], p[0]), mn[1] = std::min(mn[1], p[2]), mx[0] = std::max(mx[0], p[0]), mx[1] = std::max(mx[1], p[2]);
    if (tris_.empty()) mn[0] = mn[1] = 0, mx[0] = mx[1] = 1;
    min_[0] = mn[0], min_[1] = mn[1];
    cell_ = std::max({2.0f, (mx[0] - mn[0]) / 2047, (mx[1] - mn[1]) / 2047});
    nx_ = std::clamp(int((mx[0] - mn[0]) / cell_) + 1, 1, 2048);
    nz_ = std::clamp(int((mx[1] - mn[1]) / cell_) + 1, 1, 2048);
    cells_.assign(size_t(nx_) * size_t(nz_), {});
    for (uint32_t i = 0; i < tris_.size(); ++i) {
        const Tri& t = tris_[i];
        const float x0 = std::min({t.a[0], t.b[0], t.c[0]}), x1 = std::max({t.a[0], t.b[0], t.c[0]});
        const float z0 = std::min({t.a[2], t.b[2], t.c[2]}), z1 = std::max({t.a[2], t.b[2], t.c[2]});
        const int i0 = std::clamp(int((x0 - min_[0]) / cell_), 0, nx_ - 1), i1 = std::clamp(int((x1 - min_[0]) / cell_), 0, nx_ - 1);
        const int k0 = std::clamp(int((z0 - min_[1]) / cell_), 0, nz_ - 1), k1 = std::clamp(int((z1 - min_[1]) / cell_), 0, nz_ - 1);
        for (int k = k0; k <= k1; ++k)
            for (int j = i0; j <= i1; ++j) cells_[size_t(k) * size_t(nx_) + size_t(j)].push_back(i);
    }
    cx_ = (mn[0] <= 0 && mx[0] >= 0) ? 0 : (mn[0] + mx[0]) / 2, cz_ = (mn[1] <= 0 && mx[1] >= 0) ? 0 : (mn[1] + mx[1]) / 2;
}

float Ground::onTri(const float* a, const float* b, const float* c, float x, float z, bool& inside) {
    inside = false;
    const float d = (b[2] - c[2]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[2] - c[2]);
    if (std::fabs(d) < 1e-12f) return 0;
    const float u = ((b[2] - c[2]) * (x - c[0]) + (c[0] - b[0]) * (z - c[2])) / d;
    const float v = ((c[2] - a[2]) * (x - c[0]) + (a[0] - c[0]) * (z - c[2])) / d;
    const float w = 1 - u - v;
    if (u < -1e-4f || v < -1e-4f || w < -1e-4f) return 0;
    inside = true;
    return u * a[1] + v * b[1] + w * c[1];
}

float Ground::at(float x, float z, float fromY, float step) const {
    float best = -std::numeric_limits<float>::infinity();
    const int j = int(std::floor((x - min_[0]) / cell_)), k = int(std::floor((z - min_[1]) / cell_));
    if (j < 0 || k < 0 || j >= nx_ || k >= nz_) return best;
    for (uint32_t i : cells_[size_t(k) * size_t(nx_) + size_t(j)]) {
        bool in = false;
        const float y = onTri(tris_[i].a, tris_[i].b, tris_[i].c, x, z, in);
        if (in && y <= fromY + step && y > best) best = y;
    }
    return best;
}

} // namespace spatia
