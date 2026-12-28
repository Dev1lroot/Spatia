#include "common/avatar_stream.hpp"
#include "common/net.hpp"
#include "engine/identity.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <miniz.h>
#include <random>
#include <unordered_map>

namespace spatia::stream {

namespace {
void deflate(const std::vector<uint8_t>& in, std::vector<uint8_t>& out, int level) {
    mz_ulong n = mz_compressBound(mz_ulong(in.size()));
    out.resize(n);
    if (mz_compress2(out.data(), &n, in.data(), mz_ulong(in.size()), level) != MZ_OK) n = 0;
    out.resize(n);
}
bool inflate(const std::vector<uint8_t>& in, std::vector<uint8_t>& out, size_t exact) {
    out.resize(exact);
    mz_ulong n = mz_ulong(exact);
    return mz_uncompress(out.data(), &n, in.data(), mz_ulong(in.size())) == MZ_OK && n == exact;
}
void put(Writer& w, const vec3& v) { w.f32(v.x), w.f32(v.y), w.f32(v.z); }
vec3 get3(Reader& r) {
    vec3 v;
    v.x = r.f32(), v.y = r.f32(), v.z = r.f32();
    return v;
}
bool near0(const vec3& v, float most) { return std::fabs(v.x) < most && std::fabs(v.y) < most && std::fabs(v.z) < most; }
double getAt(Reader& r) { const double t = r.raw<double>(); return std::isfinite(t) ? t : 0; }

// a texture as the viewers get it: no bigger than this, and never the file it came from
std::vector<uint8_t> smaller(const std::vector<uint8_t>& file, bool alpha) {
    constexpr int MOST = 1024;
    Image img;
    std::vector<uint8_t> out;
    if (file.empty() || !decodePng(file, img) || img.w <= 0 || img.h <= 0) return out;
    while (img.w > MOST || img.h > MOST) {
        Image h;
        h.w = std::max(1, img.w / 2), h.h = std::max(1, img.h / 2);
        h.rgba.resize(size_t(h.w) * size_t(h.h) * 4);
        for (int y = 0; y < h.h; ++y)
            for (int x = 0; x < h.w; ++x)
                for (int c = 0; c < 4; ++c) {
                    const int x1 = std::min(2 * x + 1, img.w - 1), y1 = std::min(2 * y + 1, img.h - 1);
                    h.px(x, y)[c] = uint8_t((img.px(2 * x < img.w ? 2 * x : x1, std::min(2 * y, img.h - 1))[c] + img.px(x1, std::min(2 * y, img.h - 1))[c] +
                                             img.px(std::min(2 * x, img.w - 1), y1)[c] + img.px(x1, y1)[c] + 2) / 4);
                }
        img = std::move(h);
    }
    if (alpha) encodePng(img, out);
    else encodeJpg(img, 88, out);
    return out;
}
// numbers as few bytes as they take, small ones either side of zero first
void putVar(std::vector<uint8_t>& b, uint32_t v) {
    while (v >= 128) b.push_back(uint8_t(v | 128)), v >>= 7;
    b.push_back(uint8_t(v));
}
uint32_t zig(int32_t v) { return (uint32_t(v) << 1) ^ uint32_t(v >> 31); }
int32_t zag(uint32_t v) { return int32_t(v >> 1) ^ -int32_t(v & 1); }
struct Vars {
    const std::vector<uint8_t>& b;
    size_t at = 0;
    bool ok = true;
    uint32_t get() {
        uint32_t v = 0;
        for (int s = 0; s < 35; s += 7) {
            if (at >= b.size()) return ok = false, 0;
            const uint8_t c = b[at++];
            v |= uint32_t(c & 127) << s;
            if (c < 128) return v;
        }
        return ok = false, 0;
    }
};
// packed with its size when opened before it; opened at most `most` big
std::vector<uint8_t> pack(const std::vector<uint8_t>& raw, int level) {
    std::vector<uint8_t> z;
    deflate(raw, z, level);
    Writer w;
    w.u32(uint32_t(raw.size()));
    w.fixed(z.data(), z.size());
    return std::move(w.buf);
}
bool unpack(const std::vector<uint8_t>& b, std::vector<uint8_t>& raw, size_t most) {
    uint32_t size = 0;
    if (b.size() < 5) return false;
    std::memcpy(&size, b.data(), 4);
    return size > 0 && size <= most && size_t(size) <= b.size() * 1100 && inflate({b.begin() + 4, b.end()}, raw, size);
}
uint32_t randomId() {
    uint32_t v = 0;
    const std::vector<uint8_t> r = randomBytes(4);
    std::memcpy(&v, r.data(), std::min<size_t>(4, r.size()));
    return v;
}
} // namespace

Kind kindOf(const std::vector<uint8_t>& p) { return !p.empty() && p[0] >= PICTURE && p[0] <= FRAME ? Kind(p[0]) : Kind(0); }

// ---- pictures ----
std::vector<uint8_t> packPicture(Picture& p, int quality) {
    const int n = p.img.w;
    std::vector<uint8_t> bits((size_t(n) * size_t(n) + 7) / 8, 0), packed, jpg;
    // beyond its edge: each 16 x 16 block's own colours there averaged, so the JPEG has no hard edge to blur
    uint8_t last[3] = {128, 128, 128};
    for (int by = 0; by < n; by += 16)
        for (int bx = 0; bx < n; bx += 16) {
            int sum[3] = {}, k = 0;
            for (int y = by; y < std::min(n, by + 16); ++y)
                for (int x = bx; x < std::min(n, bx + 16); ++x)
                    if (const uint8_t* c = p.img.px(x, y); c[3] >= 128) sum[0] += c[0], sum[1] += c[1], sum[2] += c[2], ++k;
            if (k)
                for (int c = 0; c < 3; ++c) last[c] = uint8_t(sum[c] / k);
            for (int y = by; y < std::min(n, by + 16); ++y)
                for (int x = bx; x < std::min(n, bx + 16); ++x) {
                    uint8_t* c = p.img.px(x, y);
                    const size_t i = size_t(y) * size_t(n) + size_t(x);
                    if (c[3] >= 128) bits[i / 8] |= uint8_t(1u << (i % 8));
                    else std::copy(last, last + 3, c);
                }
        }
    deflate(bits, packed, 1);
    encodeJpg(p.img, quality, jpg);
    Writer w;
    w.u8(PICTURE);
    w.raw(p.at);
    put(w, p.middle), put(w, p.eye);
    w.f32(p.half);
    w.u16(uint16_t(n));
    w.bytes(packed), w.bytes(jpg);
    return std::move(w.buf);
}

bool readPicture(const std::vector<uint8_t>& packet, Picture& p) {
    Reader r(packet);
    if (r.u8() != PICTURE) return false;
    p.at = getAt(r);
    p.middle = get3(r), p.eye = get3(r);
    p.half = r.f32();
    const int n = r.u16();
    const std::vector<uint8_t> packed = r.bytes(256 * 1024), jpg = r.bytes(900 * 1024);
    if (!r.done() || n < 16 || n > MAX_PICTURE || !(p.half > 0.01f && p.half < 50) || !near0(p.middle, 1e5f) || !near0(p.eye, 1e5f)) return false;
    std::vector<uint8_t> bits;
    if (!inflate(packed, bits, (size_t(n) * size_t(n) + 7) / 8) || !decodePng(jpg, p.img) || p.img.w != n || p.img.h != n) return false;
    for (size_t i = 0; i < size_t(n) * size_t(n); ++i) p.img.rgba[i * 4 + 3] = bits[i / 8] >> (i % 8) & 1 ? 255 : 0;
    return true;
}

mat4 standMat(const Stand& s) { return mat4::translate(s.pos) * mat4::rotateY(s.yaw); }

// ---- the owner's side of the surface ----
bool Surface::make(std::shared_ptr<const Model> m, uint32_t newId, const std::vector<uint8_t>* parts, const std::vector<int>* textures, const std::vector<float>* hues,
                   std::string& error) {
    m_ = std::move(m), id = newId;
    src_.clear(), tris_.clear(), look.clear(), clear_.clear();
    std::vector<uint32_t> which;
    std::vector<uint8_t> used(m_->materials.size(), 0);
    for (size_t b = 0; b < m_->batches.size(); ++b) {
        const ModelBatch& bt = m_->batches[b];
        if (bt.verts.empty() || bt.indices.empty() || bt.layer || bt.shell || bt.maskPage >= 0) continue;
        if (parts && bt.part >= 0 && (size_t(bt.part) >= parts->size() || !(*parts)[size_t(bt.part)])) continue;
        which.push_back(uint32_t(b));
        if (bt.material >= 0 && size_t(bt.material) < used.size()) used[size_t(bt.material)] = 1;
    }
    Writer w;
    w.u32(uint32_t(m_->materials.size()) + 1);
    for (size_t i = 0; i <= m_->materials.size(); ++i) {   // (what it looks like: no names, maps or shaders; the last: none)
        static const ModelMaterial none = [] { ModelMaterial n; n.color[0] = n.color[1] = n.color[2] = 0.9f; return n; }();
        const ModelMaterial& mt = i < m_->materials.size() && used[i] ? m_->materials[i] : none;
        for (float c : mt.color) w.f32(c);
        for (float c : mt.emission) w.f32(c);
        w.f32(mt.opacity), w.f32(mt.baseStrength), w.f32(mt.metallic), w.f32(mt.roughness);
        w.f32(hues && i < hues->size() ? (*hues)[i] : 0);
        w.u8(uint8_t((mt.blend ? 1 : 0) | (mt.cutout ? 2 : 0) | (mt.pbr ? 4 : 0)));
        const int k = &mt != &none && textures && i < textures->size() ? (*textures)[i] : -1;
        const std::vector<uint8_t>& tex = k >= 0 && size_t(k) < m_->extraTextures.size() ? m_->extraTextures[size_t(k)] : mt.texture;
        w.bytes(smaller(tex, mt.blend || mt.cutout));
        w.bytes(smaller(mt.emissionMap, false));
        clear_.push_back(mt.blend || mt.cutout || mt.color[3] * mt.opacity < 0.999f);
    }
    // the parts worn, their vertices in the same place made one point
    struct Key {
        float f[10];
        uint16_t b[4];
        bool operator==(const Key& o) const { return std::memcmp(this, &o, sizeof *this) == 0; }
    };
    struct Hash {
        size_t operator()(const Key& k) const {
            uint64_t h = 1469598103934665603ull;
            for (size_t i = 0; i < sizeof k; ++i) h = (h ^ reinterpret_cast<const uint8_t*>(&k)[i]) * 1099511628211ull;
            return size_t(h);
        }
    };
    for (uint32_t b : which) {
        const ModelBatch& bt = m_->batches[b];
        std::unordered_map<Key, uint32_t, Hash> at;
        std::vector<uint32_t> of(bt.verts.size());
        for (uint32_t v = 0; v < bt.verts.size(); ++v) {
            const ModelVertex& x = bt.verts[v];
            Key k;
            std::memset(&k, 0, sizeof k);
            std::copy(x.pos, x.pos + 3, k.f), std::copy(x.normal, x.normal + 3, k.f + 3), std::copy(x.weight, x.weight + 4, k.f + 6);
            std::copy(x.bone, x.bone + 4, k.b);
            const auto [it, fresh] = at.try_emplace(k, uint32_t(src_.size()));
            if (fresh) src_.push_back({b, v});
            of[v] = it->second;
        }
        for (size_t i = 0; i + 2 < bt.indices.size(); i += 3) {
            Tri t;
            for (size_t k = 0; k < 3; ++k) {
                const uint32_t v = bt.indices[i + k];
                t.p[k] = of[v];
                for (int c = 0; c < 2; ++c) t.uv[k][c] = std::clamp(std::isfinite(bt.verts[v].uv[c]) ? bt.verts[v].uv[c] : 0.0f, -1000.0f, 1000.0f);
            }
            if (t.p[0] == t.p[1] || t.p[1] == t.p[2] || t.p[0] == t.p[2]) continue;
            const ModelVertex &x0 = bt.verts[bt.indices[i]], &x1 = bt.verts[bt.indices[i + 1]], &x2 = bt.verts[bt.indices[i + 2]];
            const vec3 e1(x1.pos[0] - x0.pos[0], x1.pos[1] - x0.pos[1], x1.pos[2] - x0.pos[2]), e2(x2.pos[0] - x0.pos[0], x2.pos[1] - x0.pos[1], x2.pos[2] - x0.pos[2]);
            t.turned = dot(cross(e1, e2), vec3(x0.normal[0] + x1.normal[0] + x2.normal[0], x0.normal[1] + x1.normal[1] + x2.normal[1], x0.normal[2] + x1.normal[2] + x2.normal[2])) < 0;
            t.material = bt.material >= 0 && size_t(bt.material) < m_->materials.size() ? uint32_t(bt.material) : uint32_t(m_->materials.size());
            tris_.push_back(t);
        }
    }
    nextAt_.assign(src_.size() + 1, 0);
    for (const Tri& t : tris_)
        for (uint32_t p : t.p) ++nextAt_[p + 1];
    for (size_t i = 0; i < src_.size(); ++i) nextAt_[i + 1] += nextAt_[i];
    next_.resize(tris_.size() * 3);
    {
        std::vector<uint32_t> fill(nextAt_.begin(), nextAt_.end() - 1);
        for (uint32_t i = 0; i < tris_.size(); ++i)
            for (uint32_t p : tris_[i].p) next_[fill[p]++] = i;
    }
    if (tris_.empty()) return error = "nothing of it is shown", false;
    if (src_.size() > MAX_POINTS || tris_.size() > MAX_TRIANGLES || w.buf.size() > MAX_LOOK) return error = "it is too detailed for its surface to be streamed", false;
    look = pack(w.buf, 6);
    return true;
}

std::vector<uint8_t> Surface::piece(size_t offset) const {
    Writer w;
    w.u8(LOOK);
    w.u32(id), w.u32(uint32_t(look.size())), w.u32(uint32_t(offset));
    w.bytes(look.data() + offset, std::min(LOOK_PIECE, look.size() - offset));
    return std::move(w.buf);
}

std::vector<vec3> Surface::pose(const std::vector<mat4>& bones, const std::vector<float>& morphs, const mat4& root) const {
    std::vector<vec3> pts(src_.size());
    uint32_t batch = ~0u;   // (by batch: which of its blend shapes are at work)
    std::vector<std::pair<const float*, float>> act;
    for (size_t i = 0; i < src_.size(); ++i) {
        const auto [b, vi] = src_[i];
        const ModelBatch& bt = m_->batches[b];
        if (b != batch) {
            batch = b, act.clear();
            for (const ModelMorphDelta& d : bt.morphs)
                if (d.morph >= 0 && size_t(d.morph) < morphs.size() && std::fabs(morphs[size_t(d.morph)]) > 0.002f) act.push_back({d.delta.data(), morphs[size_t(d.morph)]});
        }
        const ModelVertex& v = bt.verts[vi];
        vec3 p(v.pos[0], v.pos[1], v.pos[2]);
        for (const auto& [d, k] : act) p += vec3(d[size_t(vi) * 3], d[size_t(vi) * 3 + 1], d[size_t(vi) * 3 + 2]) * k;
        vec3 q(0, 0, 0);
        float sum = 0;
        for (int k = 0; k < 4; ++k)
            if (v.weight[k] > 0 && v.bone[k] < bones.size()) q += bones[v.bone[k]].transformPoint(p) * v.weight[k], sum += v.weight[k];
        pts[i] = sum > 0.001f ? q : root.transformPoint(p);
        if (!(std::fabs(pts[i].x) < 1e5f && std::fabs(pts[i].y) < 1e5f && std::fabs(pts[i].z) < 1e5f)) pts[i] = vec3(0, 0, 0);
    }
    return pts;
}

std::vector<uint8_t> Surface::seen(const std::vector<vec3>& pts, const std::vector<vec3>& eyes) const {
    constexpr int N = 384;
    std::vector<uint8_t> out(tris_.size(), 0);
    vec3 lo(1e30f, 1e30f, 1e30f), hi(-1e30f, -1e30f, -1e30f);
    for (const vec3& p : pts) lo = vec3(std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)), hi = vec3(std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z));
    const vec3 mid = (lo + hi) * 0.5f;
    const float R = std::max(0.05f, length(hi - lo) * 0.5f);
    std::vector<float> depth(size_t(N) * N), far(size_t(N) * N);
    std::vector<vec3> at(pts.size());   // x y in pixels, z how far ahead
    for (const vec3& eye : eyes) {
        const vec3 to = mid - eye;
        const float dist = length(to);
        const vec3 f = dist > 0.01f ? to * (1 / dist) : vec3(0, 0, -1);
        const vec3 s = normalize(cross(f, std::fabs(f.y) > 0.99f ? vec3(0, 0, 1) : vec3(0, 1, 0))), u = cross(s, f);
        // (its whole ball in the picture; from within it, as wide as can be: what is outside counts as seen)
        const float half = dist > R * 1.2f ? std::tan(std::asin(R / dist)) : 1.6f, k = float(N) / 2 / half, NEAREST = 0.03f;
        for (size_t i = 0; i < pts.size(); ++i) {
            const vec3 d = pts[i] - eye;
            const float z = dot(d, f);
            at[i] = z > NEAREST ? vec3(float(N) / 2 + dot(d, s) / z * k, float(N) / 2 + dot(d, u) / z * k, z) : vec3(0, 0, -1);
        }
        std::fill(depth.begin(), depth.end(), 1e30f);
        for (const Tri& t : tris_) {   // what stands in front
            if (clear_[t.material]) continue;
            const vec3 &a = at[t.p[0]], &b = at[t.p[1]], &c = at[t.p[2]];
            if (a.z < 0 || b.z < 0 || c.z < 0) continue;
            const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
            if (std::fabs(area) < 1e-6f) continue;
            const int x0 = std::max(0, int(std::ceil(std::min({a.x, b.x, c.x}) - 0.5f))), x1 = std::min(N - 1, int(std::floor(std::max({a.x, b.x, c.x}) - 0.5f)));
            const int y0 = std::max(0, int(std::ceil(std::min({a.y, b.y, c.y}) - 0.5f))), y1 = std::min(N - 1, int(std::floor(std::max({a.y, b.y, c.y}) - 0.5f)));
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) {
                    const float px = float(x) + 0.5f, py = float(y) + 0.5f;
                    const float wa = ((b.x - px) * (c.y - py) - (b.y - py) * (c.x - px)) / area, wb = ((c.x - px) * (a.y - py) - (c.y - py) * (a.x - px)) / area, wc = 1 - wa - wb;
                    if (wa < 0 || wb < 0 || wc < 0) continue;
                    float& d = depth[size_t(y) * N + size_t(x)];
                    d = std::min(d, 1 / (wa / a.z + wb / b.z + wc / c.z));
                }
        }
        // the farthest of each pixel's neighbours: what is by an edge is seen, not lost to a pixel's rounding
        for (int y = 0; y < N; ++y)
            for (int x = 0; x < N; ++x) {
                float m = 0;
                for (int yy = std::max(0, y - 1); yy <= std::min(N - 1, y + 1); ++yy)
                    for (int xx = std::max(0, x - 1); xx <= std::min(N - 1, x + 1); ++xx) m = std::max(m, depth[size_t(yy) * N + size_t(xx)]);
                far[size_t(y) * N + size_t(x)] = m;
            }
        // (its back, seen into an open coat or skirt: only where nothing at all is before it; on a closed body, never)
        bool back = false;
        auto shows = [&](float x, float y, float z) {
            const int px = int(std::floor(x)), py = int(std::floor(y));
            if (px < 0 || py < 0 || px >= N || py >= N) return true;
            const size_t k = size_t(py) * N + size_t(px);
            return back ? depth[k] < 1e29f && z <= depth[k] + 0.001f : z <= far[k] + 0.004f;
        };
        for (size_t i = 0; i < tris_.size(); ++i) {
            if (out[i]) continue;
            const vec3 &a = at[tris_[i].p[0]], &b = at[tris_[i].p[1]], &c = at[tris_[i].p[2]];
            if (a.z < 0 || b.z < 0 || c.z < 0) {   // (at the eye itself, or behind it)
                out[i] = a.z > 0 || b.z > 0 || c.z > 0;
                continue;
            }
            // its corners (a back's: shared with the front at the edges, so not those), its middle and, for a big one, more
            back = !clear_[tris_[i].material] && ((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x) < 0) != tris_[i].turned;
            bool s1 = !back && (shows(a.x, a.y, a.z) || shows(b.x, b.y, b.z) || shows(c.x, c.y, c.z));
            const float span = std::max({std::fabs(a.x - b.x), std::fabs(b.x - c.x), std::fabs(c.x - a.x), std::fabs(a.y - b.y), std::fabs(b.y - c.y), std::fabs(c.y - a.y)});
            const int n = std::clamp(int(span / 2), 1, 24);
            for (int q = 0; q <= n && !s1; ++q)
                for (int w = 0; w <= n - q && !s1; ++w) {
                    const float wa = (float(q) + 0.33f) / (float(n) + 1), wb = (float(w) + 0.33f) / (float(n) + 1), wc = 1 - wa - wb;
                    s1 = shows(a.x * wa + b.x * wb + c.x * wc, a.y * wa + b.y * wb + c.y * wc, 1 / (wa / a.z + wb / b.z + wc / c.z));
                }
            out[i] = s1;
        }
    }
    return out;
}

