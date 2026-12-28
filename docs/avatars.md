# Avatars, levels and props

## Any format

Spatia reads Forma's `.scena` and `.forma` ([FORMATS.md](FORMATS.md)), FBX, OBJ, glTF and GLB.

- **Packing.** When you choose a model, the game packs it with what it names: its textures (found beside it, or in
  a `Textures` folder near it), an OBJ's `.mtl`, a glTF's `.bin`, and its `avatar.json` (`<model>.json` or
  `avatar.json` beside it). Your character keeps that package, and the host is sent it as it is.
- **Facing and orientation.** An avatar made facing +Z (Unity's way) is turned round. One lying down (a Z-up export
  that says it is Y-up) is stood up.

How to make an `.avatar` (and check it): [packaging.md](packaging.md).

## avatar.json

```json
{
  "scale": 0.19,                                   // as Unity's import scale
  "rotate": [0, 0, 0],
  "materials": { "Body": { "texture": "body.png", "emission": "glow.png", "cutout": false, "doubleSided": false } },
  "visemes": { "aa": "vrc.v_aa", "oh": "vrc.v_oh" },   // (found by name when left out)
  "blink": "vrc.blink",
  "bones": { "Bip001 Head": "Head" },                // humanoid names for bones not named so
  "physics": { "Tail": { "stiffness": 0.25, "damping": 0.2, "gravity": 0.35, "chain": true } },
  "toggles": [ { "name": "Long tail", "group": "Tail", "parts": ["LongTail"], "default": true },
               { "name": "Smile", "shapes": { "MOUTH Smile": 1 } } ],
  "sliders": [ { "name": "Cheeks", "shape": "Cheeks Puff" } ],
  "scripts": [ "wag.js" ]
}
```

- **Toggles** show and hide parts (the model's meshes, by name) and set blend shapes. Toggles in a group are
  exclusive: one at a time. **Sliders** set a blend shape.
- **Physics** makes a bone (and, with `chain`, every bone under it) swing after its parent.

## Scripts

Scripts are JavaScript, run by QuickJS on every player's machine, sandboxed:
- the language alone: no files, no network;
- 8 MB of memory, and 2 ms a frame;
- a script that throws or runs too long three times is stopped.

The host and each player can turn avatar scripts off. A script defines `update()` and uses the global `avatar`:

| | |
|---|---|
| `avatar.turn(bone, x, y, z, degrees)` | turn a bone about an axis in its own frame (this frame) |
| `avatar.shape(name, weight)` | set a blend shape (this frame) |
| `avatar.toggle(name)`, `avatar.slider(name)`, `avatar.choice(name)` | the avatar's menu as its player set it (a choice: its option's name) |
| `avatar.param(name)` | one of its own values (`"params"`, 0 .. 1: set by the local API, [api.md](api.md)) |
| `avatar.time`, `avatar.dt`, `avatar.speaking`, `avatar.speed`, `avatar.vr` | what is going on |

`assets/avatars/sample/nod.js` nods the sample avatar's head while its player talks.

# From Forma

Everything in Spatia is a Forma model (`.forma`). Spatia reads it as Forma saves it, without Forma:
`src/common/forma_model.cpp`.

## The menu, as VRChat's

What an avatar's menu does (Menu > Avatar > Its menu; Q or the right controller's lower button for the quick panel:
emotions, poses, toggles) is all in avatar.json, everyone sees it as its player sets it, and the character keeps it
between games:

- **toggles**: switches. `"expression": true` puts one in the quick panel's emotions (1 .. 9 switch the first nine);
  the rest are in its toggles. `"icon": "icons/blep.png"` gives its tile a picture of its own (a PNG or JPEG in the
  package, square, under 1 MB); without one the game draws a face (by the emotion's name: happy, sad, angry, wink,
  blep ...) or a switch;
- **choices**: one of several (a tail, a collar, a design): each option shows or hides parts, sets shapes, swaps a
  material's picture (`"textures": { "Shirt": "shirts/stripes.jpg" }`: loaded only when chosen), turns bones;
