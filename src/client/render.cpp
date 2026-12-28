#include <unordered_map>
#include "render/BlockCompress.h"
#include "common/model_lod.hpp"
#ifdef SPATIA_VULKAN
#include "engine/vk/vkgl.hpp"
#endif
#include "client/render.hpp"
#include "engine/image.hpp"
#include "core/Document.h"
#include <iostream>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <string_view>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace spatia {

namespace {

const char* MESH_VS = R"(#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;
layout(location = 3) in uvec4 aBones;
layout(location = 4) in vec4 aWeights;
layout(location = 5) in float aPaint;
layout(location = 6) in vec2 aUv2;
layout(location = 7) in vec4 aSurf;   // (Forma's surface: layer, part, seed, height)
layout(location = 8) in vec3 aTint;
layout(location = 9) in vec2 aMaskUv;       // (a Material Brush layer's: its texel from its tiles' box,
layout(location = 10) in vec4 aMaskRegion;  // the box's run of the index (first, across, down), its slot and those below)
uniform mat4 uViewProj;
uniform mat4 uModel;
uniform sampler2D uBoneTex;     // a bone a row: its matrix's four columns
uniform float uSkinned;
uniform sampler2D uMorphTex;    // morph offsets: a row block each
uniform float uMorphCount;
uniform float uMorphWidth;
uniform float uMorphRow[16];
uniform float uMorphW[16];
uniform vec4 uClip;
out vec3 vWorld;
out vec3 vNormal;
out vec2 vUv;
out float vPaint;
out vec2 vUv2;
out vec4 vSurf;
out vec3 vTint;
centroid out vec2 vMaskUv;   // (multisampled: where a pixel's samples on the face are, not its centre off it)
flat out vec4 vMaskRegion;
mat4 bone(uint b) {
    int r = int(b);
    return mat4(texelFetch(uBoneTex, ivec2(0, r), 0), texelFetch(uBoneTex, ivec2(1, r), 0),
                texelFetch(uBoneTex, ivec2(2, r), 0), texelFetch(uBoneTex, ivec2(3, r), 0));
}
void main() {
    vec3 p = aPos;
    int w = int(uMorphWidth);
    for (int i = 0; i < 16; ++i) {
        if (float(i) >= uMorphCount) break;
        int row = int(uMorphRow[i]) + gl_VertexID / w;
        p += texelFetch(uMorphTex, ivec2(gl_VertexID % w, row), 0).xyz * uMorphW[i];
    }
    mat4 m = uModel;
    float wsum = aWeights.x + aWeights.y + aWeights.z + aWeights.w;
    if (uSkinned > 0.5 && wsum > 0.001)
        m = bone(aBones.x) * aWeights.x + bone(aBones.y) * aWeights.y + bone(aBones.z) * aWeights.z + bone(aBones.w) * aWeights.w;
    vec4 wp = m * vec4(p, 1.0);
    vWorld = wp.xyz;
    vNormal = mat3(m) * aNormal;
    vUv = aUv;
    vPaint = aPaint;
    vUv2 = aUv2;
    vSurf = aSurf;
    vTint = aTint;
    vMaskUv = aMaskUv;
    vMaskRegion = aMaskRegion;
    gl_ClipDistance[0] = dot(vec4(wp.xyz, 1.0), uClip);
    gl_Position = uViewProj * wp;
}
)";

// the fragment shader: Forma's Surface, filled in by the material (and by its own shader where one runs), then lit as
// Forma lights it (Animus' render/Shading.h: the same chunks, in Forma's coordinates, Z up). The head goes before a
// material's own surface(), the tail after it.
const char* MESH_FS_INPUTS = R"(
in vec3 vWorld;
in vec3 vNormal;
in vec2 vUv;
in float vPaint;
in vec2 vUv2;
in vec4 vSurf;
in vec3 vTint;
centroid in vec2 vMaskUv;      // a Material Brush layer's: its texel from its tiles' box,
flat in vec4 vMaskRegion;      // the box's run of the index (first, across, down), its slot and those below (k + 4 * bits)
uniform float uMaskColour;     // (the layer is its colour, not its material)
uniform sampler2D uLightmap;   // (baked shadows: red the sun's share, green the sky's)
uniform float uHasLightmap;
uniform vec4 uColor;
uniform vec4 uEmission;
uniform vec4 uHasMaps;         // normal, roughness, metallic, occlusion maps: there (1) or not
uniform vec4 uPbr;             // metallic, roughness, the normal map's strength, the occlusion's
uniform float uHasTex;
uniform float uCover;         // (Renderer::cover)
uniform float uFoliage;       // shaded as facing up from either side (Forma's baked grass: lit as its ground)
uniform float uBaseMix;        // -1: the picture times the colour; 0 .. 1: the colour mixed towards the picture (Forma's)
uniform float uHasEmission;
uniform float uCutout;
uniform float uPlain;          // the plain look (not physically based)
uniform sampler2D uEmissionTex;
uniform sampler2D _BaseMap;
uniform sampler2D _NormalMap;
uniform sampler2D _MetallicMap;
uniform sampler2D _RoughnessMap;
uniform sampler2D _OcclusionMap;
uniform sampler2D _HeightMap;
uniform sampler2D _EmissionMap;
uniform sampler2D _OpacityMap;
uniform float _Time;
uniform vec3 uEye;
uniform float uFarCut;   // (detail: fading out before this far from the eye; 0 never)
uniform float uAlpha;
uniform float uFlipFacing;
uniform float uHue;            // the material's hue turned (0 .. 1 a whole turn)
uniform sampler2D uShadowMap;  // the sun's: how far from it the nearest thing is (0 .. 1)
uniform mat4 uShadowVP;
uniform float uShadowOn;
uniform float uExposure, uGamma, uFog, uSoft;
out vec4 fragColor;
vec3 zUp(vec3 v) { return vec3(v.x, -v.z, v.y); }   // (Spatia's Y up to Forma's Z up, and back)
vec3 yUp(vec3 v) { return vec3(v.x, v.z, -v.y); }
float sunShadow(vec3 p, vec3 n) {   // (Y up)
    if (uShadowOn < 0.5) return 1.0;
    vec4 q = uShadowVP * vec4(p + n * 0.02, 1.0);
    vec3 c = q.xyz / q.w * 0.5 + 0.5;
    if (c.x <= 0.0 || c.x >= 1.0 || c.y <= 0.0 || c.y >= 1.0 || c.z >= 1.0) return 1.0;
    vec2 texel = 1.0 / vec2(textureSize(uShadowMap, 0));
    float lit = 0.0, taps = 0.0;
    int r = uSoft > 0.5 ? 1 : 0;   // (soft: nine taps; hard: one)
    for (int y = -r; y <= r; ++y)
        for (int x = -r; x <= r; ++x) {
            lit += c.z - 0.0015 <= texture(uShadowMap, c.xy + vec2(x, y) * texel * 1.25).r ? 1.0 : 0.0;
            taps += 1.0;
        }
    float edge = max(abs(c.x - 0.5), abs(c.y - 0.5)) * 2.0;   // (fading out at the map's edge)
    return mix(lit / taps, 1.0, smoothstep(0.85, 1.0, edge));
}
float gBakedSun = 1.0;   // (the lightmap's sun here: what moves still shadows it now)
bool an_shadowed() { return uShadowOn > 0.5 || uHasLightmap > 0.5; }
float an_sunShadow(vec3 p, vec3 n) { return min(sunShadow(yUp(p), yUp(n)), gBakedSun); }
float an_lightShadow(int i, vec3 p, vec3 n) { return 1.0; }
)";
const char* MESH_FS_PLAIN = "void surface(inout Surface s) {}\n";
const char* MESH_FS_MAIN = R"(
vec3 hueTurn(vec3 c, float t) {   // (about the grey axis: brightness kept)
    if (t == 0.0) return c;
    float a = t * 6.2831853;
    const vec3 k = vec3(0.57735);
    float ca = cos(a);
    return c * ca + cross(k, c) * sin(a) + k * dot(k, c) * (1.0 - ca);
}
void main() {
    if (uFarCut > 0.0) {   // detail thinning out towards its reach (dithered: no sorting, no pop)
        float fade = clamp((uFarCut - length(uEye - vWorld)) / (uFarCut * 0.3), 0.0, 1.0);
        if (fade < 1.0 && fract(sin(dot(floor(gl_FragCoord.xy), vec2(12.9898, 78.233))) * 43758.5453) > fade) discard;
    }
    Surface s;
    vec4 base = uColor;
    if (uHasTex > 0.5) {
        vec4 t = mt_tex(_BaseMap, vUv);
        if (uBaseMix < 0.0) base *= t;   // (glTF's, FBX's: the picture times the colour)
        else base = vec4(mix(base.rgb, t.rgb, uBaseMix), base.a * mix(1.0, t.a, uBaseMix));   // (Forma's)
    }
    base.rgb = hueTurn(base.rgb, uHue);
    {   // a Material Brush layer: as much of it as its mask says
        int info = int(vMaskRegion.w + 0.5);
        int k = info % 4, bits = info / 4;
        vec4 sel = vec4(k == 0, k == 1, k == 2, k == 3);
        vec4 below = uMaskColour > 0.5 ? vec4(-1.0) : vec4((bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0, (bits & 8) != 0);
        base = maskPaint(base, vMaskUv, vMaskRegion, sel, below);
    }
    vec3 ng = normalize(gl_FrontFacing != (uFlipFacing > 0.5) ? vNormal : -vNormal);   // (Y up: the side seen)
    s.albedo = lin(base.rgb);
    s.alpha = base.a * uAlpha * vPaint;
    s.metallic = uPbr.x * (uHasMaps.z > 0.5 ? mt_tex(_MetallicMap, vUv).r : 1.0);
    s.roughness = uPbr.y * (uHasMaps.y > 0.5 ? mt_tex(_RoughnessMap, vUv).r : 1.0);
    s.normal = ng;
    float detail = mt_detail(vUv);   // (the maps' fine detail: none far off, as Animus draws it)
    if (uHasMaps.x > 0.5 && detail > 0.0) {   // the normal map, in a frame made from how the texture runs across the screen
        vec3 dp1 = dFdx(vWorld), dp2 = dFdy(vWorld);
        vec2 du1 = dFdx(vUv), du2 = dFdy(vUv);
        vec3 p2 = cross(dp2, s.normal), p1 = cross(s.normal, dp1);
        vec3 T = p2 * du1.x + p1 * du2.x, B = p2 * du1.y + p1 * du2.y;
        float k = max(dot(T, T), dot(B, B));
        if (k > 1e-20) {
            k = inversesqrt(k);
            vec3 t = mt_tex(_NormalMap, vUv).xyz * 2.0 - 1.0;
            t.xy *= uPbr.z * detail;
            s.normal = normalize(T * k * t.x + B * k * t.y + s.normal * max(t.z, 1e-3));
        }
    }
    s.emission = uEmission.rgb;
    if (uHasEmission > 0.5) s.emission += hueTurn(texture(uEmissionTex, vUv).rgb, uHue);
    s.emission = lin(s.emission);
    s.ao = uHasMaps.w > 0.5 && detail > 0.0 ? mix(1.0, mt_tex(_OcclusionMap, vUv).r, uPbr.w * detail) : 1.0;
    s.uv = vUv;
    // from here on Forma's coordinates (Z up), as in Forma and Materia: a material's own shader, the same look
    s.worldPos = zUp(vWorld);
    s.normal = zUp(s.normal);
    s.viewDir = zUp(normalize(uEye - vWorld));
    s.layer = vSurf.x;
    s.part = vSurf.y;
    s.seed = vSurf.z;
    s.height = vSurf.w;
    srf_finish(s, lin(vTint), zUp(normalize(vNormal)));
    bool layer = s.part > 0.5 && s.part < 1.5;
    surface(s);
    if (s.alpha < (uCutout > 0.5 || layer ? 0.5 : 0.02)) discard;   // (layers and cut-outs: whole or not there)
    if (layer || uCutout > 0.5) s.alpha = 1.0;
    if (uFoliage > 0.5) s.normal = vec3(0.0, 0.0, 1.0);
    if (dot(s.normal, s.normal) < 1e-10) s.normal = s.viewDir;   // (no normal: lit as if facing the eye)
    float sky = 1.0;
    if (uHasLightmap > 0.5) {   // (Forma's baked shadows: the sun's, with what moves still shadowing it now; the creases')
        vec2 lm = texture(uLightmap, vUv2).rg;
        gBakedSun = lm.r;
        sky = mix(0.25, 1.0, lm.g);
    }
    vec3 p = zUp(vWorld);
    vec3 c;
    float alpha = s.alpha;
    if (uPlain > 0.5) {
        c = an_plainLit(unlin(s.albedo), normalize(s.normal), p, sky);
        c = unlin(lin(c) + max(s.emission, vec3(0.0)));   // (what glows, glows in the plain look too)
    } else {
        vec4 r = an_shadePbr(s, p, zUp(ng), s.viewDir, sky);
        c = r.rgb;
        alpha = r.a;
    }
    c = pow(lin(c) * uExposure, vec3(1.0 / (2.2 * uGamma)));   // (the player's exposure and gamma: 1, 1 as Forma shows it)
    // a little haze far off, as the horizon
    float fog = (1.0 - exp(-length(uEye - vWorld) * 0.004)) * uFog;
    c = mix(c, uEnvHorizon, fog);
    // grass and foliage (layers, cards, baked cut-outs) marked in the alpha (the post effects' ambient occlusion leaves
    // them out: thin blades in its depth would shimmer, dark patches coming and going as the view moves). Nothing
    // else is drawn with an alpha this low: blending leaves at least three quarters of what was there.
    bool foliage = layer || s.part > 2.5 || uFoliage > 0.5 || uCutout > 0.5;
    fragColor = vec4(c, foliage && uCover < 0.5 ? 0.0 : alpha);
}
)";