std::vector<uint8_t> Surface::seenRound(const std::vector<vec3>& pts, vec3 eye, float turn, bool sidesOnly) const {
    vec3 mid(0, 0, 0);
    for (const vec3& p : pts) mid += p;
    mid = mid * (1.0f / float(std::max<size_t>(1, pts.size())));
    const vec3 d = eye - mid;
    const vec3 f = normalize(d), s = normalize(cross(std::fabs(f.y) > 0.99f ? vec3(0, 0, 1) : vec3(0, 1, 0), f)), u = cross(f, s);
    const float r = length(d), c = std::cos(turn), k = std::sin(turn);
    if (sidesOnly) return seen(pts, {mid + (f * c + s * k) * r, mid + (f * c - s * k) * r});
    return seen(pts, {eye, mid + (f * c + s * k) * r, mid + (f * c - s * k) * r, mid + (f * c + u * k * 0.6f) * r, mid + (f * c - u * k * 0.6f) * r});
}

std::vector<uint8_t> Surface::patch(const std::vector<uint8_t>& show, Viewer& v, float step) const {
    v.patch = randomId(), v.given = show, v.given.resize(tris_.size(), 0);
    v.order.clear(), v.was.clear(), v.seq = 0, v.step = step;
    // their order: walked from face to neighbouring face, from faces picked at random (near ones stay near, which packs
    // well; nothing of the model's own order is left)
    std::mt19937 rng(randomId());
    std::vector<uint32_t> starts, walk;
    for (uint32_t i = 0; i < tris_.size(); ++i)
        if (v.given[i]) starts.push_back(i);
    std::shuffle(starts.begin(), starts.end(), rng);
    std::vector<uint8_t> done(tris_.size(), 0);
    std::vector<uint32_t> number(src_.size(), ~0u);
    walk.reserve(starts.size());
    for (uint32_t s : starts) {
        if (done[s]) continue;
        done[s] = 1;
        size_t head = walk.size();
        walk.push_back(s);
        for (; head < walk.size(); ++head) {
            uint32_t q[3] = {0, 1, 2};
            std::shuffle(q, q + 3, rng);
            for (uint32_t k : q) {
                const uint32_t p = tris_[walk[head]].p[k];
                if (number[p] == ~0u) number[p] = uint32_t(v.order.size()), v.order.push_back(p);
                for (uint32_t n = nextAt_[p]; n < nextAt_[p + 1]; ++n)
                    if (const uint32_t t = next_[n]; v.given[t] && !done[t]) done[t] = 1, walk.push_back(t);
            }
        }
    }
    std::map<uint32_t, std::vector<uint32_t>> by;   // (by material)
    for (uint32_t t : walk) by[tris_[t].material].push_back(t);
    std::vector<uint8_t> raw;
    putVar(raw, uint32_t(v.order.size()));
    putVar(raw, uint32_t(by.size()));
    for (const auto& [mat, list] : by) {
        std::map<std::array<int32_t, 3>, uint32_t> vert;   // (a point with a place on the picture)
        std::vector<std::array<int32_t, 3>> verts;
        std::vector<uint32_t> idx;
        for (uint32_t t : list)
            for (size_t k = 0; k < 3; ++k) {
                const std::array<int32_t, 3> key{int32_t(number[tris_[t].p[k]]), int32_t(std::lround(tris_[t].uv[k][0] * 8192)), int32_t(std::lround(tris_[t].uv[k][1] * 8192))};
                const auto [it, fresh] = vert.try_emplace(key, uint32_t(verts.size()));
                if (fresh) verts.push_back(key);
                idx.push_back(it->second);
            }
        putVar(raw, mat), putVar(raw, uint32_t(verts.size())), putVar(raw, uint32_t(idx.size()));
        std::array<int32_t, 3> was{};
        for (int c = 0; c < 3; ++c) {
            was = {};
            for (const auto& x : verts) putVar(raw, zig(x[size_t(c)] - was[size_t(c)])), was = x;
        }
        int32_t last = 0;
        for (uint32_t i : idx) putVar(raw, zig(int32_t(i) - last)), last = int32_t(i);
    }
    Writer w;
    w.u8(PATCH);
    w.u32(id), w.u32(v.patch);
    w.bytes(pack(raw, 1));
    return std::move(w.buf);
}