- **puppets**: a 2D pad, as VRChat's two- and four-axis puppets: `right`, `left`, `up`, `down`, each an effect, set
  by how far the pad leans its way (bones too: `"bones": { "Ear.L": [x, y, z] }`, degrees in the bone's own frame);
- **sliders**: a blend shape (`"shape"`), or a hue shift of materials (`"hue": ["Body"]`);
- **attachments**: models worn that aren't in the avatar (a hat, a badge): `model`, `bone`, `offset` (metres, in
  the avatar's own frame, -Z ahead), `rotate`, `scale`, `"center": true`, their `materials`. Each is a part, switched
  by name;
- **shapes**: its blend shapes' weights at rest, as a Unity prefab's renderer has them (a `Blush` shape at 1 that
  hides a blush, and a Blush emotion that takes it down, -1, to show it);
- **lights**: on a bone (a spot with `cone`, else a point), switched by effects' `"lights"` (a headlamp);
- **params**: values of the avatar's own, not in its menu (as VRChat's expression parameters):
  `"params": [ { "name": "wave", "default": 0 } ]`, 0 .. 1 each. Its scripts read them (`avatar.param("wave")`), the
  local API sets them ([api.md](api.md)), and everyone sees them as its player has them.

`spatia-pack info model-or-package [bone]` lists what can be named: parts (with where each is), materials, shapes,
bones. A VRChat avatar's Unity project (its FX layers and expressions menu) maps onto all of it.

## Bones and how they are wired

An avatar can be anything from a head alone to a full humanoid rig. Spatia finds the bones it drives by their
**humanoid names**, whatever the rig calls them, and drives what it finds: the more of the body there is, the more of
it moves. Nothing is required; an avatar with no bones at all is simply placed where its player stands.

### What each bone does

| Humanoid bone | Driven by | Needed for |
|---|---|---|
| `Hips` | down (and along) as far as the head is from where it stands: crouching, leaning; a bob while walking | crouching, walking |
| `Spine`, `Chest`, `UpperChest`, `Neck` | follow the hips (not driven on their own) | |
| `Head` | turned as the headset (or the mouse) looks; without a `Neck`, also placed at the eyes | looking about |
| `LeftEye`, `RightEye` | where the eyes are: the headset's eyes are put between them (else at the head bone's middle) | seeing from the right place |
| `Jaw` | (recognised; the mouth moves by visemes, blend shapes: see `visemes`) | |
| `LeftShoulder`, `RightShoulder` | follow the chest | |
| `LeftUpperArm`, `LeftLowerArm` (and right) | two-bone IK: the arm reaches the controller, the elbow down and out | arms reaching |
| `LeftHand`, `RightHand` | placed and turned as the controller is (its palm on it) | hands |
| `LeftUpperLeg`, `LeftLowerLeg`, `LeftFoot` (and right) | two-bone IK: the feet stay planted while crouching, and step while walking; the knee bends forward | legs, walking |
| `LeftToes`, `RightToes` | follow the feet | |
| fingers: `LeftThumbProximal` .. `LeftLittleDistal` (5 fingers x 3 segments, each side) | where the runtime tracks fingers (below): each joint bent as the player's is, each finger spread at its base; else curled by the controller: the trigger the index, the grip the others (the thumb a little) | fingers |

