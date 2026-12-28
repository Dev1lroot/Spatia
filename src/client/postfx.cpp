#include "client/postfx.hpp"
#ifdef SPATIA_VULKAN
#include "engine/vk/vkgl.hpp"
#endif
#include <algorithm>
#include <cmath>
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

// the depth as it is, then over each mirror's glass the depth of what is seen in it
const char* SEEN_FS = R"(
in vec2 vUV; out vec4 frag;
uniform sampler2D uDepth;
void main() { frag = vec4(texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).r, 0.0, 0.0, 1.0); }
)";
const char* SEEN_MIRROR_VS = R"(#version 330 core
layout(location = 0) in vec3 aPos;
uniform mat4 uViewProj, uQuad;
out vec4 vClip;
void main() {
    vec2 p = vec2((gl_VertexID == 1 || gl_VertexID == 2 || gl_VertexID == 4) ? 0.5 : -0.5, (gl_VertexID == 2 || gl_VertexID == 4 || gl_VertexID == 5) ? 0.5 : -0.5);
    vClip = uViewProj * uQuad * vec4(p, 0.0, 1.0);
    gl_Position = vClip;
}
)";
const char* SEEN_MIRROR_FS = R"(#version 330 core
in vec4 vClip;
uniform sampler2D uDepth, uMirror;
uniform mat4 uToView;
uniform vec4 uRect;
uniform vec2 uZ;   // the eye's projection: m10, m14
out vec4 frag;
void main() {
    if (texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).r < gl_FragCoord.z - 2e-5) discard;   // (something stands before the glass)
    vec2 at = vClip.xy / vClip.w;
    vec2 uv = vec2(uRect.z - at.x, at.y - uRect.y) / (uRect.zw - uRect.xy);
    float d = texture(uMirror, uv).r;
    vec4 v = uToView * vec4(uv * 2.0 - 1.0, d * 2.0 - 1.0, 1.0);
    float z = v.z / v.w;
    frag = vec4(d > 0.99999 || z > -0.01 ? 1.0 : clamp((uZ.x * z + uZ.y) / -z * 0.5 + 0.5, 0.0, 1.0), 0.0, 0.0, 1.0);
}
)";