// a model's fragment shader: the shared chunks, Spatia's inputs, its material's own surface() (else none), the rest
std::string meshFragmentSource(const std::string& surface) {
    std::string fs = "#version 330 core\n";
    fs += animus::shading::glslEnvironment();
    fs += MESH_FS_INPUTS;
    fs += animus::shading::glslSurface();
    fs += animus::shading::glslMask();
    fs += animus::shading::glslLights();
    fs += surface.empty() ? std::string(MESH_FS_PLAIN) : "#line 1\n" + surface + "\n";
    fs += "#line 1000\n";
    fs += animus::shading::glslShade();
    fs += MESH_FS_MAIN;
    return fs;
}

// the sun's shadow map: how far each thing is from the sun (cut-out textures' holes let it through)
const char* SHADOW_FS = R"(#version 330 core
in vec3 vWorld;
in vec3 vNormal;
in vec2 vUv;
uniform vec4 uColor;
uniform float uHasTex;
uniform float uCutout;
uniform sampler2D _BaseMap;
out vec4 fragColor;
void main() {
    if (uCutout > 0.5 && uHasTex > 0.5 && (texture(_BaseMap, vUv).a * uColor.a) < 0.5) discard;
    fragColor = vec4(gl_FragCoord.z, 0.0, 0.0, 1.0);
}
)";

const char* SKY_VS = R"(#version 330 core
out vec2 vNdc;
void main() {
    vec2 p = vec2((gl_VertexID == 1) ? 3.0 : -1.0, (gl_VertexID == 2) ? 3.0 : -1.0);
    vNdc = p;
    gl_Position = vec4(p, 0.999, 1.0);
}
)";
const char* SKY_MAIN = R"(
in vec2 vNdc;
uniform mat4 uInvViewProj;
uniform float uExposure, uGamma;
out vec4 fragColor;
void main() {
    vec4 a = uInvViewProj * vec4(vNdc, -1.0, 1.0), b = uInvViewProj * vec4(vNdc, 1.0, 1.0);
    vec3 d = normalize(b.xyz / b.w - a.xyz / a.w);
    vec3 c = an_skyColor(vec3(d.x, -d.z, d.y));   // (Forma's sky, Z up)
    fragColor = vec4(pow(pow(c, vec3(2.2)) * uExposure, vec3(1.0 / (2.2 * uGamma))), 1.0);
}
)";
// a picture another renderer drew of this view (Animus' of the level: client/level_renderer) and its depth, put
// into the frame as if drawn here: the player's exposure and gamma on its colour, its depth what hides what comes after
const char* COMPOSITE_FS = R"(#version 330 core
in vec2 vNdc;
uniform sampler2D uPicture, uPictureDepth;
uniform float uExposure, uGamma;
out vec4 fragColor;
void main() {
    ivec2 at = ivec2(gl_FragCoord.xy);
    vec3 c = texelFetch(uPicture, at, 0).rgb;
    gl_FragDepth = texelFetch(uPictureDepth, at, 0).r;
    fragColor = vec4(pow(pow(c, vec3(2.2)) * uExposure, vec3(1.0 / (2.2 * uGamma))), 1.0);
}
)";

std::string skyFragmentSource() {
    return std::string("#version 330 core\n") + animus::shading::glslEnvironment() + animus::shading::glslSky() + SKY_MAIN;
}

const char* FLOOR_VS = R"(#version 330 core
layout(location = 0) in vec3 aPos;
uniform mat4 uViewProj;
uniform float uSize;
out vec3 vWorld;
void main() {
    vWorld = aPos * uSize;
    gl_Position = uViewProj * vec4(vWorld, 1.0);
}
)";
const char* FLOOR_FS = R"(#version 330 core
in vec3 vWorld;
uniform vec3 uEye;
uniform sampler2D uShadowMap;
uniform mat4 uShadowVP;
uniform float uShadowOn;
uniform float uExposure, uGamma, uFog;
out vec4 fragColor;
float sunShadow(vec3 p) {
    if (uShadowOn < 0.5) return 1.0;
    vec4 q = uShadowVP * vec4(p, 1.0);
    vec3 c = q.xyz / q.w * 0.5 + 0.5;
    if (c.x <= 0.0 || c.x >= 1.0 || c.y <= 0.0 || c.y >= 1.0 || c.z >= 1.0) return 1.0;
    vec2 texel = 1.0 / vec2(textureSize(uShadowMap, 0));
    float lit = 0.0;
    for (int y = -2; y <= 2; ++y)
        for (int x = -2; x <= 2; ++x)
            lit += c.z - 0.002 <= texture(uShadowMap, c.xy + vec2(x, y) * texel).r ? 1.0 : 0.0;
    return lit / 25.0;
}
float grid(vec2 p, float k) {
    vec2 g = abs(fract(p / k - 0.5) - 0.5) / fwidth(p / k);
    return 1.0 - min(min(g.x, g.y), 1.0);
}
void main() {
    vec2 p = vWorld.xz;
    vec3 c = vec3(0.36, 0.39, 0.42);
    c = mix(c, vec3(0.30, 0.33, 0.36), grid(p, 1.0) * 0.6);
    c = mix(c, vec3(0.20, 0.55, 0.90), grid(p, 10.0) * 0.5);
    c *= mix(0.55, 1.0, sunShadow(vWorld));
    c = pow(c * uExposure, vec3(1.0 / uGamma));
    float fog = (1.0 - exp(-length(uEye - vWorld) * 0.012)) * uFog;
    fragColor = vec4(mix(c, vec3(0.62, 0.72, 0.86), fog), 1.0);
}
)";

const char* MIRROR_VS = R"(#version 330 core
layout(location = 0) in vec3 aPos;
uniform mat4 uViewProj;
uniform mat4 uModel;
out vec4 vClip;
out vec2 vUv;
void main() {
    vUv = aPos.xy + 0.5;
    vClip = uViewProj * uModel * vec4(aPos, 1.0);
    gl_Position = vClip;
}
)";
const char* MIRROR_FS = R"(#version 330 core
in vec4 vClip;
in vec2 vUv;
uniform sampler2D uTex;
uniform float uLive;
uniform vec4 uRect;    // the part of the view the picture is of (-1 .. 1), its left and right swapped
uniform vec4 uRound;   // (rounded corners: its size w, h, the radius, which corners: 1 bottom-left 2 bottom-right 4 top-left 8 top-right)
bool cutAway(vec2 uv) {
    if (uRound.z <= 0.0) return false;
    vec2 p = uv * uRound.xy;
    float r = min(uRound.z, 0.5 * min(uRound.x, uRound.y));
    int m = int(uRound.w + 0.5);
    bool l = p.x < r, rt = p.x > uRound.x - r, b = p.y < r, t = p.y > uRound.y - r;
    vec2 c = vec2(l ? r : uRound.x - r, b ? r : uRound.y - r);
    bool corner = (l && b && (m & 1) != 0) || (rt && b && (m & 2) != 0) || (l && t && (m & 4) != 0) || (rt && t && (m & 8) != 0);
    return corner && length(p - c) > r;
}
out vec4 fragColor;
void main() {
    if (cutAway(vUv)) discard;
    // what the reflected view saw at this very place on the screen (a point on the mirror is its own reflection)
    vec2 at = vClip.xy / vClip.w;
    vec2 uv = vec2(uRect.z - at.x, at.y - uRect.y) / (uRect.zw - uRect.xy);
    vec3 c = uLive > 0.5 ? texture(uTex, uv).rgb * 0.96 + vec3(0.01, 0.015, 0.02) : vec3(0.55, 0.6, 0.65);
    // its frame
    vec2 e = min(vUv, 1.0 - vUv);
    if (min(e.x, e.y) < 0.012) c = vec3(0.12, 0.13, 0.16);
    fragColor = vec4(c, 1.0);
}
)";

