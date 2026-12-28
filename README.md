# Spatia

**Spatia** is a decentralized VR social platform from Dev1lroot Software. You can play it in a headset (OpenXR:
SteamVR, Monado, Meta Quest Link ...) or on the desktop with a mouse and keyboard. There is no central service and
no account: a session is hosted by one of its players, or by the dedicated `spatia-server`. Everyone brings their
own avatar, props and worlds, and all of it is checked before anyone sees it (by the host, or
by each player's game where an avatar is protected).

Spatia is written in C++20. It draws with Vulkan (OpenGL as a fallback) and runs on Linux and Windows. It is in
beta (1.0.0-beta): expect rough edges, and changes to the wire protocol between versions.

## Features

- **Hosting and joining.** Create an instance (a name, a port, a password, a world), join one by address or from
  the LAN list, or play alone. Each player is an Ed25519 key, never sent anywhere, so bans and per-player settings
  hold whatever name someone uses.
- **Avatars from any rigged model.** It reads Forma (`.scena`, `.forma`), FBX, OBJ, glTF and GLB, including VRChat-style
  avatars:
  - the head, hands and fingers follow the headset and controllers (IK), with finger tracking where the runtime
    has it;
  - the hips crouch and the legs walk;
  - tails, ears and hair swing with spring physics;
  - lipsync from your microphone (15 visemes), and blinking;
  - a menu of toggles, choices, sliders, puppets and emotions from `avatar.json`;
  - sandboxed JavaScript avatar scripts;
  - protection: avatars are encrypted from player to player, so the host can't read them and nobody keeps them on disk.
    Those you don't trust can be shown only the faces they see as you move: never the rig, scripts or hidden parts.
- **Props and worlds.** Place props that fall, can be thrown, and have working buttons. Worlds made in Forma bring
  their doors, lifts and buttons with them, and their entity scripts run on the host.
  - They look as Forma shows them: PBR materials, smooth shading and painted textures.
  - Their spawn points, and which parts collide, are set in Forma.
  - Walls stop you, and you slide along them.
  - A Lobby comes with the game, a Classroom with a blackboard to paint on, and a Theater with a big screen.
- **Painting.** A 3D pen draws in the air, or leaves its paint on the walls.
- **A 3D editor in the world.** Draw, Rectangle, Push/Pull, Eraser, Union, Split and Scale on Forma's kernel, with
  Forma's snapping (axes, corners, middles, edges) and lengths in mm, cm or m that go in steps you choose.
- **Poses.** Crouch, sit in the air or on the floor, lie face up or down, crawl, plus an avatar's own poses made in
  the Creator Companion. Everyone sees them.
- **Mirrors and browser screens.** Each is a floating screen. Its title bar has an eye (everyone sees it, or only
  you), a lock (only you use it) and a pin (it can't be moved by accident). A browser screen is a real
  Firefox (headless, driven over Marionette) or Raccoon, as you choose; whoever hosts can also show everyone a page or a
  stream from a program on their own computer.
- **Voice.** Opus, positional. Your microphone is cleaned first: echo cancellation, noise suppression, protection
  against speaker echo for players without headphones, an equaliser and a gate.
- **VR comfort.**
  - Every menu is a floating window that you move, size, and turn on any axis.
  - A floating keyboard appears whenever something takes typing.
  - Laser pointers show what they would press.
  - You can level the view for playing lying down or reclining.
- **Host controls.** The host sets limits on avatars and props (file size, triangles, dimensions, height), custom
  shaders and scripts, and shared screens. It can kick, ban and change the world, and new limits apply to what is
  already there.
- **Per-player settings.** Volume, mute, hide, shaders off and block, kept across hosts.
- **Local API.** Your own scripts, stream decks or ESP32s can drive your avatar's emotions and parameters over
  your home network (off by default, token-protected).
- **Effects for strong machines.** Anti-aliasing (FXAA, supersampling, TAA with a sharpen slider, and NVIDIA's DLAA and
  DLSS on RTX cards), ambient occlusion and bloom (after Strata's), each optional in Settings > Video > Effects, on the
  desktop and in each VR eye. Settings lower themselves when the machine can't keep up, or memory runs short.
- **Screenshots and video.** PNG and AVI, made in the game, with no external tools.

## Getting the source

Spatia builds the geometry kernel of [Forma](https://github.com/Dev1lroot/Forma), its sister 3D modeller, from
source. Clone both side by side:

```sh
git clone https://github.com/Dev1lroot/Forma.git
git clone https://github.com/Dev1lroot/Spatia.git
cd Spatia
```

(Forma elsewhere: pass `-DFORMA_DIR=/path/to/Forma` to CMake.)

## Building

You need:
- CMake 3.20+ and a C++20 compiler (GCC or Clang);
- the Vulkan headers and loader (`libvulkan-dev`);
- X11 development headers;
- for VR: OpenXR (`libopenxr-dev`).

GLFW is used from the system if it is there, and fetched if not. DLSS (Linux, Vulkan builds) needs NVIDIA's DLSS
SDK: the build fetches it from github.com/NVIDIA/DLSS into the build tree (never into the repository; its licence is
there, `_deps/dlss-sdk/LICENSE.txt`) and puts its library beside the game. Without it, DLSS is off and TAA takes its
place (`-DSPATIA_DLSS=OFF` skips it). The other libraries are fetched by CMake: glslang,
VMA, Opus, SpeexDSP, miniaudio, Monocypher, nlohmann/json, stb, earcut, ufbx, cgltf, QuickJS-ng, miniz and Jolt Physics.

Raccoon (a browser backend beside Firefox) is built when `cargo` and the Raccoon repository beside this one are there
(`-DSPATIA_RACCOON=OFF` skips it); without it, browser screens use Firefox.

The default avatar, a small robot in a scarf, is `assets/avatars/default`: Spatia's own, made from nothing but numbers by
`python3 tools/make_default_avatar.py assets/avatars/default` (it needs NumPy). `default.forma`, a head and two hands, stands in
where it is missing.

```sh
./build.sh                # Release build: programs and assets in build/<os>_<arch>/portable/
./build.sh test           # ... and run the tests
./build.sh run            # ... and start the game
./build.sh debug          # a Debug build, in its own tree
./build.sh windows        # 64-bit Windows, cross-built with MinGW-w64 (g++-mingw-w64-x86-64-posix)
./build.sh windows test   # ... and its tests, under Wine
```

The `portable/` folder is the whole game: the programs and `assets/`. To play on Windows, copy it to the PC as it
is:
- it draws with OpenGL (MinGW has no Vulkan loader to link);
- VR goes through the system's OpenXR runtime;
- browser screens need an installed Firefox, or `spatia-raccoon.exe` beside the game.

## Running

```sh
spatia                                    # the intro, who is playing, then home
spatia --vr                               # in a headset (--vr-sim: VR's drawing without one)
spatia --character Alice --single --level hall.scena
spatia --character Bob --join 192.168.1.5:27770 --password secret
spatia-server --port 27770 --password secret --level hall.scena   # a dedicated host; its console: players, kick, ban, set ...
spatia-creator fox.scena                  # Spatia Creator Companion (see below)
spatia-pack avatar my-avatar/ -o my.avatar   # make (and check) a package
```

`spatia --help` lists every option.

On Linux, settings, characters and your library live in `~/.local/share/spatia`. On Windows they live in
`%APPDATA%\Spatia`.

### Controls

| | Desktop | VR |
|---|---|---|
| move | WASD, Shift runs, Space jumps | left stick (where you look) |
| turn | mouse | right stick; your head |
| pick up / let go | E (what you look at) | grip |
| push a held screen away / nearer | mouse wheel | the holding controller's thumbstick forward / back |
| roll a held screen | Ctrl + mouse wheel | the holding controller's thumbstick left / right |
| press a button | E | trigger (the laser shows green) |
| take a model away | Delete (yours; the host: any) | Place > Placed by you |
| menu | Esc | left lower button (X): a short press |
| talk | V (push to talk) or open mic | the same |
| chat | T | Menu > Chat |
| emotions | Q, 1 .. 9 | right lower button (A) |
| crouch (again: stand) | C | click a thumbstick |
| poses | P, or Menu > Pose | Menu > Pose |
| screenshot / video | F12 / F9 | hold the left lower button + left trigger |
| level the view | | hold the right thumbstick pressed 1 s |

Every desktop key can be rebound in Settings > Controls. The [player's guide](docs/guide.md) covers everything in
the game in detail.

## Making content

Avatars, props and worlds travel as zip packages: `.avatar`, `.prop` and `.world`. They hold a model, its textures,
a JSON description and any scripts. A package can be signed with one of your characters, so others can see who made
it, and any change after signing breaks the signature.

- **Spatia Creator Companion** (`spatia-creator`) sits between Forma and Spatia. It opens a model saved from
  Forma (or an FBX or glTF) and makes it an avatar, prop or world. It also opens and edits existing packages, signs
  them, tests them in a 3D view (avatar animations, lipsync and menu; prop physics and buttons; world entities), and
  starts Spatia to try them.
- **spatia-pack** does the same from the command line, for scripts and CI. It exits with 1 when a package has
  errors.

The repository ships some public examples:
- `assets/avatars/sample` (a minimal avatar with a script);
- `assets/props/buttonbox` (a prop with physics and a working button);
- `assets/worlds/test` (a world with a door, a button and a lift).

The build packs them, along with any other avatar folder you put in `assets/avatars`. Your own avatar folders there
are ignored by git; keep tests of your own content in `tests/private/`, which is ignored too.

## Repository layout

| Path | What |
|---|---|
| `src/client` | the game: windows and menus, the world, avatars, the browser, voice, VR input |
| `src/server` | the host (used by the game and by `spatia-server`) |
| `src/common` | shared by all: the wire, packages and their checks, signing, models, Forma's format |
| `src/engine` | the engine, shared with Strata: the Vulkan layer under GL 3.3 calls, OpenXR, identity, voice, sockets |
| `src/creator` | Spatia Creator Companion |
| `src/tools` | `spatia-pack` |
| `tools` | what made the worlds and the default avatar; `raccoon-screen`, the helper that runs Raccoon for a browser screen |
| `tests` | headless tests: models, policies, whole host/player sessions over the loopback |
| `assets` | fonts, shaders, the default avatar, the public sample content |
| `docs` | the documents below |

## Documentation

- [docs/guide.md](docs/guide.md): the player's guide, everything in the game;
- [docs/avatars.md](docs/avatars.md): making an avatar (`avatar.json`, bones, menus, scripts);
- [docs/packaging.md](docs/packaging.md): packages, `spatia-pack`, the Creator Companion, signing;
- [docs/api.md](docs/api.md): the local API;
- [docs/osc.md](docs/osc.md): Spatia OSC, body trackers turning the avatar's bones;
- [docs/protocol.md](docs/protocol.md): the wire protocol;
- [docs/FORMATS.md](docs/FORMATS.md): the file formats Spatia shares with Forma (`.scena`, `.forma`, `.materia`, `.spina`).

## The Dev1lroot Software family

Spatia shares code and conventions with its siblings:
- [Forma](https://github.com/Dev1lroot/Forma): the modeller. Its formats (`.scena`, `.forma`, `.materia`, `.spina`),
  skeleton and entity scripting are Spatia's.
- [Chroma](https://github.com/Dev1lroot/Chroma): the painter.
- Strata: the voxel game. Spatia's engine layer comes from it.

## License

Copyright (C) 2026 David Eichendorf (Dev1lroot). Spatia is licensed under the GNU Affero General Public License v3
or later ([LICENSE](LICENSE)).

This program is free software: you can redistribute it and/or modify it under the terms of the GNU Affero General
Public License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any
later version. This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even
the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU Affero General Public License
([LICENSE](LICENSE)) for more details.

Under the AGPL, anyone who runs a modified Spatia (a client or a server) for other people over a network must offer
them its source code. Spatia builds in Animus ([Animus](https://github.com/Dev1lroot/Animus): the engine it shares with
[Forma](https://github.com/Dev1lroot/Forma), GNU AGPL v3 as well). The third-party libraries it uses and the bundled Lato font keep
their own licenses (`assets/fonts/LICENSE-lato.txt`: SIL OFL 1.1). The host's physics is Animus'
physics engine, on [Jolt Physics](https://github.com/jrouwe/JoltPhysics) by Jorrit Rouwe and its contributors (MIT licence; its notice
is copied beside the programs, `licenses/JoltPhysics-LICENSE.txt`). Content made by players (avatars, props, worlds)
belongs to its makers.