// ---- under water (a level's func_water, the eye inside it) ----
// What every underwater shader is given (a func_water's own too: docs/water.md), put before its source unless that
// starts with its own #version
const char* UNDER_HEAD = R"(
in vec2 vUV; out vec4 frag;
uniform sampler2D uScene;   // the picture as drawn, its effects and all
uniform mat4 uInvView;      // the view undone: view -> world
uniform vec3 uEye;          // the eye, in the world (metres, Y up)
uniform float uTime;        // seconds
uniform float uSurface;     // the height (world Y) of the water's surface over the eye; 1e6 where it has none
uniform vec3 uWaterColor;   // its material's colour
uniform vec2 uTexel;        // one pixel, in uv
uniform float uAspect;      // width / height
// what the pixel shows: where it is in the world, how far from the eye, the way to it
vec3 worldPos(vec2 uv) { return (uInvView * vec4(viewPos(uv), 1.0)).xyz; }
float sceneDistance(vec2 uv) { return texture(uDepth, uv).r >= 1.0 ? 1e4 : length(viewPos(uv)); }
vec3 viewDir(vec2 uv) { return normalize(mat3(uInvView) * viewPos(uv)); }
)";
// Strata's underwater look (its composite.frag's: everything wavering, the further the more; its colours split; light
// falling through the surface in drifting rays; marine snow about the eye; the edges darker), and the water's murk,
// which Strata's world shader adds: what is far fades into the water's colour, darker the deeper one is
const char* UNDER_DEFAULT_FS = R"(
float hash1(float n) { return fract(sin(n) * 43758.5453); }
float noise1(float x) { float i = floor(x), f = fract(x); return mix(hash1(i), hash1(i + 1.0), f * f * (3.0 - 2.0 * f)); }
vec3 hash3(vec3 p) {
    p = fract(p * vec3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return fract((p.xxy + p.yxx) * p.zyx);
}
vec3 snow(vec3 dir, float maxT, float light) {
    vec3 o = uEye;
    ivec3 cell = ivec3(floor(o)), stp = ivec3(sign(dir));
    vec3 tMax = (vec3(cell) + max(vec3(stp), 0.0) - o) / dir;
    tMax = mix(tMax, vec3(1e9), lessThan(abs(dir), vec3(1e-6)));
    vec3 tDelta = abs(1.0 / max(abs(dir), vec3(1e-6)));
    float sum = 0.0;
    for (int i = 0; i < 24; ++i) {
        vec3 h = hash3(vec3(cell));
        if (h.x < 0.7) {
            float fy = fract(h.y - uTime * (0.015 + 0.03 * h.z));   // (sinking through its block, round again)
            vec3 pp = vec3(cell) + vec3(0.15 + 0.7 * h.z + 0.08 * sin(uTime * 0.5 + h.y * 30.0), fy,
                                        0.15 + 0.7 * fract(h.x * 7.0) + 0.08 * cos(uTime * 0.4 + h.z * 20.0));
            vec3 q = pp - o;
            float tq = dot(q, dir);
            if (tq > 0.05 && tq < maxT && pp.y < uSurface) {
                float miss = length(q - dir * tq) / tq;   // (its angle off the ray: specks smaller further off)
                sum += smoothstep(0.004, 0.0, miss) * (0.6 + 0.4 * h.z) * smoothstep(0.05, 0.4, tq) * (1.0 - smoothstep(4.0, 14.0, tq));
            }
        }
        float t = min(tMax.x, min(tMax.y, tMax.z));
        if (t > maxT) break;
        if (tMax.x <= t) cell.x += stp.x, tMax.x += tDelta.x;
        else if (tMax.y <= t) cell.y += stp.y, tMax.y += tDelta.y;
        else cell.z += stp.z, tMax.z += tDelta.z;
    }
    return vec3(0.75, 0.85, 0.8) * sum * 0.35 * light;
}
void main() {
    // everything wavers, and the further away, the more water bends it
    float far = smoothstep(0.5, 24.0, -viewPos(vUV).z);
    float t = uTime;
    vec2 off = vec2(sin(vUV.y * 23.0 + t * 2.1) + sin((vUV.x + vUV.y) * 13.0 + t * 1.3) * 0.6,
                    cos(vUV.x * 19.0 - t * 1.7) + cos((vUV.x - vUV.y) * 11.0 + t * 1.1) * 0.6);
    off += vec2(sin(vUV.y * 61.0 - t * 3.3), cos(vUV.x * 53.0 + t * 2.9)) * 0.35;   // and a finer shimmer
    off *= 0.0018 + 0.0055 * far;
    vec2 uv = clamp(vUV + off, vec2(0.001), vec2(0.999));
    vec3 col = vec3(texture(uScene, uv + off * 0.25).r, texture(uScene, uv).g, texture(uScene, uv - off * 0.25).b);
    // the murk: what is far fades into the water, darker the deeper the eye
    float depth = uSurface < 1e5 ? max(uSurface - uEye.y, 0.0) : 6.0;
    float light = mix(0.25, 1.0, exp(-depth * 0.12));
    vec3 murk = uWaterColor * (0.55 + 0.45 * light) * light;
    float dist = sceneDistance(uv);
    col = mix(col * mix(vec3(1.0), uWaterColor * 1.6, 0.35), murk, 1.0 - exp(-dist * 0.09));
    vec3 dir = viewDir(uv);
    // light falling through the surface in slanting, drifting rays (seen looking up)
    float x = uv.x * 7.0 + dir.y * 1.8;
    float rays = pow(noise1(x + uTime * 0.25), 3.0) * 0.7 + pow(noise1(x * 2.3 - uTime * 0.17 + 9.0), 4.0) * 0.5;
    col += uWaterColor * light * rays * smoothstep(-0.2, 0.8, dir.y) * 0.9;
    // marine snow, to the first thing in the way (none in the air above the surface)
    float maxT = dist;
    if (dir.y > 1e-4 && uSurface < 1e5) maxT = min(maxT, (uSurface - uEye.y) / dir.y);
    col += snow(dir, maxT, light);
    vec2 v = (vUV - 0.5) * vec2(uAspect, 1.0);
    col *= mix(1.0, 0.65, smoothstep(0.4, 1.0, length(v)));   // darker towards the edges
    frag = vec4(col, 1.0);
}
)";

mat4 rigidInv(const mat4& m) {   // (a view: turned and moved, undone)
    mat4 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r(i, j) = m(j, i);
    for (int i = 0; i < 3; ++i) r(i, 3) = -(r(i, 0) * m(0, 3) + r(i, 1) * m(1, 3) + r(i, 2) * m(2, 3));
    return r;
}