std::vector<uint8_t> Surface::frame(const std::vector<vec3>& pts, const Stand& stand, double at, Viewer& v, bool whole) const {
    whole = whole || v.was.size() != v.order.size();
    const float c = std::cos(-stand.yaw), s = std::sin(-stand.yaw);
    std::vector<std::array<int32_t, 3>> now(v.order.size());
    for (size_t i = 0; i < now.size(); ++i) {
        const vec3 d = pts[v.order[i]] - stand.pos;
        const vec3 l(d.x * c + d.z * s, d.y, -d.x * s + d.z * c);   // (as seen from where it stands)
        now[i] = {int32_t(std::lround(std::clamp(l.x, -1000.0f, 1000.0f) / v.step)), int32_t(std::lround(std::clamp(l.y, -1000.0f, 1000.0f) / v.step)),
                  int32_t(std::lround(std::clamp(l.z, -1000.0f, 1000.0f) / v.step))};
    }
    // how each moved since the last (whole: from nothing), less how the one before it did: mostly nought
    std::vector<uint8_t> raw;
    raw.reserve(now.size() * 3 + 16);
    for (size_t k = 0; k < 3; ++k) {
        int32_t last = 0;
        for (size_t i = 0; i < now.size(); ++i) {
            const int32_t d = now[i][k] - (whole ? 0 : v.was[i][k]);
            putVar(raw, zig(d - last)), last = d;
        }
    }
    v.was = std::move(now);
    v.seq = whole ? 0 : v.seq + 1;
    Writer w;
    w.u8(FRAME);
    w.u32(v.patch), w.u32(v.seq);
    w.raw(at);
    put(w, stand.pos);
    w.f32(stand.yaw), w.f32(v.step);
    w.bytes(pack(raw, 1));
    return std::move(w.buf);
}

