#include "client/postfx.hpp"
#ifdef SPATIA_VULKAN
#include "engine/vk/vkgl.hpp"
#endif
#include <algorithm>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace spatia {

namespace {
const char* VS = R"(#version 330 core
out vec2 vUV;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    vUV = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
// (a place in the view from the depth: uProj = P[0][0], P[1][1], P[2][2], P[3][2] of the projection)
const char* VIEW_POS = R"(
uniform sampler2D uDepth; uniform vec4 uProj;
vec3 viewPos(vec2 uv) {
  float zn = texture(uDepth, uv).r * 2.0 - 1.0;
  float z = -uProj.w / min(zn + uProj.z, -1e-7);
  vec2 ndc = uv * 2.0 - 1.0;
  return vec3(ndc.x * -z / uProj.x, ndc.y * -z / uProj.y, z);
}
)";
const char* SSAO_FS = R"(
in vec2 vUV; out vec4 frag;
uniform vec2 uTexel; uniform float uRadius; uniform float uFar;
uniform sampler2D uMask;   // the scene's colour: its alpha under a quarter where grass or foliage was drawn
bool foliageAt(vec2 uv) { return texture(uMask, uv).a < 0.25; }
// a 4x4 tile of turns, each once: the blur (4x4 too) averages every one of them, no pattern left over
float turn(vec2 px) {
    ivec2 q = ivec2(mod(px, 4.0));
    int b = (q.x & 1) * 2 + (q.y & 1) + ((q.x >> 1) & 1) * 8 + ((q.y >> 1) & 1) * 4;
    return (float(b ^ ((b >> 2) & 1)) + 0.5) / 16.0;
}
void main() {
    if (texture(uDepth, vUV).r >= 1.0) { frag = vec4(1.0); return; }   // (the sky)
    if (foliageAt(vUV)) { frag = vec4(1.0); return; }                  // (grass: shaded at its roots by itself)
    vec3 p = viewPos(vUV);
    // its facing, from the neighbours on whichever side goes on with this surface
    vec3 r = viewPos(vUV + vec2(uTexel.x, 0.0)) - p, l = p - viewPos(vUV - vec2(uTexel.x, 0.0));
    vec3 u = viewPos(vUV + vec2(0.0, uTexel.y)) - p, d = p - viewPos(vUV - vec2(0.0, uTexel.y));
    vec3 n = normalize(cross(abs(r.z) < abs(l.z) ? r : l, abs(u.z) < abs(d.z) ? u : d));
    if (dot(n, p) > 0.0) n = -n;   // (facing the eye, whichever way the picture runs)
    float a = turn(gl_FragCoord.xy) * 6.2831853;
    // what the depth can tell apart grows with the distance (24 bits, most of them close by): a fixed margin finds
    // the ground hidden by itself far off, in stripes across the screen
    float bias = 0.02 + 0.004 * -p.z;
    vec3 rv = vec3(cos(a), sin(a), 0.0);
    vec3 t = normalize(rv - n * dot(rv, n)), b = cross(n, t);
    float occ = 0.0;
    for (int i = 0; i < 16; ++i) {
        float s = (float(i) + 0.5) / 16.0;
        float phi = float(i) * 2.3999632, ct = sqrt(1.0 - s * 0.9), st = sqrt(1.0 - ct * ct);
        vec3 k = vec3(cos(phi) * st, sin(phi) * st, ct) * mix(0.15, 1.0, s * s);
        vec3 sp = p + (t * k.x + b * k.y + n * k.z) * uRadius;
        vec2 suv = vec2(sp.x * uProj.x / -sp.z, sp.y * uProj.y / -sp.z) * 0.5 + 0.5;
        if (suv.x < 0.0 || suv.y < 0.0 || suv.x > 1.0 || suv.y > 1.0) continue;
        if (foliageAt(suv)) continue;   // (blades hide nothing)
        float sz = viewPos(suv).z;
        float near = smoothstep(0.0, 1.0, uRadius / max(abs(p.z - sz), 1e-4));
        occ += (sz >= sp.z + bias ? 1.0 : 0.0) * near;
    }
    float ao = 1.0 - occ / 16.0;
    frag = vec4(mix(ao, 1.0, smoothstep(uFar * 0.5, uFar, -p.z)));
}
)";
const char* AO_BLUR_FS = R"(
in vec2 vUV; out vec4 frag;
uniform sampler2D uAO; uniform vec2 uAOTexel; uniform float uStrength;
void main() {
    if (texture(uDepth, vUV).r >= 1.0) { frag = vec4(1.0); return; }
    float z0 = viewPos(vUV).z, sum = 0.0, wsum = 0.0;
    for (int y = -2; y < 2; ++y)
        for (int x = -2; x < 2; ++x) {   // (blurred, but not across a step in the depth)
            vec2 uv = vUV + (vec2(x, y) + 0.5) * uAOTexel;
            float w = 1.0 / (0.02 + abs(viewPos(uv).z - z0) * 8.0 / max(1.0, -z0 * 0.1));
            sum += texture(uAO, uv).r * w;
            wsum += w;
        }
    frag = vec4(vec3(mix(1.0, sum / wsum, uStrength)), 1.0);
}
)";
const char* BRIGHT_FS = R"(
in vec2 vUV; out vec4 frag;
uniform sampler2D uSrc; uniform vec2 uTexel;
vec3 pick(vec2 uv) {   // (a tone-mapped picture: what is nearly white glows, and more the whiter)
    vec3 c = texture(uSrc, uv).rgb;
    float l = dot(c, vec3(0.3, 0.59, 0.11));
    return c * smoothstep(0.72, 1.0, l);
}
void main() {
    vec2 o = uTexel * 0.5;
    frag = vec4((pick(vUV + vec2(-o.x, -o.y)) + pick(vUV + vec2(o.x, -o.y)) + pick(vUV + vec2(-o.x, o.y)) + pick(vUV + o)) * 0.25, 1.0);
}
)";
const char* DOWN_FS = R"(
in vec2 vUV; out vec4 frag;
uniform sampler2D uSrc; uniform vec2 uTexel;
void main() {
    vec3 c = texture(uSrc, vUV).rgb * 4.0;
    c += texture(uSrc, vUV + uTexel * vec2(-1.0, -1.0)).rgb + texture(uSrc, vUV + uTexel * vec2(1.0, -1.0)).rgb;
    c += texture(uSrc, vUV + uTexel * vec2(-1.0, 1.0)).rgb + texture(uSrc, vUV + uTexel).rgb;
    frag = vec4(c / 8.0, 1.0);
}
)";
const char* UP_FS = R"(
in vec2 vUV; out vec4 frag;
uniform sampler2D uSrc; uniform vec2 uTexel; uniform float uWeight;
void main() {   // (a 3x3 tent, added onto the next bigger copy)
    vec3 c = texture(uSrc, vUV).rgb * 4.0;
    c += (texture(uSrc, vUV + vec2(uTexel.x, 0.0)).rgb + texture(uSrc, vUV - vec2(uTexel.x, 0.0)).rgb +
          texture(uSrc, vUV + vec2(0.0, uTexel.y)).rgb + texture(uSrc, vUV - vec2(0.0, uTexel.y)).rgb) * 2.0;
    c += texture(uSrc, vUV + uTexel).rgb + texture(uSrc, vUV - uTexel).rgb +
         texture(uSrc, vUV + vec2(uTexel.x, -uTexel.y)).rgb + texture(uSrc, vUV + vec2(-uTexel.x, uTexel.y)).rgb;
    frag = vec4(c / 16.0 * uWeight, 1.0);
}
)";
const char* COMPOSITE_FS = R"(
in vec2 vUV; out vec4 frag;
uniform sampler2D uScene, uAO, uBloom;
uniform float uHasAO, uBloomK;
void main() {   // (the scene filtered down where it was drawn bigger; its corners darkened; its glow added)
    vec3 c = texture(uScene, vUV).rgb;
    if (uHasAO > 0.5) c *= texture(uAO, vUV).r;
    if (uBloomK > 0.0) c += texture(uBloom, vUV).rgb * uBloomK;
    frag = vec4(c, 1.0);
}
)";
const char* FXAA_FS = R"(
in vec2 vUV; out vec4 frag;
uniform sampler2D uSrc; uniform vec2 uTexel;
float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
void main() {
    vec3 cM = texture(uSrc, vUV).rgb;
    float lNW = luma(texture(uSrc, vUV + vec2(-1.0, -1.0) * uTexel).rgb), lNE = luma(texture(uSrc, vUV + vec2(1.0, -1.0) * uTexel).rgb);
    float lSW = luma(texture(uSrc, vUV + vec2(-1.0, 1.0) * uTexel).rgb), lSE = luma(texture(uSrc, vUV + vec2(1.0, 1.0) * uTexel).rgb);
    float lM = luma(cM);
    float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE))), lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));
    if (lMax - lMin < max(0.0833, lMax * 0.166)) { frag = vec4(cM, 1.0); return; }
    vec2 dir = vec2(-((lNW + lNE) - (lSW + lSE)), (lNW + lSW) - (lNE + lSE));
    float reduce = max((lNW + lNE + lSW + lSE) * 0.03125, 1.0 / 128.0);
    float rcp = 1.0 / (min(abs(dir.x), abs(dir.y)) + reduce);
    dir = clamp(dir * rcp, vec2(-8.0), vec2(8.0)) * uTexel;
    vec3 a = 0.5 * (texture(uSrc, vUV + dir * (1.0 / 3.0 - 0.5)).rgb + texture(uSrc, vUV + dir * (2.0 / 3.0 - 0.5)).rgb);
    vec3 b = a * 0.5 + 0.25 * (texture(uSrc, vUV - dir * 0.5).rgb + texture(uSrc, vUV + dir * 0.5).rgb);
    float lB = luma(b);
    frag = vec4((lB < lMin || lB > lMax) ? a : b, 1.0);
}
)";