const char* OVERLAY_VS = R"(#version 330 core
layout(location = 0) in vec3 aPos;
uniform mat4 uViewProj;
void main() { gl_Position = uViewProj * vec4(aPos, 1.0); }
)";
const char* OVERLAY_FS = R"(#version 330 core
uniform vec4 uColor;
out vec4 fragColor;
void main() { fragColor = uColor; }
)";

const char* STROKE_VS = R"(#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aDir;
layout(location = 2) in vec3 aCorner;   // (across, along, half the width)
layout(location = 3) in vec4 aColor;
layout(location = 4) in vec3 aNormal;
uniform mat4 uViewProj;
uniform vec4 uClip;
uniform vec3 uEye;
out vec2 vUv;
out vec4 vColor;
flat out float vEdge;
void main() {   // a ribbon (or a dot) turned to face the eye; on a wall, flat on it (a little off it, more from afar)
    vec3 toEye = uEye - aPos;
    float far = length(toEye), lift = 0.0005;
    toEye = far > 1e-5 ? toEye / far : vec3(0.0, 0.0, 1.0);
    vEdge = 0.18;
    if (dot(aNormal, aNormal) > 0.25) toEye = aNormal, lift = 0.0015 + 0.0012 * far, vEdge = 0.0;
    vec3 along, across;
    if (dot(aDir, aDir) > 1e-10) {
        along = normalize(aDir);
        across = cross(along, toEye);
        across = dot(across, across) > 1e-8 ? normalize(across) : vec3(0.0, 1.0, 0.0);
    } else {
        across = cross(abs(toEye.y) < 0.95 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0), toEye);
        across = normalize(across);
        along = cross(toEye, across);
    }
    vec3 p = aPos + (across * aCorner.x + along * aCorner.y) * aCorner.z + toEye * lift;
    vUv = aCorner.xy;
    vColor = aColor;
    gl_ClipDistance[0] = dot(vec4(p, 1.0), uClip);
    gl_Position = uViewProj * vec4(p, 1.0);
}
)";
const char* STROKE_FS = R"(#version 330 core
in vec2 vUv;
in vec4 vColor;
flat in float vEdge;
out vec4 fragColor;
void main() {   // flat, the colour chosen; a dot round; the edges in the air a touch darker, so a line over a line still shows
    float r = dot(vUv, vUv);
    if (r > 1.0) discard;
    fragColor = vec4(vColor.rgb * (1.0 - vEdge * r * r), 1.0);
}
)";

const char* PANEL_VS = R"(#version 330 core
layout(location = 0) in vec3 aPos;
uniform mat4 uViewProj;
uniform mat4 uModel;
out vec2 vUv;
void main() {
    vUv = vec2(aPos.x + 0.5, aPos.y + 0.5);
    gl_Position = uViewProj * uModel * vec4(aPos, 1.0);
}
)";
const char* PANEL_FS = R"(#version 330 core
in vec2 vUv;
uniform sampler2D uTex;
uniform float uAlpha;
uniform vec4 uTint;
uniform vec4 uRound;   // (rounded corners: its size w, h, the radius, which corners: 1 bottom-left 2 bottom-right 4 top-left 8 top-right)
bool cutAway(vec2 uv) {
    if (uRound.z <= 0.0) return false;
    vec2 p = uv * uRound.xy;
    float r = min(uRound.z, 0.5 * min(uRound.x, uRound.y));
    int m = int(uRound.w + 0.5);
    bool l = p.x < r, rt = p.x > uRound.x - r, b = p.y < r, t = p.y > uRound.y - r;
    vec2 c = vec2(l ? r : uRound.x - r, b ? r : uRound.y - r);
    bool corner = (l && b && (m & 1) != 0) || (rt && b && (m & 2) != 0) || (l && t && (m & 4) != 0) || (rt && t && (m & 8) != 0);
    return corner && length(p - c) > r;
}
out vec4 fragColor;
void main() {
    if (cutAway(vUv)) discard;
    vec4 c = texture(uTex, vUv) * uTint;
    if (c.a < 0.01) discard;
    fragColor = vec4(c.rgb, c.a * uAlpha);
}
)";

GLuint tryProgram(const std::string& vs, const std::string& fs, std::string* log = nullptr) {
    try {
        return gl::compileProgram(vs.c_str(), fs.c_str());
    } catch (const std::exception& e) {
        if (log) *log = e.what();
        return 0;
    }
}

// where a program's uniforms are, asked once: a draw sets some fifty (names: literals, told apart by where they are;
// UNIFORM takes no other)
std::unordered_map<GLuint, std::unordered_map<const char*, GLint>>& uniformsKept() {
    static std::unordered_map<GLuint, std::unordered_map<const char*, GLint>> kept;
    return kept;
}
GLint uniformAt(GLuint p, const char* literal) {
    static GLuint last = 0;
    static std::unordered_map<const char*, GLint>* of = nullptr;
    if (!of || last != p || uniformsKept().empty()) of = &uniformsKept()[p], last = p;   // (a map's values stay where they are)
    const auto [it, fresh] = of->try_emplace(literal, -1);
    if (fresh) it->second = glGetUniformLocation(p, literal);
    return it->second;
}
#define UNIFORM(p, name) uniformAt(p, "" name)
void setMat(GLuint p, const char* name, const mat4& m) { glUniformMatrix4fv(uniformAt(p, name), 1, GL_FALSE, m.m); }

mat4 inverse(const mat4& a) {   // (general 4x4: the sky's ray from a view-projection)
    const float* m = a.m;
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    mat4 r;
    if (std::fabs(det) < 1e-20f) return r;
    det = 1.0f / det;
    for (int i = 0; i < 16; ++i) r.m[i] = inv[i] * det;
    return r;
}

} // namespace

namespace {
std::atomic<int> texMax{8192}, texAniso{8};

struct Picture {   // as the graphics card takes it: its blocks, else its pixels
    int w = 0, h = 0;
    Image img;
    std::vector<std::vector<uint8_t>> blocks;
};
Picture decodePicture(const std::vector<uint8_t>& file, int threads) {
    Picture p;
    Image img;
    if (!decodePng(file, img) || img.w <= 0) return p;
    const int most = texMax;
    while ((img.w > most || img.h > most) && img.w > 1 && img.h > 1) {   // (halved, each pixel the four it was)
        Image h;
        h.w = img.w / 2, h.h = img.h / 2;
        h.rgba.resize(size_t(h.w) * size_t(h.h) * 4);
        for (int y = 0; y < h.h; ++y)
            for (int x = 0; x < h.w; ++x)
                for (int c = 0; c < 4; ++c) {
                    auto at = [&](int xx, int yy) { return int(img.rgba[(size_t(yy) * size_t(img.w) + size_t(xx)) * 4 + size_t(c)]); };
                    h.rgba[(size_t(y) * size_t(h.w) + size_t(x)) * 4 + size_t(c)] =
                        uint8_t((at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1) + 2) / 4);
                }
        img = std::move(h);
    }
    p.w = img.w, p.h = img.h;
#ifdef SPATIA_VULKAN
    static const bool plain = std::getenv("SPATIA_PLAIN_TEXTURES") != nullptr;   // (dev aid: to compare)
    if (!plain && vkgl::blockPictures() && img.w >= 64 && img.h >= 64) p.blocks = animus::compressPicture(img.rgba.data(), img.w, img.h, true, threads).levels;
#else
    (void)threads;
#endif
    if (p.blocks.empty()) p.img = std::move(img);
    return p;
}

std::mutex aheadLock;
std::vector<std::weak_ptr<PicturesAhead>> aheads;
uint64_t pictureKey(const std::vector<uint8_t>& f) { return std::hash<std::string_view>()({reinterpret_cast<const char*>(f.data()), f.size()}) ^ (uint64_t(f.size()) << 40); }
} // namespace
struct PicturesAhead {
    int max = 0;
    std::unordered_map<uint64_t, Picture> pictures;
};
void setTextureQuality(int maxSize, int anisotropy) { texMax = std::max(64, maxSize), texAniso = std::clamp(anisotropy, 1, 16); }

std::shared_ptr<PicturesAhead> decodeAhead(const Model& m) {
    auto a = std::make_shared<PicturesAhead>();
    a->max = texMax;
    auto one = [&](const std::vector<uint8_t>& f) {
        if (f.empty()) return;
        const uint64_t k = pictureKey(f);
        if (!a->pictures.count(k)) a->pictures[k] = decodePicture(f, 2);
    };
    for (const ModelMaterial& mt : m.materials) one(mt.texture), one(mt.emissionMap), one(mt.normalMap), one(mt.roughnessMap), one(mt.metallicMap), one(mt.occlusionMap);
    for (const std::vector<uint8_t>& lm : m.lightmaps) one(lm);
    std::lock_guard<std::mutex> l(aheadLock);
    std::erase_if(aheads, [](const auto& w) { return w.expired(); });
    aheads.push_back(a);
    return a;
}

GLuint textureFromBytes(const std::vector<uint8_t>& file, bool repeat) {
    std::shared_ptr<PicturesAhead> from;
    const Picture* pic = nullptr;
    Picture now;
    {
        std::lock_guard<std::mutex> l(aheadLock);
        const uint64_t k = aheads.empty() ? 0 : pictureKey(file);
        for (const auto& w : aheads)
            if (auto a = w.lock(); a && !pic && a->max == texMax)
                if (auto it = a->pictures.find(k); it != a->pictures.end()) pic = &it->second, from = a;
    }
    if (!pic) now = decodePicture(file, 0), pic = &now;
    if (pic->w <= 0) return 0;
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    bool small = false;
#ifdef SPATIA_VULKAN
    if (!pic->blocks.empty()) small = vkgl::blockPicture(t, pic->w, pic->h, pic->blocks);
    if (!small && pic->img.rgba.empty()) {   // (no room for it as blocks: plain, then)
        static thread_local Image again;
        if (!decodePng(file, again)) again = Image();
        now.img = std::move(again), now.w = now.img.w, now.h = now.img.h, now.blocks.clear(), pic = &now;
    }
#endif
    if (!small && pic->w > 0) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, pic->w, pic->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pic->img.rgba.data());
        glGenerateMipmap(GL_TEXTURE_2D);
    }
    if (texAniso > 1) {
        float most = 1;
        glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &most);
        glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, std::min(float(texAniso.load()), most));
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    return t;
}

