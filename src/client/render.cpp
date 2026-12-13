#include "client/render.hpp"
#include "engine/image.hpp"
#include <iostream>
#include <algorithm>
#include <cstdio>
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
layout(location = 9) in vec2 aMaskUv;       // (a Texture Brush layer's: its texel from its tiles' box,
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

// the fragment shader: Forma's Surface, filled in by the material (and by its own shader where one runs), then lit
const char* MESH_FS_HEAD = R"(#version 330 core
in vec3 vWorld;
in vec3 vNormal;
in vec2 vUv;
in float vPaint;
in vec2 vUv2;
in vec4 vSurf;
in vec3 vTint;
centroid in vec2 vMaskUv;
flat in vec4 vMaskRegion;
uniform float uMask;           // a Texture Brush layer (Forma's face masks: Animus/src/core/PaintMask.h), drawn as Forma does
uniform float uMaskColour;     // (its colour, not its material)
uniform sampler2D uMaskTex;    // its page: the materials' channels, or the colour
uniform sampler2D uMaskIndex;  // its tiles' cells on the page
// the mask here: its tile in the face's box of them, through the index to its cell on the page
vec4 maskTexel() {
    vec2 tile = floor(vMaskUv / 64.0);
    if (tile.x < 0.0 || tile.y < 0.0 || tile.x >= vMaskRegion.y || tile.y >= vMaskRegion.z) return vec4(0.0);
    int i = int(vMaskRegion.x) + int(tile.y) * int(vMaskRegion.y) + int(tile.x);
    vec4 e = texelFetch(uMaskIndex, ivec2(i % 1024, i / 1024), 0);
    if (e.a < 0.5) return vec4(0.0);
    vec2 cell = floor(e.rg * 255.0 + 0.5);
    return textureLod(uMaskTex, (cell * 66.0 + 1.0 + vMaskUv - tile * 64.0) / 2112.0, 0.0);
}
// how much of this layer's material shows: its slot's share over the materials below it (and what isn't painted)
float maskCover(vec4 m) {
    int info = int(vMaskRegion.w + 0.5);
    int k = info % 4, bits = info / 4;
    vec4 sel = vec4(k == 0, k == 1, k == 2, k == 3);
    vec4 below = vec4((bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0, (bits & 8) != 0);
    float cum = dot(m, below) + max(0.0, 1.0 - (m.r + m.g + m.b + m.a));
    return cum > 1e-4 ? dot(m, sel) / cum : 0.0;
}
uniform sampler2D uLightmap;   // (baked shadows: red the sun's share, green the sky's)
uniform float uHasLightmap;
uniform vec4 uColor;
uniform vec4 uEmission;
uniform vec4 uHasMaps;         // normal, roughness, metallic, occlusion maps: there (1) or not
uniform vec4 uPbr;             // metallic, roughness, the normal map's strength, the occlusion's
uniform float uHasTex;
uniform float uFoliage;       // shaded as facing up from either side (Forma's baked grass: lit as its ground)
uniform float uBaseMix;        // -1: the picture times the colour; 0 .. 1: the colour mixed towards the picture (Forma's)
uniform float uHasEmission;
uniform float uCutout;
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
uniform vec3 uSun;
uniform float uFarCut;   // (detail: fading out before this far from the eye; 0 never)
uniform float uAlpha;
uniform float uFlipFacing;
uniform mat4 uLightPos[2];     // (eight lights, four to a matrix: a column each)
uniform mat4 uLightColor[2];
uniform mat4 uLightDir[2];     // (a spot's way, and the cosine of half its cone; a point: w < -1)
uniform float uLights;
uniform float uHue;            // the material's hue turned (0 .. 1 a whole turn)
uniform sampler2D uShadowMap;  // the sun's: how far from it the nearest thing is (0 .. 1)
uniform mat4 uShadowVP;
uniform float uShadowOn;
uniform float uExposure, uGamma, uFull, uFog, uSoft;
// Forma's surface: tiles varied (shifted, seed, colour, its patches' size in tiles); strands a tile; relief
uniform vec4 uVary;
uniform float uLayerDensity;
uniform float uRelief;
out vec4 fragColor;
struct Surface {
    vec3 albedo; float metallic; float roughness; vec3 normal; vec3 emission; float ao; float alpha;
    vec2 uv; vec3 worldPos; vec3 viewDir;
    float layer;     // (as Forma's) a layer over the surface: 0 .. 1 the top one; a thing on it: how high up
    float part;      // 0 the surface, 1 one of its layers (grass), 2 a thing strewn on it (a rock, a tuft)
    float seed;      // a thing's own random number
    float height;    // the surface's height here (stones' tops high, cracks low)
};
struct Vertex { vec3 position; vec3 normal; vec2 uv; float pinned; };   // (displace()'s: core/Material.h; it runs per vertex)
float srf_hash(vec2 p) { vec3 q = fract(vec3(p.xyx) * 0.1031); q += dot(q, q.yzx + 33.33); return fract((q.x + q.y) * q.z); }
vec2 srf_hash2(vec2 p) { return vec2(srf_hash(p), srf_hash(p + vec2(17.31, 5.17))); }
// a grass card's blades (Forma's Surface, part 3): s across it 0 .. 1, t up it 0 .. 1, its own seed. 1 on a blade
// (shade: that blade's own brightness), 0 between them
float srf_blades(float s, float t, float seed, out float shade) {
    float hit = 0.0;
    shade = 1.0;
    float px = fwidth(s) * 0.6;   // (a blade never thinner than about a pixel: far off they would vanish, not thin out)
    for (int k = 0; k < 36; ++k) {
        vec2 h = srf_hash2(vec2(float(k) * 1.618 + seed * 113.7, seed * 71.3 - float(k) * 0.37));
        float h3 = srf_hash(vec2(float(k) * 7.13 + seed * 29.1, 3.7));
        float top = 0.35 + 0.65 * h.y;
        if (t > top) continue;
        float q = t / top;
        float x = 0.04 + 0.92 * h.x + (h3 - 0.5) * 0.25 * q * q;   // its root, and bending over to one side
        float w = max(0.0075 * pow(1.0 - q, 0.6) + 0.001, px * (1.0 - q * 0.5));              // wide at its root, to a point
        if (abs(s - x) < w) { hit = 1.0; shade = mix(0.85, 1.3, h3) * mix(1.0, 0.85, step(0.5, fract(h.x * 7.0)) * (1.0 - abs(s - x) / w)); }
    }
    return hit;
}
float srf_noise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(srf_hash(i), srf_hash(i + vec2(1.0, 0.0)), f.x), mix(srf_hash(i + vec2(0.0, 1.0)), srf_hash(i + vec2(1.0, 1.0)), f.x), f.y);
}
// a picture of the material, its tiles shifted at random and blended (no repeating), as Forma draws it
vec4 mt_tex(sampler2D t, vec2 uv) {
    if (uVary.x < 0.5) return texture(t, uv);
    vec2 dx = dFdx(uv), dy = dFdy(uv);
    vec2 g = uv - 0.5, i = floor(g), f = smoothstep(0.2, 0.8, g - i);
    vec2 sd = vec2(uVary.y, uVary.y * 1.7);
    vec4 c00 = textureGrad(t, uv + srf_hash2(i + sd), dx, dy);
    vec4 c10 = textureGrad(t, uv + srf_hash2(i + vec2(1.0, 0.0) + sd), dx, dy);
    vec4 c01 = textureGrad(t, uv + srf_hash2(i + vec2(0.0, 1.0) + sd), dx, dy);
    vec4 c11 = textureGrad(t, uv + srf_hash2(i + vec2(1.0, 1.0) + sd), dx, dy);
    vec4 w = vec4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
    vec4 c = c00 * w.x + c10 * w.y + c01 * w.z + c11 * w.w;
    vec4 mean = textureLod(t, uv, 12.0);
    return clamp(mean + (c - mean) * mix(1.0, inversesqrt(dot(w, w)), 0.75), 0.0, 1.0);
}
)";
const char* MESH_FS_PLAIN = "void surface(inout Surface s) {}\n";
const char* MESH_FS_TAIL = R"(
vec3 hueTurn(vec3 c, float t) {   // (about the grey axis: brightness kept)
    if (t == 0.0) return c;
    float a = t * 6.2831853;
    const vec3 k = vec3(0.57735);
    float ca = cos(a);
    return c * ca + cross(k, c) * sin(a) + k * dot(k, c) * (1.0 - ca);
}
float sunShadow(vec3 p, vec3 n) {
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
vec3 aces(vec3 x) { return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0); }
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
    if (uMask > 0.5) {
        vec4 mt = maskTexel();
        if (uMaskColour > 0.5) base = vec4(mt.rgb, base.a * mt.a);
        else base.a *= maskCover(mt);
    }
    s.albedo = pow(max(base.rgb, vec3(0.0)), vec3(2.2));   // (linear light, as Forma's Surface: a shader's colours look the same in both)
    s.alpha = base.a * uAlpha * vPaint;
    s.metallic = uPbr.x * (uHasMaps.z > 0.5 ? mt_tex(_MetallicMap, vUv).r : 1.0);
    s.roughness = uPbr.y * (uHasMaps.y > 0.5 ? mt_tex(_RoughnessMap, vUv).r : 1.0);
    s.normal = normalize(gl_FrontFacing != (uFlipFacing > 0.5) ? vNormal : -vNormal);
    if (uHasMaps.x > 0.5) {   // the normal map, in a frame made from how the texture runs across the screen
        vec3 dp1 = dFdx(vWorld), dp2 = dFdy(vWorld);
        vec2 du1 = dFdx(vUv), du2 = dFdy(vUv);
        vec3 p2 = cross(dp2, s.normal), p1 = cross(s.normal, dp1);
        vec3 T = p2 * du1.x + p1 * du2.x, B = p2 * du1.y + p1 * du2.y;
        float k = max(dot(T, T), dot(B, B));
        if (k > 1e-20) {
            k = inversesqrt(k);
            vec3 t = mt_tex(_NormalMap, vUv).xyz * 2.0 - 1.0;
            t.xy *= uPbr.z;
            s.normal = normalize(T * k * t.x + B * k * t.y + s.normal * max(t.z, 1e-3));
        }
    }
    s.emission = uEmission.rgb;
    if (uHasEmission > 0.5) s.emission += hueTurn(texture(uEmissionTex, vUv).rgb, uHue);
    s.emission = pow(max(s.emission, vec3(0.0)), vec3(2.2));
    s.ao = uHasMaps.w > 0.5 ? mix(1.0, mt_tex(_OcclusionMap, vUv).r, uPbr.w) : 1.0;
    s.uv = vUv;
    s.worldPos = vWorld;
    s.viewDir = normalize(uEye - vWorld);
    s.layer = vSurf.x;
    s.part = vSurf.y;
    s.seed = vSurf.z;
    s.height = vSurf.w;
    if (uVary.z > 0.0)   // (colour varied in patches across the surface)
        s.albedo *= mix(1.0 - uVary.z * 0.45, 1.0 + uVary.z * 0.3, srf_noise(vUv / max(uVary.w, 1e-3)) * 0.65 + srf_noise(vUv / max(uVary.w, 1e-3) * 3.1) * 0.35);
    if (uRelief > 0.5 && s.part < 0.5) s.ao *= mix(0.5, 1.0, smoothstep(0.0, 0.55, s.height));   // (its cracks in shade)
    if (s.part > 1.5) s.albedo *= pow(max(vTint, vec3(0.0)), vec3(2.2));   // (a thing: tinted)
    bool layer = s.part > 0.5 && s.part < 1.5;
    if (layer) {   // the built-in grass (Forma's): a strand in each cell of a fine grid, tapering to its own height
        vec2 g = vUv * uLayerDensity;
        vec2 cell = mod(floor(g), uLayerDensity);
        vec2 f = fract(g) - 0.5 + (srf_hash2(cell + 3.7) - 0.5) * 0.5;
        float top = 0.45 + 0.55 * srf_hash(cell);
        float there = step(srf_hash(cell + 19.19), s.alpha);
        float r = 0.36 * pow(max(1.0 - s.layer / top, 0.0), 0.7) + 0.04;
        s.alpha = (s.layer <= top && length(f) < r) ? there : 0.0;
        s.ao *= mix(0.3, 1.0, s.layer);
        s.albedo *= mix(0.8, 1.15, srf_hash(cell + 7.1));
    }
    if (s.part > 2.5) {
        // a grass card: its blades, cut out of it; coloured as the ground where it stands, lighter to the tips, in
        // its own shade at the roots (in place of the ground's occlusion map), lit with the ground's normal
        float shade;
        if (srf_blades(s.height, s.layer, s.seed, shade) < 0.5) discard;
        s.albedo *= shade * mix(0.85, 1.1, s.layer);
        s.albedo = mix(s.albedo, s.albedo * vec3(1.15, 1.08, 0.7), s.layer * s.layer * 0.5);
        s.ao = mix(0.8, 1.0, s.layer);
        s.alpha = 1.0;
        s.normal = normalize(vNormal);
    }
    // a material's own shader sees Forma's coordinates (Z up), as in Forma and Materia: the same code, the same look
    s.worldPos = vec3(s.worldPos.x, -s.worldPos.z, s.worldPos.y);
    s.normal = vec3(s.normal.x, -s.normal.z, s.normal.y);
    s.viewDir = vec3(s.viewDir.x, -s.viewDir.z, s.viewDir.y);
    surface(s);
    s.worldPos = vec3(s.worldPos.x, s.worldPos.z, -s.worldPos.y);
    s.normal = vec3(s.normal.x, s.normal.z, -s.normal.y);
    s.viewDir = vec3(s.viewDir.x, s.viewDir.z, -s.viewDir.y);
    if (s.alpha < (uCutout > 0.5 || layer ? 0.5 : 0.02)) discard;
    if (layer) s.alpha = 1.0;
    if (uFoliage > 0.5) s.normal = vec3(0.0, 1.0, 0.0);
    vec3 v = s.viewDir;
    vec3 n = dot(s.normal, s.normal) > 1e-10 ? normalize(s.normal) : v;   // (no normal: lit as if facing the eye)
    vec3 albedo = max(s.albedo, vec3(0.0));   // (already linear)
    // the sun (softly wrapped round, as fur and skin take it), in shadow where something is between
    float sh = sunShadow(vWorld, n);
    float bakedSky = 1.0;
    if (uHasLightmap > 0.5) {   // (Forma's baked shadows: the sun's, with what moves still shadowing it now; the creases')
        vec2 lm = texture(uLightmap, vUv2).rg;
        sh = min(sh, lm.r);
        bakedSky = mix(0.25, 1.0, lm.g);
    }
    float ndl = dot(n, uSun);
    float wrap = clamp((ndl + 0.3) / 1.3, 0.0, 1.0);
    vec3 sunC = vec3(1.0, 0.93, 0.82) * 2.0;
    vec3 diffuse = sunC * wrap * mix(0.12, 1.0, sh);
    // the sky above and the ground's bounce; a cool fill from the other side; the sky's rim round the edges
    vec3 sky = mix(vec3(0.16, 0.14, 0.13), vec3(0.32, 0.40, 0.56), n.y * 0.5 + 0.5);
    diffuse += sky * s.ao * bakedSky;
    vec3 fillDir = normalize(vec3(-uSun.x, 0.35, -uSun.z));
    diffuse += vec3(0.22, 0.26, 0.34) * max(dot(n, fillDir), 0.0) * uFull;   // (simple lighting: no fill, rim nor highlights)
    float rim = pow(1.0 - max(dot(n, v), 0.0), 3.0) * uFull;
    // the level's (and avatars') lights: points, and spots with their cones
    for (int i = 0; i < 8; ++i) {
        if (float(i) >= uLights) break;
        vec4 lp = uLightPos[i / 4][i % 4], lc = uLightColor[i / 4][i % 4], ld = uLightDir[i / 4][i % 4];
        vec3 to = lp.xyz - vWorld;
        float dist = length(to), r = max(lp.w, 0.1);
        float fall = clamp(1.0 - pow(dist / r, 4.0), 0.0, 1.0) / (1.0 + dist * dist * 0.15);
        float cone = ld.w < -1.0 ? 1.0 : smoothstep(ld.w, mix(ld.w, 1.0, 0.25), dot(-to / max(dist, 1e-4), ld.xyz));
        diffuse += lc.rgb * lc.a * max(dot(n, to / max(dist, 1e-4)), 0.0) * fall * cone * 1.6;
    }
    vec3 h = normalize(uSun + v);
    float rough = clamp(s.roughness, 0.04, 1.0), metal = clamp(s.metallic, 0.0, 1.0);
    float gloss = mix(160.0, 4.0, sqrt(rough));
    float spec = pow(max(dot(n, h), 0.0), gloss) * (gloss + 8.0) / 25.0 * (1.0 - rough * 0.85) * mix(0.12, 0.6, metal) * mix(0.35, 1.0, uFull);
    vec3 specC = mix(vec3(1.0), albedo * 1.6, metal);   // (metal: its highlight its own colour; others white)
    // metal reflects the sky more than it scatters light, sharper the smoother it is
    vec3 env = sky * mix(0.0, 1.4, metal) * (1.0 - rough * 0.7) * s.ao * specC;
    vec3 emission = max(s.emission, vec3(0.0)) * 1.5;
    vec3 c = albedo * diffuse * s.ao * (1.0 - metal * 0.85) + sunC * specC * spec * sh * max(ndl, 0.0) + env + sky * rim * 0.35 * (0.4 + albedo) + emission;
    c = pow(aces(c * 0.75 * uExposure), vec3(1.0 / (2.2 * uGamma)));   // (to the screen: filmic, then back to its gamma)
    // a little haze far off
    float fog = (1.0 - exp(-length(uEye - vWorld) * 0.004)) * uFog;
    c = mix(c, vec3(0.62, 0.72, 0.86), fog);
    // grass and foliage (layers, cards, baked cut-outs) marked in the alpha (the post effects' ambient occlusion leaves
    // them out: thin blades in its depth would shimmer, dark patches coming and going as the view moves). Nothing
    // else is drawn with an alpha this low: blending leaves at least three quarters of what was there.
    bool foliage = (s.part > 0.5 && s.part < 1.5) || s.part > 2.5 || uFoliage > 0.5 || uCutout > 0.5;
    fragColor = vec4(c, foliage ? 0.0 : s.alpha);
}
)";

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
const char* SKY_FS = R"(#version 330 core
in vec2 vNdc;
uniform mat4 uInvViewProj;
uniform vec3 uSun;
uniform float uExposure, uGamma;
out vec4 fragColor;
void main() {
    vec4 a = uInvViewProj * vec4(vNdc, -1.0, 1.0), b = uInvViewProj * vec4(vNdc, 1.0, 1.0);
    vec3 d = normalize(b.xyz / b.w - a.xyz / a.w);
    float up = d.y;
    vec3 c = mix(vec3(0.62, 0.72, 0.86), vec3(0.22, 0.42, 0.78), clamp(up, 0.0, 1.0));
    c = mix(c, vec3(0.35, 0.36, 0.38), clamp(-up * 4.0, 0.0, 1.0));
    c += vec3(1.0, 0.9, 0.7) * pow(max(dot(d, uSun), 0.0), 600.0) * 2.0;
    fragColor = vec4(pow(c * uExposure, vec3(1.0 / uGamma)), 1.0);
}
)";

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
    vec2 uv = vClip.xy / vClip.w * 0.5 + 0.5;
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
uniform mat4 uViewProj;
uniform vec4 uClip;
uniform vec3 uEye;
out vec2 vUv;
out vec4 vColor;
void main() {   // a ribbon (or a dot) turned to face the eye
    vec3 toEye = uEye - aPos;
    toEye = length(toEye) > 1e-5 ? normalize(toEye) : vec3(0.0, 0.0, 1.0);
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
    vec3 p = aPos + (across * aCorner.x + along * aCorner.y) * aCorner.z + toEye * 0.0005;
    vUv = aCorner.xy;
    vColor = aColor;
    gl_ClipDistance[0] = dot(vec4(p, 1.0), uClip);
    gl_Position = uViewProj * vec4(p, 1.0);
}
)";
const char* STROKE_FS = R"(#version 330 core
in vec2 vUv;
in vec4 vColor;
out vec4 fragColor;
void main() {   // flat, the colour chosen; a dot round; the edges a touch darker, so a line over a line still shows
    float r = dot(vUv, vUv);
    if (r > 1.0) discard;
    fragColor = vec4(vColor.rgb * (1.0 - 0.18 * r * r), 1.0);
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

void setMat(GLuint p, const char* name, const mat4& m) { glUniformMatrix4fv(glGetUniformLocation(p, name), 1, GL_FALSE, m.m); }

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
int texMax = 8192, texAniso = 8;
}
void setTextureQuality(int maxSize, int anisotropy) { texMax = std::max(64, maxSize), texAniso = std::clamp(anisotropy, 1, 16); }

