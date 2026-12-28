# Spatia: rules for working in this repository

Spatia is one of the Dev1lroot Software projects that sit side by side in one folder: Strata (the voxel game),
Forma (the modeller, formerly GNUSketch) and Chroma (the painter). Take what is there rather than writing it again,
and keep their ways.

## Models: Forma's first, any other too

Levels, avatars and props are `.forma` files (Forma/src/io/NativeFormat.h), read without Qt
(src/common/forma_model.cpp, Z up turned to Y up).

FBX, OBJ, glTF and GLB are read too (src/common/model_import.cpp: ufbx, cgltf). They are packed with their textures
and avatar.json into one asset. Never refuse a model for its format: the host checks the model itself.

The formats are declared once, in the ecosystem's root FORMATS.md (a copy in docs/FORMATS.md: keep the copies the
same). Forma saves a `.scena` (a zip: scene.json, body.forma, skeleton.spina, materials/*.materia, lightmaps/);
`.forma` is now a body alone, and the older whole-model `.forma` (plain JSON, or format 2's zip of model.json) is still
read. Spatia reads all of them through common/forma_pack, which puts a scene back together into the one JSON model, so
every reader parses JSON only; go by content (isFormaPack) or isFormaName, never by `.forma` alone. Baked shadows (Animus'
core/Bake.h, built into Spatia with the rest of Animus) come as charts per (top-level instance, instance, face) by
their numbers in the file, and pages; both readers (forma_model.cpp, forma_state.cpp's appendFormaMesh) apply them.

When Forma's format gains something (as it gained "skeleton" and bone physics), add it on both sides:

- Forma's NativeFormat (save and load) and its test (Forma/tests/test_io.cpp);
- Spatia's reader and tests/test_main.cpp.

Never trust a model's bytes: they come from other players. Cap sizes, check indices, avoid recursion a file can
deepen, and use `at()` rather than `operator[]` on const JSON.

## Packages are checked

`.avatar`, `.prop` and `.world` are zip archives (common/archive, common/pack_check, common/prop, tools:
spatia-pack; spatia-creator, the Creator Companion, over common/creator_project). A package may be signed with a
character's key (common/pack_sign: signature.json over every other file); a broken signature is an error. Whatever a package
may hold or name gets a check in pack_check.cpp, with a test in tests/test_main.cpp; then the game and the packer
both refuse what is wrong. World scripts are Forma's: keep world_scripts.cpp's prelude the same as Forma's
(Forma/src/io/EntityScript.cpp) and change both together.

## The host decides

Everything a player brings is checked by the host, from the bytes, against its Policy: avatars, props, their
sizes and shaders. A client may check first, to tell its player at once, but the host never trusts a client's
count. A new limit is applied to what is already there (Host::recheck).

## Animus is shared with Forma

Forma's geometry kernel, the physics and the shading are Animus (../Animus, its own repository: src/core,
src/physics, src/render), built into
Spatia from beside it (or fetched) and into Forma the same way. Change it there, for both: run its tests
(`../Animus/build.sh test`), and build and test Forma and Spatia after a change. It is in `namespace animus`
(`forma::` still reaches it); declare its types ahead in `namespace animus`, with core/Animus.h included. The host's
physics (server/physics.cpp) only says what Spatia's props, players and parts are to Animus' PhysicsEngine; what
bodies do (shapes, rolling, water, throws) belongs in Animus, so that Forma's Game Mode does the same. Likewise how
a surface is lit (render/Shading.h: Forma's look): client/render.cpp only adds Spatia's own (skinning, exposure, fog,
baked shadows, its shadow map) around those chunks, so models look in Spatia as they do in Forma. A Forma mesh's
triangles come from Animus' render/MeshDraw.h (common/forma_state.cpp's appendFormaMesh).

A Forma level is drawn by Animus' own renderer (render/SceneRenderer.h), as Forma draws it, on our Vulkan device
(client/level_renderer: World keeps the level as Forma's model, its materials whole; engine/vk's wrapExternal samples
what Animus drew; Renderer::composite puts it in the frame with its depth). Its look goes there, never into a copy in
render.cpp. Where it can't (OpenGL, Windows, mirrors' views, levels not from Forma), World::draw draws it as before;
SPATIA_LEVEL_SPATIA=1 forces that, to compare. Animus draws it as the player's Video settings ask (shadows, their
size and reach, antialiasing, reflections' light probes, global illumination, traced by the GPU's ray queries where engine/vk turned them on (vkgl::rtAvailable); LevelRenderer::quality), never richer than they allow, and Spatia then keeps no GPU copy
of its own (World::deferGpu: made only if a mirror or the fallback asks). Its level of detail (far func_detail, grass and strewn things left
out) is Animus' (SceneRenderer::setDetailReach); SPATIA_NO_LOD=1 turns it off.

## Engine code is Strata's

These files came from Strata and should stay as close to it as they can (namespace `spatia`, macros `SPATIA_`),
so that fixes can go either way:

- src/engine/vk/ (Vulkan underneath GL 3.3 calls);
- vr.cpp (OpenXR);
- identity*, sockets.hpp, voice.cpp, image.cpp, threads.cpp.

Write GL 3.3 core only, and only functions listed in engine/gl_functions.hpp. For a function not on that list,
choose another way (as render.cpp does for glUniform4fv) rather than editing the loader.

## Windows too

Spatia ships for Windows as well as Linux: `./build.sh windows` cross-builds it with MinGW-w64, and
`./build.sh windows test` runs the tests under Wine. Keep both building: guard what is POSIX-only (`_WIN32`;
engine/sockets.hpp for sockets), give Windows its own way rather than a stub where players would miss it (files:
replaceFile, not rename; dialogs; processes), and build both after a change to platform code.

## Tests

`./build.sh test` runs tests/test_main.cpp. It reads models, checks the policy, and runs whole sessions between a
host and players over the loopback. A change to the wire or the host gets a session test.

## Pointing

What a ray points at goes by common/ray_pick (tested): moving parts by their triangles, never their boxes, and a
press only when nothing solid is before it. The VR laser's colour, its trigger and the desktop's E all ask
App::usableAt, so what shows as pressable is what is pressed; keep any new way of pressing on it.

## Public repository: no user content

The repository is public (github.com/Dev1lroot/Spatia). Avatars, props and worlds made by or for people (their
own characters) are user content: never commit them, name them, or describe them in code, docs, tests or commit
messages. Only `assets/avatars/default` (Spatia's own robot, made by `tools/make_default_avatar.py`), `default.forma` and `sample` are tracked (`.gitignore` keeps the rest of
`assets/avatars` out); tests of private content go in `tests/private/` (ignored, compiled in only where it is). Use
the sample, or made-up names (Fox, Davy), in examples.

## Screens' title bars

A screen's frame goes by App::screenFrame (the bar above or below: Settings > UI); draw it, hit it (screenAt) and
place it by that, never by `sc.h / 2 + SCREEN_BAR`. Its bar's buttons (X, eye, lock, pin) are SCREEN_BAR wide each
from the right, in screenAt and drawScreenBars alike. `locked` is enforced by the host (Msg::ScreenUpdate);
`pinned` by the clients.

