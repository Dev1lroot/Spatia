#pragma once
// Making and checking .avatar and .world files (spatia-pack; and the game, when a file is picked).
//
// An .avatar is a zip: avatar.json (its manifest: "model" names the model in it; the rest is its menu and wiring,
// docs/packaging.md), the model (.fbx .obj .gltf .glb .forma), its textures, its scripts.
// A .prop is a zip as an .avatar is, its manifest prop.json (common/prop.hpp: physics, scripts).
// A .world is a zip: world.json ("level": the .forma the world is; "objects": more models placed in it; "scripts":
// world scripts; "spawn"), the level, the models, textures, scripts. The level's entities keep their own scripts.
//
// Made from a folder (its avatar.json or world.json says what goes in; the files it and the models name are found
// in it or near it) or, for an avatar, from a model alone. Everything is checked as it goes in, and again as a whole:
// a JSON that doesn't say what it should, a texture or a file named and not there or not a picture, a model that
// won't load, a script with an error (each script is compiled and run a few steps) is an error; what is odd but
// works (a key not known, a file put in but never used) a warning.
#include "common/archive.hpp"
#include "engine/image.hpp"
#include <string>
#include <vector>

namespace spatia {

struct PackReport {
    std::vector<std::string> errors, warnings, info;
    bool ok() const { return errors.empty(); }
    std::string text() const;   // all of it, a line each ("error: ...", "warning: ...", then the info)
};

enum class PackKind { Unknown, Avatar, World, Prop };

PackKind packKind(const Files& files);
// checks an archive as the game will read it
PackReport checkPackage(const std::vector<uint8_t>& bytes, PackKind* kind = nullptr);
// makes one: source is a folder with avatar.json / world.json, or (avatar) a model file. out: the archive's bytes
// (made even with errors: ok() says whether it may be used)
PackReport buildAvatar(const std::string& source, std::vector<uint8_t>& out);
PackReport buildWorld(const std::string& folder, std::vector<uint8_t>& out);
// a .prop (common/prop.hpp): as an avatar, from a folder with prop.json or a model
PackReport buildProp(const std::string& source, std::vector<uint8_t>& out);
// a file a model names (a texture), found on disk near the model: beside it, in a textures folder, a little way up
// ("" not found)
std::string findBeside(const std::string& name, const std::string& modelPath);
// a package's own picture for the menus (its manifest's "preview": a PNG or JPEG in it); false: it has none
constexpr size_t MAX_PREVIEW_BYTES = 4u << 20;
bool packagePicture(const std::vector<uint8_t>& bytes, Image& out);
// what a world's parts may open for whoever presses them (world.json "menus": an entity's targetname -> one of these)
const std::vector<std::string>& worldMenus();

} // namespace spatia
