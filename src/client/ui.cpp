#include "client/ui.hpp"
#include "engine/image.hpp"
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#include <algorithm>
#include <cctype>
#include <iterator>
#include <cmath>
#include <cstdio>
#include <fstream>

namespace spatia {

namespace {
uint32_t nextChar(const std::string& s, size_t& i) {
    const unsigned char b = static_cast<unsigned char>(s[i]);
    const int n = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : (b >> 3) == 30 ? 4 : 1;
    uint32_t cp = n == 1 ? b : n == 2 ? b & 0x1F : n == 3 ? b & 0x0F : b & 0x07;
    for (int k = 1; k < n && i + size_t(k) < s.size(); ++k) cp = cp << 6 | (static_cast<unsigned char>(s[i + size_t(k)]) & 0x3F);
    i += size_t(n);
    return cp;
}
void popChar(std::string& s) {
    if (s.empty()) return;
    size_t i = s.size() - 1;
    while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) --i;
    s.erase(i);
}

const char* UI_VS = R"(#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUv;
layout(location = 2) in vec4 aColor;
layout(location = 3) in float aTex;
uniform vec2 uRes;
out vec2 vUv;
out vec4 vColor;
out float vTex;
out vec2 vPx;
void main() {
    vUv = aUv;
    vPx = aPos;
    vColor = aColor;
    vTex = aTex;
    gl_Position = vec4(aPos.x / uRes.x * 2.0 - 1.0, 1.0 - aPos.y / uRes.y * 2.0, 0.0, 1.0);
}
)";
const char* UI_FS = R"(#version 330 core
in vec2 vUv;
in vec4 vColor;
in float vTex;
in vec2 vPx;
uniform sampler2D uTex;
uniform vec4 uRect;     // (drawing clipped to a rounded rectangle: its rectangle, pixels; uRadius 0: none)
uniform float uRadius;
uniform float uRing;    // (> 0: only a ring this thick inside its edge: an outline)
out vec4 fragColor;
float outside(vec2 p, vec4 r, float rad) {   // how far p is outside the rounded rectangle (< 0 inside)
    vec2 c = clamp(p, r.xy + rad, r.xy + r.zw - rad);
    return length(p - c) - rad;
}
void main() {
    float cover = 1.0;
    if (uRadius > 0.0) {
        cover = clamp(0.5 - outside(vPx, uRect, uRadius), 0.0, 1.0);
        if (uRing > 0.0)
            cover *= clamp(0.5 + outside(vPx, vec4(uRect.xy + uRing, uRect.zw - 2.0 * uRing), max(uRadius - uRing, 0.5)), 0.0, 1.0);
        if (cover <= 0.0) discard;
    }
    vec4 t = texture(uTex, vUv);
    // 0: a flat colour; 1: a glyph (its coverage in red); 2: a picture
    vec4 c = vTex < 0.5 ? vColor : vTex < 1.5 ? vec4(vColor.rgb, vColor.a * t.r) : t * vColor;
    fragColor = vec4(c.rgb, c.a * cover);
}
)";
} // namespace

// ---- the font ----
bool Font::load(const std::string& ttf, float px) {
    std::ifstream f(ttf, std::ios::binary);
    if (!f) return false;
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    stbtt_fontinfo info;
    if (!stbtt_InitFont(&info, data.data(), stbtt_GetFontOffsetForIndex(data.data(), 0))) return false;
    constexpr int A = 1024;
    std::vector<unsigned char> atlas(size_t(A) * A);
    stbtt_pack_context pc;
    if (!stbtt_PackBegin(&pc, atlas.data(), A, A, 0, 1, nullptr)) return false;
    const bool pixel = ttf.find("pixel") != std::string::npos;   // (a pixel font stays sharp; others are smoothed)
    if (!pixel) stbtt_PackSetOversampling(&pc, 2, 2);
    struct R { int first, count; };
    const R ranges[] = {{32, 95}, {160, 96}, {0x100, 0x80}, {0x370, 0x90}, {0x400, 0x100}, {0x2010, 0x30}, {0x2190, 0x10}, {0x25A0, 0x20}};
    for (const R& r : ranges) {
        std::vector<stbtt_packedchar> pcs(size_t(r.count));
        stbtt_PackFontRange(&pc, data.data(), 0, px, r.first, r.count, pcs.data());
        for (int i = 0; i < r.count; ++i) {
            const stbtt_packedchar& c = pcs[size_t(i)];
            if (c.x1 == 0 && c.xadvance == 0) continue;
            glyphs_[uint32_t(r.first + i)] = {c.xoff, c.yoff, c.xoff2, c.yoff2, c.x0 / float(A), c.y0 / float(A), c.x1 / float(A), c.y1 / float(A),
                                              c.xadvance};
        }
    }
    stbtt_PackEnd(&pc);
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&info, &asc, &desc, &gap);
    const float k = stbtt_ScaleForPixelHeight(&info, px);
    ascent_ = std::round(asc * k);
    size_ = std::round((asc - desc) * k);
    glGenTextures(1, &tex_);
    glBindTexture(GL_TEXTURE_2D, tex_);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, A, A, 0, GL_RED, GL_UNSIGNED_BYTE, atlas.data());
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, pixel ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, pixel ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return true;
}

float Font::layout(const std::string& s, float x, float y, std::vector<Quad>& out) const {
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = nextChar(s, i);
        auto it = glyphs_.find(cp);
        if (it == glyphs_.end()) it = glyphs_.find('?');
        if (it == glyphs_.end()) continue;
        const Glyph& g = it->second;
        if (g.x1 > g.x0) {
            const float bx = std::round(x), by = std::round(y + ascent_);
            out.push_back({bx + g.x0, by + g.y0, bx + g.x1, by + g.y1, g.u0, g.v0, g.u1, g.v1});
        }
        x += g.advance;
    }
    return x;
}

float Font::width(const std::string& s) const {
    float x = 0;
    for (size_t i = 0; i < s.size();) {
        auto it = glyphs_.find(nextChar(s, i));
        if (it != glyphs_.end()) x += it->second.advance;
    }
    return x;
}