GpuModel::~GpuModel() {
    for (Batch& b : batches) {
        if (b.vbo) glDeleteBuffers(1, &b.vbo);
        if (b.ebo) glDeleteBuffers(1, &b.ebo);
        if (b.vao) glDeleteVertexArrays(1, &b.vao);
        if (b.morphTex) glDeleteTextures(1, &b.morphTex);
        if (b.maskVbo) glDeleteBuffers(1, &b.maskVbo);
    }
    if (ownsTextures) {
        for (GLuint t : extraTextures)
            if (t) glDeleteTextures(1, &t);
        for (GLuint t : textures)
            if (t) glDeleteTextures(1, &t);
        for (GLuint t : emissionMaps)
            if (t) glDeleteTextures(1, &t);
        for (const auto& a : pbrMaps)
            for (GLuint t : a)
                if (t) glDeleteTextures(1, &t);
        for (GLuint t : lightmaps)
            if (t) glDeleteTextures(1, &t);
        for (const auto* pages : {&maskCover, &maskColor})
            for (GLuint t : *pages)
                if (t) glDeleteTextures(1, &t);
        if (maskIndex) glDeleteTextures(1, &maskIndex);
    }
}

bool Renderer::init() {
    skyProg_ = tryProgram(SKY_VS, skyFragmentSource());
    compositeProg_ = tryProgram(SKY_VS, COMPOSITE_FS);
    updateShading();   // (day in the menus too: no world has set its sky yet)
    floorProg_ = tryProgram(FLOOR_VS, FLOOR_FS);
    panelProg_ = tryProgram(PANEL_VS, PANEL_FS);
    mirrorProg_ = tryProgram(MIRROR_VS, MIRROR_FS);
    overlayProg_ = tryProgram(OVERLAY_VS, OVERLAY_FS);
    {
        std::string slog;
        strokeProg_ = tryProgram(STROKE_VS, STROKE_FS, &slog);
        if (!strokeProg_) std::cerr << "[render] the pens' lines' shader: " << slog << "\n";
    }
    shadowProg_ = tryProgram(MESH_VS, SHADOW_FS);
    if (!shadowProg_) std::fprintf(stderr, "the shadow shader doesn't compile: no shadows\n");
    if (!skyProg_ || !floorProg_ || !panelProg_ || !mirrorProg_ || !program("")) return false;
    glGenVertexArrays(1, &emptyVao_);
    const float quad[] = {-0.5f, -0.5f, 0, 0.5f, -0.5f, 0, 0.5f, 0.5f, 0, -0.5f, -0.5f, 0, 0.5f, 0.5f, 0, -0.5f, 0.5f, 0};
    glGenVertexArrays(1, &quadVao_);
    glGenBuffers(1, &quadVbo_);
    glBindVertexArray(quadVao_);
    glBindBuffer(GL_ARRAY_BUFFER, quadVbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 12, nullptr);
    glBindVertexArray(0);
    const uint8_t px[4] = {255, 255, 255, 255};
    glGenTextures(1, &white_);
    glBindTexture(GL_TEXTURE_2D, white_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenTextures(1, &boneTex_);
    // the unit box (Forma's way: written as a model and read back)
    {
        Model m;
        ModelBatch b;
        const float F[6][4][3] = {{{-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}},     {{1, -1, -1}, {-1, -1, -1}, {-1, 1, -1}, {1, 1, -1}},
                                  {{-1, 1, 1}, {1, 1, 1}, {1, 1, -1}, {-1, 1, -1}},     {{-1, -1, -1}, {1, -1, -1}, {1, -1, 1}, {-1, -1, 1}},
                                  {{1, -1, 1}, {1, -1, -1}, {1, 1, -1}, {1, 1, 1}},     {{-1, -1, -1}, {-1, -1, 1}, {-1, 1, 1}, {-1, 1, -1}}};
        const float N[6][3] = {{0, 0, 1}, {0, 0, -1}, {0, 1, 0}, {0, -1, 0}, {1, 0, 0}, {-1, 0, 0}};
        for (int f = 0; f < 6; ++f)
            for (int k : {0, 1, 2, 0, 2, 3}) {
                ModelVertex v{};
                for (int c = 0; c < 3; ++c) v.pos[c] = F[f][k][c] * 0.5f, v.normal[c] = N[f][c];
                b.indices.push_back(uint32_t(b.verts.size()));
                b.verts.push_back(v);
            }
        m.batches.push_back(std::move(b));
        cube_ = upload(std::move(m));
    }
    return true;
}

// the mesh's vertex shader; for a material whose own shader moves its surface (Forma's displace(), core/Material.h),
// with that run on each vertex in the world, in Forma's coordinates (Z up) as Forma runs it
std::string meshVertexSource(const std::string& surface) {
    std::string vs = MESH_VS;
    if (surface.empty() || !forma::shaderDisplaces(surface)) return vs;
    const std::string at = "mat4 bone(uint b) {";
    const std::string was = "    vWorld = wp.xyz;\n    vNormal = mat3(m) * aNormal;\n";
    const size_t a = vs.find(at), w = vs.find(was);
    if (a == std::string::npos || w == std::string::npos) return vs;
    vs.replace(w, was.size(), R"(    vec3 nw = normalize(mat3(m) * aNormal);
    Vertex v;
    v.position = vec3(wp.x, -wp.z, wp.y);
    v.normal = vec3(nw.x, -nw.z, nw.y);
    v.uv = aUv;
    v.pinned = aSurf.y < 0.5 ? aSurf.z : 0.0;   // (a cut surface's vertex: its seed says it is pinned)
    displace(v);
    wp = vec4(v.position.x, v.position.z, -v.position.y, 1.0);
    vWorld = wp.xyz;
    vNormal = vec3(v.normal.x, v.normal.z, -v.normal.y);
)");
    vs.insert(a, std::string(forma::shaderVertexDecls()) + "#line 1 1\n" + forma::shaderVertexCode(surface) + "\n#line 1 2\n");
    return vs;
}

GLuint Renderer::shadowProgram(const std::string& surface) {
    if (surface.empty() || !forma::shaderDisplaces(surface) || broken_.count(surface)) return shadowProg_;
    if (auto it = shadowProgs_.find(surface); it != shadowProgs_.end()) return it->second ? it->second : shadowProg_;
    const GLuint p = tryProgram(meshVertexSource(surface), SHADOW_FS);
    if (shadowProgs_.size() > 32) {   // (too many kept: all go, made again as they are drawn)
        for (auto& [k, q] : shadowProgs_)
            if (q) glDeleteProgram(q);
        uniformsKept().clear();
        shadowProgs_.clear();
    }
    shadowProgs_[surface] = p;
    return p ? p : shadowProg_;
}

GLuint Renderer::program(const std::string& surface) {
    auto it = programs_.find(surface);
    if (it != programs_.end()) return it->second;
    if (broken_.count(surface)) return programs_[""];
    std::string log;
    const std::string fs = meshFragmentSource(surface);
    const GLuint p = tryProgram(meshVertexSource(surface), fs, &log);
    if (!p) {
        if (surface.empty()) {
            std::fprintf(stderr, "the mesh shader: %s\n", log.c_str());
            return 0;
        }
        std::fprintf(stderr, "a model's shader doesn't compile (drawn plainly): %s\n", log.c_str());
        broken_[surface] = true;
        ++failed_;
        return programs_[""];
    }
    if (programs_.size() > 64) {   // (too many shaders kept: the oldest custom ones go)
        for (auto i = programs_.begin(); i != programs_.end(); ++i)
            if (!i->first.empty()) {
                glDeleteProgram(i->second);
                uniformsKept().clear();
                programs_.erase(i);
                break;
            }
    }
    return programs_[surface] = p;
}

namespace {
constexpr int MORPH_WIDTH = 4096;   // (vertices a row)
uint16_t halfOf(float f) {   // (offsets in metres: to a thousandth of themselves; the tiniest are none)
    if (!(std::fabs(f) >= 6.2e-5f)) return 0;
    uint32_t u;
    std::memcpy(&u, &f, 4);
    const uint32_t sign = (u >> 16) & 0x8000;
    u = (u & 0x7fffffff) + 0x1000;   // (rounded)
    if (u >= 0x47800000) return uint16_t(sign | 0x7bff);
    return uint16_t(sign | ((u - 0x38000000) >> 13));
}
} // namespace

void packMorphs(Model& m) {
    for (ModelBatch& b : m.batches) {
        if (b.morphs.empty() || b.verts.empty() || !b.morphTexels.empty()) continue;
        const size_t nv = b.verts.size(), w = std::min(nv, size_t(MORPH_WIDTH)), each = (nv + w - 1) / w * w * 4;
        b.morphTexels.assign(each * b.morphs.size(), 0);
        for (size_t k = 0; k < b.morphs.size(); ++k) {
            const float* d = b.morphs[k].delta.data();
            uint16_t* to = b.morphTexels.data() + k * each;
            for (size_t v = 0; v < nv; ++v)
                for (int c = 0; c < 3; ++c) to[v * 4 + size_t(c)] = halfOf(d[v * 3 + size_t(c)]);
        }
    }
}

std::shared_ptr<GpuModel> Renderer::upload(Model&& m, std::shared_ptr<GpuModel> sharing) {
    faceOutward(m);   // (only fronts are drawn)
    packMorphs(m);
    auto g = std::make_shared<GpuModel>();
    if (sharing && sharing->textures.size() == m.materials.size()) {   // (its textures: the other's)
        g->textures = sharing->textures, g->emissionMaps = sharing->emissionMaps, g->pbrMaps = sharing->pbrMaps, g->lightmaps = sharing->lightmaps, g->ownsTextures = false;
        g->maskCover = sharing->maskCover, g->maskColor = sharing->maskColor, g->maskOne = sharing->maskOne, g->maskIndex = sharing->maskIndex;
        g->texOwner = sharing->texOwner ? sharing->texOwner : sharing;
        m.extraTextures.clear();   // (the owner keeps those, and makes them)
    } else {
        for (const ModelMaterial& mt : m.materials) {
            g->textures.push_back(mt.texture.empty() ? 0 : textureFromBytes(mt.texture));
            g->emissionMaps.push_back(mt.emissionMap.empty() ? 0 : textureFromBytes(mt.emissionMap));
            std::array<GLuint, 4> pm{};
            const std::vector<uint8_t>* src[4] = {&mt.normalMap, &mt.roughnessMap, &mt.metallicMap, &mt.occlusionMap};
            for (int k = 0; k < 4; ++k) pm[size_t(k)] = src[k]->empty() ? 0 : textureFromBytes(*src[k]);
            g->pbrMaps.push_back(pm);
        }
        g->extraTextures.assign(m.extraTextures.size(), 0);   // (their bytes kept in the model: each made when first shown)
        for (const std::vector<uint8_t>& lm : m.lightmaps) {   // (no mipmaps: they would blur neighbouring charts into each other)
            const GLuint t = lm.empty() ? 0 : textureFromBytes(lm);
            if (t) {
                glBindTexture(GL_TEXTURE_2D, t);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            }
            g->lightmaps.push_back(t);
        }
        // its Material Brush paint: the pages (no mipmaps: tiles lie side by side) and their index (exact texels)
        auto page = [&](const std::vector<uint8_t>& px, int w, int h, GLint filter, bool one = false) {
            GLuint t = 0;
            glGenTextures(1, &t);
            glBindTexture(GL_TEXTURE_2D, t);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, one ? GL_R8 : GL_RGBA8, w, h, 0, one ? GL_RED : GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            return t;
        };
        // (a page of one slot: a byte a texel; its colour only where some was painted: core/PaintMask.h)
        for (const forma::MaskAtlas::Page& pg : m.masks.pages) {
            g->maskCover.push_back(page(pg.cover, forma::kMaskPageSize, forma::kMaskPageSize, GL_LINEAR, pg.one));
            g->maskColor.push_back(pg.color.empty() ? 0 : page(pg.color, forma::kMaskPageSize, forma::kMaskPageSize, GL_LINEAR));
            g->maskOne.push_back(pg.one);
        }
        if (m.masks.indexRows() > 0) g->maskIndex = page(m.masks.index, forma::kMaskIndexWidth, m.masks.indexRows(), GL_NEAREST);
    }
    for (ModelBatch& b : m.batches) {
        if (b.verts.empty() || b.indices.empty()) continue;
        GpuModel::Batch gb;
        gb.material = b.material;
        gb.part = b.part;
        gb.count = GLsizei(b.indices.size());
        glGenVertexArrays(1, &gb.vao);
        glGenBuffers(1, &gb.vbo);
        glGenBuffers(1, &gb.ebo);
        glBindVertexArray(gb.vao);
        glBindBuffer(GL_ARRAY_BUFFER, gb.vbo);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(b.verts.size() * sizeof(ModelVertex)), b.verts.data(), GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gb.ebo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(b.indices.size() * 4), b.indices.data(), GL_STATIC_DRAW);
        const GLsizei st = sizeof(ModelVertex);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, st, (void*)offsetof(ModelVertex, pos));
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, st, (void*)offsetof(ModelVertex, normal));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, st, (void*)offsetof(ModelVertex, uv));
        glEnableVertexAttribArray(3);
        glVertexAttribIPointer(3, 4, GL_UNSIGNED_SHORT, st, (void*)offsetof(ModelVertex, bone));
        glEnableVertexAttribArray(4);
        glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, st, (void*)offsetof(ModelVertex, weight));
        glEnableVertexAttribArray(5);
        glVertexAttribPointer(5, 1, GL_FLOAT, GL_FALSE, st, (void*)offsetof(ModelVertex, paint));
        glEnableVertexAttribArray(6);
        glVertexAttribPointer(6, 2, GL_FLOAT, GL_FALSE, st, (void*)offsetof(ModelVertex, uv2));
        glEnableVertexAttribArray(7);
        glVertexAttribPointer(7, 4, GL_FLOAT, GL_FALSE, st, (void*)offsetof(ModelVertex, surf));
        glEnableVertexAttribArray(8);
        glVertexAttribPointer(8, 3, GL_FLOAT, GL_FALSE, st, (void*)offsetof(ModelVertex, tint));
        gb.layer = b.layer, gb.lightmap = b.lightmap, gb.shell = b.shell, gb.doubleSided = b.doubleSided, gb.farCut = b.farCut;
        if (b.maskPage >= 0 && b.maskVerts.size() == b.verts.size()) {   // (a Material Brush layer: its mask data beside)
            gb.maskPage = b.maskPage, gb.maskColour = b.maskColour;
            glGenBuffers(1, &gb.maskVbo);
            glBindBuffer(GL_ARRAY_BUFFER, gb.maskVbo);
            glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(b.maskVerts.size() * sizeof(b.maskVerts[0])), b.maskVerts.data(), GL_STATIC_DRAW);
            const GLsizei ms = GLsizei(sizeof(b.maskVerts[0]));
            glEnableVertexAttribArray(9);
            glVertexAttribPointer(9, 2, GL_FLOAT, GL_FALSE, ms, nullptr);
            glEnableVertexAttribArray(10);
            glVertexAttribPointer(10, 4, GL_FLOAT, GL_FALSE, ms, (void*)(2 * sizeof(float)));
        }
        gb.still = b.morphs.empty();
        for (int k = 0; k < 3; ++k) gb.lo[k] = 1e30f, gb.hi[k] = -1e30f;
        for (const ModelVertex& v : b.verts) {
            gb.still = gb.still && v.weight[0] + v.weight[1] + v.weight[2] + v.weight[3] <= 0;
            for (int k = 0; k < 3; ++k) gb.lo[k] = std::min(gb.lo[k], v.pos[k]), gb.hi[k] = std::max(gb.hi[k], v.pos[k]);
        }
        glBindVertexArray(0);
        // its morphs' offsets: one texture, a block of rows each
        if (!b.morphs.empty()) {
            const int nv = int(b.verts.size());
            gb.morphWidth = std::min(nv, MORPH_WIDTH);
            const int rowsEach = (nv + gb.morphWidth - 1) / gb.morphWidth;
            gb.morphRows = rowsEach * int(b.morphs.size());
            for (size_t k = 0; k < b.morphs.size(); ++k) gb.morphRow[b.morphs[k].morph] = int(k) * rowsEach;
            glGenTextures(1, &gb.morphTex);
            glBindTexture(GL_TEXTURE_2D, gb.morphTex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, gb.morphWidth, gb.morphRows, 0, GL_RGBA, GL_HALF_FLOAT, b.morphTexels.data());
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        }
        g->batches.push_back(gb);
        std::vector<ModelVertex>().swap(b.verts);   // (on the GPU now)
        std::vector<std::array<float, 6>>().swap(b.maskVerts);
        std::vector<uint32_t>().swap(b.indices);
        b.morphs.clear();
        std::vector<uint16_t>().swap(b.morphTexels);
    }
    m.batches.clear();
    for (ModelMaterial& mt : m.materials) dropPictures(mt);
    std::vector<std::vector<uint8_t>>().swap(m.lightmaps);
    m.masks = forma::MaskAtlas();   // (on the GPU now)
    g->model = std::move(m);
    return g;
}

