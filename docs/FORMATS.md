# Dev1lroot Software: file formats

The formats Forma (the modeller), Materia (the material editor), Spatia (the VR platform), its Creator Companion, Lira (the DAW) and the
other tools share. This is the one declaration of them; each repository keeps a copy in `docs/FORMATS.md`.

| Format | What it is | Container | Status |
|---|---|---|---|
| `.forma` | a **body**: the physical shape alone | binary (version 4), or JSON | in use |
| `.materia` | a **material**: its settings, its pictures, its shaders (and the node graph they were made from) | zip | in use: what Materia saves |
| `.textura` | a **texture** | (planned) | reserved: any image file (PNG, JPEG) stands in |
| `.spina` | the **bones** of a body: skeletons and their weights | JSON | in use |
| `.scena` | a **scene**: a body with its materials and bones, its lights, cameras, spawn points, animation and baked shadows | zip | in use: what Forma saves |
| `.musica` | a **piece of music**: Lira's project, with its audio files and its plugins' states | zip | in use: what Lira saves (described in Lira's `docs/FORMAT.md`) |

All JSON is UTF-8. Coordinates are metres, Z up (`"units": "meter"`, `"up": "Z"`). Readers never trust a file: they
cap sizes, check every index, and refuse paths that climb out of a zip (`..`, absolute paths).

## `.forma`: a body

The shape alone: vertices, edges, faces (n-gons with holes), the components and where each is placed. Forma writes
version 4, the same body with its meshes binary (below); version 3 is all JSON, simple to write by hand or from a
script, and always read:

```json
{ "format": "Forma", "version": 3,
  "units": "meter", "up": "Z",
  "vertices": [[x, y, z], ...],
  "edges":    [{ "v": [a, b], "soft": true, "smooth": true, "hidden": false }, ...],
  "faces":    [{ "outer": [...], "holes": [[...]], "normal": [x, y, z],
                 "front": { "material": 0, "uv": {...}, "axis": [...] }, "back": {...} }, ...],
  "paint":    [[vertex, material, weight], [vertex, material, weight, scale], ...],
  "components": [{ "name": "...", "uid": "...", "vertices": ..., "edges": ..., "faces": ..., "states": [...] }],
  "instances":  [{ "component": 0, "parent": -1, "transform": [16 numbers], "hidden": false, "collision": false, "doubleSided": true }] }
```

- A face's `material` is a number: the scene's material of that number (a `.forma` alone has none: drawn white).
- `paint`: materials painted over the surface with the Material Brush, by vertex; surfaces (`surfaceOnly` materials)
  painted with the Surface Painter, at a density (`weight`) and a size (`scale`, times their own: 1 when left out).
- `collision: false`: a component only seen, walked through.
- `doubleSided: true`: a component whose faces are seen from behind too, and all inside it (Properties > Flags). Left out:
  only from their fronts.
- `baked: true`: a component Forma's Bake Materials made or remade (relief, strewn things, grass layers as faces). In
  a `.scena` its geometry is a `.forma` of its own (`"file": "parts/03-Landscape.forma"`): the body keeps its `name`,
  `uid`, `baked` and `file`; the part file holds the rest (`vertices`, `edges`, `faces`, `paint` ...). Readers put it
  back in place of `file`.
- A body has no materials, bones, lights, cameras, scripts, animation timeline or view: those are the scene's.

### Version 4: binary meshes

Written since December 2026, alone and inside a `.scena`: some ten times faster to open, and smaller. Little-endian:

```
89 'F' 'O' 'R' 'M' 'A' 0D 0A    u32 version (4)    u32 number of chunks
then each chunk:  char[4] what   u32 zero   u64 length   its bytes, then zeros up to a multiple of 8
  "JSON"   the body as above, without its geometry: where a mesh's "vertices", "edges", "faces", "paint" and "nextCurve"
           were (the body's own, and each component's), "mesh": n, the n-th MESH chunk; its faces' Material Brush paint
           as "masks": [[face, {...}], ...]
  "MESH"   one mesh
  (others: skip them)
```

A mesh chunk: 14 `u32`, then its columns, one after the other, nothing between them.

- The `u32`s: vertices `V`, edges `E`, faces `F`, holes `H`, corners `C` (of all loops), sides with a map `U`, axes
  `A`, bent maps `B`, their corners `BC` and loops `BL`, paint `P`, nextCurve, different maps `M`, zero.
- A column of `n` numbers has first the first byte of each, then the second byte of each, and so on (they compress
  well so). *int*: `i32`, each kept as its step from the one before (the first: from 0), zigzag (0, -1, 1, -2, 2 ... as 0, 1, 2,
  3, 4 ...) in a `u32`. *vec*: three columns of `f64`, all x, all y, all z.

| Columns, in this order | |
|---|---|
| vec `V` | the vertices |
| int `E`, int `E`, int `E`, u8 `E` | edges: from, to, curve (-1 none), flags: 1 soft, 2 smooth, 4 hidden |
| int `F`, int `F`, int `H`, int `C` | faces: outer loop's length, number of holes; each hole's length; every face's corners: outer loop, then its holes |
| vec `F`, u8 `F` | the faces' normals; flags: 1 hidden |
| (int `F`, u8 `F`) twice | fronts, then backs: material (-1 none), flags: 1 has a map, 2 shared, 4 projected, 8 has an axis, 16 a bent map, 32 (backs) the front's axis turned round |
| int `U`, vec `M`, vec `M`, vec `M` | for each side with a map (face by face, front then back) its map; the maps: origin, u, v |
| vec `A` | for each side with an axis, it |
| int `B`, int `B`, vec `BC`, f64 `BC`, f64 `BC`, int `BL` | bent maps: number of corners, of loops; corners' places, corrections u and v; loops' lengths |
| int `P`, int `P`, f32 `P`, f32 `P` | paint: vertex, material, weight, scale |

Animus' core/BodyFile reads and writes it. A reader checks the counts against the chunk's length before it makes room for
them, and every index after.

Older `.forma` files are still read:
- **version 1**: plain JSON holding everything (materials with base64 pictures, skeletons, lights ...);
- **version 2**: a zip, `model.json` (version 1's JSON, pictures as files beside it). It is now `.scena`;
- **version 3**: plain JSON, the body alone (above).

## `.materia`: a material

A zip:

```
material.json     its settings (below); its pictures and shaders named by their paths in this zip
textures/*.png    its pictures (any image files: see .textura)
shaders/*.glsl    its custom surface shader, if it has one
thumbnail.png     a ball made of it, nothing round it (see-through: ARGB, 512 px), for file managers' previews;
                  kept as it is (not compressed); nothing needs it
```

```json
{ "format": "Materia", "version": 1,
  "name": "Red Brick", "color": [r, g, b, a], "opacity": 1, "pbr": true,
  "texture": { "file": "textures/3f2a.jpg", "mime": "image/jpeg", "width": 0.9, "height": 0.6 },
  "maps": { "normal": { "strength": 1, "texture": {...} }, "roughness": {...}, "metallic": {...},
            "occlusion": {...}, "height": {...}, "emission": {...}, "opacity": {...} },
  "emission": [r, g, b, a], "baseStrength": 1, "blend": false, "cutout": false, "foliage": false, "surfaceOnly": false,
  "surface": { "relief":    { "amount": 0.06, "midlevel": 0.5, "detail": 0.12, "pattern": "map", "scale": 0.6, "seed": 5 },
               "layers":    { "count": 12, "height": 0.08, "density": 70 },
               "scatter":   [{ "shape": "rock", "density": 0.5, "size": [0.12, 0.5], "sink": 0.35, "clump": 0.4,
                               "clumpScale": 3, "seed": 11, "tint": [r, g, b] }],
               "props":     [{ "generator": "Tree Generator", "kind": "Conifer", "density": 4, "size": [0.75, 1.3],
                               "variants": 6, "seed": 3, "random": [false, false, true], "angle": [0, 0, 180],
                               "followGround": false, "collides": false },
                             { "component": "uid", "density": 2, "size": [0.8, 1.2], "seed": 5, ... }],
               "variation": { "tiles": true, "seed": 7, "tint": 0.35, "scale": 9 } },
  "shaderOn": true, "shaderFile": "shaders/a1b2.glsl", "shaderProps": { "name": [x, y, z, w] },
  "graph": { "nodes": [{ "id": 1, "type": "output", "x": 120, "y": 0, "values": [[r, g, b, a], ...], "options": {...} }, ...],
             "links": [[from node, its output, to node, its input], ...] } }
```

`width` and `height`: one tile's size in metres, for Forma's default projection.

`baseStrength`: 0 the colour alone, 1 the picture alone (the colour then only its average), between them mixed.
`cutout`: holes where the picture's alpha is under a half (baked grass layers).
`foliage`: shaded as facing straight up from either side, lit as the ground it grows on (baked grass cards).

`surface`: what the material makes of a face besides its look, the same in Forma, Materia and Spatia (Forma's
core/SurfaceGen: integer hashing, never the order things are drawn in, so every reader makes the same triangles):
- `relief`: the face cut into triangles of `detail` metres at most and moved along its normal by `amount` metres times
  (height − `midlevel`); the height from the material's Height map (`"pattern": "map"`) or a pattern (`noise`,
  `stones`, `ripples`) of `scale` metres. Edges to faces that don't move, and hard edges, stay put.
- `layers`: `count` copies of the surface up to `height` metres over it (the shader's `s.layer` 0 .. 1,
  `s.part` 1); without a shader of its own, grass: `density` strands a metre across.
- `scatter`: up to 8 kinds of things strewn over the face (`rock`, `pebble`, `tuft`, `grass`; `s.part` 2): `density` a
  square metre, `size` across in metres (`grass` and `tuft`: tall), `sink` the share below the surface, `clump` 0 even .. 1 in patches of `clumpScale`
  metres. Rocks and pebbles are walked on and into; grass, tufts and layers are only seen.
  `grass` is cards: upright quads at random turns (a tuft: three crossed), each drawn by the shader as some thirty
  cut-out blades (`s.part` 3, `s.height` across it, `s.layer` up it), coloured as the ground where it stands and lit
  with the ground's normal. Bake Materials makes them faces with a cut-out picture of their blades.
- `variation`: the picture's tiles shifted at random and blended (`tiles`: no repeating), its colour varied by
  `tint` in patches of `scale` metres.
- Painted on (the Material Brush), a material's surface counts by its weight: relief mixes, layers and things thin out.

- `props`: what the Surface Painter plants where the surface is painted (trees, bushes, boulders, crystals): a
  generator plugin's (Forma's Draw > Nature) `kind`, `density` a hundred square metres, `size` times its own, made in
  `variants` components every planted one shares; or a `component` of the model (by its uid) as it is. Each is
  turned about X, Y and Z (Z up), in that order: where `random`, by up to plus or minus `angle` degrees, else by exactly
  `angle` (a tree: random about Z only, so it stands up); `followGround` then stands it square to the slope;
  `collides`: walked on and into. Left out: random about Z, by up to 180; `collides` for the Rock Generator's. Once planted they are plain instances in the body (their
  components' `extra` keep `{"surfaceProp": "Tree Generator|Conifer|3001"}`, and each planted one's entity names the
  surface, `"targetname": "surface:Pine Forest"`, so painting again replants them):
  readers need nothing else, and ignore `props`.