// ---- TAA (Strata's taa.frag, its camera's place in the view here: the whole view undone) ----
const char* TAA_FS = R"(
in vec2 vUV; out vec4 frag;
uniform sampler2D uCur, uHist, uDepth;
uniform vec4 uProj;      // this frame's projection: m0, m5, m10, m14
uniform vec2 uSkew;      // ... its m8, m9 (the nudge)
uniform mat4 uInvView;   // the view undone (to the world)
uniform mat4 uPrevVP;    // last frame's view and projection (not nudged)
uniform vec2 uTexel, uSceneTexel;
uniform float uValid, uBlend;
vec3 toYCoCg(vec3 c) { return vec3(dot(c, vec3(0.25, 0.5, 0.25)), dot(c, vec3(0.5, 0.0, -0.5)), dot(c, vec3(-0.25, 0.5, -0.25))); }
vec3 fromYCoCg(vec3 c) { return vec3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }
void main() {
    float d = 1.0;   // (the nearest depth around: a thin edge in front moves as it does)
    for (int j = -1; j <= 1; ++j)
        for (int i = -1; i <= 1; ++i) d = min(d, texture(uDepth, vUV + vec2(i, j) * uSceneTexel).r);
    vec2 ndc = vUV * 2.0 - 1.0;
    float z = -uProj.w / (d * 2.0 - 1.0 + uProj.z);
    vec3 v = vec3(-z * (ndc.x + uSkew.x) / uProj.x, -z * (ndc.y + uSkew.y) / uProj.y, z);
    vec4 p = uPrevVP * (uInvView * vec4(v, 1.0));
    vec2 prevUV = p.xy / p.w * 0.5 + 0.5;
    vec3 cur = toYCoCg(texture(uCur, vUV).rgb), m1 = vec3(0.0), m2 = vec3(0.0);
    for (int j = -1; j <= 1; ++j)
        for (int i = -1; i <= 1; ++i) {
            vec3 c = toYCoCg(texture(uCur, vUV + vec2(i, j) * uTexel).rgb);
            m1 += c, m2 += c * c;
        }
    m1 /= 9.0, m2 /= 9.0;
    vec3 sigma = sqrt(max(m2 - m1 * m1, 0.0)) * 1.25;
    vec3 lo = m1 - sigma, hi = m1 + sigma;
    vec3 hist = toYCoCg(texture(uHist, prevUV).rgb);
    vec3 e = 0.5 * (hi - lo) + 1e-4, off = hist - m1, r = abs(off / e);   // (clipped toward the colours round it)
    float k = max(r.x, max(r.y, r.z));
    if (k > 1.0) hist = m1 + off / k;
    float a = uBlend;
    vec2 moved = (prevUV - vUV) / uTexel;
    a = mix(a, 0.35, clamp(length(moved) / 40.0, 0.0, 1.0));   // (fast motion: less of the past, less smear)
    if (uValid < 0.5 || any(lessThan(prevUV, vec2(0.0))) || any(greaterThan(prevUV, vec2(1.0)))) a = 1.0;
    float wc = a / (1.0 + cur.x), wh = (1.0 - a) / (1.0 + hist.x);
    frag = vec4(max(fromYCoCg((cur * wc + hist * wh) / (wc + wh)), 0.0), 1.0);
}
)";
const char* SHARPEN_FS = R"(
in vec2 vUV; out vec4 frag;
uniform sampler2D uSrc; uniform vec2 uTexel; uniform float uSharp;
void main() {   // (Strata's taa_sharpen: the blur taken back, never past the neighbours' colours)
    vec3 c = texture(uSrc, vUV).rgb;
    vec3 n = texture(uSrc, vUV + vec2(0.0, -uTexel.y)).rgb, s = texture(uSrc, vUV + vec2(0.0, uTexel.y)).rgb;
    vec3 w = texture(uSrc, vUV + vec2(-uTexel.x, 0.0)).rgb, e = texture(uSrc, vUV + vec2(uTexel.x, 0.0)).rgb;
    vec3 lo = min(c, min(min(n, s), min(w, e))), hi = max(c, max(max(n, s), max(w, e)));
    frag = vec4(clamp(c + (4.0 * c - n - s - w - e) * uSharp, lo, hi), 1.0);
}
)";
const char* MOTION_FS = R"(
in vec2 vUV; out vec4 frag;
uniform sampler2D uDepth;
uniform vec4 uProj; uniform vec2 uSkew; uniform mat4 uInvView; uniform mat4 uPrevVP; uniform vec2 uSize;
void main() {   // (DLSS: how many pixels back each was last frame: the camera's move through the depth)
    float d = texture(uDepth, vUV).r;
    vec2 ndc = vUV * 2.0 - 1.0;
    float z = -uProj.w / (d * 2.0 - 1.0 + uProj.z);
    vec3 v = vec3(-z * (ndc.x + uSkew.x) / uProj.x, -z * (ndc.y + uSkew.y) / uProj.y, z);
    vec4 p = uPrevVP * (uInvView * vec4(v, 1.0));
    vec2 prevUV = p.xy / p.w * 0.5 + 0.5;
    frag = vec4((prevUV - vUV) * uSize, 0.0, 1.0);
}
)";