GLuint program(const char* fs, bool viewPos, const char* head = "") {
    const std::string src = std::string("#version 330 core\n") + (viewPos ? VIEW_POS : "") + head + fs;
    try {
        return gl::compileProgram(VS, src.c_str());
    } catch (const std::exception& e) {
        std::fprintf(stderr, "post-processing: %s\n", e.what());
        return 0;
    }
}
GLuint mirrorProgram() {
    try {
        return gl::compileProgram(SEEN_MIRROR_VS, SEEN_MIRROR_FS);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "post-processing (mirrors): %s\n", e.what());
        return 0;
    }
}
// a func_water's own shader: given UNDER_HEAD first, unless it brings its own #version (then all of it is its own)
GLuint underProgram(const std::string& own) {
    if (own.find("#version") != std::string::npos) {
        try {
            return gl::compileProgram(VS, own.c_str());
        } catch (const std::exception& e) {
            std::fprintf(stderr, "water shader: %s\n", e.what());
            return 0;
        }
    }
    return program(own.c_str(), true, UNDER_HEAD);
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
    drop(ao_), drop(aoSmooth_), drop(mid_), drop(hist_[0]), drop(hist_[1]), drop(motionTex_), drop(dlssOut_), drop(seen_);
    for (Tex& t : bloom_) drop(t);
    if (sceneFbo_) glDeleteFramebuffers(1, &sceneFbo_), glDeleteTextures(1, &sceneColor_), glDeleteTextures(1, &sceneDepth_);
    for (GLuint p : {ssao_, aoBlur_, bright_, down_, up_, composite_, fxaa_, taa_, sharpen_, motion_, under_, seenCopy_, seenMirror_})
        if (p) glDeleteProgram(p);
    for (const auto& [src, p] : ownUnder_)
        if (p) glDeleteProgram(p);
    drop(underPic_);
    if (vao_) glDeleteVertexArrays(1, &vao_);
}