`surfaceOnly`: only its surface, never a colour over the face: a **surface** (the Surface Painter's: grass, tall grass,
reeds, moss, pebbles, stones, forests), painted over the ground's own material, which keeps its texture and its own
surface (a surface's weight takes nothing from it). Bake Materials paints such a copy of a material
(`"Grass · surface"`) where the material was, for what it kept live: made again whenever the scene is opened.

The shader is a **surface shader**: GLSL 3.30 defining `void surface(inout Surface s)`, which sets the surface's fields
(`albedo`, `metallic`, `roughness`, `normal`, `emission`, `ao`, `alpha`, colours in linear light; `uv`, `worldPos`,
`viewDir` to read) and may sample the material's maps (`_BaseMap`, `_NormalMap`, `_MetallicMap`, `_RoughnessMap`,
`_OcclusionMap`, `_HeightMap`, `_EmissionMap`, `_OpacityMap`) and `_Time`. A `uniform float _Speed; // range(0, 10)
default(2)` (or `uniform vec3 _Tint; // color default(1, 1, 1)`) is a property: its value per material is in
`shaderProps`. Forma and Spatia both run it, in Forma's coordinates (Z up: the ground is `worldPos.xy`).

It may also define `void displace(inout Vertex v)`, run on each vertex (`position`, `normal` in the world, `uv`;
`pinned` 1 where the surface meets a wall or a hard edge) to move the surface: waves, a Height map
(`textureLod(_HeightMap, v.uv, 0.0)`). Faces with such a material are cut finely when loaded, as relief is, `_Detail`
metres apart (its property, if declared; else 0.25). Nothing more is saved: the cut is made again wherever it is opened.

