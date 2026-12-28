// Previews: a file's picture (an avatar's, a world's, a prop's) for the browsers' grids. A package's own picture (its
// manifest's "preview") where it has one; else drawn once: its model read beside the game, pictured, and let go again.
// Either is kept in the cache folder's previews/ (by the file's path, size and time), so the next time only that little
// picture is read, never the model. Those not asked for for a while are let go.
#include "client/app.hpp"
#include "common/pack_check.hpp"
#include "engine/identity.hpp"
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

namespace fs = std::filesystem;

namespace spatia {

namespace {
constexpr int PREVIEW_PX = 320;
constexpr int MAX_LOADING = 2;
constexpr double FORGET_AFTER = 8;   // seconds unasked
constexpr int PREVIEW_VERSION = 2;   // (drawn another way: those kept are made again)
std::string keyOf(const std::string& path) {
    if (path.empty()) return "";
    std::error_code ec;
    const auto t = fs::last_write_time(path, ec);
    return path + "|" + std::to_string(fs::file_size(path, ec)) + "|" + std::to_string(t.time_since_epoch().count());
}
std::string keptAt(const std::string& key) {
    const std::string k = std::to_string(PREVIEW_VERSION) + "|" + key;
    return cacheDir() + "/previews/" + sha256Hex(std::vector<uint8_t>(k.begin(), k.end())).substr(0, 40) + ".png";
}
void keep(const Image& img, const std::string& key) {
    std::error_code ec;
    const std::string to = keptAt(key), part = to + ".part";
    fs::create_directories(fs::path(to).parent_path(), ec);
    if (savePng(part, img)) fs::rename(part, to, ec);
}
// the middle of a picture, square, PREVIEW_PX across (each pixel the mean of those it covers)
Image squared(const Image& in) {
    Image out;
    out.w = out.h = PREVIEW_PX;
    out.rgba.resize(size_t(PREVIEW_PX) * PREVIEW_PX * 4);
    const int side = std::min(in.w, in.h), x0 = (in.w - side) / 2, y0 = (in.h - side) / 2;
    for (int y = 0; y < PREVIEW_PX; ++y)
        for (int x = 0; x < PREVIEW_PX; ++x) {
            const int xa = x0 + x * side / PREVIEW_PX, xb = std::max(xa + 1, x0 + (x + 1) * side / PREVIEW_PX);
            const int ya = y0 + y * side / PREVIEW_PX, yb = std::max(ya + 1, y0 + (y + 1) * side / PREVIEW_PX);
            unsigned sum[4] = {0, 0, 0, 0}, n = 0;
            for (int v = ya; v < yb; ++v)
                for (int u = xa; u < xb; ++u, ++n)
                    for (int c = 0; c < 4; ++c) sum[c] += in.px(u, v)[c];
            for (int c = 0; c < 4; ++c) out.px(x, y)[c] = uint8_t(sum[c] / std::max(1u, n));
        }
    return out;
}
GLuint pictureTexture(const Image& img) {   // (its last row first, as what is drawn here lies: every grid shows them so)
    Image up = img;
    for (int y = 0; y < img.h; ++y) std::copy(img.px(0, y), img.px(0, y) + size_t(img.w) * 4, up.px(0, img.h - 1 - y));
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, img.w, img.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, up.rgba.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}
} // namespace

App::Preview* App::previewEntry(const std::string& path, bool world) {
    // (its key looked up once a second at most: a grid asks for every cell, every frame)
    auto& known = previewKeys_[path];
    if (known.first.empty() || now - known.second > 1) known = {(world ? "world|" : "|") + keyOf(path), now};
    auto it = previews_.find(known.first);
    if (it == previews_.end()) {
        it = previews_.emplace(known.first, std::make_unique<Preview>()).first;
        it->second->path = path, it->second->world = world;
    }
    it->second->usedAt = now;
    return it->second.get();
}

GLuint App::preview(const std::string& path, bool world) {
    Preview* p = previewEntry(path, world);
    p->wanted = true;
    return p->tex;
}

std::string App::previewError(const std::string& path, bool world) { return previewEntry(path, world)->error; }

void App::updatePreviews() {
    int loading = 0;
    bool drew = false;
    for (auto& [key, pp] : previews_) {
        Preview& p = *pp;
        if (p.loading.valid() && !drew && p.loading.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            PreviewRead got = p.loading.get();
            if (got.picture.w > 0) p.tex = pictureTexture(got.picture);
            else if (got.model) drawPreview(p, key, got), drew = true;   // (one a frame: it goes up to the graphics card here)
            else p.error = got.error.empty() ? "can't be read" : got.error;
            if (std::getenv("SPATIA_DEBUG_PREVIEWS"))
                std::fprintf(stderr, "preview %s: %s\n", p.path.c_str(), !p.error.empty() ? p.error.c_str() : got.picture.w > 0 ? "a picture" : "drawn");
        }
        if (p.loading.valid()) ++loading;
    }
    for (auto& [key, pp] : previews_) {
        Preview& p = *pp;
        const bool want = p.wanted && !p.tex && p.error.empty() && !p.loading.valid();
        p.wanted = false;
        if (!want) continue;
        if (p.path.empty()) {   // (the default avatar: here already)
            PreviewRead none;
            if (defaultAvatar_.gpu && !drew) drawPreview(p, key, none), drew = true;
            continue;
        }
        if (loading >= MAX_LOADING) continue;
        ++loading;
        p.loading = std::async(std::launch::async, [path = p.path, key = key]() -> PreviewRead {
            PreviewRead r;
            std::vector<uint8_t> bytes;
            if (readFileBytes(keptAt(key), bytes, 4u << 20) && decodePng(bytes, r.picture) && r.picture.w > 0) return r;
            r.picture = Image();
            if (!readFileBytes(path, bytes, 512u << 20)) return r.error = "can't read it", r;
            if (Image own; packagePicture(bytes, own)) return r.picture = squared(own), keep(r.picture, key), r;
            r.picture = Image();
            auto m = std::make_shared<Model>();
            if (!loadModel(bytes, *m, r.error)) return r;
            r.model = m, r.bytes = std::move(bytes);
            return r;
        });
    }
    // forgotten: those not asked for in a while (never one still being read: its thread has it)
    for (auto it = previews_.begin(); it != previews_.end();) {
        Preview& p = *it->second;
        if (now - p.usedAt > FORGET_AFTER && !p.loading.valid()) {
            if (p.tex) glDeleteTextures(1, &p.tex);
            it = previews_.erase(it);
        } else ++it;
    }
    if (previewKeys_.size() > 4000) previewKeys_.clear();
}

// its picture drawn, once, and kept: a world as whoever comes into it first sees it, anything else from before it, a
// little from above
void App::drawPreview(Preview& p, const std::string& key, PreviewRead& got) {
    GLuint fbo = 0, depth = 0, tex = 0;
    Image blank;
    blank.w = blank.h = PREVIEW_PX, blank.rgba.assign(size_t(PREVIEW_PX) * PREVIEW_PX * 4, 0);
    tex = pictureTexture(blank);
    glGenFramebuffers(1, &fbo), glGenRenderbuffers(1, &depth);
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, PREVIEW_PX, PREVIEW_PX);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    glViewport(0, 0, PREVIEW_PX, PREVIEW_PX);
    glClearColor(0.07f, 0.08f, 0.11f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    View v;
    v.width = v.height = PREVIEW_PX;
    if (p.world) {
        World w;
        if (w.level(renderer_, got.bytes, p.error, got.model.get())) {
            float yaw = 0;
            const V3 at = w.spawn(&yaw);
            const float ground = w.groundAt(at.x, at.z, at.y);
            v.eye = {at.x, (std::isfinite(ground) ? ground : at.y) + 1.6f, at.z};
            v.view = mat4::lookDir(v.eye, {-std::sin(yaw), -0.06f, -std::cos(yaw)}, {0, 1, 0});
            v.proj = mat4::perspective(1.25f, 1, 0.05f, 1000);
            renderer_.beginScene(v, 0);
            renderer_.sky();
            w.draw(renderer_);
        }
    } else {
        std::shared_ptr<GpuModel> gpu = got.model ? renderer_.upload(std::move(*got.model)) : defaultAvatar_.gpu;
        const Model& m = gpu->model;
        Avatar avatar = got.model ? Avatar() : defaultAvatar_;
        const bool rigged = !m.bones.empty();
        if (rigged && got.model) avatar.bind(gpu);
        const vec3 lo(m.min.x, m.min.y, m.min.z), hi(m.max.x, m.max.y, m.max.z);
        const vec3 c = (lo + hi) * 0.5f;
        const float r = std::max(0.05f, length(hi - lo) * 0.5f);
        const float fov = 0.7f, a = 0.45f, dist = r / std::sin(fov / 2) * 0.92f;   // (avatars face -Z)
        v.eye = c + normalize(vec3(std::sin(a), 0.28f, -std::cos(a))) * dist;
        v.view = mat4::lookDir(v.eye, c - v.eye, {0, 1, 0});
        v.proj = mat4::perspective(fov, 1, std::max(0.01f, dist - r * 2), dist + r * 2);
        renderer_.beginScene(v, 0);
        renderer_.sky();
        if (rigged) {   // (an avatar: standing)
            const Pose pose = desktopPose(avatar, {0, 0, 0}, 0, 0, false);
            const std::vector<mat4> bones = avatar.bones(pose);
            renderer_.draw(*gpu, avatar.root(pose), avatarState(avatar, &bones, &avatar.morphs(pose, now)));
        } else renderer_.draw(*gpu, mat4::translate({0, 0, 0}), nullptr, false);
    }
    // read back, for the next time
    if (p.error.empty() && !p.path.empty()) {
        Image img, up;
        img.w = img.h = PREVIEW_PX, img.rgba.resize(size_t(PREVIEW_PX) * PREVIEW_PX * 4);
        up = img;
        glReadPixels(0, 0, PREVIEW_PX, PREVIEW_PX, GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
        for (int y = 0; y < PREVIEW_PX; ++y) std::copy(img.px(0, y), img.px(0, y) + size_t(PREVIEW_PX) * 4, up.px(0, PREVIEW_PX - 1 - y));
        for (size_t i = 3; i < up.rgba.size(); i += 4) up.rgba[i] = 255;
        keep(up, key);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo), glDeleteRenderbuffers(1, &depth);
    if (p.error.empty()) p.tex = tex;
    else glDeleteTextures(1, &tex);
}

void App::dropPreviews() {
    for (auto& [key, p] : previews_) {
        if (p->loading.valid()) p->loading.wait();
        if (p->tex) glDeleteTextures(1, &p->tex);
    }
    previews_.clear();
}

} // namespace spatia