void Renderer::reshape(GpuModel& g, size_t batch, const std::vector<ModelVertex>& verts) {
    if (batch >= g.batches.size()) return;
    GpuModel::Batch& b = g.batches[batch];
    b.still = false;   // (it moves: its box isn't kept)
    glBindBuffer(GL_ARRAY_BUFFER, b.vbo);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(verts.size() * sizeof(ModelVertex)), verts.data(), GL_DYNAMIC_DRAW);
}

void Renderer::setLights(const std::vector<ModelLight>& lights, const ModelSky& sky) {
    lights_.clear();
    sky_ = sky;
    animus::RenderStyle style;   // (the level's sun as Forma places it, else Forma's own; Y up here)
    style.sunAzimuth = sky.azimuth, style.sunAltitude = sky.altitude;
    const animus::Vec3 fs = style.sunDirection();
    sun_ = normalize(vec3(float(fs.x), float(fs.z), float(-fs.y)));
    for (const ModelLight& l : lights)
        if (l.kind != ModelLight::Directional) lights_.push_back(l);
        else sun_ = normalize(vec3(l.pos.x - l.target.x, l.pos.y - l.target.y, l.pos.z - l.target.z));
    levelLights_ = lights_;
    updateShading();
}

void Renderer::addLights(const std::vector<ModelLight>& lights) {
    lights_ = levelLights_;
    for (const ModelLight& l : lights)   // (the strongest are taken: updateShading)
        if (l.kind != ModelLight::Directional) lights_.push_back(l);
    updateShading();
}

// the sun, the sky and the lights in Forma's coordinates (Z up), as the shared shading takes them
void Renderer::updateShading() {
    namespace sh = animus::shading;
    auto zUp = [](float x, float y, float z) { return animus::Vec3(x, -z, y); };
    const animus::RenderStyle style;   // (the horizon's colour: Forma's, which its files don't keep)
    const animus::Color skyC(sky_.sky[0], sky_.sky[1], sky_.sky[2]), groundC(sky_.ground[0], sky_.ground[1], sky_.ground[2]);
    env_ = sh::environment(sky_.sun, zUp(sun_.x, sun_.y, sun_.z).normalized(), sky_.intensity, skyC, style.horizonColor, groundC);
    std::vector<sh::Light> ls;
    for (const ModelLight& l : lights_) {
        sh::Light o;
        o.kind = l.kind == ModelLight::Spot ? sh::Light::Spot : sh::Light::Point;
        o.pos = zUp(l.pos.x, l.pos.y, l.pos.z);
        o.aim = zUp(l.target.x, l.target.y, l.target.z) - o.pos;
        o.color = animus::Color(l.color[0], l.color[1], l.color[2]);
        o.intensity = l.intensity, o.range = l.range, o.coneAngle = l.cone, o.softness = l.softness;
        ls.push_back(o);
    }
    lightU_ = sh::packLights(std::move(ls));
}