// ---- the viewer's ----
bool readPiece(const std::vector<uint8_t>& packet, Piece& p) {
    Reader r(packet);
    if (r.u8() != LOOK) return false;
    p.id = r.u32(), p.total = r.u32(), p.offset = r.u32();
    p.data = r.bytes(LOOK_PIECE);
    return r.done() && p.total > 4 && p.total <= MAX_LOOK && !p.data.empty() && p.offset <= p.total && p.data.size() <= p.total - p.offset;
}

bool Skin::readLook(const std::vector<uint8_t>& bytes, uint32_t id) {
    materials.clear(), hues.clear();
    model = Model(), pointOf.clear(), points = 0, patchId = 0, whole_ = false;
    std::vector<uint8_t> raw;
    if (!unpack(bytes, raw, MAX_LOOK)) return false;
    Reader r(raw);
    const uint32_t n = r.u32();
    if (!r.ok || n == 0 || n > 4096) return false;
    for (uint32_t i = 0; i < n && r.ok; ++i) {
        ModelMaterial mt;
        for (float& c : mt.color) c = r.f32();
        for (float& c : mt.emission) c = r.f32();
        mt.opacity = r.f32(), mt.baseStrength = r.f32(), mt.metallic = r.f32(), mt.roughness = r.f32();
        hues.push_back(r.f32());
        const uint8_t f = r.u8();
        mt.blend = f & 1, mt.cutout = (f & 2) != 0, mt.pbr = (f & 4) != 0;
        mt.texture = r.bytes(MAX_LOOK), mt.emissionMap = r.bytes(MAX_LOOK);
        materials.push_back(std::move(mt));
    }
    if (!r.done()) return materials.clear(), false;
    lookId = id;
    return true;
}

