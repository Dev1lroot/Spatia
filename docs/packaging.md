# Packaging avatars, props and worlds

Spatia takes three kinds of package:

| | what it is | made from |
|---|---|---|
| **`.avatar`** | a zip: `avatar.json`, the model, its textures, its scripts | a folder with `avatar.json`, or a model alone |
| **`.prop`** | a zip: `prop.json` (its physics), the model, its textures, its scripts | a folder with `prop.json`, or a model alone |
| **`.world`** | a zip: `world.json`, the level (`.scena` or `.forma`), more models, textures, scripts | a folder with `world.json` |

They are ordinary zip files: any zip tool opens them. Make them with **`spatia-pack`**, though. It finds what the
model and the JSON name, puts them in, and checks everything:

- every JSON key and its type, and that what it names exists (materials, blend shapes, parts, bones);
- every texture: present, and readable as a picture;
- the model loads as the game loads it;
- every script compiles and is run for a few seconds (in a world, every entity is pressed once).

A package with an error is not written, and the game refuses it in its file browser.

```sh
spatia-pack avatar assets/avatars/sample -o sample.avatar   # a folder with avatar.json
spatia-pack avatar ~/Art/fox.fbx                            # a model alone (+ fox.json beside it, if any)
spatia-pack prop assets/props/buttonbox -o buttonbox.prop    # a folder with prop.json
spatia-pack world assets/worlds/test -o test.world
spatia-pack check sample.avatar test.world                  # check what is already made
spatia-pack list sample.avatar                              # what is in it
```

The exit status is 0 when all is well and 1 on errors (`--force` writes a package anyway). This makes it usable in
scripts and CI. The game's build packs every folder in `assets/avatars`, `assets/props/buttonbox` and `assets/worlds/test` this way, so a
broken one fails the build.

## Spatia Creator Companion

`spatia-creator` is the window between Forma and Spatia: save a model in Forma, drop it on the companion (or open
it with `spatia-creator model.forma`), and make it into an **avatar**, a **prop** or a **world**. Or open a package
already made (`.avatar`, `.prop`, `.world`) to change it, sign it or try it out.

- **The package (left).** Its model and where it came from. The model is read again when Forma saves it again, its
  manifest kept. The usual manifest fields are there: an avatar's scale; a prop's scale, mass, friction, bounce,
  gravity and who may pick it up; a world's spawn. **Edit … .json** opens the whole manifest (toggles, visemes,
  objects, scripts …) in your text editor, and it is read back when you save it there. Files can be added (a `.js`
  goes into `scripts/` and into the manifest's `"scripts"`) and taken out. **Double-click a `.scena` or `.forma`** in it (or
  select it and press **Open in Forma**) and, where Forma is installed, that very file opens in Forma; each time you
  save it there it is put back in the package (save the package to keep it). Forma is looked for beside the companion,
  on the PATH, in `~/.local/bin` (where Forma installs itself), or where `FORMA_PROGRAM` says. The check is the game's own, and you see
  what the game would say. Then **Save** (signed or not), **Into My Library**, or **Play in Spatia**.
- **Try it out (right, and the view).** An avatar stands, walks round or turns. Its mouth follows the microphone
  (its lipsync, sent nowhere), a demo of every viseme, or one viseme held. Every toggle, choice, slider, puppet,
  light and param of its `avatar.json` can be switched, and its scripts run. A prop is dropped or thrown by the
  host's own falling, and its buttons pressed with its scripts running. A world is shown with its spawn (green) and
  its entities pressed with its scripts running. The view turns with a drag, moves with a right-drag and zooms with
  the wheel.
- **Play in Spatia** starts the game with it as the character "Creator Test", so none of your own characters is
  changed. An avatar is worn, a world played singleplayer, a prop put in your props to place (Esc > Place).

## Signed packages