mat4 rigidInv(const mat4& m) {   // (a view: turned and moved, undone)
    mat4 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r(i, j) = m(j, i);
    for (int i = 0; i < 3; ++i) r(i, 3) = -(r(i, 0) * m(0, 3) + r(i, 1) * m(1, 3) + r(i, 2) * m(2, 3));
    return r;
}

GLuint program(const char* fs, bool viewPos) {
    const std::string src = std::string("#version 330 core\n") + (viewPos ? VIEW_POS : "") + fs;
    try {
        return gl::compileProgram(VS, src.c_str());
    } catch (const std::exception& e) {
        std::fprintf(stderr, "post-processing: %s\n", e.what());
        return 0;
    }
}
void uni(GLuint p, const char* n, float a) { glUniform1f(glGetUniformLocation(p, n), a); }
void uni(GLuint p, const char* n, float a, float b) { glUniform2f(glGetUniformLocation(p, n), a, b); }
void tex(GLuint p, const char* n, int unit, GLuint t) {
    glActiveTexture(GLenum(GL_TEXTURE0 + unit));
    glBindTexture(GL_TEXTURE_2D, t);
    glUniform1i(glGetUniformLocation(p, n), unit);
}
} // namespace

PostFx::~PostFx() {
    auto drop = [](Tex& t) {
        if (t.fbo) glDeleteFramebuffers(1, &t.fbo), glDeleteTextures(1, &t.tex);
        t = Tex();
    };
    if (!ready_) return;
    drop(ao_), drop(aoSmooth_), drop(mid_), drop(hist_[0]), drop(hist_[1]), drop(motionTex_), drop(dlssOut_);
    for (Tex& t : bloom_) drop(t);
    if (sceneFbo_) glDeleteFramebuffers(1, &sceneFbo_), glDeleteTextures(1, &sceneColor_), glDeleteTextures(1, &sceneDepth_);
    for (GLuint p : {ssao_, aoBlur_, bright_, down_, up_, composite_, fxaa_, taa_, sharpen_, motion_})
        if (p) glDeleteProgram(p);
    if (vao_) glDeleteVertexArrays(1, &vao_);
}