bool Skin::readPatch(const std::vector<uint8_t>& packet) {
    Reader r(packet);
    if (r.u8() != PATCH || r.u32() != lookId || materials.empty()) return false;
    const uint32_t newId = r.u32();
    const std::vector<uint8_t> packed = r.bytes(1000 * 1024);
    std::vector<uint8_t> raw;
    if (!r.done() || !unpack(packed, raw, 24u << 20)) return false;
    Vars v{raw};
    const uint32_t np = v.get(), nb = v.get();
    if (!v.ok || np == 0 || np > MAX_POINTS || nb > materials.size()) return false;
    Model m;
    std::vector<std::vector<uint32_t>> ofs;
    size_t tris = 0;
    for (uint32_t b = 0; b < nb; ++b) {
        ModelBatch bt;
        const uint32_t mat = v.get(), nv = v.get(), ni = v.get();
        // (each vertex takes 3 bytes at least, each index 1: never more made than came)
        if (!v.ok || mat >= materials.size() || ni % 3 || size_t(nv) * 3 + ni > raw.size() - v.at || (tris += ni / 3) > MAX_TRIANGLES) return false;
        bt.material = int(mat);
        bt.verts.resize(nv);
        std::vector<uint32_t> of(nv);
        uint32_t last = 0;   // (unsigned: whatever is sent, it wraps, and is then checked)
        for (uint32_t& p : of)
            if (p = last += uint32_t(zag(v.get())); p >= np) return false;
        for (int c = 0; c < 2; ++c) {
            last = 0;
            for (ModelVertex& x : bt.verts) last += uint32_t(zag(v.get())), x.uv[c] = float(int32_t(last)) / 8192;
        }
        for (ModelVertex& x : bt.verts) x.pos[0] = x.pos[1] = x.pos[2] = x.normal[0] = x.normal[2] = 0, x.normal[1] = 1;
        bt.indices.resize(ni);
        last = 0;
        for (uint32_t& i : bt.indices)
            if (i = last += uint32_t(zag(v.get())); i >= nv) return false;
        if (!v.ok) return false;
        m.batches.push_back(std::move(bt)), ofs.push_back(std::move(of));
    }
    if (v.at != raw.size()) return false;
    for (const ModelMaterial& mt : materials) m.materials.push_back(mt), dropPictures(m.materials.back());
    m.stats.triangles = uint32_t(tris), m.stats.bytes = packet.size(), m.format = "stream";
    model = std::move(m), pointOf = std::move(ofs), points = np, patchId = newId, whole_ = false;
    return true;
}