A package can be signed with one of your characters: the same Ed25519 key the character joins hosts with. Signing
writes `signature.json` into the zip: who signed it (the character's name and uuid), when, and a signature over
every other file's name and SHA-256. A file changed, added or taken out afterwards, or another name put on it,
breaks the signature. The check then calls it an error and the game refuses the package. An unsigned package is
fine. A signature proves who made this exact package; it doesn't make it safe, and every package is still checked.

```sh
spatia-pack sign fox.avatar ~/.local/share/spatia/characters/davy.character       # signs it (or -o another.avatar)
spatia-pack avatar ~/Art/fox.fbx --sign me.character                              # made and signed
spatia-pack check fox.avatar                                                      # "signed by Davy (uuid, date)"
```

In the companion, pick the character under **Sign as** (or any `.character` file) and save. A `.character` file
holds that character's private key: sign with it, but never share it.

## In the game

In the game, the avatar browser, the world browser and Place each have **Import**: it opens the system's file dialog
(or the game's own file browser) and copies what is picked into your library (`~/.local/share/spatia/avatars`,
`worlds`, `props`). A model that isn't a package yet is packed as spatia-pack would. Picking an `.avatar`, a `.prop`
or a `.world` in the game's file browser shows the same check.

## An avatar

A folder like this:

```
fox/
  avatar.json
  fox.fbx
  body.png  eye.png  eye_glow.png
  wag.js
```

`avatar.json`:

```json
{
  "name": "Fox",
  "author": "Dev1lroot",
  "model": "fox.fbx",
  "scale": 0.19,
  "materials": { "Body": { "texture": "body.png" }, "Eye Left": { "texture": "eye.png", "emission": "eye_glow.png" } },
  "visemes": { "aa": "vrc.v_aa", "oh": "vrc.v_oh" },
  "blink": "vrc.blink",
  "physics": { "Tail": { "stiffness": 0.25, "damping": 0.2, "gravity": 0.35, "chain": true } },
  "toggles": [ { "name": "Long tail", "group": "Tail", "parts": ["LongTail"], "default": true } ],
  "sliders": [ { "name": "Cheeks", "shape": "Cheeks Puff" } ],
  "scripts": [ "wag.js" ]
}
```

| key | what |
|---|---|
| `model` | **required**: the model file (`.scena` `.forma` `.fbx` `.obj` `.gltf` `.glb`) |
| `name`, `author`, `description` | shown in the game |
| `scale`, `rotate` | as Unity's import settings: `0.19` for a model made five times too big; `[x, y, z]` degrees |
| `materials` | by the model's material names: `texture`, `emission` (files), `color` `[r,g,b,a]`, `cutout`, `blend` |
| `visemes` | the 15 visemes (`sil PP FF TH DD kk CH SS nn RR aa E ih oh ou`) to blend shapes; those left out are found by their usual names (`vrc.v_aa`, `v_aa`, `viseme_aa` ...) |
| `blink` | the blend shape that closes the eyes |
| `bones` | `{ "the model's bone": "Head" }` for bones not named in a way Spatia knows |
| `physics` | passive bones: `stiffness`, `damping` (0..1), `gravity` (-1..1); `chain`: every bone under it too |
| `toggles` | the avatar's menu: `name`, `group` (one at a time), `parts` (meshes shown while on), `shapes` (`{ "blend shape": weight }`), `default` |
| `sliders` | `name`, `shape` (a blend shape), `default` |
| `scripts` | JavaScript files (see [avatars.md](avatars.md): `avatar.turn`, `avatar.shape` ...) |

**Where files are found.** Textures are looked for beside the folder's files, in a `textures` or `Textures`
folder, and up to a couple of folders around the model. That covers a Unity project's `Raw FBX/` next to
`Textures/`. The textures the model names itself are found the same way. If the model names a texture that isn't
there (from where it was made, `C:\Art\...`), give that material its texture in `avatar.json`; the warning then
says so.

In the package, textures go under `textures/`, scripts under `scripts/`, and `avatar.json` is rewritten to name them
there.

## A prop

Any model can be placed as it is. A `.prop` is a model that knows what it is: how heavy, whether it falls, and what
it does. Its folder:

```
buttonbox/
  prop.json
  buttonbox.forma          made in Forma: a box, a button on it (func_button), a flag (func_door)
  box.js                   its own script
```

`prop.json`:

```json
{
  "name": "Button box",
  "model": "buttonbox.forma",
  "physics": { "mass": 2, "friction": 0.6, "bounce": 0.3 },
  "scripts": ["box.js"]
}
```

| key | what |
|---|---|
| `model` | **required**: the model (`.forma` for one with buttons and moving parts; any format otherwise) |
| `name`, `author`, `description` | shown in the game |
| `scale`, `rotate`, `materials` | as in `avatar.json` |
| `physics` | `mass` (kg, 0.01 .. 10000), `friction` and `bounce` (0 .. 1), `gravity` (true unless it says false), `collision` (false unless it says true: without gravity, fixed and solid: props land on it, players walk against it). With physics, the host's physics moves it: it falls when let go, at the speed it was thrown (a heavy one less far), rolls, slides and bounces off the level and other props, and in water floats or sinks by its mass against its size. Its shape: a sphere if round, a box if boxy, else the hull round its points (a fixed one: its triangles). Without, it stays where it is put. The phys wand can change these in the game. |
| `grab` | `false`: only its owner (or the host) moves it |
| `camera` | `true`: a camera. Whoever holds it takes photos and recordings through its lens: from its box's front middle (its -Z side; the game's own at 4 cm up, 6.5 cm ahead), looking along -Z, 60° up and down; its viewfinder drawn on its back |
| `pen` | `true`: a 3D pen. Whoever holds it draws lines in the air with its tip (its -Z end: the game's own 7.5 cm ahead of its middle) and rubs them out with its back (+Z, 7.5 cm behind) |
| `wand` | `true`: a phys wand. Whoever holds it (and is allowed it) gives what its tip points at (its -Z end: the game's own 16 cm ahead of its middle) the physics in its window |
| `magnet` | `true`: a Magnet. Whoever holds it (and is allowed it) draws what its -Z end points at to them, from up to 15 m (its beam leaves it 13 cm ahead of its middle) |
| `mop` | `true`: a Mop. Whoever holds it takes away what its -Z end points at (up to 6 m), if it is theirs; the host's player, anyone's |
| `scripts` | scripts run by the host beside its entities, as a world's (below): `on`, `find`, `after`, `every`, `log` |

**Its moving parts are Forma's.** A `.forma` prop's entities work exactly as a world's: a `func_button` on it is
pressed with E (or the VR trigger), and a `func_door` or `func_actor` plays its states. The host runs them, so
everyone sees the same. The button box's button triggers `flag` (its pole and its pennant: two entities named
alike), which goes up, then down again. Make a Forma prop at its real size, in metres, standing on the ground.

The host's admin can turn props' scripts off (Admin > Props' scripts run); the props then stay as they are.

## A world

```
test/
  world.json
  world.forma              the level: made in Forma, its doors, buttons and actors with their scripts
  meshes/pillar.forma      more models to place
  scripts/world.js         the world's own script
```

`world.json`:

```json
{
  "name": "Test world",
  "level": "world.forma",
  "spawn": [0, -4, 0],
  "objects": [ { "model": "meshes/pillar.forma", "position": [-2.5, -2, 0], "turn": 0, "scale": 1 } ],
  "scripts": [ "scripts/world.js" ]
}
```

| key | what |
|---|---|
| `level` | **required**: the `.scena` (or `.forma`) the world is |
| `name`, `author`, `description` | shown in the game |
| `spawn` | where players start: `[x, y, z]` in Forma's coordinates (metres, Z up). Without it, the level's **spawn points** (placed in Forma: Draw → Spawn Point) are used, one at random for each player, facing the way each points; without those, the middle |
| `objects` | more models (any format) placed in it: `model`, `position` `[x, y, z]` (Forma's), `turn` (degrees about up), `scale` |
| `scripts` | world scripts (below) |
| `rules` | the **game rules** it is made for (below); its host is shown them and confirms or corrects them |
| `screens` | screens put up with the world, for everyone: `position`, `turn` (degrees about up), `tip` (degrees back), `kind` (`"browser"` or `"mirror"`), `width` and `height` (metres), `url` (a browser's: `https://...`), `locked` (only the host uses it) |
| `pens` | 3D pens laid out in it: `position`, `turn`, `tip` |
| `menus` | parts that open a window for whoever presses them, by their name (targetname) in Forma: `"avatars"`, `"play"` (Host and Play), `"settings"` or `"players"`. A part must be one that can be pressed: `{"Closet": "avatars", "Door": "play"}` |
| `preview` | its picture in the world browser: a PNG or JPEG in the package, 4 MB at most (the middle square is shown). Without one the game draws it once, from where players start. An `avatar.json` and a `prop.json` may have one too; the Creator Companion sets it under **Choose its picture** |

```json
"rules": { "note": "Hide and seek: no peeking", "magnet": false, "physWand": false, "maxProps": 0,
           "minAvatarCm": 140, "maxAvatarCm": 200 }
```

Leave out what your game doesn't care about. On or off (`true`, `false`): `interact` (off: players only walk), `props`,
`magnet`, `physWand`, `pens`, `editor`, `mirrors`, `browsers`, `screens` (put up for everyone), `customAvatars`,
`avatarScripts`. Numbers: `maxProps` (each player's, 0 to 1000), `minAvatarCm`, `maxAvatarCm` (10 to 2000), `maxPlayers` (1 to
256). `note`: why, up to 500 letters. The Creator Companion sets them under **Game rules**. A rule it doesn't know, or
a wrong value, is an error.

A level is what Forma saves, a `.scena` (a zip of its scene, body, bones, materials and lightmaps: see
[FORMATS.md](FORMATS.md)); the older `.forma` (plain JSON, or the zip of format 2) is read too. Spatia goes by what a
file holds, so a package's model may keep a `.forma` name with a scene in it (the Creator puts Forma's saves back
under the name they had). A level baked in Forma (Tools → Bake Shadows, or `forma --bake`) brings
its baked shadows: the static world's shadows and creases come from them (soft, and free each frame), lit by the sun
they were baked for; what moves (players, props, doors) still casts the live shadow. The Lobby comes baked.

What a world's level is made of comes as Forma shows it: its PBR materials (normal, roughness, metallic and occlusion
maps), smooth shading across soft and smooth edges, and textures painted with the Material Brush (each a layer over the
surface). Players walk on floors and are stopped by walls (sliding along them); a component whose **Collides** is off
in Forma is only seen, walked through.

The game comes with `assets/worlds/lobby` (the Lobby: the default world for a new instance) and `assets/worlds/test`.

In a world, paths are kept as they are in the folder (`meshes/pillar.forma`). A model's textures go under `textures/`.

### Forma's scripting, in the game

The level's entities are Forma's own: a component made an entity in Forma's Properties, with states recorded (F5).
These are `func_door`, `func_button` and `func_actor`. They run their scripts in the game exactly as in Forma's Game
Mode, with Forma's own animator and Forma's default script for an entity without one:
- `self.tween`, `self.play`, `self.fire`;
- `on("use" | "touch" | "trigger" | "start" | "tick")`;
- `after`, `every`, `find`.

`Forma/src/io/EntityScript.h` describes it all.

How it runs in the game:
- **The host runs the scripts**, so the world is one for everyone. Players' presses (E, or a VR trigger) and the
  entities they walk into go to the host. Where each entity is goes back to every player.
- **What can be pressed.** As in Hammer, a door or actor that another entity targets takes no "use" from a player,
  only "trigger". The test world's door opens from its button, not by hand.
- **Lifts.** A moving part that faces up carries you.
- **Physics entities** (Forma's "physics" option) stay where they are for now.

**World scripts** (`world.json` "scripts") run beside the entities:

```js
on("start", function () { log("hello"); });
on("tick", function (dt) { ... });
find("door").forEach(function (d) { d.on("trigger", function () { log("the door opens"); }); });
every(20, function () { log(game.time); });
```

They have `on`, `find` (by name, from anywhere: `"hall/door"` for one inside a component named hall), `after`,
`every`, `cancel`, `log` and `game.time`. Every entity also has `entity.on(event, fn)`.

Scripts run sandboxed:
- the language alone: no files, no network;
- 50 ms a call at most.

What goes wrong in them is printed on the host's console (`script error: ...`).

### Home, the Classroom and the Theater

`tools/make_rooms.py` writes them (`python3 tools/make_rooms.py assets/worlds`, nothing else needed). `assets/worlds/home` is
where every player starts: its closet and door open windows (`menus`), its mirror is a `screens` entry. `assets/worlds/classroom` has a blackboard with
pens on its tray, for painting before others; `assets/worlds/theater` a stage with an 8 m browser screen (its `screens`
entry), for whatever the host or a player puts on it. All open in Forma like any other.

### The test world and the button box

`assets/worlds/test` was made with Forma's kernel: `tools/make_test_world.cpp` (how to build it is at its top). It
has a room with a door that slides aside when the red button is pressed, a lift going up and down by itself, two
pillars placed by `world.json`, and a world script that talks about it. Its `.forma` opens in Forma like any other.
The same tool writes the button box's model (`assets/props/buttonbox/buttonbox.forma`).

## A world's own mirrors

In Forma, set a component's class to `func_mirror` (Entity Properties): its largest flat face reflects the world, and so
does any other nearly as large (a pane's back). Any outline does; a level has at most 16, and the 3 that look biggest
are drawn at once. It has no window round it and nobody can move or close it. A `"kind": "mirror"` in world.json's
`screens` is still a mirror in a window, as players put up. Forma's Game Mode
and the games made with it reflect too; its modelling views show the material you gave it, so give it a shiny one:
Spatia shows that too where the mirror is too far off to be drawn.
