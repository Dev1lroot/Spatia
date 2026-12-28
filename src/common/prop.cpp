#include "common/forma_pack.hpp"
#include "common/prop.hpp"
#include "engine/image.hpp"
#include <cstdio>
#include <string>
#include <algorithm>
#include <cmath>
#include <nlohmann/json.hpp>
#include <algorithm>

namespace spatia {

using json = nlohmann::json;

bool readPropConfig(const Files& files, PropConfig& cfg) {
    auto it = files.find("prop.json");
    if (it == files.end()) return false;
    const json j = json::parse(it->second.begin(), it->second.end(), nullptr, false);
    if (!j.is_object()) return false;
    cfg = PropConfig();
    if (j.contains("name") && j.at("name").is_string()) cfg.name = j.at("name").get<std::string>();
    if (j.contains("scale") && j.at("scale").is_number()) cfg.scale = std::clamp(j.at("scale").get<float>(), 0.001f, 1000.0f);
    if (j.contains("grab") && j.at("grab").is_boolean()) cfg.grab = j.at("grab").get<bool>();
    if (j.contains("camera") && j.at("camera").is_boolean()) cfg.camera = j.at("camera").get<bool>();
    if (j.contains("pen") && j.at("pen").is_boolean()) cfg.pen = j.at("pen").get<bool>();
    if (j.contains("wand") && j.at("wand").is_boolean()) cfg.wand = j.at("wand").get<bool>();
    if (j.contains("mop") && j.at("mop").is_boolean()) cfg.mop = j.at("mop").get<bool>();
    if (j.contains("magnet") && j.at("magnet").is_boolean()) cfg.magnet = j.at("magnet").get<bool>();
    if (j.contains("physics") && j.at("physics").is_object()) {
        const json& p = j.at("physics");
        cfg.gravity = true;   // (physics given: it falls, unless it says it doesn't)
        if (p.contains("gravity") && p.at("gravity").is_boolean()) cfg.gravity = p.at("gravity").get<bool>();
        if (p.contains("mass") && p.at("mass").is_number()) cfg.mass = std::clamp(p.at("mass").get<float>(), 0.01f, 10000.0f);
        if (p.contains("friction") && p.at("friction").is_number()) cfg.friction = std::clamp(p.at("friction").get<float>(), 0.0f, 1.0f);
        if (p.contains("bounce") && p.at("bounce").is_number()) cfg.bounce = std::clamp(p.at("bounce").get<float>(), 0.0f, 1.0f);
        if (p.contains("collision") && p.at("collision").is_boolean()) cfg.collide = p.at("collision").get<bool>();
    }
    return true;
}

bool readProp(const std::vector<uint8_t>& bytes, PropConfig& cfg, std::vector<uint8_t>& forma, std::vector<std::pair<std::string, std::string>>& scripts) {
    Files f;
    std::string err;
    forma.clear(), scripts.clear();
    if (!isZip(bytes) || !readZip(bytes, f, err) || !readPropConfig(f, cfg)) return false;
    const json j = json::parse(f.at("prop.json").begin(), f.at("prop.json").end(), nullptr, false);
    if (j.contains("model") && j.at("model").is_string()) {
        const std::string m = cleanPath(j.at("model").get<std::string>());
        std::string low = m;
        std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (isFormaName(low) && f.count(m)) forma = f.at(m);
    }
    if (j.contains("scripts") && j.at("scripts").is_array())
        for (const json& s : j.at("scripts"))
            if (s.is_string())
                if (const auto* d = findIn(f, s.get<std::string>())) scripts.push_back({s.get<std::string>(), std::string(d->begin(), d->end())});
    return true;
}

// ---- props the game makes itself: an OBJ, its .mtl, its pictures, and prop.json ----
namespace {
struct Obj {
    std::string v, vt, vn, f;
    int nv = 0, nt = 0, nn = 0;
    std::string mat;
    void use(const std::string& m) {
        if (m != mat) f += "usemtl " + m + "\n", mat = m;
    }
    // a quad: corners counter-clockwise as seen from its front, their (u, v), its normal
    void quad(const float p[4][3], const float uv[4][2], const float n[3]) {
        char b[160];
        for (int i = 0; i < 4; ++i) {
            std::snprintf(b, sizeof b, "v %.5f %.5f %.5f\n", p[i][0], p[i][1], p[i][2]), v += b;
            std::snprintf(b, sizeof b, "vt %.5f %.5f\n", uv[i][0], uv[i][1]), vt += b;
        }
        std::snprintf(b, sizeof b, "vn %.3f %.3f %.3f\n", n[0], n[1], n[2]), vn += b;
        const int a = nv + 1, t = nt + 1, k = nn + 1;
        std::snprintf(b, sizeof b, "f %d/%d/%d %d/%d/%d %d/%d/%d\nf %d/%d/%d %d/%d/%d %d/%d/%d\n", a, t, k, a + 1, t + 1, k, a + 2, t + 2, k, a, t, k,
                      a + 2, t + 2, k, a + 3, t + 3, k);
        f += b;
        nv += 4, nt += 4, nn += 1;
    }
    // a box from lo to hi, one material
    void box(const std::string& m, float x0, float y0, float z0, float x1, float y1, float z1) {
        use(m);
        static const float uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
        const float faces[6][4][3] = {
            {{x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}},   // +z
            {{x1, y0, z0}, {x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}},   // -z
            {{x1, y0, z1}, {x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}},   // +x
            {{x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0}},   // -x
            {{x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}, {x0, y1, z0}},   // +y
            {{x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}},   // -y
        };
        static const float ns[6][3] = {{0, 0, 1}, {0, 0, -1}, {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}};
        for (int i = 0; i < 6; ++i) quad(faces[i], uv, ns[i]);
    }
    std::vector<uint8_t> text() const {
        const std::string s = "# made by Spatia\nmtllib model.mtl\n" + v + vt + vn + f;
        return {s.begin(), s.end()};
    }
};
std::vector<uint8_t> bytesOf(const std::string& s) { return {s.begin(), s.end()}; }
} // namespace

std::vector<uint8_t> photoProp(const Image& src, float width) {
    if (src.w <= 0 || src.h <= 0 || src.rgba.size() < size_t(src.w) * size_t(src.h) * 4 || !(width > 0)) return {};
    // at most 1024 across: each pixel the mean of those it covers
    const int big = std::max(src.w, src.h), k = (big + 1023) / 1024;
    Image img;
    img.w = std::max(1, src.w / k), img.h = std::max(1, src.h / k);
    img.rgba.resize(size_t(img.w) * size_t(img.h) * 4);
    for (int y = 0; y < img.h; ++y)
        for (int x = 0; x < img.w; ++x) {
            unsigned sum[4] = {0, 0, 0, 0}, n = 0;
            for (int dy = 0; dy < k && y * k + dy < src.h; ++dy)
                for (int dx = 0; dx < k && x * k + dx < src.w; ++dx, ++n)
                    for (int c = 0; c < 4; ++c) sum[c] += src.px(x * k + dx, y * k + dy)[c];
            for (int c = 0; c < 4; ++c) img.px(x, y)[c] = uint8_t(sum[c] / std::max(1u, n));
        }
    std::vector<uint8_t> jpg;
    if (!encodeJpg(img, 90, jpg) || jpg.empty()) return {};
    const float w = width, h = width * float(img.h) / float(img.w), t = 0.003f;
    Obj o;
    o.use("Photo");
    {   // its front (+Z), and its back (-Z: the picture turned, so it reads the right way from there too)
        const float front[4][3] = {{-w / 2, 0, t}, {w / 2, 0, t}, {w / 2, h, t}, {-w / 2, h, t}};
        const float back[4][3] = {{w / 2, 0, -t}, {-w / 2, 0, -t}, {-w / 2, h, -t}, {w / 2, h, -t}};
        static const float uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
        static const float nf[3] = {0, 0, 1}, nb[3] = {0, 0, -1};
        o.quad(front, uv, nf), o.quad(back, uv, nb);
    }
    {   // its edges: a thin white rim
        o.use("Edge");
        static const float uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
        const float top[4][3] = {{-w / 2, h, t}, {w / 2, h, t}, {w / 2, h, -t}, {-w / 2, h, -t}};
        const float bot[4][3] = {{-w / 2, 0, -t}, {w / 2, 0, -t}, {w / 2, 0, t}, {-w / 2, 0, t}};
        const float rgt[4][3] = {{w / 2, 0, t}, {w / 2, 0, -t}, {w / 2, h, -t}, {w / 2, h, t}};
        const float lft[4][3] = {{-w / 2, 0, -t}, {-w / 2, 0, t}, {-w / 2, h, t}, {-w / 2, h, -t}};
        static const float ny[3] = {0, 1, 0}, nyd[3] = {0, -1, 0}, nx[3] = {1, 0, 0}, nxl[3] = {-1, 0, 0};
        o.quad(top, uv, ny), o.quad(bot, uv, nyd), o.quad(rgt, uv, nx), o.quad(lft, uv, nxl);
    }
    Files f;
    f["model.obj"] = o.text();
    f["model.mtl"] = bytesOf("newmtl Photo\nKd 1 1 1\nmap_Kd photo.jpg\nnewmtl Edge\nKd 0.95 0.95 0.93\n");
    f["photo.jpg"] = std::move(jpg);
    f["prop.json"] = bytesOf(R"({"model": "model.obj", "name": "Photo", "grab": true})");
    return writeZip(f);
}

std::vector<uint8_t> cameraProp() {
    Obj o;
    o.box("Body", -0.06f, 0.0f, -0.025f, 0.06f, 0.08f, 0.025f);
    o.box("Lens", -0.024f, 0.016f, -0.062f, 0.024f, 0.064f, -0.025f);
    o.box("Glass", -0.018f, 0.022f, -0.065f, 0.018f, 0.058f, -0.062f);
    o.box("Button", 0.028f, 0.08f, -0.012f, 0.048f, 0.09f, 0.008f);
    o.box("Grip", 0.035f, 0.004f, -0.032f, 0.058f, 0.076f, -0.025f);
    // its screen on its back (the holder's viewfinder is drawn over it)
    o.box("Screen", -CAMERA_SCREEN_W / 2, CAMERA_SCREEN_Y - CAMERA_SCREEN_H / 2, 0.025f, CAMERA_SCREEN_W / 2, CAMERA_SCREEN_Y + CAMERA_SCREEN_H / 2, 0.0254f);
    Files f;
    f["model.obj"] = o.text();
    f["model.mtl"] = bytesOf("newmtl Body\nKd 0.16 0.17 0.2\nnewmtl Lens\nKd 0.05 0.05 0.06\nnewmtl Glass\nKd 0.12 0.2 0.35\n"
                             "newmtl Button\nKd 0.85 0.15 0.12\nnewmtl Grip\nKd 0.09 0.09 0.1\nnewmtl Screen\nKd 0.02 0.03 0.04\n");
    f["prop.json"] = bytesOf(R"({"model": "model.obj", "name": "Camera", "grab": true, "camera": true})");
    return writeZip(f);
}

std::vector<uint8_t> penProp() {
    Obj o;
    const float r = 0.006f;
    o.box("Body", -r, -r, -0.05f, r, r, 0.055f);
    o.box("Grip", -r - 0.001f, -r - 0.001f, -0.045f, r + 0.001f, r + 0.001f, -0.015f);
    o.box("Point", -0.0035f, -0.0035f, PEN_TIP_Z, 0.0035f, 0.0035f, -0.05f);
    o.box("Band", -r - 0.0005f, -r - 0.0005f, 0.055f, r + 0.0005f, r + 0.0005f, 0.06f);
    o.box("Eraser", -r + 0.0005f, -r + 0.0005f, 0.06f, r - 0.0005f, r - 0.0005f, PEN_BACK_Z);
    Files f;
    f["model.obj"] = o.text();
    f["model.mtl"] = bytesOf("newmtl Body\nKd 0.92 0.92 0.94\nnewmtl Grip\nKd 0.12 0.12 0.14\nnewmtl Point\nKd 0.1 0.1 0.1\n"
                             "newmtl Band\nKd 0.75 0.75 0.78\nnewmtl Eraser\nKd 0.95 0.45 0.5\n");
    f["prop.json"] = bytesOf(R"({"model": "model.obj", "name": "Pen", "grab": true, "pen": true})");
    return writeZip(f);
}

std::vector<uint8_t> magnetProp() {
    Obj o;
    const float t = 0.011f;
    o.box("Grip", -0.012f, -0.012f, 0.01f, 0.012f, 0.012f, 0.12f);
    o.box("Band", -0.014f, -0.014f, 0.0f, 0.014f, 0.014f, 0.012f);
    o.box("Red", -0.032f, -t, -0.028f, 0.032f, t, 0.0f);         // (the bow, its corners cut)
    o.box("Red", -0.045f, -t, -0.045f, 0.045f, t, -0.022f);
    o.box("Red", -0.052f, -t, -0.1f, -0.026f, t, -0.038f);       // (the arms)
    o.box("Red", 0.026f, -t, -0.1f, 0.052f, t, -0.038f);
    o.box("Pole", -0.052f, -t, MAGNET_TIP_Z, -0.026f, t, -0.1f);
    o.box("Pole", 0.026f, -t, MAGNET_TIP_Z, 0.052f, t, -0.1f);
    Files f;
    f["model.obj"] = o.text();
    f["model.mtl"] = bytesOf("newmtl Grip\nKd 0.12 0.12 0.14\nnewmtl Band\nKd 0.7 0.7 0.74\nnewmtl Red\nKd 0.85 0.12 0.1\nnewmtl Pole\nKd 0.86 0.87 0.9\n");
    f["prop.json"] = bytesOf(R"({"model": "model.obj", "name": "Magnet", "grab": true, "magnet": true})");
    return writeZip(f);
}

std::vector<uint8_t> mopProp() {
    Obj o;
    o.box("Handle", -0.011f, -0.011f, -0.22f, 0.011f, 0.011f, 0.13f);
    o.box("Grip", -0.014f, -0.014f, -0.02f, 0.014f, 0.014f, 0.14f);
    o.box("Clamp", -0.09f, -0.022f, -0.24f, 0.09f, 0.022f, -0.20f);
    for (int k = 0; k < 9; ++k) {   // (its strands)
        const float x = -0.1f + 0.0225f * float(k), y = k % 2 ? 0.012f : -0.004f;
        o.box(k % 3 ? "Strand" : "Blue", x, y - 0.018f, MOP_TIP_Z + (k % 2 ? 0.0f : 0.014f), x + 0.02f, y + 0.018f, -0.235f);
    }
    Files f;
    f["model.obj"] = o.text();
    f["model.mtl"] = bytesOf("newmtl Handle\nKd 0.72 0.52 0.32\nnewmtl Grip\nKd 0.2 0.45 0.75\nnewmtl Clamp\nKd 0.2 0.45 0.75\n"
                             "newmtl Strand\nKd 0.93 0.92 0.88\nnewmtl Blue\nKd 0.62 0.78 0.92\n");
    f["prop.json"] = bytesOf(R"({"model": "model.obj", "name": "Mop", "grab": true, "mop": true})");
    return writeZip(f);
}

std::vector<uint8_t> wandProp() {
    Obj o;
    const float r = 0.007f;
    o.box("Rod", -r, -r, -0.13f, r, r, 0.12f);
    o.box("Grip", -r - 0.002f, -r - 0.002f, 0.04f, r + 0.002f, r + 0.002f, 0.12f);
    o.box("Band", -r - 0.001f, -r - 0.001f, -0.135f, r + 0.001f, r + 0.001f, -0.13f);
    o.box("Tip", -0.012f, -0.012f, WAND_TIP_Z, 0.012f, 0.012f, -0.135f);
    Files f;
    f["model.obj"] = o.text();
    f["model.mtl"] = bytesOf("newmtl Rod\nKd 0.35 0.22 0.12\nnewmtl Grip\nKd 0.12 0.1 0.09\nnewmtl Band\nKd 0.85 0.7 0.25\n"
                             "newmtl Tip\nKd 0.3 0.8 1.0\nKe 0.2 0.6 0.9\n");
    f["prop.json"] = bytesOf(R"({"model": "model.obj", "name": "Phys Wand", "grab": true, "wand": true})");
    return writeZip(f);
}

bool stepPropFall(Transform& xf, V3& vel, const PropConfig& cfg, const ModelStats& stats, float dt,
                  const std::function<float(float x, float z, float fromY)>& groundAt) {
    vel.y -= 9.81f * dt;
    xf.pos = {xf.pos.x + vel.x * dt, xf.pos.y + vel.y * dt, xf.pos.z + vel.z * dt};
    float lowest = 1e30f;
    const V3 lo = stats.lo, sz = stats.size;
    for (int c = 0; c < 8; ++c) {
        const float x = lo.x + (c & 1 ? sz.x : 0), y = lo.y + (c & 2 ? sz.y : 0), z = lo.z + (c & 4 ? sz.z : 0);
        const Quat& q = xf.rot;   // (rotated: v + 2w(q x v) + 2 q x (q x v))
        const float tx = 2 * (q.y * z - q.z * y), ty = 2 * (q.z * x - q.x * z), tz = 2 * (q.x * y - q.y * x);
        const float ry = y + q.w * ty + (q.z * tx - q.x * tz);
        lowest = std::min(lowest, ry * xf.scale);
    }
    const float bottom = xf.pos.y + lowest;
    const float g = groundAt(xf.pos.x, xf.pos.z, bottom + 0.3f);
    bool rested = false;
    if (std::isfinite(g) && bottom <= g) {
        xf.pos.y += g - bottom;
        vel.y = vel.y < -1.0f ? -vel.y * cfg.bounce : 0.0f;
        const float keep = std::max(0.0f, 1.0f - (0.5f + 6 * cfg.friction) * dt);
        vel.x *= keep, vel.z *= keep;
        rested = vel.y == 0 && vel.x * vel.x + vel.z * vel.z < 0.0025f;
    }
    if (xf.pos.y < -200) rested = true;   // (fell out of the world: it stops there)
    if (rested) vel = {};
    return rested;
}

} // namespace spatia