bool PostFx::init() {
    if (ready_ || failed_) return ready_;
    ssao_ = program(SSAO_FS, true), aoBlur_ = program(AO_BLUR_FS, true), bright_ = program(BRIGHT_FS, false), down_ = program(DOWN_FS, false);
    up_ = program(UP_FS, false), composite_ = program(COMPOSITE_FS, false), fxaa_ = program(FXAA_FS, false);
    taa_ = program(TAA_FS, false), sharpen_ = program(SHARPEN_FS, false), motion_ = program(MOTION_FS, false);
    seenCopy_ = program(SEEN_FS, false), seenMirror_ = mirrorProgram();
    under_ = program(UNDER_DEFAULT_FS, true, UNDER_HEAD);
    if (!ssao_ || !aoBlur_ || !bright_ || !down_ || !up_ || !composite_ || !fxaa_ || !taa_ || !sharpen_ || !motion_ || !under_) return failed_ = true, false;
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
    glTexImage2D(GL_TEXTURE_2D, 0, GLint(format), w, h, 0, format == GL_R32F ? GL_RED : format == GL_RG16F ? GL_RG : GL_RGBA, format == GL_R32F ? GL_FLOAT : GL_HALF_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, format == GL_R32F ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, format == GL_R32F ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
    t.w = w, t.h = h;
    histValid_ = dlssValid_ = false;
}

void PostFx::bind() {
    glBindFramebuffer(GL_FRAMEBUFFER, sceneFbo_);
    glViewport(0, 0, sw_, sh_);
}

GLuint PostFx::seenDepth(const View& v) {
    if (mirrors.empty() || !seenCopy_ || !seenMirror_) return sceneDepth_;
    fitF(seen_, sw_, sh_, GL_R32F);
    glUseProgram(seenCopy_);
    tex(seenCopy_, "uDepth", 0, sceneDepth_);
    pass(seenCopy_, &seen_, sw_, sh_);
    glUseProgram(seenMirror_);
    tex(seenMirror_, "uDepth", 0, sceneDepth_);
    const mat4 vp = v.proj * v.view;
    glUniformMatrix4fv(glGetUniformLocation(seenMirror_, "uViewProj"), 1, GL_FALSE, vp.m);
    uni(seenMirror_, "uZ", v.proj.m[10], v.proj.m[14]);
    for (const Mirror& m : mirrors) {
        tex(seenMirror_, "uMirror", 1, m.depth);
        glUniformMatrix4fv(glGetUniformLocation(seenMirror_, "uQuad"), 1, GL_FALSE, m.quad.m);
        glUniformMatrix4fv(glGetUniformLocation(seenMirror_, "uToView"), 1, GL_FALSE, m.toView.m);
        glUniform4f(glGetUniformLocation(seenMirror_, "uRect"), m.rect[0], m.rect[1], m.rect[2], m.rect[3]);
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }
    glActiveTexture(GL_TEXTURE0);
    return seen_.tex;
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

void PostFx::underwater(const ModelWater* w, float time, bool ownShaders) {
    water_ = w, time_ = time, ownShaders_ = ownShaders;
}

bool PostFx::begin(int w, int h, const Settings& s, int& drawW, int& drawH, int dlssView, float resolution) {
    if ((!wanted(s) && !water_ && resolution == 1) || !init()) return false;
    // DLAA, DLSS where NVIDIA's runs (else TAA in their place); TAA
    dlssOn_ = s.antialias >= 6 && dlssView >= 0 && dlssHere(), dlssView_ = dlssView;
    taaOn_ = s.antialias == 5 || (s.antialias >= 6 && !dlssOn_);
    const float k = scale(s) * resolution;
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
    // under water: all of it into a picture of its own first, then through the water's shader onto the target
    const GLuint finalTarget = target;
    if (water_) fit(underPic_, w, h, true), target = underPic_.fbo;
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDepthMask(GL_FALSE);
    const mat4& proj = view.proj;
    const float P[4] = {proj.m[0], proj.m[5], proj.m[10], proj.m[14]};
    const mat4 invView = rigidInv(view.view);
    if (length(view.eye - prevEye_) > 16) histValid_ = dlssValid_ = false;   // (a jump across the world: nothing to take from before)
    // DLSS: the scene upscaled (and smoothed) to w x h, from its depth and how far each pixel moved
    const GLuint moved = jittered_ ? seenDepth(view) : sceneDepth_;   // (where what is seen moves by)
    mirrors.clear();
    GLuint scene = sceneColor_;
    bool upscaled = false;
#ifdef SPATIA_VULKAN
    if (dlssOn_ && jittered_) {
        fitF(motionTex_, sw_, sh_, GL_RG16F);
        glUseProgram(motion_);
        tex(motion_, "uDepth", 0, moved);
        glUniform4f(glGetUniformLocation(motion_, "uProj"), proj_.m[0], proj_.m[5], proj_.m[10], proj_.m[14]);
        uni(motion_, "uSkew", proj_(0, 2), proj_(1, 2));
        glUniformMatrix4fv(glGetUniformLocation(motion_, "uInvView"), 1, GL_FALSE, invView.m);
        const mat4 prev = dlssValid_ ? prevVP_ : proj_ * view.view;
        glUniformMatrix4fv(glGetUniformLocation(motion_, "uPrevVP"), 1, GL_FALSE, prev.m);
        uni(motion_, "uSize", float(sw_), float(sh_));
        pass(motion_, &motionTex_, sw_, sh_);
        upscaled = vkgl::dlssEvaluate(sceneColor_, sceneDepth_, motionTex_.tex, dlssOut_.tex, s.antialias - 6, jx_, jy_, !dlssValid_, dlssView_);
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
            tex(taa_, "uDepth", 2, moved);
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
    if (water_) {
        GLuint prog = under_;
        if (ownShaders_ && !water_->shader.empty()) {   // (its own, compiled once; one that fails: the default, said once)
            auto it = ownUnder_.find(water_->shader);
            if (it == ownUnder_.end()) it = ownUnder_.emplace(water_->shader, underProgram(water_->shader)).first;
            if (it->second) prog = it->second;
        }
        glUseProgram(prog);
        tex(prog, "uScene", 0, underPic_.tex);
        tex(prog, "uDepth", 1, sceneDepth_);
        glUniform4f(glGetUniformLocation(prog, "uProj"), P[0], P[1], P[2], P[3]);
        glUniformMatrix4fv(glGetUniformLocation(prog, "uInvView"), 1, GL_FALSE, invView.m);
        glUniform3f(glGetUniformLocation(prog, "uEye"), view.eye.x, view.eye.y, view.eye.z);
        const float surface = water_->surfaceAbove({view.eye.x, view.eye.y, view.eye.z});
        uni(prog, "uSurface", std::isfinite(surface) ? surface : 1e6f);
        glUniform3f(glGetUniformLocation(prog, "uWaterColor"), water_->color[0], water_->color[1], water_->color[2]);
        uni(prog, "uTime", time_);
        uni(prog, "uTexel", 1.0f / float(w), 1.0f / float(h));
        uni(prog, "uAspect", float(w) / float(std::max(1, h)));
        glBindFramebuffer(GL_FRAMEBUFFER, finalTarget);
        pass(prog, nullptr, w, h);
    }
    water_ = nullptr;   // (said again each frame, by who draws it)
    prevVP_ = (jittered_ ? proj_ : proj) * view.view, prevEye_ = view.eye;
    jittered_ = false;
    glBindVertexArray(0);
    glActiveTexture(GL_TEXTURE0);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
}

} // namespace spatia