void Renderer::setShading(GLuint p) {
    auto v3 = [&](const char* name, const animus::Vec3& v) { glUniform3f(glGetUniformLocation(p, name), float(v.x), float(v.y), float(v.z)); };
    v3("uLight", env_.light);
    glUniform1i(glGetUniformLocation(p, "uSunOn"), env_.sunOn ? 1 : 0);
    v3("uSunColor", env_.sunColor);
    v3("uSkyAmbient", env_.skyAmbient);
    v3("uGroundAmbient", env_.groundAmbient);
    v3("uEnvSky", env_.envSky);
    v3("uEnvHorizon", env_.envHorizon);
    v3("uEnvGround", env_.envGround);
    glUniform1i(glGetUniformLocation(p, "uLightCount"), lightU_.count);
    if (lightU_.count <= 0) return;
    glUniform3fv(glGetUniformLocation(p, "uLightPos"), lightU_.count, lightU_.pos);
    glUniform3fv(glGetUniformLocation(p, "uLightDir"), lightU_.count, lightU_.dir);
    glUniform3fv(glGetUniformLocation(p, "uLightColor"), lightU_.count, lightU_.color);
    glUniform3fv(glGetUniformLocation(p, "uLightParam"), lightU_.count, lightU_.param);
    glUniform1fv(glGetUniformLocation(p, "uLightInner"), lightU_.count, lightU_.inner);
}

void Renderer::beginShadow(vec3 focus, float radius) {
    if (!shadowProg_) return;
    if (look.shadowSize <= 0) {   // (no shadows: none drawn, none shown)
        shadowReady_ = false;
        return;
    }
    if (shadowFbo_ && shadowSize_ != look.shadowSize) {   // (another size: made again)
        glDeleteFramebuffers(1, &shadowFbo_), glDeleteTextures(1, &shadowTex_), glDeleteRenderbuffers(1, &shadowDepth_);
        shadowFbo_ = shadowTex_ = shadowDepth_ = 0;
    }
    shadowSize_ = look.shadowSize;
    if (!shadowFbo_) {
        glGenFramebuffers(1, &shadowFbo_), glGenTextures(1, &shadowTex_), glGenRenderbuffers(1, &shadowDepth_);
        glBindTexture(GL_TEXTURE_2D, shadowTex_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, shadowSize_, shadowSize_, 0, GL_RED, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindRenderbuffer(GL_RENDERBUFFER, shadowDepth_);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, shadowSize_, shadowSize_);
        glBindFramebuffer(GL_FRAMEBUFFER, shadowFbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, shadowTex_, 0);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, shadowDepth_);
    }
    // the sun's view: square on to it, the focus in its middle; snapped to its texels so that shadows don't crawl
    const vec3 up = std::fabs(sun_.y) > 0.95f ? vec3(0, 0, 1) : vec3(0, 1, 0);
    const mat4 look = mat4::lookDir({0, 0, 0}, -sun_, up);
    vec3 f = look.transformPoint(focus);
    const float texel = 2 * radius / float(shadowSize_);
    f.x = std::floor(f.x / texel) * texel, f.y = std::floor(f.y / texel) * texel;
    const mat4 view = mat4::translate({-f.x, -f.y, -f.z}) * look;
    const mat4 proj = mat4::ortho(-radius, radius, -radius, radius, -radius * 4, radius * 4);
    shadowVP_ = proj * view;
    viewBeforeShadow_ = v_;
    v_.view = view, v_.proj = proj, v_.flipped = false;
    v_.eye = focus + sun_ * radius * 2;
    glBindFramebuffer(GL_FRAMEBUFFER, shadowFbo_);
    glViewport(0, 0, shadowSize_, shadowSize_);
    glClearColor(1, 1, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    shadowPass_ = true;
}

void Renderer::endShadow() {
    if (!shadowPass_) return;
    shadowPass_ = false;
    shadowReady_ = true;
    v_ = viewBeforeShadow_;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void Renderer::bindShadow(GLuint prog, int unit) {
    glActiveTexture(GLenum(GL_TEXTURE0 + unit));
    glBindTexture(GL_TEXTURE_2D, shadowReady_ ? shadowTex_ : white_);
    glUniform1i(glGetUniformLocation(prog, "uShadowMap"), unit);
    setMat(prog, "uShadowVP", shadowVP_);
    glUniform1f(glGetUniformLocation(prog, "uShadowOn"), shadowReady_ ? 1.0f : 0.0f);
}

mat4 View::cutProj() const {   // (Lengyel's oblique near plane: Animus' Camera::cutBefore, in Spatia's matrices)
    const mat4 inv = inverse(proj * view);
    float c[4] = {}, d = 0;
    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 4; ++k) c[i] += plane[k] * inv(k, i);
    const float far[4] = {c[0] < 0 ? -1.0f : 1.0f, c[1] < 0 ? -1.0f : 1.0f, 1, 1};
    for (int i = 0; i < 4; ++i) d += c[i] * far[i];
    if (std::fabs(d) < 1e-9f) return proj;
    mat4 out = proj;
    for (int k = 0; k < 4; ++k) {
        float row = 0;
        for (int i = 0; i < 4; ++i) row += c[i] * proj(i, k);
        out(2, k) = 2 / d * row - proj(3, k);
    }
    return out;
}

void Renderer::beginScene(const View& v, float time) {
    if (shadowPass_) return;   // (drawing into the sun's shadow map: its view kept)
    v_ = v;
    raysProj_ = v.proj;
    if (v.cut) v_.proj = v.cutProj();
    time_ = time;
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_TRUE);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
}

