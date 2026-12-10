# Water (Forma's func_water)

A `func_water` instance is a **volume of water**: any closed shape (a box, a pond's basin, a tank hanging in the air).
Forma's Water brush makes one (its outline as the top, straight sides down under the deepest ground it fills, a
bottom); any component can be one by setting its class to `func_water` in Entity Properties.

In Spatia:

- **Swimming.** A player whose chest is inside the volume swims: Jump held swims up (to the surface, the head out of
  it), Crouch held swims down, moving while looking up or down goes that way (VR: the way the head looks; the right
  stick pulled back dives). Let go, one sinks slowly. One climbs out up a bank or a pool's wall, and falls out of a
  tank's bottom.
- **Under water.** While the eye is inside the volume, the world is drawn through the water's shader: its own, or
  Strata's underwater look (everything wavering, colours split, the water's murk tinted by its material's colour and
  darker the deeper one is, light falling through in rays, marine snow, darker edges).
- Files from before volumes (one flat face): the water is everything under that face.

## A shader of its own

Entity Properties > **Water** tab (shown for `func_water`): write a fragment shader, load a `.frag`, or start from
**Example**. It is stored in the entity (`"shader"` in the file, at most 64 KB). Spatia runs it only where the host
allows custom shaders and the player shows them; else, and if it does not compile (the error goes to the log), the
default look is used.

Write `void main()` and set `frag`. Given before it:

| name | what |
|---|---|
| `vUV` | the pixel, 0..1 |
| `frag` | the output colour (`vec4`) |
| `uScene` | the picture as drawn, its effects and all |
| `uDepth`, `uProj` | the depth and the projection |
| `uInvView` | view -> world |
| `uEye` | the eye in the world (metres, Y up) |
| `uTime` | seconds |
| `uSurface` | the height (world Y) of the water's surface over the eye; `1e6` where it has none |
| `uWaterColor` | the water material's colour |
| `uTexel`, `uAspect` | one pixel in uv; width / height |
| `viewPos(uv)` | what the pixel shows, in the view |
| `worldPos(uv)` | ... in the world |
| `sceneDistance(uv)` | how far it is from the eye (`1e4`: the sky) |
| `viewDir(uv)` | the way to it, in the world |

A shader that starts with its own `#version` gets none of these: it declares what it uses.

```glsl
void main() {
    vec2 uv = vUV + vec2(sin(vUV.y * 20.0 + uTime * 2.0), cos(vUV.x * 18.0 + uTime * 1.6)) * 0.004;
    vec3 col = texture(uScene, uv).rgb;
    float fog = 1.0 - exp(-sceneDistance(uv) * 0.15);
    frag = vec4(mix(col, vec3(0.05, 0.25, 0.12), fog), 1.0);
}
```
