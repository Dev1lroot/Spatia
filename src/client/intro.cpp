// The intro, as Strata's: the Dev1lroot Software logo flickering up out of the dark, glitching (bands torn sideways,
// its colours split, scanlines and noise), then breaking up and going dark again, before the characters. Any key or
// click skips it. Its shader is Strata's own (assets/shaders/intro.*).
#include "client/app.hpp"
#include "engine/image.hpp"
#include "engine/vr.hpp"
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

namespace spatia {

namespace {
float hash1(double t) {
    const double v = std::sin(t * 12.9898) * 43758.5453;
    return float(v - std::floor(v));
}
std::string text(const std::string& path) {
    std::ifstream f(path);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}
} // namespace

bool App::intro() {
    const std::string vs = text(cfg.assetsDir + "/shaders/intro.vert"), fs = text(cfg.assetsDir + "/shaders/intro.frag");
    if (vs.empty() || fs.empty()) return true;
    gl::Shader shader;
    try {
        shader.create(vs.c_str(), fs.c_str());
    } catch (const std::exception&) {
        return true;
    }
    GLuint vao = 0, logoTex = 0;
    glGenVertexArrays(1, &vao);
    Image img;
    float logoW = 909, logoH = 263;
    if (loadPng(cfg.assetsDir + "/textures/dev1software.png", img) && img.w > 0) {
        glGenTextures(1, &logoTex);
        glBindTexture(GL_TEXTURE_2D, logoTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, img.w, img.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        logoW = float(img.w), logoH = float(img.h);
    }
    constexpr double DARK = 0.5, RISE = 2.4, HOLD = 1.8, BREAK = 0.9, GONE = 0.4, END = DARK + RISE + HOLD + BREAK + GONE;
    const double t0 = glfwGetTime();
    bool skip = false;
    while (!glfwWindowShouldClose(win_)) {
        glfwPollEvents();
        const double t = glfwGetTime() - t0;
        for (int k = GLFW_KEY_SPACE; k <= GLFW_KEY_LAST && !skip && t > 0.3; ++k)
            if (glfwGetKey(win_, k) == GLFW_PRESS) skip = true;
        if (t > 0.3 && glfwGetMouseButton(win_, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS) skip = true;
        if (vr_ && vr_->running()) {   // (in a headset: the controllers' triggers skip it too)
            bool draw = false;
            if (vr_->beginFrame(draw)) {
                for (int e = 0; e < 2 && draw; ++e) {
                    glBindFramebuffer(GL_FRAMEBUFFER, vr_->eyes[e].fbo);
                    glViewport(0, 0, vr_->eyes[e].width, vr_->eyes[e].height);
                    glClearColor(0, 0, 0, 1);
                    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
                }
                vr_->endFrame();
            }
            if (t > 0.3 && (vr_->hands[0].trigger || vr_->hands[1].trigger)) skip = true;
        }
        if (t >= END || skip) break;
        float light = 0, glitch = 0;
        if (t > DARK && t < DARK + RISE) {
            const double k = (t - DARK) / RISE;
            const float flick = hash1(std::floor(t * 18.0)) < 0.35 * (1 - k) ? 0.15f : 1.0f;
            light = float(k * k) * flick;
            glitch = float(0.7 * (1 - k)) + (hash1(std::floor(t * 6.0) + 5) > 0.7 ? 0.4f : 0.0f);
        } else if (t >= DARK + RISE && t < DARK + RISE + HOLD) {
            light = 1;
            glitch = hash1(std::floor(t * 5.0) + 11) > 0.8 ? 0.35f + 0.4f * hash1(std::floor(t * 24.0)) : 0.03f;
        } else if (t >= DARK + RISE + HOLD && t < DARK + RISE + HOLD + BREAK) {
            const double k = (t - DARK - RISE - HOLD) / BREAK;
            light = float(1 - k * 0.7) * (hash1(std::floor(t * 30.0)) < 0.15 ? 0.2f : 1.0f);
            glitch = float(0.3 + k * 0.7);
        } else if (t >= DARK + RISE + HOLD + BREAK) {
            light = float(std::max(0.0, 1 - (t - DARK - RISE - HOLD - BREAK) / GONE)) * 0.3f;
            glitch = 1;
        }
        int w, h;
        glfwGetFramebufferSize(win_, &w, &h);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, w, h);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        shader.use();
        const float lw = float(w) * 0.42f, lh = lw * logoH / logoW;
        glUniform2f(shader.loc("uRes"), float(w), float(h));
        glUniform2f(shader.loc("uLogoSize"), lw, lh);
        glUniform1f(shader.loc("uTime"), float(t));
        glUniform1f(shader.loc("uLight"), light);
        glUniform1f(shader.loc("uGlitch"), std::clamp(glitch, 0.0f, 1.0f));
        glUniform1i(shader.loc("uLogo"), 0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, logoTex);
        glBindVertexArray(vao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);
        gl::swapBuffers(win_);
    }
    glDeleteTextures(1, &logoTex);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(shader.id);
    // (the keys pressed to skip it don't carry on into the menus)
    typed_.clear();
    escape_ = enter_ = false;
    return !glfwWindowShouldClose(win_);
}

} // namespace spatia