void Renderer::sky() {
    if (shadowPass_) return;
    glDepthMask(GL_FALSE);
    glUseProgram(skyProg_);
    setMat(skyProg_, "uInvViewProj", inverse(raysProj_ * v_.view));
    setShading(skyProg_);
    glUniform1f(glGetUniformLocation(skyProg_, "uExposure"), look.exposure);
    glUniform1f(glGetUniformLocation(skyProg_, "uGamma"), look.gamma);
    glBindVertexArray(emptyVao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
}

void Renderer::composite(GLuint picture, GLuint depth) {
    if (shadowPass_ || !compositeProg_ || !picture || !depth) return;
    glUseProgram(compositeProg_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, picture);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, depth);
    glUniform1i(glGetUniformLocation(compositeProg_, "uPicture"), 0);
    glUniform1i(glGetUniformLocation(compositeProg_, "uPictureDepth"), 1);
    glUniform1f(glGetUniformLocation(compositeProg_, "uExposure"), look.exposure);
    glUniform1f(glGetUniformLocation(compositeProg_, "uGamma"), look.gamma);
    glDepthFunc(GL_ALWAYS);
    glBindVertexArray(emptyVao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glDepthFunc(GL_LEQUAL);   // (the scene's: beginScene)
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
}

void Renderer::floor(float size) {
    if (shadowPass_) return;
    glUseProgram(floorProg_);
    bindShadow(floorProg_, 5);
    glActiveTexture(GL_TEXTURE0);
    glUniform1f(glGetUniformLocation(floorProg_, "uExposure"), look.exposure);
    glUniform1f(glGetUniformLocation(floorProg_, "uGamma"), look.gamma);
    glUniform1f(glGetUniformLocation(floorProg_, "uFog"), look.fog ? 1.0f : 0.0f);
    setMat(floorProg_, "uViewProj", v_.proj * v_.view);
    glUniform1f(glGetUniformLocation(floorProg_, "uSize"), size);
    glUniform3f(glGetUniformLocation(floorProg_, "uEye"), v_.eye.x, v_.eye.y, v_.eye.z);
    static GLuint vao = 0, vbo = 0;   // (a square on the ground, -1 .. 1, scaled by uSize)
    if (!vao) {
        const float q[] = {-1, 0, -1, 1, 0, -1, 1, 0, 1, -1, 0, -1, 1, 0, 1, -1, 0, 1};
        glGenVertexArrays(1, &vao);
        glGenBuffers(1, &vbo);
        glBindVertexArray(vao);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glBufferData(GL_ARRAY_BUFFER, sizeof q, q, GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 12, nullptr);
    }
    glBindVertexArray(vao);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void Renderer::setClip(const float* plane) {
    clipOn_ = plane != nullptr;
    if (plane) std::copy(plane, plane + 4, clip_);
    if (clipOn_) glEnable(GL_CLIP_DISTANCE0);
    else glDisable(GL_CLIP_DISTANCE0);
}

void Renderer::draw(const GpuModel& g, const mat4& xf, const DrawState& st) {
    if (st.alpha < 0.999f && !shadowPass_) {   // a whole model faded (one pointed at): its nearest faces only, not those behind them
        DrawState depth = st;                    // too (a photo's back over its front): its depth first, then it faded over that
        depth.alpha = 1;
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        draw(g, xf, depth);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }
    const mat4 vp = v_.proj * v_.view;
    // its bones, into the bone texture (a row each)
    const bool skinned = st.bones && !st.bones->empty();
    if (skinned) {
        const int n = int(std::min<size_t>(st.bones->size(), MAX_BONES));
        glBindTexture(GL_TEXTURE_2D, boneTex_);
        if (n > boneTexRows_) {
            boneTexRows_ = std::max(n, 64);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 4, boneTexRows_, 0, GL_RGBA, GL_FLOAT, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        }
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, n, GL_RGBA, GL_FLOAT, (*st.bones)[0].m);
    }
    // what is out of view is left out (a level comes in chunks: common/model_lod), and detail beyond its reach
    const mat4 clipOf = vp * xf;
    const vec3 eye = shadowPass_ ? viewBeforeShadow_.eye : v_.eye;
    const float sx = std::sqrt(xf.m[0] * xf.m[0] + xf.m[1] * xf.m[1] + xf.m[2] * xf.m[2]);
    auto seen = [&](const GpuModel::Batch& b) {
        if (!b.still) return true;
        if (b.farCut > 0) {   // (by its box's nearest point to the eye)
            float d2 = 0;
            const float c[3] = {xf.m[12], xf.m[13], xf.m[14]};
            const float e[3] = {eye.x, eye.y, eye.z};
            for (int k = 0; k < 3; ++k) {   // (placed with a turn: its box's middle, padded by its half-diagonal)
                const float mid = c[k] + (xf.m[k] * (b.lo[0] + b.hi[0]) + xf.m[4 + k] * (b.lo[1] + b.hi[1]) + xf.m[8 + k] * (b.lo[2] + b.hi[2])) * 0.5f;
                const float half = 0.5f * sx * std::sqrt((b.hi[0] - b.lo[0]) * (b.hi[0] - b.lo[0]) + (b.hi[1] - b.lo[1]) * (b.hi[1] - b.lo[1]) +
                                                         (b.hi[2] - b.lo[2]) * (b.hi[2] - b.lo[2]));
                const float out = std::max(0.0f, std::fabs(e[k] - mid) - half);
                d2 += out * out;
            }
            if (d2 > b.farCut * b.farCut) return false;
        }
        // its box against each side of the view: wholly beyond one, it is not seen
        int outside[6] = {};
        for (int i = 0; i < 8; ++i) {
            const float p[3] = {(i & 1) ? b.hi[0] : b.lo[0], (i & 2) ? b.hi[1] : b.lo[1], (i & 4) ? b.hi[2] : b.lo[2]};
            float q[4];
            for (int r = 0; r < 4; ++r) q[r] = clipOf.m[r] * p[0] + clipOf.m[4 + r] * p[1] + clipOf.m[8 + r] * p[2] + clipOf.m[12 + r];
            outside[0] += q[0] < -q[3], outside[1] += q[0] > q[3], outside[2] += q[1] < -q[3];
            outside[3] += q[1] > q[3], outside[4] += q[2] < -q[3], outside[5] += q[2] > q[3];
        }
        for (int k = 0; k < 6; ++k)
            if (outside[k] == 8) return false;
        return true;
    };
    const float* X = xf.m;   // (placed mirrored: its triangles run the other way round)
    const bool turned = X[0] * (X[5] * X[10] - X[9] * X[6]) - X[4] * (X[1] * X[10] - X[9] * X[2]) + X[8] * (X[1] * X[6] - X[5] * X[2]) < 0;
    for (int pass = 0; pass < 3; ++pass) {   // the opaque, then the painted layers over them, then the see-through
        for (const GpuModel::Batch& b : g.batches) {
            if (st.parts && b.part >= 0 && (size_t(b.part) >= st.parts->size() || !(*st.parts)[size_t(b.part)])) continue;
            if (!seen(b)) continue;
            const ModelMaterial* m = b.material >= 0 && b.material < int(g.model.materials.size()) ? &g.model.materials[size_t(b.material)] : nullptr;
            const float a = (m ? m->color[3] * m->opacity : 1) * st.alpha;
            const bool clear = a < 0.999f || (m && m->blend);
            if (b.layer ? pass != 1 : clear != (pass == 2)) continue;
            if (shadowPass_ && (clear || b.layer || b.shell)) continue;   // (see-through things cast none; a layer's shadow is its surface's)
            const std::string& own = st.shaders && m && m->shaderOn ? m->shader : std::string();
            const GLuint p = shadowPass_ ? shadowProgram(own) : program(own);
            if (!p) return;
            glUseProgram(p);
            setMat(p, "uViewProj", vp);
            setMat(p, "uModel", xf);
            glUniform1f(UNIFORM(p, "uSkinned"), skinned ? 1.0f : 0.0f);
            glUniform4f(UNIFORM(p, "uClip"), clip_[0], clip_[1], clip_[2], clipOn_ ? clip_[3] : 1.0f);
            glActiveTexture(GL_TEXTURE2);
            glBindTexture(GL_TEXTURE_2D, skinned ? boneTex_ : white_);
            glUniform1i(UNIFORM(p, "uBoneTex"), 2);
            // the morphs that weigh most, of those that move this batch
            float rows[MAX_MORPHS_DRAWN] = {}, ws[MAX_MORPHS_DRAWN] = {};
            int nm = 0;
            if (st.morphs && b.morphTex) {
                std::vector<std::pair<float, int>> act;
                for (const auto& [mi, row] : b.morphRow)
                    if (size_t(mi) < st.morphs->size() && std::fabs((*st.morphs)[size_t(mi)]) > 0.002f) act.push_back({(*st.morphs)[size_t(mi)], row});
                std::sort(act.begin(), act.end(), [](auto& x, auto& y) { return std::fabs(x.first) > std::fabs(y.first); });
                for (const auto& [w, row] : act) {
                    if (nm == MAX_MORPHS_DRAWN) break;
                    rows[nm] = float(row), ws[nm] = w, ++nm;
                }
            }
            glUniform1f(UNIFORM(p, "uMorphCount"), float(nm));
            glUniform1f(UNIFORM(p, "uMorphWidth"), float(std::max(1, b.morphWidth)));
            glUniform1fv(UNIFORM(p, "uMorphRow"), MAX_MORPHS_DRAWN, rows);
            glUniform1fv(UNIFORM(p, "uMorphW"), MAX_MORPHS_DRAWN, ws);
            glActiveTexture(GL_TEXTURE3);
            glBindTexture(GL_TEXTURE_2D, b.morphTex ? b.morphTex : white_);
            glUniform1i(UNIFORM(p, "uMorphTex"), 3);
            const float* c = m ? m->color : nullptr;
            glUniform4f(UNIFORM(p, "uColor"), c ? c[0] : 0.9f, c ? c[1] : 0.9f, c ? c[2] : 0.9f, a);
            glUniform4f(UNIFORM(p, "uEmission"), m ? m->emission[0] : 0, m ? m->emission[1] : 0, m ? m->emission[2] : 0, 0);
            glUniform1f(UNIFORM(p, "uCutout"), m && m->cutout ? 1.0f : 0.0f);
            if (!shadowPass_) glUniform1f(UNIFORM(p, "uCover"), cover ? 1.0f : 0.0f);
            if (!shadowPass_) glUniform1f(UNIFORM(p, "uFoliage"), m && m->foliage ? 1.0f : 0.0f);
            if (!shadowPass_) glUniform1i(UNIFORM(p, "uMatte"), m && m->foliage ? 1 : 0);   // (Animus' shading: no shine)
            if (!shadowPass_) {
                glUniform1f(UNIFORM(p, "uBaseMix"), m ? m->baseStrength : -1.0f);   // Forma's surface (as Forma's renderer sets it): tiles varied, strands a tile, relief
                const forma::SurfaceSpec none;
                const forma::SurfaceSpec& sp = m ? m->surface : none;
                const double tile = m ? std::max(1e-6, (double(m->texWorld[0]) + double(m->texWorld[1])) * 0.5) : 1.0;
                glUniform4f(UNIFORM(p, "uVary"), sp.vary ? 1.0f : 0.0f, float(sp.varySeed % 9973u) * 0.6180339f + 0.37f, float(sp.varyTint),
                            float(sp.varyScale / tile));
                glUniform1f(UNIFORM(p, "uLayerDensity"), float(std::max(1.0, std::round(sp.layerDensity * tile))));
                glUniform1f(UNIFORM(p, "uRelief"), sp.hasRelief() ? 1.0f : 0.0f);
            }
            GLuint tex = b.material >= 0 && b.material < int(g.textures.size()) ? g.textures[size_t(b.material)] : 0;
            if (st.textures && b.material >= 0 && size_t(b.material) < st.textures->size()) {   // (swapped by the avatar's menu)
                const int k = (*st.textures)[size_t(b.material)];
                const GpuModel& tx = g.texOwner ? *g.texOwner : g;   // (whose textures: a shared copy's are its owner's)
                if (k >= 0 && size_t(k) < tx.extraTextures.size()) {
                    GLuint& et = tx.extraTextures[size_t(k)];
                    if (!et && size_t(k) < tx.model.extraTextures.size() && !tx.model.extraTextures[size_t(k)].empty()) {
                        glActiveTexture(GL_TEXTURE0);   // (made on the unit the base map is bound to next anyway)
                        et = textureFromBytes(tx.model.extraTextures[size_t(k)]);
                        if (!et) const_cast<std::vector<uint8_t>&>(tx.model.extraTextures[size_t(k)]).clear();   // (not a picture: not tried again)
                    }
                    if (et) tex = et;
                }
            }
            glUniform1f(UNIFORM(p, "uHue"),
                        st.hues && b.material >= 0 && size_t(b.material) < st.hues->size() ? (*st.hues)[size_t(b.material)] : 0.0f);
            const GLuint em = b.material >= 0 && b.material < int(g.emissionMaps.size()) ? g.emissionMaps[size_t(b.material)] : 0;
            glUniform1f(UNIFORM(p, "uHasTex"), tex ? 1.0f : 0.0f);
            glUniform1f(UNIFORM(p, "uHasEmission"), em ? 1.0f : 0.0f);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, tex ? tex : white_);
            glUniform1i(UNIFORM(p, "_BaseMap"), 0);
            glActiveTexture(GL_TEXTURE4);
            glBindTexture(GL_TEXTURE_2D, em ? em : white_);
            glUniform1i(UNIFORM(p, "uEmissionTex"), 4);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, white_);
            for (const char* name : {"_HeightMap", "_OpacityMap"}) glUniform1i(uniformAt(p, name), 1);
            glUniform1i(UNIFORM(p, "_EmissionMap"), 4);   // (the material's emission map, or white)
            {   // its PBR maps (Forma's): units 6 .. 9, white where there is none
                const std::array<GLuint, 4> pm = b.material >= 0 && b.material < int(g.pbrMaps.size()) ? g.pbrMaps[size_t(b.material)] : std::array<GLuint, 4>{};
                const char* names[4] = {"_NormalMap", "_RoughnessMap", "_MetallicMap", "_OcclusionMap"};
                for (int k = 0; k < 4; ++k) {
                    glActiveTexture(GLenum(GL_TEXTURE6 + k));
                    glBindTexture(GL_TEXTURE_2D, pm[size_t(k)] ? pm[size_t(k)] : white_);
                    glUniform1i(uniformAt(p, names[k]), 6 + k);
                }
                const GLuint lmTex = b.lightmap >= 0 && b.lightmap < int(g.lightmaps.size()) ? g.lightmaps[size_t(b.lightmap)] : 0;
                glActiveTexture(GL_TEXTURE10);
                glBindTexture(GL_TEXTURE_2D, lmTex ? lmTex : white_);
                glUniform1i(UNIFORM(p, "uLightmap"), 10);
                glUniform1f(UNIFORM(p, "uHasLightmap"), lmTex ? 1.0f : 0.0f);
                // a Material Brush layer: its mask page and the index, on units 11 and 12
                const bool masked = b.maskPage >= 0 && b.maskPage < int(g.maskCover.size()) && g.maskIndex &&
                                    (b.maskColour ? g.maskColor : g.maskCover)[size_t(b.maskPage)];
                glActiveTexture(GL_TEXTURE11);
                glBindTexture(GL_TEXTURE_2D, masked ? (b.maskColour ? g.maskColor : g.maskCover)[size_t(b.maskPage)] : white_);
                glUniform1i(UNIFORM(p, "uMaskOne"), masked && !b.maskColour && g.maskOne[size_t(b.maskPage)] ? 1 : 0);
                glUniform1i(UNIFORM(p, "uMaskTex"), 11);
                glActiveTexture(GL_TEXTURE12);
                glBindTexture(GL_TEXTURE_2D, masked ? g.maskIndex : white_);
                glUniform1i(UNIFORM(p, "uMaskIndex"), 12);
                glUniform1i(UNIFORM(p, "uMask"), masked ? 1 : 0);
                glUniform1f(UNIFORM(p, "uMaskColour"), masked && b.maskColour ? 1.0f : 0.0f);
                glUniform4f(UNIFORM(p, "uHasMaps"), pm[0] ? 1.0f : 0.0f, pm[1] ? 1.0f : 0.0f, pm[2] ? 1.0f : 0.0f, pm[3] ? 1.0f : 0.0f);
                glUniform4f(UNIFORM(p, "uPbr"), m ? m->metallic : 0.0f, m ? m->roughness : 0.7f, m ? m->normalStrength : 1.0f,
                            m ? m->occlusionStrength : 1.0f);
            }
            glUniform1f(UNIFORM(p, "_Time"), time_);
            if (st.shaders && m && m->shaderOn) {   // its own shader's sliders and colours: as set in Forma, else their default()
                auto props = shaderProps_.find(m->shader);
                if (props == shaderProps_.end()) props = shaderProps_.emplace(m->shader, forma::parseShaderProps(m->shader)).first;
                for (const forma::ShaderProp& sp : props->second) {
                    const auto set = m->shaderProps.find(sp.name);
                    const std::array<float, 4> val = set != m->shaderProps.end() ? set->second : sp.def;
                    const GLint loc = glGetUniformLocation(p, sp.name.c_str());
                    if (loc < 0) continue;
                    switch (sp.components) {
                    case 1: glUniform1f(loc, val[0]); break;
                    case 2: glUniform2f(loc, val[0], val[1]); break;
                    case 3: glUniform3f(loc, val[0], val[1], val[2]); break;
                    default: glUniform4f(loc, val[0], val[1], val[2], val[3]); break;
                    }
                }
            }
            glUniform3f(UNIFORM(p, "uEye"), v_.eye.x, v_.eye.y, v_.eye.z);
            if (!shadowPass_) setShading(p);
            glUniform1f(UNIFORM(p, "uAlpha"), st.alpha);
            glUniform1f(UNIFORM(p, "uFarCut"), b.farCut);
            glUniform1f(UNIFORM(p, "uFlipFacing"), v_.flipped ? 1.0f : 0.0f);
            if (!shadowPass_) {
                bindShadow(p, 5);
                glUniform1f(UNIFORM(p, "uExposure"), look.exposure);
                glUniform1f(UNIFORM(p, "uGamma"), look.gamma);
                // Forma's look: plain unless the material asks for more (simple lighting: plain everything)
                glUniform1f(UNIFORM(p, "uPlain"), m && m->pbr && look.full ? 0.0f : 1.0f);
                glUniform1f(UNIFORM(p, "uFog"), look.fog ? 1.0f : 0.0f);
                glUniform1f(UNIFORM(p, "uSoft"), look.soft ? 1.0f : 0.0f);
            }
            const bool blended = clear || b.layer;   // (a layer lies exactly on its surface: the depth test is LEQUAL)
            if (blended) {
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                glDepthMask(GL_FALSE);
            }
            // its fronts only, unless it is made to be seen from behind too (holes, see-through and thin things are)
            const bool both = shadowPass_ || b.doubleSided || b.shell || clear || (m && (m->doubleSided || m->cutout || m->foliage));
            if (both) glDisable(GL_CULL_FACE);
            else glEnable(GL_CULL_FACE), glCullFace(GL_BACK), glFrontFace(v_.flipped != turned ? GL_CW : GL_CCW);
            glBindVertexArray(b.vao);
            glDrawElements(GL_TRIANGLES, b.count, GL_UNSIGNED_INT, nullptr);
            if (blended) glDisable(GL_BLEND), glDepthMask(GL_TRUE);
        }
    }
    glDisable(GL_CULL_FACE);
    glFrontFace(GL_CCW);
    glBindVertexArray(0);
    glActiveTexture(GL_TEXTURE0);
}