**Finger tracking.** Where the OpenXR runtime tracks fingers (`XR_EXT_hand_tracking`: a Quest's or Pico's hand tracking
through SteamVR, Steam Link, Quest Link or Virtual Desktop; Index controllers' finger sensing; Monado and WiVRn), each
finger's three joints bend as the player's do and each finger spreads, and everyone sees it. With no controller in a
hand, that hand is the controller: it points where the hand points, a pinch (thumb and index together) is the trigger
and a fist the grip. The finger bones need all three segments of a finger to show it fully; a rig with fewer simply
shows fewer joints.

What makes a **full body** (arms that reach and legs that walk): `Hips`, both upper and lower arms and hands, and both
upper legs, lower legs and feet. Walking needs all six leg bones and `Hips`; without them the avatar glides.

The three kinds an avatar can be:

1. **A head and hands** (Forma's way: bones `head`, `hand.L`, `hand.R`, each moving a component rigidly): the head
   where the headset is, each hand where its controller is.
2. **A humanoid rig** (FBX, glTF; Unity / VRChat, Mixamo, Blender's Rigify, VRoid, Valve's ...): all of the above.
3. **Anything else** (a creature, an object): whatever of the names it has; the rest follows its parents. Name its
   bones in `avatar.json` `"bones"` to wire them (below).

### How bones are recognised

A bone's name is matched after:

- **Prefixes taken off**: `mixamorig:`, `mixamorig_`, `Armature|`, `armature_`, `Bip01 `, `Bip001 `, `DEF-`, `def_`,
  `J_Bip_`, `ValveBiped.Bip01_`;
- **case, spaces, `_`, `.` and `-` ignored**;
- **its side** from `.L` / `.R`, `_L` / `_R`, ` L` / ` R`, `-L` / `-R`, `L_` / `R_` at the start, or `Left` / `Right`
  anywhere (`LeftHand`, `Hand_Left`, `hand.L`, `L_Hand` are all the left hand).

Then by these names (any of them):

| Humanoid | Names |
|---|---|
| Hips | `Hips`, `Pelvis`, `Hip` |
| Spine, Chest, UpperChest | `Spine`; `Chest`, `Spine1`; `UpperChest`, `Spine2` |
| Neck, Head, Jaw | `Neck`, `Head`, `Jaw` |
| Eye | `Eye` (with a side) |
| Shoulder | `Shoulder`, `Clavicle`, `Collar` |
| UpperArm, LowerArm, Hand | `UpperArm`, `Arm`, `UpArm`; `LowerArm`, `ForeArm`, `Elbow`; `Hand`, `Wrist` |
| UpperLeg, LowerLeg, Foot, Toes | `UpperLeg`, `Thigh`, `UpLeg`; `LowerLeg`, `Leg`, `Calf`, `Shin`, `Knee`; `Foot`, `Ankle`; `Toes`, `Toe`, `ToeBase` |
| Fingers | `Thumb`, `Index`, `Middle`, `Ring`, `Little` / `Pinkie` / `Pinky`, then the segment: `1` / `01` / `Proximal` / none, `2` / `02` / `Mid` / `Intermediate`, `3` / `03` / `Tip` / `Distal` |

A finger's fourth bone (`_end`, `4`) is left alone. A usual Blender rig: `Hips`, `Spine`, `Chest`, `Neck`, `Head`,
`LeftEye`, `UpperArm.L`, `LowerArm.L`, `Hand.L`, `Thumb.L`, `ThumbMid.L`, `ThumbTip.L`, `UpperLeg.L` ... all found by
themselves.

### Wiring bones by hand

Where a rig's names aren't recognised, name them in `avatar.json`:

```json
"bones": { "Bone.017": "Head", "arm_twist_L": "LeftLowerArm", "Bone.031": "LeftIndexProximal" }
```

The humanoid names are those of the table above, as Unity's: `Hips`, `Spine`, `Chest`, `UpperChest`, `Neck`, `Head`,
`LeftEye`, `RightEye`, `Jaw`, `LeftShoulder`, `LeftUpperArm`, `LeftLowerArm`, `LeftHand`, `LeftUpperLeg`,
`LeftLowerLeg`, `LeftFoot`, `LeftToes` (and `Right...`), and `LeftThumbProximal` .. `RightLittleDistal`.
`spatia-pack info avatar.avatar` lists the rig's bones.

### Bones that aren't humanoid

- **Swinging** (tails, ears, hair, breasts, a bell): `"physics"` makes a bone swing after its parent, with
  `stiffness`, `damping` and `gravity`; `"chain": true` (the default) does every bone under it too.
- **Posed by the menu**: an effect's `"bones"` turns a bone in its own frame (degrees), by a toggle, an option or a
  puppet (ears bent by a puppet).
- **Posed by scripts**: `avatar.turn("Ear.L", 1, 0, 0, degrees)` each frame (a tail wagged while talking).
- **Worn things**: `"attachments"` put a model on any bone; `"lights"` a light.

The order things happen in, each frame: the hips; each bone after its parent; the head turned; the arms and legs
reached by IK (and stepping); the fingers curled; the menu's turns; the scripts' turns; then the swinging bones.

## Poses

The quick panel's poses (Q, then Pose; P on the desktop) hold the body as a pose says (it again: stand up): **Crouch** (also C, or a click of a
thumbstick in VR; again to stand), **Sit in the air**, **Sit on the floor**, **Lie face up**, **Lie face down**,
**Crawl**, then the avatar's own. Walking gets you up from sitting and lying; crouching and crawling go slower. Everyone
sees the pose (it travels in each pose: protocol 9).

A pose is not a set of bone rotations, so it fits any rig: the hips at a height, the body tipped, and limbs **aimed**,
each pointing a way in the body's frame (x right, y up, z ahead). Its own go in avatar.json:

```json
"poses": [ { "name": "Wave", "hips": 1, "eye": 1, "pitch": 0, "feet": false,
             "aims": { "RightUpperArm": [0.6, 0.8, 0], "RightLowerArm": [0.2, 1, 0] } } ]
```

| key | what |
|---|---|
| `hips` | their height, of their height standing (0: on the ground) |
| `eye` | the view's height, of the eyes' standing |
| `pitch` | the body tipped about the hips, degrees (90: lying face down, -90 face up) |
| `feet` | the legs reach the ground under it (as crouching does) instead of being aimed |
| `aims` | humanoid bones (`LeftUpperLeg`, `RightLowerArm`, `Spine`, `Head` ...) and the way each points |
| `icon` | its tile's picture in the quick panel (a PNG or JPEG in the package, as a toggle's) |