bool PostFx::init() {
    if (ready_ || failed_) return ready_;
    ssao_ = program(SSAO_FS, true), aoBlur_ = program(AO_BLUR_FS, true), bright_ = program(BRIGHT_FS, false), down_ = program(DOWN_FS, false);
    up_ = program(UP_FS, false), composite_ = program(COMPOSITE_FS, false), fxaa_ = program(FXAA_FS, false);
    taa_ = program(TAA_FS, false), sharpen_ = program(SHARPEN_FS, false), motion_ = program(MOTION_FS, false);
    if (!ssao_ || !aoBlur_ || !bright_ || !down_ || !up_ || !composite_ || !fxaa_ || !taa_ || !sharpen_ || !motion_) return failed_ = true, false;
    glGenVertexArrays(1, &vao_);
    return ready_ = true;
}

void PostFx::fit(Tex& t, int w, int h, bool linear) {
    w = std::max(1, w), h = std::max(1, h);
    if (t.fbo && t.w == w && t.h == h) return;
    if (!t.fbo) glGenFramebuffers(1, &t.fbo), glGenTextures(1, &t.tex);
    glBindTexture(GL_TEXTURE_2D, t.tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
    t.w = w, t.h = h;
}

bool PostFx::dlssHere() {
#ifdef SPATIA_VULKAN
    return vkgl::active() && vkgl::dlssAvailable();
#else
    return false;
#endif
}

std::string PostFx::dlssWhy() {
#ifdef SPATIA_VULKAN
    if (!vkgl::active()) return "DLSS needs the Vulkan renderer (not --opengl)";
    return vkgl::dlssAvailable() ? "" : vkgl::dlssStatus();
#else
    return "this build draws with OpenGL only: DLSS needs Vulkan";
#endif
}

void PostFx::fitF(Tex& t, int w, int h, GLenum format) {
    w = std::max(1, w), h = std::max(1, h);
    if (t.fbo && t.w == w && t.h == h) return;
    if (!t.fbo) glGenFramebuffers(1, &t.fbo), glGenTextures(1, &t.tex);
    glBindTexture(GL_TEXTURE_2D, t.tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GLint(format), w, h, 0, format == GL_RG16F ? GL_RG : GL_RGBA, GL_HALF_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
    t.w = w, t.h = h;
    histValid_ = dlssValid_ = false;
}

void PostFx::jitter(View& v) {
    jittered_ = false;
    if (!taaOn_ && !dlssOn_) return;
    // Halton (2, 3): 8 points through the pixel (DLSS: 8 for each window pixel a drawn one covers, as NVIDIA asks)
    auto halton = [](unsigned i, unsigned b) {
        float f = 1, r = 0;
        for (; i > 0; i /= b) f /= float(b), r += f * float(i % b);
        return r;
    };
    const float up = dlssOn_ ? float(std::max(1, dlssOut_.w)) / float(std::max(1, sw_)) : 1.0f;
    const unsigned n = dlssOn_ ? unsigned(std::clamp(std::lround(8 * up * up), 8l, 64l)) : 8, i = (++frame_ % n) + 1;
    jx_ = halton(i, 2) - 0.5f, jy_ = halton(i, 3) - 0.5f;
    proj_ = v.proj;
    v.proj(0, 2) -= jx_ * 2 / float(sw_);   // (the projection's skew: the picture moved by the nudge, in pixels)
    v.proj(1, 2) -= jy_ * 2 / float(sh_);
    jittered_ = true;
}

bool PostFx::begin(int w, int h, const Settings& s, int& drawW, int& drawH, bool allowDlss) {
    if (!wanted(s) || !init()) return false;
    // DLAA, DLSS where NVIDIA's runs (else TAA in their place); TAA
    dlssOn_ = s.antialias >= 6 && allowDlss && dlssHere();
    taaOn_ = s.antialias == 5 || (s.antialias >= 6 && !dlssOn_);
    const float k = scale(s);
    drawW = std::max(1, int(float(w) * k)), drawH = std::max(1, int(float(h) * k));
#ifdef SPATIA_VULKAN
    if (dlssOn_) {
        int rw = w, rh = h;
        if (!vkgl::dlssRenderSize(s.antialias - 6, w, h, rw, rh)) rw = w, rh = h;
        drawW = std::max(1, rw), drawH = std::max(1, rh);
        fitF(dlssOut_, w, h, GL_RGBA16F);
    }
#endif
    if (!sceneFbo_ || sw_ != drawW || sh_ != drawH) {
        if (!sceneFbo_) glGenFramebuffers(1, &sceneFbo_), glGenTextures(1, &sceneColor_), glGenTextures(1, &sceneDepth_);
        glBindTexture(GL_TEXTURE_2D, sceneColor_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, drawW, drawH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, sceneDepth_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, drawW, drawH, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindFramebuffer(GL_FRAMEBUFFER, sceneFbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sceneColor_, 0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, sceneDepth_, 0);
        sw_ = drawW, sh_ = drawH;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, sceneFbo_);
    glViewport(0, 0, drawW, drawH);
    glClearColor(0.05f, 0.06f, 0.08f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    return true;
}

void PostFx::pass(GLuint prog, Tex* to, int w, int h) {
    (void)prog;
    if (to) glBindFramebuffer(GL_FRAMEBUFFER, to->fbo);
    glViewport(0, 0, w, h);
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

void PostFx::end(GLuint target, int w, int h, const View& view, const Settings& s) {
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDepthMask(GL_FALSE);
    const mat4& proj = view.proj;
    const float P[4] = {proj.m[0], proj.m[5], proj.m[10], proj.m[14]};
    const mat4 invView = rigidInv(view.view);
    if (length(view.eye - prevEye_) > 16) histValid_ = dlssValid_ = false;   // (a jump across the world: nothing to take from before)
    // DLSS: the scene upscaled (and smoothed) to w x h, from its depth and how far each pixel moved
    GLuint scene = sceneColor_;
    bool upscaled = false;
#ifdef SPATIA_VULKAN
    if (dlssOn_ && jittered_) {
        fitF(motionTex_, sw_, sh_, GL_RG16F);
        glUseProgram(motion_);
        tex(motion_, "uDepth", 0, sceneDepth_);
        glUniform4f(glGetUniformLocation(motion_, "uProj"), proj_.m[0], proj_.m[5], proj_.m[10], proj_.m[14]);
        uni(motion_, "uSkew", proj_(0, 2), proj_(1, 2));
        glUniformMatrix4fv(glGetUniformLocation(motion_, "uInvView"), 1, GL_FALSE, invView.m);
        const mat4 prev = dlssValid_ ? prevVP_ : proj_ * view.view;
        glUniformMatrix4fv(glGetUniformLocation(motion_, "uPrevVP"), 1, GL_FALSE, prev.m);
        uni(motion_, "uSize", float(sw_), float(sh_));
        pass(motion_, &motionTex_, sw_, sh_);
        upscaled = vkgl::dlssEvaluate(sceneColor_, sceneDepth_, motionTex_.tex, dlssOut_.tex, s.antialias - 6, jx_, jy_, !dlssValid_);
        dlssValid_ = upscaled;
        if (upscaled) scene = dlssOut_.tex;
    }
#endif
    // ambient occlusion: half size, then blurred where the depth agrees
    const bool ao = s.ambientOcclusion;
    if (ao) {
        const int aw = std::max(1, sw_ / 2), ah = std::max(1, sh_ / 2);
        fit(ao_, aw, ah, true), fit(aoSmooth_, aw, ah, true);
        glUseProgram(ssao_);
        tex(ssao_, "uDepth", 0, sceneDepth_);
        tex(ssao_, "uMask", 2, sceneColor_);
        glUniform4f(glGetUniformLocation(ssao_, "uProj"), P[0], P[1], P[2], P[3]);
        uni(ssao_, "uTexel", 1.0f / float(sw_), 1.0f / float(sh_));
        uni(ssao_, "uRadius", s.aoRadius), uni(ssao_, "uFar", 40.0f);
        pass(ssao_, &ao_, aw, ah);
        glUseProgram(aoBlur_);
        tex(aoBlur_, "uDepth", 0, sceneDepth_);
        tex(aoBlur_, "uAO", 1, ao_.tex);
        glUniform4f(glGetUniformLocation(aoBlur_, "uProj"), P[0], P[1], P[2], P[3]);
        uni(aoBlur_, "uAOTexel", 1.0f / float(aw), 1.0f / float(ah));
        uni(aoBlur_, "uStrength", s.aoStrength);
        pass(aoBlur_, &aoSmooth_, aw, ah);
    }
    // bloom: what is brightest at half size, down through smaller copies, back up added
    const bool bloom = s.bloom && s.bloomStrength > 0;
    if (bloom) {
        int bw = std::max(1, w / 2), bh = std::max(1, h / 2);
        for (int i = 0; i < LEVELS; ++i) fit(bloom_[i], bw >> i, bh >> i, true);
        glUseProgram(bright_);
        tex(bright_, "uSrc", 0, sceneColor_);
        uni(bright_, "uTexel", 1.0f / float(bloom_[0].w), 1.0f / float(bloom_[0].h));
        pass(bright_, &bloom_[0], bloom_[0].w, bloom_[0].h);
        glUseProgram(down_);
        for (int i = 1; i < LEVELS; ++i) {
            tex(down_, "uSrc", 0, bloom_[i - 1].tex);
            uni(down_, "uTexel", 1.0f / float(bloom_[i - 1].w), 1.0f / float(bloom_[i - 1].h));
            pass(down_, &bloom_[i], bloom_[i].w, bloom_[i].h);
        }
        glUseProgram(up_);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE);
        for (int i = LEVELS - 1; i > 0; --i) {
            tex(up_, "uSrc", 0, bloom_[i].tex);
            uni(up_, "uTexel", 1.0f / float(bloom_[i].w), 1.0f / float(bloom_[i].h));
            uni(up_, "uWeight", 1.0f);
            pass(up_, &bloom_[i - 1], bloom_[i - 1].w, bloom_[i - 1].h);
        }
        glDisable(GL_BLEND);
    }
    // all of it together (filtered down to w x h), then FXAA if it is wanted
    const bool fx = s.antialias == 1 || s.antialias == 4;
    glUseProgram(composite_);
    tex(composite_, "uScene", 0, scene);
    tex(composite_, "uAO", 1, ao ? aoSmooth_.tex : sceneColor_);
    tex(composite_, "uBloom", 2, bloom ? bloom_[0].tex : sceneColor_);
    uni(composite_, "uHasAO", ao ? 1.0f : 0.0f);
    uni(composite_, "uBloomK", bloom ? s.bloomStrength : 0.0f);
    const bool temporal = (taaOn_ && jittered_) || upscaled;
    if (temporal) {   // TAA: gathered with the frames before (DLSS has done its own); then sharpened, onto the target
        fit(mid_, w, h, true);
        pass(composite_, &mid_, w, h);
        GLuint result = mid_.tex;
        if (!upscaled) {
            fitF(hist_[0], w, h, GL_RGBA16F), fitF(hist_[1], w, h, GL_RGBA16F);
            const int prev = histCur_, next = 1 - histCur_;
            glUseProgram(taa_);
            tex(taa_, "uCur", 0, mid_.tex);
            tex(taa_, "uHist", 1, hist_[prev].tex);
            tex(taa_, "uDepth", 2, sceneDepth_);
            glUniform4f(glGetUniformLocation(taa_, "uProj"), P[0], P[1], P[2], P[3]);
            uni(taa_, "uSkew", proj(0, 2), proj(1, 2));
            glUniformMatrix4fv(glGetUniformLocation(taa_, "uInvView"), 1, GL_FALSE, invView.m);
            glUniformMatrix4fv(glGetUniformLocation(taa_, "uPrevVP"), 1, GL_FALSE, prevVP_.m);
            uni(taa_, "uTexel", 1.0f / float(w), 1.0f / float(h));
            uni(taa_, "uSceneTexel", 1.0f / float(sw_), 1.0f / float(sh_));
            uni(taa_, "uValid", histValid_ ? 1.0f : 0.0f);
            uni(taa_, "uBlend", s.taaBlend);
            pass(taa_, &hist_[next], w, h);
            histCur_ = next, histValid_ = true, result = hist_[next].tex;
        }
        glUseProgram(sharpen_);
        tex(sharpen_, "uSrc", 0, result);
        uni(sharpen_, "uTexel", 1.0f / float(w), 1.0f / float(h));
        uni(sharpen_, "uSharp", s.sharpen * 0.6f);
        glBindFramebuffer(GL_FRAMEBUFFER, target);
        pass(sharpen_, nullptr, w, h);
    } else {
        histValid_ = false;   // (a frame without it: what was gathered is stale)
        if (fx) {
            fit(mid_, w, h, true);
            pass(composite_, &mid_, w, h);
            glUseProgram(fxaa_);
            tex(fxaa_, "uSrc", 0, mid_.tex);
            uni(fxaa_, "uTexel", 1.0f / float(w), 1.0f / float(h));
        }
        glBindFramebuffer(GL_FRAMEBUFFER, target);
        pass(fx ? fxaa_ : composite_, nullptr, w, h);
    }
    prevVP_ = (jittered_ ? proj_ : proj) * view.view, prevEye_ = view.eye;
    jittered_ = false;
    glBindVertexArray(0);
    glActiveTexture(GL_TEXTURE0);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
}

} // namespace spatia
