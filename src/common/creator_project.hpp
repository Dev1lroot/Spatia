#pragma once
// What Spatia Creator Companion (src/creator) works on: one package being made or changed, an .avatar, .prop or .world.
//
// Made from a model (a .forma just saved in Forma, or an FBX, OBJ, glTF ...): an avatar or a prop as spatia-pack makes
// one (the model, its textures, its avatar.json / prop.json), a world from its level (.forma). Or opened from a
// package already made. Then its manifest edited, files put in or taken out, the model read again from where it came
// from (Forma saved it again), checked as the game will check it (pack_check), and saved, signed with a character's
// key or not (pack_sign). Any change takes the old signature off: it is signed again as it is saved.
#include "common/pack_check.hpp"
#include "common/pack_sign.hpp"
#include <array>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace spatia {

struct Project {
    PackKind kind = PackKind::Unknown;
    Files files;                 // what is in it (without signature.json)
    std::string path;            // the package's file ("" not saved yet)
    std::string modelSource;     // where its model (a world's level) was read from on disk ("" unknown)
    PackSignature signature;     // as it was opened or last saved
    bool dirty = false;

    static const char* kindName(PackKind k);       // "avatar", "prop", "world"
    static const char* extension(PackKind k);      // ".avatar" ...
    const char* manifestFile() const;              // avatar.json, prop.json, world.json
    nlohmann::json manifest() const;               // ({} if none or unreadable)
    void setManifest(const nlohmann::json& j);
    std::string modelFile() const;                 // the manifest's "model" (a world's "level")

    // new: kind Avatar or Prop from any model file, World from a .forma level
    static bool create(PackKind kind, const std::string& modelPath, Project& out, std::string& error);
    static bool open(const std::string& packagePath, Project& out, std::string& error);

    // the model read again from modelSource (or `from`), its textures too where they are found beside it
    bool reloadModel(std::string& error, const std::string& from = "");
    bool addFile(const std::string& diskPath, const std::string& nameInPackage, std::string& error);
    void removeFile(const std::string& name);
    void touch() { dirty = true, signature = {}; }

    // a world's places, in world.json (Forma's coordinates: metres, Z up), so nothing need be typed into it:
    // its spawn (none: the level's own spawn points, else over its middle)
    bool hasSpawn() const;
    std::array<double, 3> spawn() const;   // ({0, 0, 0} none)
    void setSpawn(const std::array<double, 3>& at);
    void clearSpawn();
    // its objects: a model from disk (.scena, .forma, FBX, OBJ, glTF ...) put in it, with the textures it names found
    // beside it, and placed at `at`; its index in "objects". Taken out again: its model and textures too, when
    // nothing else uses them
    size_t objectCount() const;
    bool addObject(const std::string& diskPath, const std::array<double, 3>& at, std::string& error, size_t* index = nullptr);
    void removeObject(size_t i);

    // an avatar's menu pictures (avatar.json "icon": a toggle's tile, a pose's): a PNG or JPEG from disk (1 MB at most)
    // put in icons/ and named by the toggle or pose of that name in `list` ("toggles", "poses"). diskPath "": its icon
    // taken off (the picture too, when nothing else names it)
    bool setIcon(const std::string& list, const std::string& name, const std::string& diskPath, std::string& error);
    std::string iconOf(const std::string& list, const std::string& name) const;   // ("" none)

    // its picture for the menus (the manifest's "preview"): a PNG or JPEG from disk (4 MB at most); "" taken off
    bool setPreview(const std::string& diskPath, std::string& error);
    std::string previewFile() const;               // ("" none: the game draws one)

    std::vector<uint8_t> bytes() const { return writeZip(files); }   // (unsigned)
    PackReport check() const { return checkPackage(bytes()); }
    // written to `to` (else path), signed with characterFile's key if one is given; the check of what was written
    bool save(const std::string& to, const std::string& characterFile, PackReport& report, std::string& error);
};

} // namespace spatia