Skin::Got Skin::pose(const std::vector<uint8_t>& packet, double& at) {
    Reader r(packet);
    if (r.u8() != FRAME) return Broken;
    const uint32_t patch = r.u32(), seq = r.u32();
    at = getAt(r);
    Stand st;
    st.pos = get3(r), st.yaw = r.f32();
    const float step = r.f32();
    const std::vector<uint8_t> packed = r.bytes(1000 * 1024);
    if (!r.done() || !near0(st.pos, 1e5f) || !(step >= 1e-4f && step < 0.1f)) return Broken;
    if (!points || patch != patchId || (seq != 0 && (!whole_ || seq != seq_ + 1))) return Lost;
    std::vector<uint8_t> raw;
    if (!unpack(packed, raw, points * 15)) return Broken;
    if (seq == 0) was_.assign(points, {0, 0, 0});
    Vars v{raw};
    for (size_t k = 0; k < 3; ++k) {
        uint32_t last = 0;
        for (size_t i = 0; i < points; ++i) last += uint32_t(zag(v.get())), was_[i][k] = int32_t(uint32_t(was_[i][k]) + last);
    }
    if (!v.ok || v.at != raw.size()) return whole_ = false, Broken;
    seq_ = seq, whole_ = true, stand = st;
    std::vector<vec3> pts(points), normals(points, vec3(0, 0, 0));
    for (size_t i = 0; i < points; ++i) pts[i] = vec3(float(was_[i][0]), float(was_[i][1]), float(was_[i][2])) * step;
    for (size_t b = 0; b < model.batches.size(); ++b) {
        const ModelBatch& bt = model.batches[b];
        for (size_t i = 0; i + 2 < bt.indices.size(); i += 3) {
            const uint32_t p[3] = {pointOf[b][bt.indices[i]], pointOf[b][bt.indices[i + 1]], pointOf[b][bt.indices[i + 2]]};
            const vec3 n = cross(pts[p[1]] - pts[p[0]], pts[p[2]] - pts[p[0]]);   // (by its area)
            for (uint32_t q : p) normals[q] += n;
        }
    }
    for (size_t b = 0; b < model.batches.size(); ++b)
        for (size_t i = 0; i < model.batches[b].verts.size(); ++i) {
            ModelVertex& x = model.batches[b].verts[i];
            const uint32_t p = pointOf[b][i];
            const vec3& n = normals[p];
            const float l = std::sqrt(dot(n, n));
            x.pos[0] = pts[p].x, x.pos[1] = pts[p].y, x.pos[2] = pts[p].z;
            if (l > 1e-20f && std::isfinite(l)) x.normal[0] = n.x / l, x.normal[1] = n.y / l, x.normal[2] = n.z / l;
        }
    return Moved;
}

} // namespace spatia::stream