// ---- the painter ----
bool Painter::init(const std::string& assetsDir) {
    try {
        prog_ = gl::compileProgram(UI_VS, UI_FS);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "ui shader: %s\n", e.what());
        return false;
    }
    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(V), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(V), (void*)(2 * sizeof(float)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(V), (void*)(4 * sizeof(float)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, sizeof(V), (void*)(8 * sizeof(float)));
    glBindVertexArray(0);
    const uint8_t px[4] = {255, 255, 255, 255};
    glGenTextures(1, &white_);
    glBindTexture(GL_TEXTURE_2D, white_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    // the game's pixel font at twice its size (each of its pixels 2x2), else the system's
    const std::string fonts[] = {assetsDir + "/fonts/Lato-Regular.ttf", "/usr/share/fonts/truetype/lato/Lato-Regular.ttf",
                                 "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                                 "C:/Windows/Fonts/segoeui.ttf"};
    for (const std::string& f : fonts)
        if (font_.load(f, 20.0f)) return true;
    std::fprintf(stderr, "no font found (assets/fonts)\n");
    return false;
}

void Painter::begin(int w, int h) {
    w_ = w, h_ = h;
    clips_.clear();
    verts_.clear();
    boundTex_ = 0;
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
}

void Painter::flush() {
    if (verts_.empty()) return;
    glUseProgram(prog_);
    glUniform2f(glGetUniformLocation(prog_, "uRes"), float(w_), float(h_));
    glUniform1i(glGetUniformLocation(prog_, "uTex"), 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, boundTex_ ? boundTex_ : white_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(verts_.size() * sizeof(V)), verts_.data(), GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, GLsizei(verts_.size()));
    glBindVertexArray(0);
    verts_.clear();
}

void Painter::rect(float x, float y, float w, float h, Rgba c) {
    if (boundTex_ && boundTex_ != font_.texture()) flush(), boundTex_ = 0;
    const float t = 0;
    const V a{x, y, 0, 0, c.r, c.g, c.b, c.a, t}, b{x + w, y, 0, 0, c.r, c.g, c.b, c.a, t}, d{x, y + h, 0, 0, c.r, c.g, c.b, c.a, t},
        e{x + w, y + h, 0, 0, c.r, c.g, c.b, c.a, t};
    verts_.insert(verts_.end(), {a, b, d, b, e, d});
}

void Painter::rounded(float x, float y, float w, float h, float radius, float ring) {
    flush();
    glUseProgram(prog_);
    glUniform4f(glGetUniformLocation(prog_, "uRect"), x, y, w, h);
    glUniform1f(glGetUniformLocation(prog_, "uRadius"), std::max(0.5f, std::min(radius, std::min(w, h) / 2)));
    glUniform1f(glGetUniformLocation(prog_, "uRing"), ring);
}

void Painter::unrounded() {
    flush();
    glUseProgram(prog_);
    glUniform1f(glGetUniformLocation(prog_, "uRadius"), 0);
    glUniform1f(glGetUniformLocation(prog_, "uRing"), 0);
}

void Painter::roundRect(float x, float y, float w, float h, Rgba c, float radius) {
    rounded(x, y, w, h, radius);
    rect(x, y, w, h, c);
    unrounded();
}

void Painter::roundFrame(float x, float y, float w, float h, Rgba c, float t, float radius) {
    rounded(x, y, w, h, radius, t);
    rect(x, y, w, h, c);
    unrounded();
}

void Painter::triangle(float x0, float y0, float x1, float y1, float x2, float y2, Rgba c) {
    if (boundTex_ && boundTex_ != font_.texture()) flush(), boundTex_ = 0;
    verts_.insert(verts_.end(), {V{x0, y0, 0, 0, c.r, c.g, c.b, c.a, 0}, V{x1, y1, 0, 0, c.r, c.g, c.b, c.a, 0}, V{x2, y2, 0, 0, c.r, c.g, c.b, c.a, 0}});
}

void Painter::frame(float x, float y, float w, float h, Rgba c, float t) {
    rect(x, y, w, t, c), rect(x, y + h - t, w, t, c), rect(x, y, t, h, c), rect(x + w - t, y, t, h, c);
}

void Painter::text(float x, float y, const std::string& s, Rgba c) {
    if (boundTex_ != font_.texture()) flush(), boundTex_ = font_.texture();
    std::vector<Font::Quad> q;
    font_.layout(s, x, y, q);
    for (const Font::Quad& g : q) {
        const V a{g.x0, g.y0, g.u0, g.v0, c.r, c.g, c.b, c.a, 1}, b{g.x1, g.y0, g.u1, g.v0, c.r, c.g, c.b, c.a, 1},
            d{g.x0, g.y1, g.u0, g.v1, c.r, c.g, c.b, c.a, 1}, e{g.x1, g.y1, g.u1, g.v1, c.r, c.g, c.b, c.a, 1};
        verts_.insert(verts_.end(), {a, b, d, b, e, d});
    }
}

void Painter::image(float x, float y, float w, float h, GLuint tex, bool flipY, float radius) {
    flush();
    boundTex_ = tex;
    const float v0 = flipY ? 1.0f : 0.0f, v1 = flipY ? 0.0f : 1.0f;
    const V a{x, y, 0, v0, 1, 1, 1, 1, 2}, b{x + w, y, 1, v0, 1, 1, 1, 1, 2}, d{x, y + h, 0, v1, 1, 1, 1, 1, 2}, e{x + w, y + h, 1, v1, 1, 1, 1, 1, 2};
    if (radius > 0) {
        boundTex_ = 0;
        rounded(x, y, w, h, radius);
        boundTex_ = tex;
    }
    verts_.insert(verts_.end(), {a, b, d, b, e, d});
    flush();
    if (radius > 0) unrounded();
    boundTex_ = 0;
}

void Painter::applyClip() {
    flush();
    if (clips_.empty()) {
        glDisable(GL_SCISSOR_TEST);
        return;
    }
    const auto& c = clips_.back();
    glEnable(GL_SCISSOR_TEST);
    glScissor(int(c[0]), int(float(h_) - (c[1] + c[3])), int(std::max(0.0f, c[2])), int(std::max(0.0f, c[3])));
}

void Painter::clip(float x, float y, float w, float h) {
    if (!clips_.empty()) {   // (within the one before)
        const auto& o = clips_.back();
        const float x1 = std::min(x + w, o[0] + o[2]), y1 = std::min(y + h, o[1] + o[3]);
        x = std::max(x, o[0]), y = std::max(y, o[1]);
        w = std::max(0.0f, x1 - x), h = std::max(0.0f, y1 - y);
    }
    clips_.push_back({x, y, w, h});
    applyClip();
}

void Painter::unclip() {
    if (!clips_.empty()) clips_.pop_back();
    applyClip();
}

void Painter::end() {
    flush();
    clips_.clear();
    glDisable(GL_SCISSOR_TEST);
}

// ---- windows ----
Window::Window(std::string id_, std::string title_, float w_, float h_) : id(std::move(id_)), title(std::move(title_)), w(w_), h(h_) {}
Window::~Window() {
    if (fbo_) glDeleteFramebuffers(1, &fbo_);
    if (tex_) glDeleteTextures(1, &tex_);
}

void Window::bind() {
    const int W = int(w), H = int(h);
    if (!fbo_ || W != tw_ || H != th_) {
        if (!fbo_) glGenFramebuffers(1, &fbo_);
        if (!tex_) glGenTextures(1, &tex_);
        glBindTexture(GL_TEXTURE_2D, tex_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex_, 0);
        tw_ = W, th_ = H;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, W, H);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
}

void Window::unbind(int screenW, int screenH) {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, screenW, screenH);
}

// ---- widgets ----
float Gui::titleH() const { return p_.lineH() + 14; }

void Gui::begin(Window& win, const UiInput& in) {
    win_ = &win;
    in_ = in;
    closeClicked_ = false;
    wheelUsed_ = false;
    pressTaken_ = false;
    if (!in_.down) {   // (let go: whatever held this window lets it go)
        if (dragWin_ == win.id) dragWin_.clear();
        if (sizeWin_ == win.id) sizeWin_.clear();
    }
    p_.begin(int(win.w), int(win.h));
    atX_ = -1;
    if (win.frameless) {   // (an overlay: nothing of its own, its widgets wherever they are put)
        top_ = 0;
        scrollY_ = 0;
        y_ = pad_;
        cols_ = 0;
        colW_ = rowWhole_ = win.w - 2 * pad_;
        p_.clip(0, 0, win.w, win.h);
        if (in_.escape) focus_.clear();
        return;
    }
    p_.rect(0, 0, win.w, win.h, theme::window);
    const float th = titleH();
    const bool held = dragWin_ == win.id || sizeWin_ == win.id;
    p_.rect(0, 0, win.w, th, held ? theme::hover : theme::title);
    p_.rect(0, th - 1, win.w, 1, theme::line);
    // its edges: which one the pointer is on (sizing it), shown
    int edges = 0;
    if (in_.over && win.resizable)
        edges = (in_.x < EDGE ? Left : 0) | (in_.x > win.w - EDGE ? Right : 0) | (in_.y < EDGE * 0.6f ? Top : 0) | (in_.y > win.h - EDGE ? Bottom : 0);
    const bool overClose = win.closable && in_.over && in_.x >= win.w - th - 4 && in_.y < th && in_.y > 4 && in_.x < win.w - 4;
    if (overClose) edges = 0;
    const bool overTitle = in_.over && in_.y < th && !edges && !overClose;
    p_.clip(0, 0, win.w - (win.closable ? th + 6 : 0), th);
    p_.text(pad_ + 2, (th - p_.font().height()) / 2, win.title, theme::text);
    p_.unclip();
    if (win.closable) {   // the close box: big enough to hit with a ray
        const float bx = win.w - th + 3, s = th - 6;
        p_.rect(bx, 3, s, s, overClose ? theme::bad : theme::button);
        // an X of two strokes (little squares along each diagonal)
        for (int i = 0; i <= 10; ++i) {
            const float t = s * (0.3f + 0.4f * float(i) / 10);
            p_.rect(bx + t - 1.5f, 3 + t - 1.5f, 3, 3, theme::text);
            p_.rect(bx + s - t - 1.5f, 3 + t - 1.5f, 3, 3, theme::text);
        }
        if (overClose && in_.released) closeClicked_ = true;
        if (overClose && in_.pressed) pressTaken_ = true;
    }
    if (in_.pressed && edges) sizeWin_ = win.id, sizeEdges_ = edges, pressTaken_ = true;
    if (sbHeld_ && sbWin_ == win.id) sizeWin_.clear();   // (the scrollbar held: it scrolls, never sizes)
    else if (in_.pressed && overTitle) dragWin_ = win.id, pressTaken_ = true;
    // the frame: the edge under the pointer (or being dragged) lit
    const int lit = sizeWin_ == win.id ? sizeEdges_ : edges;
    p_.frame(0, 0, win.w, win.h, theme::line);
    if (lit & Left) p_.rect(0, 0, 3, win.h, theme::accent);
    if (lit & Right) p_.rect(win.w - 3, 0, 3, win.h, theme::accent);
    if (lit & Top) p_.rect(0, 0, win.w, 3, theme::accent);
    if (lit & Bottom) p_.rect(0, win.h - 3, win.w, 3, theme::accent);
    if (win.resizable)   // (the corner's grip)
        for (int i = 0; i < 3; ++i) p_.rect(win.w - 6 - float(i) * 5, win.h - 6, 3, 3, theme::dim), p_.rect(win.w - 6, win.h - 6 - float(i) * 5, 3, 3, theme::dim);
    // the content: below the title bar, scrolled, clipped to the window (the scrollbar's room kept on the right)
    top_ = th;
    scrollY_ = scroll_[win.id + "#"];
    y_ = th + pad_ - scrollY_;
    cols_ = 0;
    colW_ = rowWhole_ = win.w - 2 * pad_ - SCROLLBAR;
    p_.clip(1, th, win.w - 2, win.h - th - 1);
    if (in_.escape) focus_.clear();
}

void Gui::end() {
    p_.unclip();
    if (win_->frameless) {
        p_.end();
        if (in_.pressed && in_.over && !held_.empty()) held_.clear();
        if (!in_.down) held_.clear();
        atX_ = -1;
        win_ = nullptr;
        return;
    }
    // how tall the content was: a scrollbar if it doesn't fit, the wheel scrolls it (unless a list took the wheel)
    Window& w = *win_;
    const float viewH = w.h - top_, content = y_ + scrollY_ - top_ + pad_;
    const float most = std::max(0.0f, content - viewH);
    float& sc = scroll_[w.id + "#"];
    if (in_.over && in_.wheel != 0 && !wheelUsed_) sc -= in_.wheel * 48;
    if (most > 0) {
        // (the bar inside the edge that sizes the window, so taking it scrolls and never sizes)
        const float tx = w.w - EDGE - 10, ty = top_ + 2, th = viewH - 4;
        const float thumbH = std::max(24.0f, th * viewH / content), thumbY = ty + (th - thumbH) * (most > 0 ? sc / most : 0);
        const bool overBar = in_.over && in_.x >= tx - 4 && in_.x < w.w - EDGE && in_.y >= ty;
        if (overBar && in_.pressed) pressTaken_ = true;
        if (in_.pressed && overBar && sizeWin_ != w.id) {
            sbHeld_ = true, sbWin_ = w.id;
            sbGrab_ = (in_.y >= thumbY && in_.y < thumbY + thumbH) ? in_.y - thumbY : thumbH / 2;
        }
        if (sbHeld_ && sbWin_ == w.id && in_.down) sc = (in_.y - sbGrab_ - ty) / std::max(1.0f, th - thumbH) * most;
        p_.rect(tx, ty, 8, th, theme::field);
        p_.rect(tx, thumbY, 8, thumbH, sbHeld_ && sbWin_ == w.id ? theme::accent : theme::hover);
    }
    if (!in_.down) sbHeld_ = false;
    sc = std::clamp(sc, 0.0f, most);
    // a press on the content where no widget is: the window is held by it (moved)
    if (in_.pressed && in_.over && in_.y >= top_ && !pressTaken_ && sizeWin_ != w.id && !(in_.x >= w.w - SCROLLBAR)) dragWin_ = w.id;
    p_.end();
    if (in_.pressed && in_.over && !held_.empty()) held_.clear();
    if (!in_.down) held_.clear();
    win_ = nullptr;
}

bool Gui::hit(float x, float y, float w, float h) const {
    // (only what shows: below the title bar, left of the scrollbar, off the edges that size the window)
    if (!in_.over || in_.y < top_ || (win_ && !win_->frameless && in_.x >= win_->w - SCROLLBAR)) return false;
    if (win_ && win_->resizable && (in_.x < EDGE || in_.y > win_->h - EDGE)) return false;
    if (!holding() && in_.x >= x && in_.y >= y && in_.x < x + w && in_.y < y + h) {
        if (in_.pressed) pressTaken_ = true;
        return true;
    }
    return false;
}

float Gui::cx() const { return (atX_ >= 0 ? atX_ : pad_) + (cols_ ? float(col_) * (colW_ + 6) : 0); }

void Gui::at(float x, float y, float w) {
    if (atX_ < 0) flowY_ = y_;
    cols_ = 0, col_ = 0;
    atX_ = x, y_ = y, colW_ = rowWhole_ = w;
}
void Gui::flow() {
    if (atX_ < 0) return;
    atX_ = -1, y_ = flowY_, cols_ = 0;
    colW_ = rowWhole_ = win_->w - 2 * pad_ - (win_->frameless ? 0 : 10);
}

void Gui::advance(float h) {
    if (cols_) {
        rowH_ = std::max(rowH_, h);
        if (++col_ >= cols_) col_ = 0, y_ = rowY_ + rowH_ + 6, rowY_ = y_, rowH_ = 0;
        return;
    }
    y_ += h + 6;
}

void Gui::row(int columns) {
    cols_ = std::max(1, columns), col_ = 0;
    rowY_ = y_, rowH_ = 0;
    colW_ = (rowWhole_ - 6 * float(cols_ - 1)) / float(cols_);
}
void Gui::endRow() {
    if (cols_ && col_ != 0) y_ = rowY_ + rowH_ + 6;
    cols_ = 0, col_ = 0;
    colW_ = rowWhole_;
}

void Gui::heading(const std::string& s) {
    const float y = cols_ ? rowY_ : y_;
    p_.clip(cx(), y, colW_, p_.lineH());
    p_.text(cx(), y + 2, s, theme::accent);
    p_.unclip();
    advance(p_.lineH());
}

void Gui::label(const std::string& s, Rgba c) {
    const float y = cols_ ? rowY_ : y_;
    if (p_.font().width(s) > colW_) return note(s, c);   // (too long for a line: it wraps)
    p_.text(cx(), y + 3, s, c);
    advance(p_.lineH());
}

void Gui::progress(float done, float height) {
    const float y = (cols_ ? rowY_ : y_) + 4, x = cx(), w = colW_;
    p_.rect(x, y, w, height, theme::field);
    if (done >= 0) {
        p_.rect(x, y, w * std::clamp(done, 0.0f, 1.0f), height, theme::accent);
    } else {
        const float seg = w * 0.28f, t = float(std::fmod(in_.time * 0.6, 1.0));
        const float a = x - seg + (w + seg) * t, b = a + seg;
        const float l = std::max(a, x), r = std::min(b, x + w);
        if (r > l) p_.rect(l, y, r - l, height, theme::accent);
    }
    advance(height + 8);
}

void Gui::plate(float x, float y, float w, float h, Rgba c) { p_.roundRect(x, y, w, h, c, theme::corner); }

void Gui::backdrop(Rgba c) {
    if (win_) p_.rect(0, 0, win_->w, win_->h, c);
}

void Gui::note(const std::string& s, Rgba c) {
    // words to the width, line by line
    std::string line, word;
    std::vector<std::string> lines;
    auto flushWord = [&] {
        if (word.empty()) return;
        const std::string t = line.empty() ? word : line + " " + word;
        if (p_.font().width(t) > colW_ && !line.empty()) lines.push_back(line), line = word;
        else line = t;
        word.clear();
    };
    for (char ch : s) {
        if (ch == ' ') flushWord();
        else if (ch == '\n') flushWord(), lines.push_back(line), line.clear();
        else word += ch;
    }
    flushWord();
    if (!line.empty()) lines.push_back(line);
    const float y = cols_ ? rowY_ : y_;
    for (size_t i = 0; i < lines.size(); ++i) p_.text(cx(), y + 2 + float(i) * p_.font().height(), lines[i], c);
    advance(std::max(1.0f, float(lines.size())) * p_.font().height() + 2);
}

bool Gui::button(const std::string& s, bool enabled, Rgba face) {
    const float y = cols_ ? rowY_ : y_, h = p_.lineH() + 6, x = cx();
    const bool hot = enabled && hit(x, y, colW_, h);
    Rgba c = hot ? theme::hover : face;
    if (!enabled) c.a = 0.4f;
    if (hot && in_.down) c = theme::accent;
    p_.roundRect(x, y, colW_, h, c, theme::corner);
    p_.clip(x + 2, y, colW_ - 4, h);
    p_.text(x + std::max(4.0f, (colW_ - p_.font().width(s)) / 2), y + (h - p_.font().height()) / 2, s, enabled ? theme::text : theme::dim);
    p_.unclip();
    advance(h);
    return hot && in_.released;
}

bool Gui::keyCap(const std::string& id, float x, float y, float w, float h, const std::string& label, bool lit, bool repeat) {
    x += pad_, y += top_ + pad_;
    const std::string key = win_->id + "/" + id;
    const bool hot = hit(x, y, w, h);
    const bool down = hot && in_.down;
    Rgba c = lit ? theme::accent : hot ? theme::hover : theme::button;
    if (down) c = {0.35f, 0.65f, 1, 1};
    p_.roundRect(x, y, w, h, c, theme::corner);
    p_.roundFrame(x, y, w, h, hot ? theme::text : theme::line, 1, theme::corner);
    p_.text(x + (w - p_.font().width(label)) / 2, y + (h - p_.font().height()) / 2, label, theme::text);
    bool fire = hot && in_.pressed;   // (on the press: typing is quick)
    if (fire) keyHeld_ = key, keyHeldAt_ = keyRepeatAt_ = in_.time;
    if (keyHeld_ == key && !down) keyHeld_.clear();
    if (repeat && keyHeld_ == key && down && in_.time - keyHeldAt_ > 0.5 && in_.time - keyRepeatAt_ > 0.06) fire = true, keyRepeatAt_ = in_.time;
    return fire;
}

bool Gui::bigButton(const std::string& s, const std::string& what, bool enabled, Rgba face) {
    const float y = cols_ ? rowY_ : y_, h = what.empty() ? p_.lineH() * 2 + 8 : p_.lineH() * 2 + 22, x = cx();
    const bool hot = enabled && hit(x, y, colW_, h);
    Rgba c = hot ? theme::hover : face;
    if (!enabled) c.a = 0.4f;
    if (hot && in_.down) c = theme::accent;
    p_.rounded(x, y, colW_, h, theme::corner);
    p_.rect(x, y, colW_, h, c);
    p_.rect(x, y, 6, h, hot ? theme::text : theme::accent);   // (a bar down its side: where it is, at a glance)
    p_.unrounded();
    if (hot) p_.roundFrame(x, y, colW_, h, theme::text, 2, theme::corner);
    p_.clip(x + 2, y, colW_ - 4 - reserve_, h);
    reserve_ = 0;
    const float ty = what.empty() ? y + (h - p_.font().height()) / 2 : y + 10;
    p_.text(x + 22, ty, s, enabled ? theme::text : theme::dim);
    if (!what.empty()) p_.text(x + 22, ty + p_.font().height() + 4, what, enabled ? theme::dim : Rgba{0.4f, 0.4f, 0.45f, 1});
    p_.unclip();
    advance(h);
    return hot && in_.released;
}

bool Gui::check(const std::string& s, bool& v) {
    const float y = cols_ ? rowY_ : y_, h = p_.lineH(), x = cx(), box = h - 6;
    const bool hot = hit(x, y, colW_, h);
    p_.rect(x, y + 3, box, box, hot ? theme::hover : theme::field);
    p_.frame(x, y + 3, box, box, theme::line);
    if (v) p_.rect(x + 4, y + 7, box - 8, box - 8, theme::accent);
    p_.clip(x, y, colW_, h);
    p_.text(x + box + 8, y + 3, s);
    p_.unclip();
    advance(h);
    if (hot && in_.released) {
        v = !v;
        return true;
    }
    return false;
}

bool Gui::slider(const std::string& s, float& v, float lo, float hi, const char* fmt) {
    const float y = cols_ ? rowY_ : y_, h = p_.lineH(), x = cx();
    char num[32];
    std::snprintf(num, sizeof num, fmt, v);
    const float lw = std::min(colW_ * 0.4f, p_.font().width(s) + 12);
    p_.clip(x, y, lw - 4, h);
    p_.text(x, y + 3, s, theme::dim);
    p_.unclip();
    const float tx = x + lw, tw = colW_ - lw - p_.font().width(num) - 12;
    const std::string key = win_->id + "/" + s;
    if (hit(tx, y, tw, h) && in_.pressed) held_ = key;
    bool changed = false;
    if (held_ == key && in_.down && tw > 0) {
        const float nv = lo + std::clamp((in_.x - tx) / tw, 0.0f, 1.0f) * (hi - lo);
        changed = nv != v;
        v = nv;
    }
    p_.rect(tx, y + h / 2 - 2, tw, 4, theme::field);
    const float k = hi != lo ? std::clamp((v - lo) / (hi - lo), 0.0f, 1.0f) : 0;
    p_.rect(tx, y + h / 2 - 2, tw * k, 4, theme::accent);
    p_.rect(tx + tw * k - 5, y + 4, 10, h - 8, held_ == key ? theme::accent : theme::text);
    p_.text(tx + tw + 8, y + 3, num);
    advance(h);
    return changed;
}

bool Gui::field(const std::string& id, std::string& text, bool password, const std::string& hint) {
    const float y = cols_ ? rowY_ : y_, h = p_.lineH() + 4, x = cx();
    const std::string key = win_->id + "/" + id;
    const bool hot = hit(x, y, colW_, h);
    if (in_.pressed && hot) focus_ = key, ++focusPresses_;
    else if (in_.pressed && in_.over && focus_ == key) focus_.clear();
    const bool focused = focus_ == key;
    bool changed = false;
    if (focused) {
        for (char c : in_.typed) text += c, changed = true;
        if (in_.backspace && !text.empty()) popChar(text), changed = true;
        if (in_.enter || in_.tab) focus_.clear();
    }
    p_.rect(x, y, colW_, h, theme::field);
    p_.frame(x, y, colW_, h, focused ? theme::accent : theme::line);
    std::string shown = password ? std::string(text.size(), '*') : text;
    p_.clip(x + 4, y, colW_ - 8, h);
    if (shown.empty() && !focused) p_.text(x + 6, y + 5, hint, theme::dim);
    else {
        const float tw = p_.font().width(shown);
        const float off = std::max(0.0f, tw - (colW_ - 20));
        p_.text(x + 6 - off, y + 5, shown);
        if (focused && std::fmod(float(in_.time), 1.0f) < 0.6f) p_.rect(x + 7 + tw - off, y + 5, 2, p_.font().height() - 2, theme::text);
    }
    p_.unclip();
    advance(h);
    return changed;
}

bool Gui::number(const std::string& id, double& v, double lo, double hi, int decimals) {
    const std::string key = win_->id + "/" + id;
    static std::map<std::string, std::string> texts;   // (what is being typed, while it is)
    char b[64];
    std::snprintf(b, sizeof b, "%.*f", decimals, v);
    std::string& t = texts[key];
    if (focus_ != key) t = b;
    const bool wasFocused = focus_ == key;
    field(id, t);
    if (wasFocused && focus_ != key) {   // (left the field: the number taken)
        try {
            const double nv = std::clamp(std::stod(t), lo, hi);
            const bool changed = nv != v;
            v = nv;
            return changed;
        } catch (...) {
        }
    }
    return false;
}

int Gui::list(const std::string& id, const std::vector<std::string>& rows, int selected, int visibleRows) {
    const float rh = p_.lineH(), x = cx(), y = cols_ ? rowY_ : y_, h = rh * float(visibleRows) + 4;
    const std::string key = win_->id + "/" + id;
    float& sc = scroll_[key];
    const bool hot = hit(x, y, colW_, h);
    if (hot && in_.wheel != 0) {
        const float before = sc;
        sc -= in_.wheel * rh;
        sc = std::clamp(sc, 0.0f, std::max(0.0f, float(rows.size()) * rh - (h - 4)));
        wheelUsed_ = sc != before;   // (at its end, the window scrolls instead)
    }
    sc = std::clamp(sc, 0.0f, std::max(0.0f, float(rows.size()) * rh - (h - 4)));
    p_.rect(x, y, colW_, h, theme::field);
    p_.frame(x, y, colW_, h, theme::line);
    p_.clip(x + 1, y + 1, colW_ - 2, h - 2);
    int clicked = -1;
    for (size_t i = 0; i < rows.size(); ++i) {
        const float ry = y + 2 + float(i) * rh - sc;
        if (ry + rh < y || ry > y + h) continue;
        const bool rhot = hot && in_.y >= ry && in_.y < ry + rh;
        if (int(i) == selected) p_.rect(x + 1, ry, colW_ - 2, rh, theme::accent);
        else if (rhot) p_.rect(x + 1, ry, colW_ - 2, rh, theme::hover);
        p_.clip(x + 1, std::max(ry, y + 1), colW_ - 2, rh);
        p_.text(x + 6, ry + 3, rows[i]);
        p_.unclip();
        if (rhot && in_.released) clicked = int(i);
    }
    if (rows.empty()) p_.text(x + 6, y + 5, "(nothing here)", theme::dim);
    p_.unclip();
    advance(h);
    return clicked;
}

bool Gui::meter(const std::string& s, float db, float* mark, Rgba c) {
    const float y = cols_ ? rowY_ : y_, h = p_.lineH() + 4, x = cx();
    const float lw = std::min(colW_ * 0.3f, p_.font().width(s) + 12);
    p_.clip(x, y, lw - 4, h);
    p_.text(x, y + 4, s, theme::dim);
    p_.unclip();
    const float tx = x + lw, tw = colW_ - lw;
    auto at = [&](float d) { return tx + tw * std::clamp((d + 70) / 70, 0.0f, 1.0f); };
    p_.rect(tx, y + 3, tw, h - 6, theme::field);
    p_.rect(tx, y + 3, at(db) - tx, h - 6, db > -6 ? theme::bad : c);
    bool changed = false;
    if (mark) {
        const std::string key = win_->id + "/" + s;
        if (hit(tx, y, tw, h) && in_.pressed) held_ = key;
        if (held_ == key && in_.down) {
            const float nv = std::clamp((in_.x - tx) / tw * 70 - 70, -70.0f, 0.0f);
            changed = nv != *mark, *mark = nv;
        }
        const float mx = at(*mark);
        p_.rect(mx - 2, y, 4, h, held_ == key ? theme::accent : theme::text);
    }
    advance(h);
    return changed;
}

bool Gui::equaliser(const std::string& id, const std::vector<float>& bandsDb, float lo, float hi, float* eq, const float* hz, int n, float height) {
    const float y = cols_ ? rowY_ : y_, x = cx(), w = colW_, h = height;
    p_.rect(x, y, w, h, theme::field);
    p_.frame(x, y, w, h, theme::line);
    const float mid = y + h / 2;
    p_.rect(x, mid, w, 1, theme::line);   // (0 dB)
    auto xOf = [&](float f) { return x + w * std::clamp(std::log(f / lo) / std::log(hi / lo), 0.0f, 1.0f); };
    auto yOf = [&](float g) { return mid - g / 12 * (h / 2 - 10); };
    // the spectrum, behind (-80 .. -10 dB to the box's height)
    const int nb = int(bandsDb.size());
    for (int b = 0; b < nb; ++b) {
        const float k = std::clamp((bandsDb[size_t(b)] + 80) / 70, 0.0f, 1.0f), bw = w / float(nb);
        p_.rect(x + bw * float(b) + 1, y + h - h * k, bw - 2, h * k, {0.20f, 0.45f, 0.35f, 1});
    }
    // the curve: the points' gains, joined (a dot every few pixels)
    for (float px = 0; px < w; px += 3) {
        const float f = lo * std::pow(hi / lo, px / w);
        float g = 0;
        for (int i = 0; i < n; ++i) {   // (each peak's bell, an octave or so wide)
            const float o = std::log2(f / hz[i]);
            g += eq[i] * std::exp(-o * o * 1.4f);
        }
        p_.rect(x + px, yOf(std::clamp(g, -12.0f, 12.0f)) - 1, 3, 2, theme::accent);
    }
    // the points: pressed, then dragged up and down
    bool changed = false;
    const std::string key = win_->id + "/" + id;
    for (int i = 0; i < n; ++i) {
        const float px = xOf(hz[i]), py = yOf(eq[i]);
        const std::string k = key + "#" + std::to_string(i);
        if (hit(px - 16, y, 32, h) && in_.pressed) held_ = k;
        if (held_ == k && in_.down) {
            const float g = std::clamp((mid - in_.y) / (h / 2 - 10) * 12, -12.0f, 12.0f);
            const float snapped = std::fabs(g) < 0.6f ? 0.0f : std::round(g * 2) / 2;
            changed = snapped != eq[i], eq[i] = snapped;
        }
        const bool hot = held_ == k || hit(px - 16, y, 32, h);
        p_.rect(px - 9, py - 9, 18, 18, hot ? theme::accent : theme::text);
        p_.rect(px - 6, py - 6, 12, 12, theme::window);
        char lab[32];
        std::snprintf(lab, sizeof lab, hz[i] >= 1000 ? "%.1fk" : "%.0f", hz[i] >= 1000 ? hz[i] / 1000 : hz[i]);
        p_.text(std::clamp(px - p_.font().width(lab) / 2, x + 2, x + w - p_.font().width(lab) - 2), y + h + 2, lab, theme::dim);
        if (held_ == k) {
            std::snprintf(lab, sizeof lab, "%+.1f dB", eq[i]);
            p_.text(std::clamp(px + 12, x + 2, x + w - 80), py - 24, lab, theme::text);
        }
    }
    advance(h + p_.font().height() + 4);
    return changed;
}

void Gui::separator() {
    const float y = cols_ ? rowY_ : y_;
    p_.rect(cx(), y + 2, colW_, 1, theme::line);
    advance(4);
}

void Gui::space(float h) {
    if (!cols_) y_ += h;
}

void Gui::stroke(float x0, float y0, float x1, float y1, float t, Rgba c) {
    const float len = std::hypot(x1 - x0, y1 - y0);
    const int n = std::max(1, int(len / std::max(0.5f, t * 0.4f)));
    for (int i = 0; i <= n; ++i) {
        const float k = float(i) / float(n);
        p_.rect(x0 + (x1 - x0) * k - t / 2, y0 + (y1 - y0) * k - t / 2, t, t, c);
    }
}

void Gui::icon(Icon ic, float x, float y, float S, Rgba c) {
    const float t = std::max(2.0f, S * 0.09f);
    auto line = [&](float u0, float v0, float u1, float v1, float th = 0) {
        stroke(x + u0 * S, y + v0 * S, x + u1 * S, y + v1 * S, th > 0 ? th : t, c);
    };
    auto box = [&](float u0, float v0, float u1, float v1) {
        line(u0, v0, u1, v0), line(u1, v0, u1, v1), line(u1, v1, u0, v1), line(u0, v1, u0, v0);
    };
    // a ring of dots (a head, a lens, a face's outline) about (u, v), radius r
    auto ring = [&](float u, float v, float r, float th = 0) {
        const float d = th > 0 ? th : t;
        const int n = std::max(10, int(r * S * 6.2832f / std::max(1.0f, d * 0.5f)));
        for (int k = 0; k < n; ++k) {
            const float a = float(k) / float(n) * 6.2832f;
            p_.rect(x + S * (u + r * std::cos(a)) - d / 2, y + S * (v + r * std::sin(a)) - d / 2, d, d, c);
        }
    };
    auto dot = [&](float u, float v, float k = 1.4f) { p_.rect(x + S * u - t * k / 2, y + S * v - t * k / 2, t * k, t * k, c); };
    auto ground = [&](float v) { line(0.08f, v, 0.92f, v, t * 0.6f); };
    auto face = [&] { ring(0.5f, 0.5f, 0.38f); };
    switch (ic) {
    case Icon::None: break;
    case Icon::Stand:
        ring(0.5f, 0.17f, 0.08f);
        line(0.5f, 0.27f, 0.5f, 0.56f), line(0.5f, 0.33f, 0.34f, 0.52f), line(0.5f, 0.33f, 0.66f, 0.52f);
        line(0.5f, 0.56f, 0.40f, 0.88f), line(0.5f, 0.56f, 0.60f, 0.88f);
        break;
    case Icon::Crouch:   // (from the side, facing right)
        ring(0.54f, 0.32f, 0.08f);
        line(0.50f, 0.41f, 0.40f, 0.64f), line(0.40f, 0.64f, 0.64f, 0.62f), line(0.64f, 0.62f, 0.52f, 0.86f), line(0.52f, 0.86f, 0.66f, 0.86f);
        line(0.48f, 0.47f, 0.68f, 0.56f);
        ground(0.90f);
        break;
    case Icon::Sit:      // (on nothing: as on a chair)
        ring(0.40f, 0.16f, 0.08f);
        line(0.40f, 0.25f, 0.40f, 0.56f), line(0.40f, 0.56f, 0.68f, 0.56f), line(0.68f, 0.56f, 0.68f, 0.86f), line(0.68f, 0.86f, 0.80f, 0.86f);
        line(0.40f, 0.33f, 0.58f, 0.46f);
        line(0.28f, 0.64f, 0.62f, 0.64f, t * 0.6f), line(0.30f, 0.64f, 0.30f, 0.90f, t * 0.6f), line(0.60f, 0.64f, 0.60f, 0.90f, t * 0.6f);
        line(0.28f, 0.64f, 0.28f, 0.30f, t * 0.6f);
        break;
    case Icon::SitFloor:
        ring(0.30f, 0.30f, 0.08f);
        line(0.31f, 0.39f, 0.34f, 0.78f), line(0.34f, 0.78f, 0.86f, 0.80f), line(0.32f, 0.47f, 0.20f, 0.78f);
        ground(0.84f);
        break;
    case Icon::LieUp:
        ring(0.17f, 0.64f, 0.08f), dot(0.17f, 0.58f, 1.0f);
        line(0.26f, 0.68f, 0.60f, 0.70f), line(0.60f, 0.70f, 0.90f, 0.72f), line(0.32f, 0.68f, 0.52f, 0.62f);
        ground(0.80f);
        break;
    case Icon::LieDown:
        ring(0.17f, 0.64f, 0.08f), dot(0.17f, 0.70f, 1.0f);
        line(0.26f, 0.68f, 0.60f, 0.70f), line(0.60f, 0.70f, 0.90f, 0.72f), line(0.32f, 0.70f, 0.30f, 0.78f);
        ground(0.80f);
        break;
    case Icon::Crawl:
        ring(0.20f, 0.40f, 0.08f);
        line(0.28f, 0.47f, 0.64f, 0.50f), line(0.32f, 0.49f, 0.30f, 0.82f), line(0.64f, 0.50f, 0.64f, 0.82f), line(0.64f, 0.82f, 0.88f, 0.82f);
        ground(0.86f);
        break;
    case Icon::FaceSad:
        face(), dot(0.38f, 0.40f), dot(0.62f, 0.40f);
        line(0.34f, 0.72f, 0.42f, 0.64f), line(0.42f, 0.64f, 0.58f, 0.64f), line(0.58f, 0.64f, 0.66f, 0.72f);
        break;
    case Icon::FaceAngry:
        face(), dot(0.38f, 0.44f), dot(0.62f, 0.44f);
        line(0.28f, 0.30f, 0.44f, 0.38f), line(0.72f, 0.30f, 0.56f, 0.38f), line(0.36f, 0.68f, 0.64f, 0.68f);
        break;
    case Icon::FaceSurprised:
        face(), ring(0.38f, 0.40f, 0.05f, t * 0.8f), ring(0.62f, 0.40f, 0.05f, t * 0.8f), ring(0.5f, 0.66f, 0.08f, t * 0.8f);
        break;
    case Icon::FaceWink:
        face(), dot(0.38f, 0.40f), line(0.56f, 0.40f, 0.68f, 0.40f);
        line(0.32f, 0.60f, 0.42f, 0.70f), line(0.42f, 0.70f, 0.58f, 0.70f), line(0.58f, 0.70f, 0.68f, 0.60f);
        break;
    case Icon::FaceTongue:
        face(), dot(0.38f, 0.40f), dot(0.62f, 0.40f), line(0.34f, 0.62f, 0.66f, 0.62f);
        line(0.44f, 0.62f, 0.44f, 0.74f), line(0.56f, 0.62f, 0.56f, 0.74f), line(0.44f, 0.76f, 0.56f, 0.76f);
        break;
    case Icon::FaceCalm:
        face(), line(0.32f, 0.42f, 0.44f, 0.42f), line(0.56f, 0.42f, 0.68f, 0.42f), line(0.40f, 0.66f, 0.60f, 0.66f);
        break;
    case Icon::Switch:
        box(0.12f, 0.34f, 0.88f, 0.66f);
        p_.rect(x + S * 0.56f, y + S * 0.40f, S * 0.26f, S * 0.20f, c);
        break;
    case Icon::Camera:
        box(0.10f, 0.32f, 0.90f, 0.80f), line(0.30f, 0.32f, 0.38f, 0.22f), line(0.38f, 0.22f, 0.58f, 0.22f), line(0.58f, 0.22f, 0.66f, 0.32f);
        ring(0.5f, 0.56f, 0.15f), dot(0.78f, 0.42f, 1.0f);
        break;
    case Icon::Photo:
        box(0.10f, 0.18f, 0.90f, 0.82f);
        line(0.16f, 0.76f, 0.38f, 0.50f), line(0.38f, 0.50f, 0.54f, 0.66f), line(0.54f, 0.66f, 0.66f, 0.56f), line(0.66f, 0.56f, 0.84f, 0.76f);
        ring(0.68f, 0.34f, 0.07f, t * 0.8f);
        break;
    case Icon::Plus:
        p_.rect(x + S * 0.44f, y + S * 0.12f, S * 0.12f, S * 0.76f, c);
        p_.rect(x + S * 0.12f, y + S * 0.44f, S * 0.76f, S * 0.12f, c);
        break;
    case Icon::Pen:   // a pencil, its point down at the left
        line(0.30f, 0.70f, 0.78f, 0.22f, t * 2.2f);
        line(0.30f, 0.70f, 0.18f, 0.82f, t * 1.1f);
        line(0.70f, 0.14f, 0.86f, 0.30f, t * 1.2f);
        line(0.14f, 0.88f, 0.86f, 0.88f, t * 0.7f);
        break;
    case Icon::Left: line(0.64f, 0.16f, 0.30f, 0.50f, t * 1.6f), line(0.30f, 0.50f, 0.64f, 0.84f, t * 1.6f); break;
    case Icon::Right: line(0.36f, 0.16f, 0.70f, 0.50f, t * 1.6f), line(0.70f, 0.50f, 0.36f, 0.84f, t * 1.6f); break;
    case Icon::Mirror:
        box(0.22f, 0.10f, 0.78f, 0.90f);
        line(0.36f, 0.40f, 0.52f, 0.24f, t * 0.8f), line(0.36f, 0.62f, 0.66f, 0.32f, t * 0.8f);
        break;
    case Icon::Browser:
        box(0.10f, 0.18f, 0.90f, 0.82f);
        line(0.10f, 0.34f, 0.90f, 0.34f);
        p_.rect(x + S * 0.16f, y + S * 0.23f, t, t, c), p_.rect(x + S * 0.24f, y + S * 0.23f, t, t, c);
        line(0.22f, 0.50f, 0.78f, 0.50f, t * 0.7f), line(0.22f, 0.62f, 0.62f, 0.62f, t * 0.7f);
        break;
    case Icon::Globe:
        for (int k = 0; k < 40; ++k) {
            const float a = float(k) / 40 * 6.2832f;
            p_.rect(x + S * (0.5f + 0.38f * std::cos(a)) - t / 2, y + S * (0.5f + 0.38f * std::sin(a)) - t / 2, t, t, c);
            p_.rect(x + S * (0.5f + 0.16f * std::cos(a)) - t / 2, y + S * (0.5f + 0.38f * std::sin(a)) - t / 2, t * 0.7f, t * 0.7f, c);
        }
        line(0.12f, 0.50f, 0.88f, 0.50f, t * 0.7f);
        break;
    case Icon::Import:
        line(0.50f, 0.12f, 0.50f, 0.62f), line(0.30f, 0.44f, 0.50f, 0.64f), line(0.70f, 0.44f, 0.50f, 0.64f);
        line(0.14f, 0.66f, 0.14f, 0.86f), line(0.14f, 0.86f, 0.86f, 0.86f), line(0.86f, 0.86f, 0.86f, 0.66f);
        break;
    case Icon::Export:
        line(0.50f, 0.66f, 0.50f, 0.14f), line(0.30f, 0.34f, 0.50f, 0.14f), line(0.70f, 0.34f, 0.50f, 0.14f);
        line(0.14f, 0.66f, 0.14f, 0.86f), line(0.14f, 0.86f, 0.86f, 0.86f), line(0.86f, 0.86f, 0.86f, 0.66f);
        break;
    case Icon::Trash:
        line(0.18f, 0.24f, 0.82f, 0.24f), line(0.40f, 0.14f, 0.60f, 0.14f);
        line(0.26f, 0.24f, 0.32f, 0.88f), line(0.32f, 0.88f, 0.68f, 0.88f), line(0.68f, 0.88f, 0.74f, 0.24f);
        line(0.44f, 0.40f, 0.44f, 0.76f, t * 0.7f), line(0.56f, 0.40f, 0.56f, 0.76f, t * 0.7f);
        break;
    case Icon::Person:
        box(0.38f, 0.12f, 0.62f, 0.36f);
        line(0.24f, 0.88f, 0.30f, 0.48f), line(0.30f, 0.48f, 0.70f, 0.48f), line(0.70f, 0.48f, 0.76f, 0.88f);
        break;
    case Icon::Play: line(0.30f, 0.16f, 0.30f, 0.84f), line(0.30f, 0.16f, 0.80f, 0.50f), line(0.30f, 0.84f, 0.80f, 0.50f); break;
    case Icon::Folder:
        line(0.12f, 0.30f, 0.40f, 0.30f), line(0.40f, 0.30f, 0.48f, 0.38f), line(0.48f, 0.38f, 0.88f, 0.38f);
        box(0.12f, 0.38f, 0.88f, 0.82f);
        break;
    case Icon::Link:
        box(0.10f, 0.38f, 0.48f, 0.62f), box(0.52f, 0.38f, 0.90f, 0.62f), line(0.36f, 0.50f, 0.64f, 0.50f);
        break;
    case Icon::Gear:
        for (int k = 0; k < 8; ++k) {
            const float a = float(k) / 8 * 6.2832f;
            line(0.5f + 0.24f * std::cos(a), 0.5f + 0.24f * std::sin(a), 0.5f + 0.40f * std::cos(a), 0.5f + 0.40f * std::sin(a), t * 1.6f);
        }
        for (int k = 0; k < 28; ++k) {
            const float a = float(k) / 28 * 6.2832f;
            p_.rect(x + S * (0.5f + 0.25f * std::cos(a)) - t / 2, y + S * (0.5f + 0.25f * std::sin(a)) - t / 2, t, t, c);
        }
        break;
    case Icon::Power:
        for (int k = 0; k < 30; ++k) {
            const float a = -1.0f + float(k) / 29 * 5.2832f;   // (an open ring, its gap at the top)
            p_.rect(x + S * (0.5f + 0.34f * std::sin(a)) - t / 2, y + S * (0.55f - 0.34f * std::cos(a)) - t / 2, t, t, c);
        }
        line(0.5f, 0.10f, 0.5f, 0.46f);
        break;
    case Icon::Back: line(0.20f, 0.50f, 0.82f, 0.50f), line(0.20f, 0.50f, 0.44f, 0.26f), line(0.20f, 0.50f, 0.44f, 0.74f); break;
    case Icon::Face:
        for (int k = 0; k < 36; ++k) {
            const float a = float(k) / 36 * 6.2832f;
            p_.rect(x + S * (0.5f + 0.38f * std::cos(a)) - t / 2, y + S * (0.5f + 0.38f * std::sin(a)) - t / 2, t, t, c);
        }
        p_.rect(x + S * 0.36f, y + S * 0.36f, t * 1.4f, t * 1.4f, c), p_.rect(x + S * 0.58f, y + S * 0.36f, t * 1.4f, t * 1.4f, c);
        line(0.32f, 0.60f, 0.42f, 0.70f), line(0.42f, 0.70f, 0.58f, 0.70f), line(0.58f, 0.70f, 0.68f, 0.60f);
        break;
    case Icon::People:
        box(0.20f, 0.16f, 0.38f, 0.34f), line(0.10f, 0.80f, 0.16f, 0.46f), line(0.16f, 0.46f, 0.42f, 0.46f), line(0.42f, 0.46f, 0.48f, 0.80f);
        box(0.62f, 0.22f, 0.80f, 0.40f), line(0.54f, 0.84f, 0.58f, 0.52f), line(0.58f, 0.52f, 0.84f, 0.52f), line(0.84f, 0.52f, 0.90f, 0.84f);
        break;
    case Icon::Shield:
        line(0.20f, 0.18f, 0.80f, 0.18f), line(0.20f, 0.18f, 0.20f, 0.50f), line(0.80f, 0.18f, 0.80f, 0.50f);
        line(0.20f, 0.50f, 0.50f, 0.88f), line(0.80f, 0.50f, 0.50f, 0.88f);
        break;
    case Icon::Chat:
        box(0.12f, 0.18f, 0.88f, 0.66f), line(0.30f, 0.66f, 0.24f, 0.86f), line(0.24f, 0.86f, 0.48f, 0.66f);
        break;
    case Icon::Speaker:
        box(0.12f, 0.38f, 0.30f, 0.62f), line(0.30f, 0.38f, 0.52f, 0.18f), line(0.30f, 0.62f, 0.52f, 0.82f), line(0.52f, 0.18f, 0.52f, 0.82f);
        line(0.66f, 0.36f, 0.72f, 0.50f), line(0.72f, 0.50f, 0.66f, 0.64f), line(0.78f, 0.26f, 0.88f, 0.50f), line(0.88f, 0.50f, 0.78f, 0.74f);
        break;
    case Icon::Screen: box(0.10f, 0.18f, 0.90f, 0.70f), line(0.50f, 0.70f, 0.50f, 0.84f), line(0.30f, 0.86f, 0.70f, 0.86f); break;
    case Icon::Circle:
        for (int k = 0; k < 32; ++k) {
            const float a = float(k) / 32 * 6.2832f, b = float(k + 1) / 32 * 6.2832f;
            line(0.5f + 0.38f * std::cos(a), 0.5f + 0.38f * std::sin(a), 0.5f + 0.38f * std::cos(b), 0.5f + 0.38f * std::sin(b));
        }
        break;
    case Icon::Polygon:
        for (int k = 0; k < 6; ++k) {
            const float a = float(k) / 6 * 6.2832f, b = float(k + 1) / 6 * 6.2832f;
            line(0.5f + 0.40f * std::cos(a), 0.5f + 0.40f * std::sin(a), 0.5f + 0.40f * std::cos(b), 0.5f + 0.40f * std::sin(b));
        }
        break;
    case Icon::Magnet:   // (a horseshoe, its poles up)
        line(0.22f, 0.12f, 0.22f, 0.55f), line(0.40f, 0.12f, 0.40f, 0.55f), line(0.60f, 0.12f, 0.60f, 0.55f), line(0.78f, 0.12f, 0.78f, 0.55f);
        line(0.22f, 0.12f, 0.40f, 0.12f), line(0.60f, 0.12f, 0.78f, 0.12f), line(0.22f, 0.28f, 0.40f, 0.28f), line(0.60f, 0.28f, 0.78f, 0.28f);
        for (int k = 0; k < 12; ++k) {
            const float a = float(k) / 12 * 3.1416f, b = float(k + 1) / 12 * 3.1416f;
            for (const float w : {0.28f, 0.10f}) line(0.5f + w * std::cos(a), 0.55f + w * 1.1f * std::sin(a), 0.5f + w * std::cos(b), 0.55f + w * 1.1f * std::sin(b));
        }
        break;
    case Icon::Mop:
        line(0.80f, 0.08f, 0.44f, 0.56f), line(0.26f, 0.50f, 0.58f, 0.74f);
        for (int k = 0; k < 5; ++k) line(0.27f + 0.07f * float(k), 0.52f + 0.052f * float(k), 0.14f + 0.085f * float(k), 0.80f + 0.03f * float(k));
        break;
    case Icon::Door: box(0.24f, 0.10f, 0.76f, 0.90f), line(0.10f, 0.90f, 0.90f, 0.90f), box(0.62f, 0.49f, 0.67f, 0.54f); break;
    case Icon::Home:
        line(0.10f, 0.50f, 0.50f, 0.14f), line(0.50f, 0.14f, 0.90f, 0.50f), line(0.22f, 0.42f, 0.22f, 0.88f), line(0.78f, 0.42f, 0.78f, 0.88f);
        line(0.22f, 0.88f, 0.78f, 0.88f), box(0.42f, 0.60f, 0.58f, 0.88f);
        break;
    case Icon::Shapes:
        box(0.12f, 0.14f, 0.46f, 0.48f);
        for (int k = 0; k < 28; ++k) {
            const float a = float(k) / 28 * 6.2832f;
            p_.rect(x + S * (0.68f + 0.18f * std::cos(a)) - t / 2, y + S * (0.32f + 0.18f * std::sin(a)) - t / 2, t, t, c);
        }
        line(0.30f, 0.56f, 0.10f, 0.88f), line(0.10f, 0.88f, 0.50f, 0.88f), line(0.50f, 0.88f, 0.30f, 0.56f);
        break;
    case Icon::Sparkle:
        line(0.50f, 0.10f, 0.50f, 0.90f), line(0.10f, 0.50f, 0.90f, 0.50f), line(0.26f, 0.26f, 0.74f, 0.74f, t * 0.7f), line(0.74f, 0.26f, 0.26f, 0.74f, t * 0.7f);
        break;
    case Icon::Box:
        box(0.16f, 0.34f, 0.66f, 0.86f);
        line(0.16f, 0.34f, 0.34f, 0.16f), line(0.66f, 0.34f, 0.84f, 0.16f), line(0.66f, 0.86f, 0.84f, 0.68f);
        line(0.34f, 0.16f, 0.84f, 0.16f), line(0.84f, 0.16f, 0.84f, 0.68f);
        break;
    }
}

bool Gui::iconButton(Icon ic, const std::string& s, float w, float h, bool enabled, Rgba face) {
    if (w <= 0) w = colW_;
    if (h <= 0) h = p_.lineH() + 6;
    const float y = cols_ ? rowY_ : y_, x = cx();
    const bool hot = enabled && hit(x, y, w, h);
    Rgba c = hot ? theme::hover : face;
    if (!enabled) c.a = 0.4f;
    if (hot && in_.down) c = theme::accent;
    p_.roundRect(x, y, w, h, c, theme::corner);
    if (hot) p_.roundFrame(x, y, w, h, theme::text, 2, theme::corner);
    const Rgba fg = enabled ? theme::text : theme::dim;
    const float lh = p_.font().height();
    if (s.empty()) {   // the icon alone, in the middle
        const float S = std::min(w, h) * 0.7f;
        icon(ic, x + (w - S) / 2, y + (h - S) / 2, S, fg);
    } else if (h >= lh * 3) {   // the icon above, the label under it
        const float S = std::min(w * 0.8f, h - lh - 18);
        icon(ic, x + (w - S) / 2, y + 8, S, fg);
        p_.clip(x + 2, y, w - 4, h);
        p_.text(x + std::max(4.0f, (w - p_.font().width(s)) / 2), y + h - lh - 8, s, fg);
        p_.unclip();
    } else {   // the icon at the left, the label beside it
        const float S = h - 10;
        const float tw = S + 8 + p_.font().width(s), x0 = x + std::max(4.0f, (w - tw) / 2);
        icon(ic, x0, y + 5, S, fg);
        p_.clip(x + 2, y, w - 4, h);
        p_.text(x0 + S + 8, y + (h - lh) / 2, s, fg);
        p_.unclip();
    }
    if (cols_) advance(h);
    else y_ += h + 6;
    return hot && in_.released;
}

void Gui::picture(GLuint tex, float aspect, float maxH, bool flipY) {
    const float y = cols_ ? rowY_ : y_;
    float w = colW_, h = w / std::max(0.01f, aspect);
    if (h > maxH) h = maxH, w = h * aspect;
    const float x = cx() + (colW_ - w) / 2;
    p_.rect(x - 1, y - 1, w + 2, h + 2, theme::line);
    if (tex) p_.image(x, y, w, h, tex, flipY);
    advance(h);
}

void Gui::centered(const std::string& s, Rgba c, Rgba back) {
    const float y = cols_ ? rowY_ : y_, x = cx();
    if (back.a > 0) {
        const float tw = std::min(colW_, p_.font().width(s) + 24);
        p_.rect(x + (colW_ - tw) / 2, y - 2, tw, p_.lineH() + 2, back);
    }
    p_.clip(x, y, colW_, p_.lineH());
    p_.text(x + std::max(0.0f, (colW_ - p_.font().width(s)) / 2), y + 3, s, c);
    p_.unclip();
    advance(p_.lineH());
}

int Gui::grid(const std::string& id, int count, int selected, float cellW, float cellH, const std::function<Cell(int)>& cellOf,
              const std::function<GLuint(int)>& tex) {
    (void)id;   // (one day: its own scrolling)
    const float gap = 8, x0 = cx(), y0 = cols_ ? rowY_ : y_;
    const int across = std::max(1, int((colW_ + gap) / (cellW + gap)));
    const float cw = (colW_ - gap * float(across - 1)) / float(across);
    const int rows = (count + across - 1) / across;
    const float lh = p_.font().height();
    int clicked = -1;
    for (int i = 0; i < count; ++i) {
        const float x = x0 + float(i % across) * (cw + gap), y = y0 + float(i / across) * (cellH + gap);
        if (y + cellH < top_ || y > win_->h) continue;   // (out of sight: not drawn, its picture not asked for)
        const Cell c = cellOf(i);
        const bool hot = hit(x, y, cw, cellH);
        p_.rect(x, y, cw, cellH, i == selected ? Rgba{0.16f, 0.26f, 0.42f, 1} : hot ? theme::hover : theme::field);
        const float picH = cellH - lh * (c.sub.empty() ? 1 : 2) - 14;
        const GLuint t = tex ? tex(i) : 0;
        if (t) p_.image(x + 4, y + 4, cw - 8, picH, t, true);
        else if (c.icon != Icon::None) {
            const float S = std::min(cw - 8, picH) * 0.6f;
            icon(c.icon, x + (cw - S) / 2, y + 4 + (picH - S) / 2, S, c.dim ? theme::dim : theme::text);
        }
        p_.clip(x + 2, y, cw - 4, cellH);
        p_.text(x + std::max(4.0f, (cw - p_.font().width(c.label)) / 2), y + picH + 8, c.label, c.dim ? theme::dim : theme::text);
        if (!c.sub.empty()) p_.text(x + std::max(4.0f, (cw - p_.font().width(c.sub)) / 2), y + picH + 8 + lh, c.sub, theme::dim);
        p_.unclip();
        if (i == selected) p_.frame(x, y, cw, cellH, theme::accent, 3);
        else if (hot) p_.frame(x, y, cw, cellH, theme::text, 1);
        if (hot && in_.released) clicked = i;
    }
    if (count == 0) {
        p_.text(x0 + 6, y0 + 5, "(nothing here)", theme::dim);
        advance(lh + 10);
        return -1;
    }
    advance(float(rows) * (cellH + gap) - gap);
    return clicked;
}

bool Gui::pad(const std::string& id, float& px, float& py, const std::string labels[4], float size) {
    const float lh = p_.font().height();
    const float y0 = (cols_ ? rowY_ : y_) + lh + 4, x0 = cx() + (colW_ - size) / 2;
    const std::string key = win_->id + "/" + id;
    // its ways' names: up over it, down under it, left and right beside it
    auto txt = [&](const std::string& s, float x, float y) { p_.text(x - p_.font().width(s) / 2, y, s, theme::dim); };
    txt(labels[2], x0 + size / 2, y0 - lh - 2);
    txt(labels[3], x0 + size / 2, y0 + size + 2);
    p_.clip(cx(), y0, (colW_ - size) / 2 - 4, size);
    p_.text(x0 - 8 - p_.font().width(labels[1]), y0 + size / 2 - lh / 2, labels[1], theme::dim);
    p_.unclip();
    p_.clip(x0 + size + 4, y0, (colW_ - size) / 2 - 4, size);
    p_.text(x0 + size + 8, y0 + size / 2 - lh / 2, labels[0], theme::dim);
    p_.unclip();
    if (hit(x0, y0, size, size) && in_.pressed) held_ = key;
    bool changed = false;
    if (held_ == key && in_.down) {
        const float nx = std::clamp((in_.x - x0) / size * 2 - 1, -1.0f, 1.0f), ny = std::clamp(1 - (in_.y - y0) / size * 2, -1.0f, 1.0f);
        // (near the middle: the middle)
        const bool mid = std::hypot(nx, ny) < 0.12f;
        changed = (mid ? 0 : nx) != px || (mid ? 0 : ny) != py;
        px = mid ? 0 : nx, py = mid ? 0 : ny;
    }
    p_.rect(x0, y0, size, size, theme::field);
    p_.frame(x0, y0, size, size, held_ == key ? theme::accent : theme::line);
    p_.rect(x0 + size / 2, y0, 1, size, theme::line), p_.rect(x0, y0 + size / 2, size, 1, theme::line);
    const float hx = x0 + (px + 1) / 2 * size, hy = y0 + (1 - py) / 2 * size;
    p_.rect(hx - 10, hy - 10, 20, 20, held_ == key ? theme::accent : theme::text);
    p_.rect(hx - 6, hy - 6, 12, 12, theme::window);
    advance(size + 2 * lh + 10);
    return changed;
}

bool Gui::stepper(const std::string& label, const std::vector<std::string>& options, int& value) {
    if (options.empty()) return false;
    const float y = cols_ ? rowY_ : y_, h = p_.lineH() + 6, x = cx();
    const float lw = std::min(colW_ * 0.38f, p_.font().width(label) + 12), bw = h + 6;
    p_.clip(x, y, lw - 4, h);
    p_.text(x, y + 6, label, theme::dim);
    p_.unclip();
    const float bx = x + lw, mw = colW_ - lw - 2 * bw - 8;
    bool changed = false;
    const int n = int(options.size());
    auto arrow = [&](float ax, Icon ic, int step) {
        const bool hot = hit(ax, y, bw, h);
        p_.roundRect(ax, y, bw, h, hot ? (in_.down ? theme::accent : theme::hover) : theme::button, theme::corner);
        icon(ic, ax + (bw - h * 0.7f) / 2, y + h * 0.15f, h * 0.7f, theme::text);
        if (hot && in_.released) value = ((value + step) % n + n) % n, changed = true;
    };
    arrow(bx, Icon::Left, -1);
    p_.rect(bx + bw + 4, y, mw, h, theme::field);
    const std::string& name = options[size_t(std::clamp(value, 0, n - 1))];
    p_.clip(bx + bw + 6, y, mw - 4, h);
    p_.text(bx + bw + 4 + std::max(4.0f, (mw - p_.font().width(name)) / 2), y + 6, name);
    p_.unclip();
    arrow(bx + bw + 8 + mw, Icon::Right, 1);
    advance(h);
    return changed;
}

bool Gui::combo(const std::string& id, const std::vector<std::string>& options, int& value, bool& open) {
    if (options.empty()) return false;
    const float y = cols_ ? rowY_ : y_, h = p_.lineH() + 14, x = cx();
    const bool hot = hit(x, y, colW_, h);
    p_.roundRect(x, y, colW_, h, hot ? theme::hover : theme::field, theme::corner);
    p_.frame(x, y, colW_, h, open ? theme::accent : theme::line, 1);
    p_.clip(x + 8, y, colW_ - h - 8, h);
    p_.text(x + 12, y + (h - p_.font().height()) / 2, options[size_t(std::clamp(value, 0, int(options.size()) - 1))]);
    p_.unclip();
    const float mx = x + colW_ - h * 0.55f, my = y + h * (open ? 0.42f : 0.58f), a = h * 0.16f, up = open ? 1.0f : -1.0f;
    stroke(mx - a, my + up * a, mx, my, 2, theme::text), stroke(mx, my, mx + a, my + up * a, 2, theme::text);
    const bool pressed = hot && in_.released;
    advance(h);
    if (pressed) open = !open;
    if (!open || pressed) return false;
    const int k = list(id, options, value, std::min(8, int(options.size())));
    if (k < 0) return false;
    open = false;
    const bool other = k != value;
    value = k;
    return other;
}

int Gui::tiles(const std::vector<Tile>& t, float tileW, float tileH) {
    const float gap = 8, x0 = cx(), y0 = cols_ ? rowY_ : y_;
    const int n = int(t.size());
    const int across = std::max(1, std::min(n, int((colW_ + gap) / (tileW + gap))));
    const float w = (colW_ - gap * float(across - 1)) / float(across);
    const float lh = p_.font().height();
    int clicked = -1;
    for (int i = 0; i < n; ++i) {
        const Tile& tl = t[size_t(i)];
        const float x = x0 + float(i % across) * (w + gap), y = y0 + float(i / across) * (tileH + gap);
        const bool hot = tl.enabled && hit(x, y, w, tileH);
        Rgba c = tl.on ? Rgba{0.16f, 0.34f, 0.58f, 1} : tl.face;
        if (hot) c = in_.down ? theme::accent : tl.on ? Rgba{0.22f, 0.42f, 0.68f, 1} : theme::hover;
        if (!tl.enabled) c.a = 0.4f;
        p_.rounded(x, y, w, tileH, theme::corner);
        p_.rect(x, y, w, tileH, c);
        if (tl.on) p_.rect(x, y + tileH - 4, w, 4, theme::accent);
        p_.unrounded();
        if (hot) p_.roundFrame(x, y, w, tileH, theme::text, 2, theme::corner);
        const float S = std::min(w * 0.6f, tileH - lh - 26);
        if (tl.tex) p_.image(x + (w - S) / 2, y + 8, S, S, tl.tex, false, theme::corner);
        else icon(tl.icon, x + (w - S) / 2, y + 8, S, tl.enabled ? theme::text : theme::dim);
        p_.clip(x + 2, y, w - 4, tileH);
        p_.text(x + std::max(4.0f, (w - p_.font().width(tl.label)) / 2), y + tileH - lh - 10, tl.label, tl.enabled ? theme::text : theme::dim);
        p_.unclip();
        if (hot && in_.released) clicked = i;
    }
    const int rows = (n + across - 1) / across;
    advance(float(rows) * (tileH + gap) - gap);
    return clicked;
}

Icon emotionIcon(const std::string& name) {
    std::string n;
    for (char ch : name) n += char(std::tolower(static_cast<unsigned char>(ch)));
    auto has = [&](std::initializer_list<const char*> words) {
        for (const char* w : words)
            if (n.find(w) != std::string::npos) return true;
        return false;
    };
    if (has({"blep", "tongue", "mlem", "silly"})) return Icon::FaceTongue;
    if (has({"wink"})) return Icon::FaceWink;
    if (has({"sad", "cry", "tear", "upset", "sorrow", "pout"})) return Icon::FaceSad;
    if (has({"angry", "mad", "rage", "annoy", "grump", "frown"})) return Icon::FaceAngry;
    if (has({"surpris", "shock", "wow", "scare", "fear", "gasp"})) return Icon::FaceSurprised;
    if (has({"calm", "sleep", "tired", "bored", "neutral", "relax", "closed"})) return Icon::FaceCalm;
    return Icon::Face;
}

Icon poseIcon(int posture) {
    static const Icon order[] = {Icon::Stand, Icon::Crouch, Icon::Sit, Icon::SitFloor, Icon::LieUp, Icon::LieDown, Icon::Crawl};
    return posture >= 0 && posture < int(std::size(order)) ? order[posture] : Icon::People;
}

} // namespace spatia
