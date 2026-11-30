#version 330 core
in vec2 vUV;
out vec4 frag;
uniform sampler2D uLogo;
uniform vec2 uRes, uLogoSize;   // the screen, and the logo's size on it (pixels)
uniform float uTime, uLight, uGlitch;   // seconds; how lit it is (0..1); how badly it glitches (0..1)
float hash(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }
vec3 logo(vec2 uv) {   // the logo where uv (0..1 across it) falls, black outside it
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) return vec3(0.0);
    vec4 c = texture(uLogo, vec2(uv.x, 1.0 - uv.y));
    return c.rgb * c.a;
}
void main() {
    vec2 px = vUV * uRes;
    vec2 uv = (px - 0.5 * (uRes - uLogoSize)) / uLogoSize;
    float tick = floor(uTime * 24.0);   // the glitch jumps 24 times a second
    // torn bands: some rows of it pushed sideways, more and farther the worse it glitches
    float band = floor(vUV.y * 36.0 + hash(vec2(tick, 3.0)) * 4.0);
    float torn = step(1.0 - uGlitch * 0.55, hash(vec2(band, tick)));
    float shift = (hash(vec2(band, tick + 7.0)) - 0.5) * 0.25 * uGlitch * torn;
    shift += (hash(vec2(tick, 1.0)) - 0.5) * 0.02 * uGlitch;   // and the whole of it jolts a little
    vec2 at = uv + vec2(shift, 0.0);
    // its colours split apart
    float split = 0.006 + 0.03 * uGlitch * (0.5 + hash(vec2(tick, 9.0)));
    vec3 col = vec3(logo(at + vec2(split, 0.0)).r, logo(at).g, logo(at - vec2(split, 0.0)).b);
    // now and then a block of it goes missing, or doubles
    vec2 blockId = floor(vec2(uv.x * 12.0, uv.y * 6.0));
    if (hash(blockId + tick) > 1.0 - uGlitch * 0.12) col = logo(at + vec2(0.0, 0.18 * (hash(blockId + tick + 2.0) - 0.5)));
    col *= uLight;
    col *= 0.86 + 0.14 * sin(px.y * 3.14159);                           // scanlines
    col += (hash(px + fract(uTime * 13.0) * 97.0) - 0.5) * (0.04 + 0.12 * uGlitch) * (0.3 + uLight);   // noise
    col += vec3(0.0, 0.02, 0.03) * torn * uGlitch * uLight;             // (a cold tint in the tears)
    frag = vec4(max(col, 0.0), 1.0);
}
