# Dev1lroot Software: file formats

The formats Forma (the modeller), Spatia (the VR platform), its Creator Companion and the other tools share. This is
the one declaration of them; each repository keeps a copy in `docs/FORMATS.md`.

| Format | What it is | Container | Status |
|---|---|---|---|
| `.forma` | a **body**: the physical shape alone | JSON | in use |
| `.materia` | a **material**: its settings, its pictures, its shaders | zip | in use |
| `.textura` | a **texture** | (planned) | reserved: any image file (PNG, JPEG) stands in |
| `.spina` | the **bones** of a body: skeletons and their weights | JSON | in use |
| `.scena` | a **scene**: a body with its materials and bones, its lights, cameras, spawn points, animation and baked shadows | zip | in use: what Forma saves |

All JSON is UTF-8. Coordinates are metres, Z up (`"units": "meter"`, `"up": "Z"`). Readers never trust a file: they
cap sizes, check every index, and refuse paths that climb out of a zip (`..`, absolute paths).

## `.forma`: a body

The shape alone: vertices, edges, faces (n-gons with holes), the components and where each is placed.

```json
{ "format": "Forma", "version": 3,
  "units": "meter", "up": "Z",
  "vertices": [[x, y, z], ...],
  "edges":    [{ "v": [a, b], "soft": true, "smooth": true, "hidden": false }, ...],
  "faces":    [{ "outer": [...], "holes": [[...]], "normal": [x, y, z],
                 "front": { "material": 0, "uv": {...}, "axis": [...] }, "back": {...} }, ...],
  "paint":    [[vertex, material, weight], ...],
  "components": [{ "name": "...", "uid": "...", "vertices": ..., "edges": ..., "faces": ..., "states": [...] }],
  "instances":  [{ "component": 0, "parent": -1, "transform": [16 numbers], "hidden": false, "collision": false }] }
```

- A face's `material` is a number: the scene's material of that number (a `.forma` alone has none: drawn white).
- `paint`: materials painted over the surface with the Texture Brush, by vertex.
- `collision: false`: a component only seen, walked through.
- A body has no materials, bones, lights, cameras, scripts, animation timeline or view: those are the scene's.

Older `.forma` files are still read:
- **version 1**: plain JSON holding everything (materials with base64 pictures, skeletons, lights ...);
- **version 2**: a zip, `model.json` (version 1's JSON, pictures as files beside it). It is now `.scena`.

## `.materia`: a material

A zip:

```
material.json     its settings (below); its pictures and shaders named by their paths in this zip
textures/*.png    its pictures (any image files: see .textura)
shaders/*.glsl    its custom surface shader, if it has one
```

```json
{ "format": "Materia", "version": 1,
  "name": "Red Brick", "color": [r, g, b, a], "opacity": 1, "pbr": true,
  "texture": { "file": "textures/3f2a.jpg", "mime": "image/jpeg", "width": 0.9, "height": 0.6 },
  "maps": { "normal": { "strength": 1, "texture": {...} }, "roughness": {...}, "metallic": {...},
            "occlusion": {...}, "height": {...}, "emission": {...}, "opacity": {...} },
  "emission": [r, g, b, a], "baseStrength": 1, "blend": false,
  "shaderOn": true, "shaderFile": "shaders/a1b2.glsl", "shaderProps": { "name": [x, y, z, w] } }
```

`width` and `height`: one tile's size in metres, for Forma's default projection.

## `.textura`: a texture (planned)

Reserved for a texture format of its own (layers, tiling, its real size). Until then a texture is any image file
(PNG, JPEG) pinned as it is, inside a `.materia`'s `textures/`.

## `.spina`: bones

The bones of a body, for the same body (its vertex and instance numbers):

```json
{ "format": "Spina", "version": 1,
  "skeleton": { "bones": [...], "weights": [...] },
  "components": { "3": { "bones": [...], "weights": [...] } } }
```

`skeleton`: the body's own bones (what its loose geometry and instances follow); `components`: each component's
own rig, by the component's number. Bones are head, tail, roll, parent, physics (passive bones: tails, ears, hair);
weights tie vertices to bones.

## `.scena`: a scene

A zip, whole by itself:

```
scene.json            the scene: what is in it, and all that isn't body, material or bones
body.forma            its body
skeleton.spina        its bones (if it has any)
materials/*.materia   its materials, in their order (a face's material number is its place in this list)
lightmaps/*.png       its baked shadows (if baked)
```

```json
{ "format": "Scena", "version": 1,
  "body": "body.forma",
  "skeleton": "skeleton.spina",
  "materials": ["materials/00-Red Brick.materia", ...],
  "objects": [ lights, cameras, spawn points ],
  "entities": { "4": { "classname": "func_door", "targetname": "door", "script": "...", ... } },
  "timeline": {...},
  "avatar": {...},
  "bake": { "sun": [x, y, z], "texelsPerMeter": 8, "size": 2048,
            "pages": ["lightmaps/4cb971f5.png"], "charts": [[root, instance, face, page, origin xyz, u xyz, v xyz], ...] },
  "view": {...} }
```

- `objects`: point, spot and directional lights, cameras, and **spawn points** (`"kind": "spawn"`: where players come
  into the world in Spatia, facing its `target`).
- `entities`: what an instance does (doors, buttons, actors, their scripts, physics), by the instance's number.
- `bake`: Forma's Bake Shadows. Each page a picture: red the share of the sun that reaches each texel, green the
  share of the sky. Each chart puts one face (of the loose geometry: instance -1, or of an instance under a
  top-level one) on a page: `u = (p - origin) . u`, `v = (p - origin) . v`, with `p` in the world.

Readers put a scene back together as one model: the body, each material's settings (its files with it), the bones,
the scene's own keys. Forma writes `.scena` when it saves; Spatia takes a `.scena` anywhere it takes a model (levels,
props, avatars, and inside `.world`, `.prop` and `.avatar` packages).

## Spatia's packages

Spatia's own packages are zips too, made and checked by `spatia-pack` (`Spatia/docs/packaging.md`): `.avatar`
(`avatar.json`), `.prop` (`prop.json`), `.world` (`world.json`), each with its model (any format above, or FBX,
OBJ, glTF) and its files; `.character` (a player: name, key, avatar). A zip holding `scene.json` (or `model.json`)
and no such manifest is a scene, never a package.