`graph`: the node graph Materia made the shader from (Forma's core/MaterialGraph: the node types, and the compiler
from a graph to the shader). Only editors read it: whatever draws needs `shaderFile` alone, which is always written
with it. A shader edited by hand drops the graph. Readers check it as any file: unknown node types, links to nodes that
are not there and loops are dropped.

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
parts/*.forma         components' geometry kept apart (Bake Materials' baked components: see .forma's "baked")
thumbnail.png         a picture of it for file managers' previews: as Forma's view showed it when saved (512 px
                      its longer side), kept as it is (not compressed); Forma writes it, nothing needs it. A file
                      without one gets it when Forma opens it: added after the last entry, the others untouched
```

```json
{ "format": "Scena", "version": 2,
  "binaryBody": "body.forma",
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

- `binaryBody`: its body, a `.forma` of version 4. Scenes of version 1 name it `body` instead (a `.forma` of version 3, JSON);
  both are read. (Version 2's `body` is a text that is no file's name: programs from before it then say they can't
  open the scene, rather than show it empty.)
- `objects`: point, spot and directional lights, cameras, and **spawn points** (`"kind": "spawn"`: where players come
  into the world in Spatia, facing its `target`).
- `entities`: what an instance does (doors, buttons, actors, their scripts, physics), by the instance's number.
  `func_water` is water: its component is a closed volume (any shape), walked into (`collision: false`), swum in
  and seen under (Spatia: Jump held up, Crouch held down). A component of one flat face alone (older files) is water
  everywhere under that face. It has no script and doesn't move. Its own keys: `shader` (GLSL, at most 64 KB), how the
  world looks from inside it (none: Strata's underwater look; Spatia/docs/water.md); `waterColor`, `[r, g, b]` 0..1,
  the water's colour seen from inside (none: its material's), the shader's `uWaterColor`; `visibility`, how far one
  sees through it in metres (default 16), the shader's `uVisibility`.
  `func_mirror` is a mirror: its component's largest flat face reflects the world (and any other at least nine tenths
  as large: a pane's back), whatever its outline; at most 16 a level (Spatia, Forma's Game Mode and
  the games made with it; Forma's modelling views draw the material it has). It has no script and doesn't move.
  `func_detail` is detail (the Surface Painter plants its trees, bushes, rocks and crystals so): drawn only as near as
  its size makes worth it (Spatia: some 55 metres a metre of its height), fading out before; it is still walked on
  and into where it collides, has no script and doesn't move.
- `bake`: Forma's Bake Shadows. Each page a picture: red the share of the sun that reaches each texel, green the
  share of the sky. Each chart puts one face (of the loose geometry: instance -1, or of an instance under a
  top-level one) on a page: `u = (p - origin) . u`, `v = (p - origin) . v`, with `p` in the world.

Readers put a scene back together as one model: the body, each material's settings (its files with it), the bones,
the scene's own keys. Forma writes `.scena` when it saves; Spatia takes a `.scena` anywhere it takes a model (levels,
props, avatars, and inside `.world`, `.prop` and `.avatar` packages).

### Protected scenes

A `.scena` saved with a password is not a zip but one encrypted message holding the zip; it keeps its extension.
Nothing of it can be read without the password, its thumbnail neither, and any change to it is noticed. Little-endian:

```
 0  8   89 'S' 'C' 'X' 0D 0A 1A 0A
 8  4   u32 version (1)
12  4   u8 key derivation (1: scrypt), u8 log2 N, u8 r, u8 p      (Forma writes 17, 8, 1: 128 MB)
16  4   u8 cipher (1: AES-256-GCM), three zeros
20 16   salt
36 12   nonce, another every time it is saved
48  n   the zip, encrypted
 .. 16  the GCM tag; the 48 bytes before the zip are its additional data
```

The key is scrypt's 32 bytes from the password in UTF-8 (Unicode NFC) and the salt. Readers cap N, r and p before
using them. Only Forma reads protected scenes so far.

## Mass import

File > Import > Files… (Ctrl+I) and dropping files on the window take any number of files, and folders (the model
files in them, all the way down) at once:

- One file goes in as it always has: a scene is opened, an OBJ adds loose geometry, a 3D printing file a component,
  a plugin's format whatever the plugin reads, a `.materia` a material, a `.spina` bones, a picture a material.
- Several: each model file (`.scena`, `.forma`, `.gsketch`, `.obj`, `.3mf`, `.amf`, `.stl`, `.ply`, `.off`)
  becomes one component named after the file, standing on the ground, in a row along X to the right of what is
  already there; all of them are one undo step and end up selected. The unit of unitless print files is asked
  once for all of them. A plugin's format is read by its plugin, a step each. Materials, bones and pictures go
  in as they would alone. What could not be read is listed at the end.

## Spatia's packages

Spatia's own packages are zips too, made and checked by `spatia-pack` (`Spatia/docs/packaging.md`): `.avatar`
(`avatar.json`), `.prop` (`prop.json`), `.world` (`world.json`), each with its model (any format above, or FBX,
OBJ, glTF) and its files; `.character` (a player: name, key, avatar). A zip holding `scene.json` (or `model.json`)
and no such manifest is a scene, never a package.