GLuint textureFromBytes(const std::vector<uint8_t>& file, bool repeat) {
    Image img;
    if (!decodePng(file, img) || img.w <= 0) return 0;
    while ((img.w > texMax || img.h > texMax) && img.w > 1 && img.h > 1) {   // (halved, each pixel the four it was)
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
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, img.w, img.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
    glGenerateMipmap(GL_TEXTURE_2D);
    if (texAniso > 1) {
        float most = 1;
        glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &most);
        glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, std::min(float(texAniso), most));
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
    skyProg_ = tryProgram(SKY_VS, SKY_FS);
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
    const std::string fs = std::string(MESH_FS_HEAD) + (surface.empty() ? MESH_FS_PLAIN : "#line 1\n" + surface + "\n") + MESH_FS_TAIL;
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
                programs_.erase(i);
                break;
            }
    }
    return programs_[surface] = p;
}

std::shared_ptr<GpuModel> Renderer::upload(Model&& m, std::shared_ptr<GpuModel> sharing) {
    auto g = std::make_shared<GpuModel>();
    if (sharing && sharing->textures.size() == m.materials.size()) {   // (its textures: the other's)
        g->textures = sharing->textures, g->emissionMaps = sharing->emissionMaps, g->pbrMaps = sharing->pbrMaps, g->lightmaps = sharing->lightmaps, g->ownsTextures = false;
        g->maskCover = sharing->maskCover, g->maskColor = sharing->maskColor, g->maskIndex = sharing->maskIndex;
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
        // its Texture Brush paint: the pages (no mipmaps: tiles lie side by side) and their index (exact texels)
        auto page = [&](const std::vector<uint8_t>& px, int w, int h, GLint filter) {
            GLuint t = 0;
            glGenTextures(1, &t);
            glBindTexture(GL_TEXTURE_2D, t);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            return t;
        };
        for (size_t k = 0; k < m.masks.cover.size(); ++k) {
            g->maskCover.push_back(page(m.masks.cover[k], forma::kMaskPageSize, forma::kMaskPageSize, GL_LINEAR));
            g->maskColor.push_back(page(m.masks.color[k], forma::kMaskPageSize, forma::kMaskPageSize, GL_LINEAR));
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
        gb.layer = b.layer, gb.lightmap = b.lightmap, gb.shell = b.shell, gb.farCut = b.farCut;
        if (b.maskPage >= 0 && b.maskVerts.size() == b.verts.size()) {   // (a Texture Brush layer: its mask data beside)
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
            gb.morphWidth = std::min(nv, 4096);
            const int rowsEach = (nv + gb.morphWidth - 1) / gb.morphWidth;
            gb.morphRows = rowsEach * int(b.morphs.size());
            std::vector<float> px(size_t(gb.morphWidth) * size_t(gb.morphRows) * 4, 0.0f);
            for (size_t k = 0; k < b.morphs.size(); ++k) {
                gb.morphRow[b.morphs[k].morph] = int(k) * rowsEach;
                for (int v = 0; v < nv; ++v) {
                    const size_t at = (size_t(k) * size_t(rowsEach) * size_t(gb.morphWidth) + size_t(v)) * 4;
                    std::copy(&b.morphs[k].delta[size_t(v) * 3], &b.morphs[k].delta[size_t(v) * 3] + 3, &px[at]);
                }
            }
            glGenTextures(1, &gb.morphTex);
            glBindTexture(GL_TEXTURE_2D, gb.morphTex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, gb.morphWidth, gb.morphRows, 0, GL_RGBA, GL_FLOAT, px.data());
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        }
        g->batches.push_back(gb);
        std::vector<ModelVertex>().swap(b.verts);   // (on the GPU now)
        std::vector<std::array<float, 6>>().swap(b.maskVerts);
        std::vector<uint32_t>().swap(b.indices);
        b.morphs.clear();
    }
    m.batches.clear();
    for (ModelMaterial& mt : m.materials) dropPictures(mt);
    std::vector<std::vector<uint8_t>>().swap(m.lightmaps);
    m.masks = forma::MaskAtlas();   // (on the GPU now)
    g->model = std::move(m);
    return g;
}

void Renderer::setLights(const std::vector<ModelLight>& lights) {
    lights_.clear();
    sun_ = normalize(vec3(0.35f, 0.85f, 0.4f));
    for (const ModelLight& l : lights)
        if (l.kind != ModelLight::Directional && lights_.size() < 8) lights_.push_back(l);
        else if (l.kind == ModelLight::Directional) sun_ = normalize(vec3(l.pos.x - l.target.x, l.pos.y - l.target.y, l.pos.z - l.target.z));
    levelLights_ = lights_;
}

void Renderer::addLights(const std::vector<ModelLight>& lights) {
    lights_ = levelLights_;
    for (const ModelLight& l : lights)   // (the nearest first would be better; there are rarely many)
        if (lights_.size() < 8 && l.kind != ModelLight::Directional) lights_.push_back(l);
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

void Renderer::beginScene(const View& v, float time) {
    if (shadowPass_) return;   // (drawing into the sun's shadow map: its view kept)
    v_ = v;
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
    setMat(skyProg_, "uInvViewProj", inverse(v_.proj * v_.view));
    glUniform3f(glGetUniformLocation(skyProg_, "uSun"), sun_.x, sun_.y, sun_.z);
    glUniform1f(glGetUniformLocation(skyProg_, "uExposure"), look.exposure);
    glUniform1f(glGetUniformLocation(skyProg_, "uGamma"), look.gamma);
    glBindVertexArray(emptyVao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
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
            glUniform1f(glGetUniformLocation(p, "uSkinned"), skinned ? 1.0f : 0.0f);
            glUniform4f(glGetUniformLocation(p, "uClip"), clip_[0], clip_[1], clip_[2], clipOn_ ? clip_[3] : 1.0f);
            glActiveTexture(GL_TEXTURE2);
            glBindTexture(GL_TEXTURE_2D, skinned ? boneTex_ : white_);
            glUniform1i(glGetUniformLocation(p, "uBoneTex"), 2);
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
            glUniform1f(glGetUniformLocation(p, "uMorphCount"), float(nm));
            glUniform1f(glGetUniformLocation(p, "uMorphWidth"), float(std::max(1, b.morphWidth)));
            glUniform1fv(glGetUniformLocation(p, "uMorphRow"), MAX_MORPHS_DRAWN, rows);
            glUniform1fv(glGetUniformLocation(p, "uMorphW"), MAX_MORPHS_DRAWN, ws);
            glActiveTexture(GL_TEXTURE3);
            glBindTexture(GL_TEXTURE_2D, b.morphTex ? b.morphTex : white_);
            glUniform1i(glGetUniformLocation(p, "uMorphTex"), 3);
            const float* c = m ? m->color : nullptr;
            glUniform4f(glGetUniformLocation(p, "uColor"), c ? c[0] : 0.9f, c ? c[1] : 0.9f, c ? c[2] : 0.9f, a);
            glUniform4f(glGetUniformLocation(p, "uEmission"), m ? m->emission[0] : 0, m ? m->emission[1] : 0, m ? m->emission[2] : 0, 0);
            glUniform1f(glGetUniformLocation(p, "uCutout"), m && m->cutout ? 1.0f : 0.0f);
            if (!shadowPass_) glUniform1f(glGetUniformLocation(p, "uFoliage"), m && m->foliage ? 1.0f : 0.0f);
            if (!shadowPass_) {
                glUniform1f(glGetUniformLocation(p, "uBaseMix"), m ? m->baseStrength : -1.0f);   // Forma's surface (as Forma's renderer sets it): tiles varied, strands a tile, relief
                const forma::SurfaceSpec none;
                const forma::SurfaceSpec& sp = m ? m->surface : none;
                const double tile = m ? std::max(1e-6, (double(m->texWorld[0]) + double(m->texWorld[1])) * 0.5) : 1.0;
                glUniform4f(glGetUniformLocation(p, "uVary"), sp.vary ? 1.0f : 0.0f, float(sp.varySeed % 9973u) * 0.6180339f + 0.37f, float(sp.varyTint),
                            float(sp.varyScale / tile));
                glUniform1f(glGetUniformLocation(p, "uLayerDensity"), float(std::max(1.0, std::round(sp.layerDensity * tile))));
                glUniform1f(glGetUniformLocation(p, "uRelief"), sp.hasRelief() ? 1.0f : 0.0f);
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
            glUniform1f(glGetUniformLocation(p, "uHue"),
                        st.hues && b.material >= 0 && size_t(b.material) < st.hues->size() ? (*st.hues)[size_t(b.material)] : 0.0f);
            const GLuint em = b.material >= 0 && b.material < int(g.emissionMaps.size()) ? g.emissionMaps[size_t(b.material)] : 0;
            glUniform1f(glGetUniformLocation(p, "uHasTex"), tex ? 1.0f : 0.0f);
            glUniform1f(glGetUniformLocation(p, "uHasEmission"), em ? 1.0f : 0.0f);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, tex ? tex : white_);
            glUniform1i(glGetUniformLocation(p, "_BaseMap"), 0);
            glActiveTexture(GL_TEXTURE4);
            glBindTexture(GL_TEXTURE_2D, em ? em : white_);
            glUniform1i(glGetUniformLocation(p, "uEmissionTex"), 4);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, white_);
            for (const char* name : {"_HeightMap", "_OpacityMap"}) glUniform1i(glGetUniformLocation(p, name), 1);
            glUniform1i(glGetUniformLocation(p, "_EmissionMap"), 4);   // (the material's emission map, or white)
            {   // its PBR maps (Forma's): units 6 .. 9, white where there is none
                const std::array<GLuint, 4> pm = b.material >= 0 && b.material < int(g.pbrMaps.size()) ? g.pbrMaps[size_t(b.material)] : std::array<GLuint, 4>{};
                const char* names[4] = {"_NormalMap", "_RoughnessMap", "_MetallicMap", "_OcclusionMap"};
                for (int k = 0; k < 4; ++k) {
                    glActiveTexture(GLenum(GL_TEXTURE6 + k));
                    glBindTexture(GL_TEXTURE_2D, pm[size_t(k)] ? pm[size_t(k)] : white_);
                    glUniform1i(glGetUniformLocation(p, names[k]), 6 + k);
                }
                const GLuint lmTex = b.lightmap >= 0 && b.lightmap < int(g.lightmaps.size()) ? g.lightmaps[size_t(b.lightmap)] : 0;
                glActiveTexture(GL_TEXTURE10);
                glBindTexture(GL_TEXTURE_2D, lmTex ? lmTex : white_);
                glUniform1i(glGetUniformLocation(p, "uLightmap"), 10);
                glUniform1f(glGetUniformLocation(p, "uHasLightmap"), lmTex ? 1.0f : 0.0f);
                // a Texture Brush layer: its mask page and the index, on units 11 and 12
                const bool masked = b.maskPage >= 0 && b.maskPage < int(g.maskCover.size()) && g.maskIndex;
                glActiveTexture(GL_TEXTURE11);
                glBindTexture(GL_TEXTURE_2D, masked ? (b.maskColour ? g.maskColor : g.maskCover)[size_t(b.maskPage)] : white_);
                glUniform1i(glGetUniformLocation(p, "uMaskTex"), 11);
                glActiveTexture(GL_TEXTURE12);
                glBindTexture(GL_TEXTURE_2D, masked ? g.maskIndex : white_);
                glUniform1i(glGetUniformLocation(p, "uMaskIndex"), 12);
                glUniform1f(glGetUniformLocation(p, "uMask"), masked ? 1.0f : 0.0f);
                glUniform1f(glGetUniformLocation(p, "uMaskColour"), masked && b.maskColour ? 1.0f : 0.0f);
                glUniform4f(glGetUniformLocation(p, "uHasMaps"), pm[0] ? 1.0f : 0.0f, pm[1] ? 1.0f : 0.0f, pm[2] ? 1.0f : 0.0f, pm[3] ? 1.0f : 0.0f);
                glUniform4f(glGetUniformLocation(p, "uPbr"), m ? m->metallic : 0.0f, m ? m->roughness : 0.7f, m ? m->normalStrength : 1.0f,
                            m ? m->occlusionStrength : 1.0f);
            }
            glUniform1f(glGetUniformLocation(p, "_Time"), time_);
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
            glUniform3f(glGetUniformLocation(p, "uEye"), v_.eye.x, v_.eye.y, v_.eye.z);
            glUniform3f(glGetUniformLocation(p, "uSun"), sun_.x, sun_.y, sun_.z);
            glUniform1f(glGetUniformLocation(p, "uAlpha"), st.alpha);
            glUniform1f(glGetUniformLocation(p, "uFarCut"), b.farCut);
            glUniform1f(glGetUniformLocation(p, "uFlipFacing"), v_.flipped ? 1.0f : 0.0f);
            float lp[32] = {}, lc[32] = {}, ld[32] = {};
            for (size_t i = 0; i < lights_.size(); ++i) {
                const ModelLight& l = lights_[i];
                lp[i * 4] = l.pos.x, lp[i * 4 + 1] = l.pos.y, lp[i * 4 + 2] = l.pos.z, lp[i * 4 + 3] = l.range;
                lc[i * 4] = l.color[0], lc[i * 4 + 1] = l.color[1], lc[i * 4 + 2] = l.color[2], lc[i * 4 + 3] = l.intensity;
                const vec3 d = normalize(vec3(l.target.x - l.pos.x, l.target.y - l.pos.y, l.target.z - l.pos.z) + vec3(0, 0, 1e-6f));
                ld[i * 4] = d.x, ld[i * 4 + 1] = d.y, ld[i * 4 + 2] = d.z;
                ld[i * 4 + 3] = l.kind == ModelLight::Spot ? std::cos(l.cone * 0.5f * 3.14159265f / 180) : -2.0f;
            }
            glUniformMatrix4fv(glGetUniformLocation(p, "uLightPos"), 2, GL_FALSE, lp);
            glUniformMatrix4fv(glGetUniformLocation(p, "uLightColor"), 2, GL_FALSE, lc);
            glUniformMatrix4fv(glGetUniformLocation(p, "uLightDir"), 2, GL_FALSE, ld);
            if (!shadowPass_) {
                bindShadow(p, 5);
                glUniform1f(glGetUniformLocation(p, "uExposure"), look.exposure);
                glUniform1f(glGetUniformLocation(p, "uGamma"), look.gamma);
                glUniform1f(glGetUniformLocation(p, "uFull"), look.full ? 1.0f : 0.0f);
                glUniform1f(glGetUniformLocation(p, "uFog"), look.fog ? 1.0f : 0.0f);
                glUniform1f(glGetUniformLocation(p, "uSoft"), look.soft ? 1.0f : 0.0f);
            }
            glUniform1f(glGetUniformLocation(p, "uLights"), float(lights_.size()));
            const bool blended = clear || b.layer;   // (a layer lies exactly on its surface: the depth test is LEQUAL)
            if (blended) {
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                glDepthMask(GL_FALSE);
            }
            glBindVertexArray(b.vao);
            glDrawElements(GL_TRIANGLES, b.count, GL_UNSIGNED_INT, nullptr);
            if (blended) glDisable(GL_BLEND), glDepthMask(GL_TRUE);
        }
    }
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

void Renderer::mirror(GLuint tex, const mat4& xf, Round rd) {
    if (shadowPass_) return;
    glUseProgram(mirrorProg_);
    glUniform4f(glGetUniformLocation(mirrorProg_, "uRound"), rd.w, rd.h, rd.r, float(rd.corners));
    setMat(mirrorProg_, "uViewProj", v_.proj * v_.view);
    setMat(mirrorProg_, "uModel", xf);
    glUniform1i(glGetUniformLocation(mirrorProg_, "uTex"), 0);
    glUniform1f(glGetUniformLocation(mirrorProg_, "uLive"), tex ? 1.0f : 0.0f);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex ? tex : white_);
    glBindVertexArray(quadVao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void Renderer::overlay(const std::vector<vec3>& tris, const float color[4]) {
    if (shadowPass_ || !overlayProg_ || tris.size() < 3) return;
    if (!overlayVao_) {
        glGenVertexArrays(1, &overlayVao_);
        glGenBuffers(1, &overlayVbo_);
        glBindVertexArray(overlayVao_);
        glBindBuffer(GL_ARRAY_BUFFER, overlayVbo_);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(vec3), nullptr);
        glBindVertexArray(0);
    }
    glBindBuffer(GL_ARRAY_BUFFER, overlayVbo_);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(tris.size() * sizeof(vec3)), tris.data(), GL_STREAM_DRAW);
    glUseProgram(overlayProg_);
    setMat(overlayProg_, "uViewProj", v_.proj * v_.view);
    glUniform4f(glGetUniformLocation(overlayProg_, "uColor"), color[0], color[1], color[2], color[3]);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBindVertexArray(overlayVao_);
    glDrawArrays(GL_TRIANGLES, 0, GLsizei(tris.size() / 3 * 3));
    glBindVertexArray(0);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
}

void Renderer::strokes(const std::vector<StrokeVertex>& verts, const std::vector<uint32_t>& tris, uint32_t revision, int slot) {
    if (shadowPass_ || !strokeProg_ || slot < 0 || slot > 1) return;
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
    glBindVertexArray(strokeVao_[slot]);
    glDrawElements(GL_TRIANGLES, strokeCount_[slot], GL_UNSIGNED_INT, nullptr);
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
