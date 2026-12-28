// Previews: a model from a file (an avatar, a world, a prop) read beside the game, then drawn into a little picture of
// its own for the browsers' grids (the selected one turning), and kept for the characters' circle. Those not asked for
// for a while are let go.
#include "client/app.hpp"
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

namespace fs = std::filesystem;

namespace spatia {

namespace {
constexpr int PREVIEW_PX = 256;
constexpr int MAX_LOADING = 2;
constexpr double FORGET_AFTER = 8;   // seconds unasked
std::string keyOf(const std::string& path) {
    if (path.empty()) return "";
    std::error_code ec;
    const auto t = fs::last_write_time(path, ec);
    return path + "|" + std::to_string(fs::file_size(path, ec)) + "|" + std::to_string(t.time_since_epoch().count());
}
} // namespace

App::Preview* App::previewEntry(const std::string& path) {
    const std::string key = keyOf(path);
    auto it = previews_.find(key);
    if (it == previews_.end()) {
        it = previews_.emplace(key, std::make_unique<Preview>()).first;
        Preview& p = *it->second;
        p.path = path;
        if (path.empty() && defaultAvatar_.gpu) p.gpu = defaultAvatar_.gpu, p.avatar = defaultAvatar_, p.rigged = true;
    }
    it->second->usedAt = now;
    return it->second.get();
}

GLuint App::preview(const std::string& path, bool turning) {
    Preview* p = previewEntry(path);
    p->wanted = true;
    p->turning = p->turning || turning;
    return p->drawn ? p->tex : 0;
}

std::string App::previewError(const std::string& path) {
    const Preview* p = previewEntry(path);
    return p->error;
}

Avatar* App::previewAvatar(const std::string& path) {
    Preview* p = previewEntry(path);
    p->needed = true;   // (the model only: no picture)
    return p->gpu && p->rigged ? &p->avatar : nullptr;
}

void App::updatePreviews() {
    int loading = 0;
    for (auto& [key, pp] : previews_) {
        Preview& p = *pp;
        if (p.loading.valid() && p.loading.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            auto got = p.loading.get();
            if (got.second) {
                p.gpu = renderer_.upload(std::move(*got.second));
                if (!p.gpu->model.bones.empty()) p.avatar = Avatar(), p.avatar.bind(p.gpu), p.rigged = true;
            } else p.error = got.first.empty() ? "can't be read" : got.first;
            if (std::getenv("SPATIA_DEBUG_PREVIEWS")) std::fprintf(stderr, "preview %s: %s\n", p.path.c_str(), p.error.empty() ? "ok" : p.error.c_str());
        }
        if (p.loading.valid()) ++loading;
    }
    // those asked for: read (a few at a time), then drawn (once; the selected one each frame, turning)
    for (auto& [key, pp] : previews_) {
        Preview& p = *pp;
        if ((!p.wanted && !p.needed) || p.gpu || !p.error.empty() || p.loading.valid()) continue;
        if (loading >= MAX_LOADING) break;
        ++loading;
        const std::string path = p.path;
        p.loading = std::async(std::launch::async, [path]() -> std::pair<std::string, std::shared_ptr<Model>> {
            std::vector<uint8_t> bytes;
            std::string err;
            if (!readFileBytes(path, bytes, 512u << 20)) return {"can't read it", nullptr};
            auto m = std::make_shared<Model>();
            if (!loadModel(bytes, *m, err)) return {err, nullptr};
            return {"", m};
        });
    }
    for (auto& [key, pp] : previews_) {
        Preview& p = *pp;
        if (p.wanted && p.gpu && (!p.drawn || p.turning)) drawPreview(p);
        p.wanted = p.needed = false, p.turning = false;
    }
    // forgotten: those not asked for in a while (never one still being read: its thread has it)
    for (auto it = previews_.begin(); it != previews_.end();) {
        Preview& p = *it->second;
        if (now - p.usedAt > FORGET_AFTER && !p.loading.valid()) {
            if (p.fbo) glDeleteFramebuffers(1, &p.fbo), glDeleteTextures(1, &p.tex), glDeleteRenderbuffers(1, &p.depth);
            it = previews_.erase(it);
        } else ++it;
    }
}

void App::drawPreview(Preview& p) {
    if (!p.fbo) {
        glGenFramebuffers(1, &p.fbo), glGenTextures(1, &p.tex), glGenRenderbuffers(1, &p.depth);
        glBindTexture(GL_TEXTURE_2D, p.tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, PREVIEW_PX, PREVIEW_PX, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindRenderbuffer(GL_RENDERBUFFER, p.depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, PREVIEW_PX, PREVIEW_PX);
        glBindFramebuffer(GL_FRAMEBUFFER, p.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, p.tex, 0);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, p.depth);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, p.fbo);
    glViewport(0, 0, PREVIEW_PX, PREVIEW_PX);
    glClearColor(0.07f, 0.08f, 0.11f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    const Model& m = p.gpu->model;
    // what it is posed as (an avatar: standing), and its box
    std::vector<mat4> bones;
    mat4 xf = mat4::translate({0, 0, 0});
    Pose pose;
    if (p.rigged) {
        pose = desktopPose(p.avatar, {0, 0, 0}, 0, 0, false);
        bones = p.avatar.bones(pose);
        xf = p.avatar.root(pose);
    }
    const vec3 lo(m.min.x, m.min.y, m.min.z), hi(m.max.x, m.max.y, m.max.z);
    const vec3 c = (lo + hi) * 0.5f;
    const float r = std::max(0.05f, length(hi - lo) * 0.5f);
    // seen from before it (avatars face -Z), a little from above; the selected one turning
    const float fov = 0.7f, a = p.turning ? float(now) * 0.8f : 0.45f;
    const float dist = r / std::sin(fov / 2) * 0.92f;
    const vec3 eye = c + normalize(vec3(std::sin(a), 0.28f, -std::cos(a))) * dist;
    View v;
    v.eye = eye;
    v.view = mat4::lookDir(eye, c - eye, {0, 1, 0});
    v.proj = mat4::perspective(fov, 1, std::max(0.01f, dist - r * 2), dist + r * 2);
    v.width = v.height = PREVIEW_PX;
    renderer_.beginScene(v, float(now));
    renderer_.sky();
    if (p.rigged) {
        const DrawState st = avatarState(p.avatar, &bones, &p.avatar.morphs(pose, now));
        renderer_.draw(*p.gpu, xf, st);
    } else renderer_.draw(*p.gpu, xf, nullptr, false);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    p.drawn = true;
}

void App::dropPreviews() {
    for (auto it = previews_.begin(); it != previews_.end();) {
        Preview& p = *it->second;
        if (p.loading.valid()) {
            ++it;
            continue;
        }
        if (p.fbo) glDeleteFramebuffers(1, &p.fbo), glDeleteTextures(1, &p.tex), glDeleteRenderbuffers(1, &p.depth);
        it = previews_.erase(it);
    }
}

} // namespace spatia

namespace spatia {

// The characters' circle: each character standing in its avatar on a little floor of its own, facing out, the one in
// front nearest; one place is "New Character" (a plus). Its front is 2.4 m before the player (desktop: the camera).
void App::drawCharacters(const View& in) {
    const int n = int(chars.size()) + 1;
    const float step = 6.2832f / float(n), R = std::max(1.6f, 1.25f / std::max(0.3f, step));
    const vec3 centre(0, 0, -2.4f - R);
    View v = in;
    if (!inVr()) {   // the desktop: looking at the one in front, from a little above
        v.eye = {0, 1.2f, 1.3f};
        v.view = mat4::lookDir(v.eye, vec3(0, 0.95f, -2.4f) - v.eye, {0, 1, 0});
        if (const char* z = std::getenv("SPATIA_SHOT_ZOOM")) {   // (dev aid: the one in front up close: "x y z" from it, "tx ty")
            float ex = 0, ey = 0.75f, ez = 0.8f, ty = 0.7f, tx = 0;
            std::sscanf(z, "%f %f %f %f %f", &ex, &ey, &ez, &tx, &ty);
            v.eye = {ex, ey, -2.4f + ez};
            v.view = mat4::lookDir(v.eye, vec3(tx, ty, -2.4f) - v.eye, {0, 1, 0});
        }
        v.proj = mat4::perspective(0.85f, float(v.width) / float(std::max(1, v.height)), 0.05f, 500);
        int sw = 1280, sh = 760;   // (to the right, clear of the menu)
        glfwGetWindowSize(win_, &sw, &sh);
        v.proj(0, 2) -= menuSide(float(sw)) / float(std::max(1, sw));
        renderer_.beginScene(v, float(now));
        renderer_.sky();
        renderer_.floor();
    }
    nameAt_ = 0.12f;
    for (int i = 0; i < n; ++i) {
        // (where it is on the circle now: turning, the front at 0; counted round so that it never jumps)
        float k = float(i) - ringShown;
        k -= std::round(k / float(n)) * float(n);
        const float th = k * step;
        const vec3 at = centre + vec3(R * std::sin(th), 0, R * std::cos(th));
        const mat4 place = mat4::translate(at) * mat4::rotateY(th + 3.14159f);   // (facing out: towards the player in front)
        const bool front = std::fabs(k) < 0.5f;
        const float pad[4] = {front ? 0.24f : 0.16f, front ? 0.32f : 0.18f, front ? 0.50f : 0.24f, 1};
        renderer_.box(mat4::translate(at + vec3(0, 0.025f, 0)) * mat4::scale(vec3(0.9f, 0.05f, 0.9f)), pad, front ? 0.25f : 0.05f);
        if (i == n - 1) {   // "New Character": a plus, turning (in front, its button is over it instead)
            if (front) continue;
            const mat4 m = mat4::translate(at + vec3(0, 1.0f, 0)) * mat4::rotateY(float(now) * 0.8f);
            const float c[4] = {0.35f, 0.65f, 1.0f, 1};
            renderer_.box(m * mat4::scale(vec3(0.8f, 0.2f, 0.2f)), c, 0.9f);
            renderer_.box(m * mat4::scale(vec3(0.2f, 0.8f, 0.2f)), c, 0.9f);
            continue;
        }
        Avatar* a = previewAvatar(chars[size_t(i)].avatarPath());
        if (!a || !a->gpu) continue;
        a->config = a->gpu->model.avatar;               // (one avatar may be several characters')
        a->setParams(chars[size_t(i)].avatarParams);   // (its menu as its player left it)
        // as tall as its player made it (else as it is made), within what hosts allow
        const float h = std::max(0.01f, a->gpu->model.stats.size.y);
        const float s = avatarHeightCm(Policy{}, h * 100, chars[size_t(i)].heightCm) / 100 / h;
        Pose p = desktopPose(*a, {0, 0, 0}, 0, 0, false);
        mat4 M = place * mat4::translate({0, 0.05f, 0}) * mat4::scale(vec3(s, s, s));   // (on its floor, not in it)
        static const float walkShot = std::getenv("SPATIA_SHOT_WALK") ? float(std::atof(std::getenv("SPATIA_SHOT_WALK"))) : 0;
        if (front && walkShot > 0 && !renderer_.shadowPass()) {   // (dev aid: walking on the spot, at this many m/s)
            static float walked = 0;
            walked += walkShot / 60;
            p = desktopPose(*a, {0, 0, -walked}, 0, 0, false);
            M = M * mat4::translate({0, 0, walked});
            a->bones(p, 1.0f / 60);   // (its step on)
        }
        if (front && !inVr()) {   // (where over its head its name goes: the overlay puts it there)
            const vec3 top = at + vec3(0, a->gpu->model.max.y * s + 0.12f, 0);
            const mat4 pv = v.proj * v.view;
            const float* m = pv.m;
            const float y = m[1] * top.x + m[5] * top.y + m[9] * top.z + m[13], w = m[3] * top.x + m[7] * top.y + m[11] * top.z + m[15];
            if (w > 0.01f) nameAt_ = std::clamp((1 - y / w) / 2, 0.08f, 0.6f);
        }
        std::vector<mat4> bones = a->bones(p);
        for (mat4& b : bones) b = M * b;
        const DrawState st = avatarState(*a, &bones, &a->morphs(p, now));
        renderer_.draw(*a->gpu, M * a->root(p), st);
    }
}

} // namespace spatia