void Renderer::box(const mat4& xf, const float color[4], float emission) {
    if (!cube_) return;
    ModelMaterial& m = cube_->model.materials.emplace_back();   // (a material for this one draw)
    std::copy(color, color + 4, m.color);
    for (int i = 0; i < 3; ++i) m.emission[i] = color[i] * emission;
    for (auto& b : cube_->batches) b.material = 0;
    draw(*cube_, xf, DrawState{});
    cube_->model.materials.clear();
}

void Renderer::mirror(GLuint tex, const mat4& xf, Round rd, const float* rect, const std::vector<V3>* shape) {
    if (shadowPass_) return;
    glUseProgram(mirrorProg_);
    glUniform4f(glGetUniformLocation(mirrorProg_, "uRect"), rect ? rect[0] : -1, rect ? rect[1] : -1, rect ? rect[2] : 1, rect ? rect[3] : 1);
    glUniform4f(glGetUniformLocation(mirrorProg_, "uRound"), rd.w, rd.h, rd.r, float(rd.corners));
    setMat(mirrorProg_, "uViewProj", v_.proj * v_.view);
    setMat(mirrorProg_, "uModel", xf);
    glUniform1i(glGetUniformLocation(mirrorProg_, "uTex"), 0);
    glUniform1f(glGetUniformLocation(mirrorProg_, "uLive"), tex ? 1.0f : 0.0f);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex ? tex : white_);
    if (shape) {
        static_assert(sizeof(V3) == sizeof(vec3));
        overlayBuffer();
        glBindBuffer(GL_ARRAY_BUFFER, overlayVbo_);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(shape->size() * sizeof(V3)), shape->data(), GL_STREAM_DRAW);
        glBindVertexArray(overlayVao_);
        glDrawArrays(GL_TRIANGLES, 0, GLsizei(shape->size() / 3 * 3));
    } else {
        glBindVertexArray(quadVao_);
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }
    glBindVertexArray(0);
}

void Renderer::overlayBuffer() {
    if (overlayVao_) return;
    glGenVertexArrays(1, &overlayVao_);
    glGenBuffers(1, &overlayVbo_);
    glBindVertexArray(overlayVao_);
    glBindBuffer(GL_ARRAY_BUFFER, overlayVbo_);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(vec3), nullptr);
    glBindVertexArray(0);
}

void Renderer::overlay(const std::vector<vec3>& tris, const float color[4], bool light) {
    if (shadowPass_ || !overlayProg_ || tris.size() < 3) return;
    overlayBuffer();
    glBindBuffer(GL_ARRAY_BUFFER, overlayVbo_);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(tris.size() * sizeof(vec3)), tris.data(), GL_STREAM_DRAW);
    glUseProgram(overlayProg_);
    setMat(overlayProg_, "uViewProj", v_.proj * v_.view);
    glUniform4f(glGetUniformLocation(overlayProg_, "uColor"), color[0], color[1], color[2], color[3]);
    if (!light) glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, light ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA);
    glBindVertexArray(overlayVao_);
    glDrawArrays(GL_TRIANGLES, 0, GLsizei(tris.size() / 3 * 3));
    glBindVertexArray(0);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
}

void Renderer::strokes(const std::vector<StrokeVertex>& verts, const std::vector<uint32_t>& tris, uint32_t revision, int slot) {
    if (shadowPass_ || !strokeProg_ || slot < 0 || slot > 3) return;
    if (!strokeVao_[slot]) {
        glGenVertexArrays(1, &strokeVao_[slot]);
        glGenBuffers(1, &strokeVbo_[slot]);
        glGenBuffers(1, &strokeEbo_[slot]);
        glBindVertexArray(strokeVao_[slot]);
        glBindBuffer(GL_ARRAY_BUFFER, strokeVbo_[slot]);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, strokeEbo_[slot]);
        const GLsizei st = sizeof(StrokeVertex);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, st, (void*)offsetof(StrokeVertex, pos));
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, st, (void*)offsetof(StrokeVertex, dir));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, st, (void*)offsetof(StrokeVertex, corner));   // (corner, half)
        glEnableVertexAttribArray(3);
        glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, st, (void*)offsetof(StrokeVertex, color));
        glEnableVertexAttribArray(4);
        glVertexAttribPointer(4, 3, GL_FLOAT, GL_FALSE, st, (void*)offsetof(StrokeVertex, normal));
        glBindVertexArray(0);
    }
    if (revision != strokeRev_[slot]) {
        glBindVertexArray(strokeVao_[slot]);
        glBindBuffer(GL_ARRAY_BUFFER, strokeVbo_[slot]);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(verts.size() * sizeof(StrokeVertex)), verts.empty() ? nullptr : verts.data(), GL_DYNAMIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, strokeEbo_[slot]);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(tris.size() * 4), tris.empty() ? nullptr : tris.data(), GL_DYNAMIC_DRAW);
        glBindVertexArray(0);
        strokeCount_[slot] = GLsizei(tris.size() / 3 * 3), strokeRev_[slot] = revision;
    }
    if (!strokeCount_[slot]) return;
    glUseProgram(strokeProg_);
    setMat(strokeProg_, "uViewProj", v_.proj * v_.view);
    glUniform4f(glGetUniformLocation(strokeProg_, "uClip"), clip_[0], clip_[1], clip_[2], clipOn_ ? clip_[3] : 1.0f);
    glUniform3f(glGetUniformLocation(strokeProg_, "uEye"), v_.eye.x, v_.eye.y, v_.eye.z);
    // (on a wall all lie in one plane: no depth of their own, so the later is over the earlier, as paint is)
    if (slot > 1) glDepthMask(GL_FALSE);
    glBindVertexArray(strokeVao_[slot]);
    glDrawElements(GL_TRIANGLES, strokeCount_[slot], GL_UNSIGNED_INT, nullptr);
    if (slot > 1) glDepthMask(GL_TRUE);
    glBindVertexArray(0);
}

void Renderer::board(const mat4& xf, const float color[4], Round rd) {
    panel(white_, xf, 1, rd, color);
}

void Renderer::panel(GLuint tex, const mat4& xf, float alpha, Round rd, const float* tint) {
    if (shadowPass_) return;
    glUseProgram(panelProg_);
    glUniform4f(glGetUniformLocation(panelProg_, "uRound"), rd.w, rd.h, rd.r, float(rd.corners));
    glUniform4f(glGetUniformLocation(panelProg_, "uTint"), tint ? tint[0] : 1, tint ? tint[1] : 1, tint ? tint[2] : 1, tint ? tint[3] : 1);
    setMat(panelProg_, "uViewProj", v_.proj * v_.view);
    setMat(panelProg_, "uModel", xf);
    glUniform1f(glGetUniformLocation(panelProg_, "uAlpha"), alpha);
    glUniform1i(glGetUniformLocation(panelProg_, "uTex"), 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBindVertexArray(quadVao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
    glDisable(GL_BLEND);
}

} // namespace spatia