The Creator Companion sets either kind of picture without typing: Try it out > Tile pictures, then a toggle or pose,
then Choose a picture.

**Spatia Creator Companion** makes them: Try it out > Poses > New pose. The avatar's bones show over it (see-through
tetrahedra, each from its root to its end; the one chosen more solid, those aimed orange). Click a bone: drag its
rings (red, green, blue: the body's x, y, z) to turn it, or its yellow handle to point it where you drag; the hips
have an arrow (their height) and a ring (the whole body tipped). The eyes' height and "feet on the ground" are in the
panel. Then Save pose.

## Coordinates

Forma is Z up and Spatia is Y up. A point (x, y, z) in Forma is (x, z, -y) in Spatia, both in metres. An avatar
**looks along Forma's +Y**: in Forma's front view you see its back. Its feet are at the origin, standing on
Forma's ground (z = 0).

## An avatar

1. Model it in Forma at real size (a person about 1.7 m tall). Make the parts that move as components (Make
   Component), and name them `head`, `hand.L` and `hand.R`.
2. Make bones with the **Bone tool** (J): click a head, then a tail; each click after it adds the next bone of the
   chain; a click on a bone's point starts a new bone there. Move a bone's point (or, with the Select tool, the
   bones selected) with the **Move** tool, turn them with **Rotate**. Or open **Window > Bones**
   and press **Avatar Bones**. This makes the three bones Spatia drives (`head`, `hand.L`,
   `hand.R`) where those components are, and binds each component to its bone. Without such components the bones
   are put at a default person's height.
3. Anything else can be bound to a bone as well: select it, pick the bone and press **Bind Selection**. A body made
   of loose geometry can follow several bones by weight: add bones for it (`hips`, `spine`, `upper_arm.L` ...: the
   names in `Animus/src/core/Skeleton.h`, `humanoid`) and press **Auto Weights** to give each vertex to its nearest
   bones. A body that is a component is skinned the same way: select the whole **Skeleton** (in the Hierarchy) and the
   component and press **Bind Selection**, or drag the Skeleton onto the component in the Hierarchy. The bones then
   live inside the component, so a copy of it is a whole rigged character; in Spatia each copy gets its own bones.
4. A bone that should swing (a tail, ears): tick **Swings** in the Bones panel and set its stiffness, damping and
   gravity.
5. Try it with **Try pose**: it turns the picked bone while you drag, and the model springs back when you let go.
6. Save, then in Spatia edit the character (the pen), **Change avatar**, **Import** the file and **Next**.

How the bones are driven:

- The **head** bone is placed so that its middle (half way from its head to its tail) is at the headset's eyes,
  turned as the head turns.
- Each **hand** bone's middle is at its controller, turned as the controller points. A hand bone should run from
  the wrist ahead (+Y in Forma).
- Every **other bone** keeps its rest turn and hangs from its parent. Root bones hang from where the player stands.

The host counts every avatar itself (file size, triangles) against its limits. An avatar over them, or on a host
that allows only the default, is shown as the default avatar, and its owner is told why.

## Levels

Any Forma model can be a level. You stand on its faces that face up (steeper than 50° is a wall) and can step up
35 cm. Its point and spot lights light it, and a directional light sets the sun. Play starts over its origin when
that is inside it, else over its middle.

## Props

A model placed in the world is a prop. The host checks its file size, triangles and size as placed (L x W x H,
scale included) and the player's count. Props hang where they are put; pick them up and carry them by hand.

## Custom shaders

A Forma material's own surface shader (`void surface(inout Surface s)`) runs only when all of these allow it:

- the host;
- the player's own setting;
- the player's setting for that model's owner.

Otherwise, and whenever it fails to compile, the material is drawn plainly. In Spatia `s.worldPos` is Y up.
