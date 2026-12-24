# Spatia: the player's guide

Everything Spatia does, as a player meets it. For building and hosting see the [README](../README.md); for making
content see [avatars.md](avatars.md) and [packaging.md](packaging.md).

## How it goes

1. **Intro.** The Dev1lroot Software logo glitches up out of the dark, as in Strata.
2. **Characters.** They stand in a circle: Left and Right (or the arrow keys; VR: the right stick) turn it, each
   one's nickname over its head, **Play** and **Edit** (the pen) under it. One place in the circle is always
   **New Character**: **Import Character** (a `.character` file) or **Create new Character** (a nickname, then an
   avatar from the avatar browser). A character has:
   - a **name**;
   - an **avatar**: any rigged model, as an `.avatar` (none: the default avatar, a head and two hands);
   - a **signature**: an Ed25519 key made with the character that is never sent to any host (Strata's identity). A
     player is their signature, so the same name with another key is another player, and bans hold whatever name
     they come back under.

   Each character is one file, `~/.local/share/spatia/characters/<name>.character`: a zip of its manifest
   (`character.json`: its name and settings), its key, its avatar and a seal (the key's signature over the rest, so
   a changed file is refused on import). **Edit > Export character** copies it out, to keep it or play it on another
   machine; it holds the key, so **never give it to anyone**: whoever has it can be you on every host. Characters kept as folders before are made into
   files the first time the game starts (the folders go to `characters/.old/`).
3. **The avatar browser** is a grid of turning 3D previews: the default avatar, the character's own, and your
   avatars (`~/.local/share/spatia/avatars/`) with those the game comes with. It has a search bar and **Import**
   (an `.avatar`, checked; or any model, packed into one), and for the one chosen **Delete** and **Export**.
4. **Play.**
   - **Create Instance**: its name, port and password, then a world from the world browser (a grid of previews: the
     flat world, your `.world`s, the game's), then **Start Instance**. It is kept for Load Instance.
   - **Load Instance**: one made before, started again as it was left (its limits and world too).
   - **Join Instance** by address and port, or pick one from the LAN list.
   - **Settings**, **Quit**.

   Import and Export open the system's file dialog (zenity or kdialog), else the game's own file browser.

## Avatars

An avatar can be any rigged model. Spatia recognises its bones by their usual names (Unity's `Hand.L`, Mixamo's
`mixamorig:LeftHand`, Blender's, VRChat's ...), or by the names its `avatar.json` gives them.

- **Head, hands and fingers.** The head follows the headset. The arms reach the controllers (IK), and the fingers
  curl with the trigger and grip.
- **Body.** The hips go down when you crouch, and the legs keep the feet planted.
- **Passive bones** (tails, ears, hair) swing with spring physics. They are set in Forma's bone properties or in
  `avatar.json`, or driven by the avatar's own **scripts** (sandboxed JavaScript).
- **Lipsync.** Your microphone is turned into the 15 visemes (VRChat's `vrc.v_aa` ... are found by themselves),
  carried in your pose, so everyone sees the same mouth. The avatar also blinks.
- **Its menu** (Menu > Avatar > Avatar settings): toggles for its parts (a tail, clothes) and its expressions, and sliders for its
  blend shapes, all from its `avatar.json`. Everyone sees them as you set them.

`assets/avatars/sample/` is a small sample: a Forma model, `avatar.json` and a script. The build packs every folder
in `assets/avatars` into an `.avatar`. See [docs/avatars.md](avatars.md).

## Packages: .avatar, .prop and .world

Avatars, props and worlds travel as zip packages:
- an `.avatar` holds the model, its textures, `avatar.json` and its scripts;
- a `.prop` holds a model to place, `prop.json` (its mass, friction, bounce: it falls and can be thrown) and its
  scripts. A Forma prop's buttons and moving parts work as a world's (`assets/props/buttonbox`);
- a `.world` holds the level (`.scena` or `.forma`), more models, `world.json` and scripts.

`spatia-pack` makes them and checks everything first: missing textures, JSON that names what isn't there, scripts
with errors. **Spatia Creator Companion** (`spatia-creator`) does the same in a window: a model saved from Forma is
made into an avatar, prop or world, a package is opened, changed and signed with one of your characters, and either
is tried out in a 3D view (an avatar walking and talking with its whole menu, a prop dropped and pressed, a world's
entities run) or played in Spatia. The game picks them with a file browser, which shows the same check. In a world, the level's Forma
entities (doors, buttons, actors) run their Forma scripts in the game. The host runs them, so everyone sees the same
world. `assets/worlds/test` is a test world; see [docs/packaging.md](packaging.md).

## In the world

Esc (VR: the left lower button) opens the menu: **Avatar** (change it from the avatar browser, or its settings),
**Players** (who is here: mute, block; for the one hosting, what each may do, kick and ban), **World** (about it;
Placed: your models, mirrors and browsers; for its admin, World settings and Change the world), **Settings**,
**Chat**, **Quit**. Placing things is in the quick panel (Q): Place.

**The quick panel** (Q; VR: the right lower button) is a ring over the view with four ways: **Emote** (up), **Toggle**
(right), **Pose** (down; P opens it there) and **Place** (left). Emote, Toggle and Pose open a ring of
the avatar's emotions, its other toggles or the poses (the avatar's own pictures where its avatar.json gives them),
eight to a turn; more make a spiral going into the view: the next turns further off, smaller and half seen, those
behind come towards you and fade, and going round takes you down it. Point
with the mouse from the ring's middle (the wheel: a turn on or back) and click, or in VR push the right thumbstick
the way you want and pull the trigger or click the stick; the circle in the middle shows which way is pointed. A press
in the middle goes back (on the four ways: closes). While it is open the right stick points rather than turns. It
doesn't stop the game: on the desktop the keys walk on while it is open, and a choice leaves it open for the next.

**Place** in the quick panel is a ring of its own: **Tools** (up), **Models** (right), **Editor** (down) and
**Primitives** (left).

- **Tools**: a mirror, a browser, a paint brush (the 3D pen), a camera or the **Phys Wand**, put up before you.
  Holding the wand, its window floats beside you: a mass, **Gravity** (it falls, rolls, bounces and is knocked
  about), **Collision** (without gravity: fixed, solid; the others land on it and players walk against it),
  **Friction** and **Bounce**. Point the wand at a model (desktop: look at it) and pull the trigger (click) to give
  it those. Only where the host lets you (off by default), and only to what you could move.
- **Models**: a spiral whose first place is **+** (a window only you see, the game's own model browser, so it
  shows in a headset too: choose a `.prop` or any model Spatia reads; it goes into your props and up before you),
  then the models you have placed, as pictures, the most used first. A click places one; held (the click or the
  trigger, half a second), it opens its menu: place it, or take it out of the list (the file stays in your props).
- **Primitives**: a spiral of Forma's shapes (box, sphere, cylinder, spike, torus, geosphere and the Platonic
  solids up to the dodecahedron and icosahedron), each a prop about 35 cm across. They can't be taken out.
- **Editor** switches the editor on and off (only where the host lets you: off by default). While it is
  on, its window floats beside you (VR: low on the left, following when you turn well away; the desktop: hold Alt
  to use it with the mouse). It edits only your own props within 3 m of you (a square 6 m across), never the
  world: their edges show faintly, and what is selected is lit blue. Its tools:
  - **Select**: VR, a pen in your right hand; touch a shape with its tip (or point at it) and pull the trigger to
    select it, again to deselect it (the desktop: click what you look at). Click Select again to put it away.
  - **Scale** (with something selected): a box round the selection; take a corner and move it, let go to scale
    the selection along each axis. Click Scale again to leave it.
  - **Union**: the selected shapes made one prop, grabbed as one (closed solids are joined as Forma joins them).
  - **Split** (two selected): Forma's Split, three shapes: the first without the second, what they share, the
    second without the first.
  - **Draw**: Forma's Line. Click point after point; corners and edges' middles snap. A line drawn on a shape
    becomes part of it, and a closed outline makes a face (lines in the air become a shape of their own as soon
    as they close a face). Click the last point again to stop.
  - **Push/Pull**: take a face and move it in or out; let go to push or pull it, as in Forma.
  - **Undo** and **Redo**: your own steps, kept by your game only.
  - **Save**: the selected shapes (none selected: all you may edit here) as one `.prop` in your props, with its
    `.forma` beside it; Place > Models has it.

  What the editor makes is a prop like any other: the host checks it against its limits, and everyone sees it.

- **Photos.** Place > Photo opens a window only you see, the game's own picture browser (so it shows in a headset too,
  never the system's dialog): Pictures, Desktop, Downloads, Home, their folders, and each PNG or JPEG as a thumbnail.
  Choose one, see it, set its width, and place it for everyone. It goes up again as a JPEG at most 1024 pixels across,
  so nothing else of the file (where it was taken) goes with it. Anyone may pick it up and move it, except those who
  blocked you and those you blocked: they don't see it at all.
- **The camera.** Place > Camera puts up a little camera everyone sees. Hold it: a click (VR: the trigger of the hand
  holding it) takes a photo through its lens, held a second it records, and again it stops. Its screen shows what it
  sees, to whoever holds it. Its pictures are drawn with the view's own effects (Settings > Video > Effects: anti-aliasing,
  ambient occlusion, bloom; DLAA and DLSS take TAA there, as they keep only the window's history), at the resolution
  Settings > Video > Detail > Camera resolution says (720p, 1080p, 1440p). On the desktop it is held ahead of you, where you look, and a right click turns it round
  (a picture of yourself). A recording goes on while it is there, held or not; F9 stops it as any recording. Any
  `.prop` with `"camera": true` works the same way (docs/packaging.md).
- **3D pens.** Place > 3D Pen puts up a pen anyone may pick up and draw in the air with; everyone sees the lines.
  Holding it, the tip draws (desktop: click and move the view, the tip at the crosshair; VR: the trigger of the hand
  that holds it). Its back rubs out what it touches: on the desktop hold the right button (the pen turns round), in VR
  pull the trigger with the back on a line. Three quick clicks (the right button; VR: the trigger) rub out all the pen
  drew (the admin's: everything drawn). The lines are flat ribbons that turn to face whoever looks at them, light to
  draw however many there are. While you hold one a palette of colours and three widths floats with you, low on your
  left at first: a little window, moved by its title bar (VR: point either hand at the bar and hold the trigger;
  desktop: aim at the bar and drag), and it stays where you put it as you walk and turn. Choose a colour by touching
  it with the tip (VR) or aiming at it and clicking (desktop). A pen's lines go when the pen does. Any `.prop` with
  `"pen": true` is a pen.

- **Bring models.** Place a model (`.prop`, `.scena`, `.forma`, `.fbx`, `.obj`, `.gltf`, `.glb`) before you. Its bytes go to
  the host, which checks them against its limits and passes them to everyone. Pick it up with a hand (VR: grip;
  desktop: E) and carry it. A `.prop` with physics falls when let go and can be thrown; its buttons are pressed
  with E or the trigger.
- **Physics.** The host runs one physics world for everyone ([Jolt Physics](https://github.com/jrouwe/JoltPhysics),
  stepped 60 times a second on its own threads), so what happens is the same for all: two balls thrown by two
  players meet in the air and bounce off each other, and everyone sees it so.
  - A model with gravity falls, rolls, slides and bounces, on the level (its triangles as they are), on its doors
    and lifts (a lift carries it, a door pushes it), and on the others. A round one rolls as a ball (its shape
    taken as a sphere), a boxy one as a box, anything else as the hull round its points.
  - What you hold pushes what it meets, as hard as you swing it: hold a club (a model given Collision with the
    wand) and hit a ball (a small one given Gravity). Your body and, in VR, your hands push models with gravity
    too: walk into a ball to kick it, bat it with your hand.
  - A model with Collision and no gravity is fixed and solid, its triangles exactly (a green with a hole in it).
  - In the level's water a light model floats and a heavy one sinks (by its mass against its size). One that falls
    out of the world comes back where it was put.
  - The host tells everyone 30 times a second where each moving model is and how fast; the game draws it smoothly
    between, going on by its speed.
- **Your avatar's height** (Avatar > Avatar settings > Height) is set in cm; the character keeps it, and the model is scaled to it.
  The host keeps every avatar between its shortest and tallest (100 to 200 cm unless the admin changes them). An
  avatar made, or set, outside them is scaled to the nearest limit, and when the limits change everyone is
  rescaled at once. Its height is its model's height as made (with `avatar.json`'s scale).
- **Your avatar** follows your head and hands. Its `head`, `hand.L` and `hand.R` bones are driven by the headset
  and controllers, or on the desktop by their stand-ins.
- **Mirrors and browser screens** (Menu > Place: Mirror or Browser; Place > Placed screens to change them). Each
  goes up just for you, and has a frame like a window's:
  - its title bar (or a mirror's glass) moves it, and its edges and corners size it. On the desktop, aim and drag;
    in VR, point and hold the trigger (or take it by the grip). Held, it turns on every axis as your hand (or, on
    the desktop, your view) turns, as a held prop does: tilt it, lay it flat, hang it overhead. While you hold it,
    the mouse wheel (VR: the holding controller's thumbstick, forward away, back nearer) pushes it away or draws it
    near, from 30 cm to 30 m, and Ctrl + the wheel (VR: the thumbstick left or right) slowly rolls it about the line
    from your eyes to it (a barrel roll as you see it). The stick of the hand that holds moves what it holds, not you;
  - the buttons on its title bar, from the right, for its owner (and the host's admin):
    - **X** takes it down;
    - **the eye**: open, everyone sees it (the host keeps it); shut, only you do. This replaces the old "For
      everyone" box;
    - **the lock**: locked, only its owner (and the admin) can use it: click and type into its page, or change its
      address. Everyone else sees the lock on its bar, and the host refuses their changes;
    - **the pin**: pinned, it can't be moved or sized (by its bar, its glass, its edges or a grip) until unpinned;
  - Settings > UI puts the title bar above or below the screen, and rounds the corners of screens and windows;
  - from behind it is a plain board (nothing of the page or the reflection shows).
  - A **browser** screen is a real Firefox (Gecko), running headless and driven over Marionette. Click it to browse
    (Esc leaves); in VR, point and pull the trigger.
  - A screen with its eye open shares its URL: each player watches the page in their own Firefox. What one player
    clicks inside a page isn't shared, so video playback isn't kept in step.
- **Light**: everything is lit as Forma lights it (Animus' shared shading): the sun, which casts shadows, the sky
  above and the ground's bounce, and the level's lights. Plain materials take Forma's plain look; materials with maps,
  a surface, cut-outs or a shader of their own are physically based and reflect the sky. A level made in Forma brings
  its sun and sky (as its render style in Forma has them). Avatars may carry lights of their own. Settings > Video > Lighting: Simple
  draws everything in the plain look; exposure and gamma still apply. Reflections (Off, Low, Medium, High) take light
  probes from the level itself: shiny things and water reflect what is round them, and shade gets the light around it.
  Global illumination (Off, Low, Medium, High) traces the light as it goes and bounces: closed places are dark, a
  room as light as what comes in.
- **Browser screens** have an address bar (click it, type, Enter; VR: a window with well-known sites). Anyone may
  take a shared one to another page; only its owner moves it. Only well-known sites (YouTube, Google, Wikipedia ...)
  load unless Settings > Browser > Load unknown sources is on; a page that goes elsewhere is stopped.
- **Voice** (Opus) comes from where each speaker is. You can open the mic or hold V to talk. Before it is sent,
  your microphone is cleaned:
  - SpeexDSP takes out the echo of your speakers and suppresses noise;
  - speaker echo protection (for playing without headphones): what is left of the speakers is suppressed hard, and
    while they play the microphone opens only for a voice clearly louder than they reach it with (learnt as you
    play), so nobody hears themselves back through you;
  - voice only: the voice's band (100 Hz .. 7.5 kHz) and a stricter test that it is a voice;
  - a five-band equaliser follows;
  - a gate lets only your voice through, so silence and room noise aren't sent and your avatar's mouth stays shut.

  Settings > Sound and voice has the devices, meters of what the microphone hears and what is sent, the gate's
  level (dragged on the meter), and the equaliser drawn over your voice's live spectrum: drag its points.
- **Per-player settings** (Menu > Players): volume, mute, hide their avatar (you see the default instead), turn
  their shaders off, block. They are kept by signature, so they hold on every host. Blocking needs no admin: from
  then on neither of you sees or hears the other, nor the other's models.
- **What each player may do** (Menu > Players, for the one hosting; the server's console: `set` for whoever joins,
  `allow <id> <key> <value>` for one). A table: a row for you (the host may do anything, and that can't be taken
  away), a row for **whoever joins** (the defaults), then one for each player here, with Kick and Ban. Its columns:
  - **Interact**: off, they can only walk about: no placing, moving or pressing anything, no drawing. What they
    have up stays;
  - **Props**: whether they may place models; **How many**, the most **triangles** each, the largest **L x W x H**
    in millimetres (by default 3 models, 1000 triangles, 500 x 500 x 500 mm);
  - **Mirrors**, **Browsers** (off by default), **Pens**, the **Editor** (off by default) and the **Phys wand**
    (off by default).

  A change applies at once: what is over it comes down (a pen's lines with it; what the editor made stays). What
  is set for a player is kept by their signature in host.json, so it holds when they come back.
- **The host's admin tools** (World > World settings, or the server's console):
  - avatars: allow players' own (or only the default), the largest file, the most triangles, the shortest and
    tallest (100 to 200 cm unless changed);
  - models placed: the largest file (the rest is each player's: above);
  - custom shaders (Forma's surface shaders) and avatar scripts on or off;
  - screens for everyone on or off, and how many each player may put up;
  - the password;
  - kick and ban (by signature), unban, take away any model;
  - another world for everyone there (World > Change the world).

  New limits apply at once to everything already there.
- **UI.** In VR every menu is a floating window in the room, pointed at with a controller's ray and clicked with
  its trigger. On the desktop the same windows sit over the screen. Each has a title bar and a close box:
  - hold it by the title bar, or by its content where nothing else is, to move it (in VR it stays where it was in
    your hand and turns on every axis as the hand turns, as a held prop does; the holding controller's thumbstick
    pushes it away or draws it near, and left or right rolls it);
  - drag any edge or corner to size it.
- **The floating keyboard.** In VR, whenever something takes typing (a menu's field, the browser's address, or a
  text box on a browser screen's page) a keyboard floats before you, low and turned up to your eyes. Point at a key
  and pull the trigger; Backspace and the arrows repeat while held. Move and turn it by its title bar; Hide (or its X)
  puts it away until the next field is clicked. Settings > Controls > Typing shows it on the desktop too.

  Menus use few, big buttons (each with a line saying what it does), so they are easy to read and to hit with a
  ray. Settings are a page for each: Sound and voice, Display and controls, Models and scripts.

## Controls

Settings > Controls rebinds every desktop action (two keys or mouse buttons each), inverts the mouse, and sets VR
turning (steps or smooth). Settings > Video has a profile (Low, Medium, High, Ultra) and each setting on its own (Effects: anti-aliasing off,
FXAA, supersampling 1.5x / 2x, TAA (with Sharpen), DLAA or DLSS Quality / Balanced / Performance on NVIDIA RTX cards
(TAA in VR, and where DLSS can't run), ambient occlusion and bloom with their strengths, for strong graphics cards):
field of view, fullscreen (F11), vsync, max FPS, brightness, gamma, fog, shadows (off to high) and their distance and
softness, lighting (simple or full), avatars' lights, texture quality and filtering, mirror quality.

Finger tracking: where the VR runtime tracks fingers (a Quest's hands through SteamVR or Steam Link, Index
controllers), each of your avatar's fingers bends and spreads as yours do, and everyone sees it. Holding no
controller, your hand is one: a pinch is the trigger, a fist the grip.

VR from any position: lie or recline as you will play, look where ahead should be, and level the view (hold the right
thumbstick pressed a second, or Settings > Controls > Level the view). The world turns so that your head is upright
and at standing height, your hands with it; it is kept until put back (the left thumbstick). The controllers and their
rays show on every page, the menus too.

Laser pointers: in a world each hand's laser is always there (Settings > Controls > VR turns it to "only with menus
open"). It reaches what it points at and stops there with a dot: a window or a browser's page (blue), something the
trigger presses within 4 m (green), a player (pink), a wall, the floor, a prop or a mirror (faint); pointing at nothing
it fades out after 6 m. Only you see your lasers. Buttons are met by the triangles they are drawn with (not their
boxes), and only when nothing solid is before them: what the laser shows green is what the trigger (or E) presses.

Screenshots and videos: what the window shows, without the menus' 2D windows over it (or, with a camera in hand, what its
lens sees, named `..._camera`).

**Settings > Video** has four pages: Picture, Shadows and light, **Effects** and Detail. Effects holds anti-aliasing
(Off, FXAA, SSAA 1.5x / 2x / 2x + FXAA, TAA, NVIDIA DLAA, NVIDIA DLSS Quality / Balanced / Performance: on RTX cards,
TAA where they can't run, and in VR; DLSS Quality from the start, the Medium preset DLSS and High DLAA), the sharpening after TAA, DLAA and DLSS, TAA's steadiness (smoother and steadier,
or quicker to follow), and ambient occlusion (its strength and reach) and bloom (its glow). Screenshots are PNGs in your
Pictures folder (Pictures/Spatia), videos are AVIs in Videos/Spatia: 30 pictures a second (at most 1920 wide) with the
sound, what your speakers play and what you say as it is sent (a browser screen's own sound isn't in it). Every player
and editor opens them; a long one is split into parts under 2 GB. While recording, the desktop shows REC and the time;
in VR a red light blinks on the left wrist, and a screenshot flashes it white. Holding the menu button alone never
opens the menu: only a short press does.

**The local API** (Settings > API, off unless turned on): your own programs and devices on this computer or your home
network (a script, a stream deck, an ESP32 with buttons) switch your avatar's emotions, toggles, choices, sliders,
puppets and its own `params` (which its scripts react to), with a token. See [docs/api.md](api.md).

**Body trackers** (Settings > OSC, off unless turned on): a tracker program (CustomBodyTracking, or any that speaks
Spatia OSC) turns your avatar's bones: hips, legs, feet, chest, head, arms, a tail. See [docs/osc.md](osc.md).

Avatars walk: without trackers on the feet (on the desktop, or in VR moving by the stick), their legs step as they move
and the hips bob; on the desktop the arms swing too.

| | Desktop | VR |
|---|---|---|
| move | WASD, Shift runs, Space jumps | left stick (where you look) |
| turn | mouse | right stick (30° steps); your head |
| pick up / let go | E (what you look at) | grip (what the hand is in) |
| take a model away | Delete (yours; the host: any) | Menu > World > Placed |
| menu | Esc | left lower button (X): a short press |
| screenshot | F12 (or Print Screen) | hold the left lower button, press the left trigger (each press: one) |
| record a video | F9 (again: stop) | hold the left lower button and the left trigger 1.5 s; again (both): stop |
| talk | V (push to talk) or open mic | the same |
| chat | T | Menu > Chat |
| emotions, poses, toggles (the quick panel) | Q (P: on the poses), 1 .. 9 the first emotions | right lower button (A) |
| a held camera | click: a photo; hold: record; right click: turn it round | the holding hand's trigger: a photo; hold: record |
| a held phys wand | click: give what you look at the window's physics | trigger: give what it points at the window's physics |
| a held 3D pen | click: draw; hold right: rub out (3 quick: all); click the palette: a colour; drag its bar: move it | trigger: draw (its back on a line: rub out; 3 quick: all); the tip on the palette: a colour; a ray on its bar, trigger held: move it |
| level the view (lying down, reclining) | | hold the right thumbstick pressed 1 s (the left one: put it back) |
| the characters' circle | Left / Right | right stick |
