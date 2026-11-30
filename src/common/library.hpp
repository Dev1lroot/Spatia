#pragma once
// The player's libraries: the avatars, worlds and props they keep (dataDir()/avatars, /worlds, /props) beside those
// the game comes with (assets/avatars, /worlds, /props: shown, never deleted). The browsers' grids list them; Import
// brings a package in (checked as spatia-pack checks it), or any model, packed into one.
#include <string>
#include <vector>

namespace spatia {

enum class LibKind { Avatar, World, Prop };

struct LibItem {
    std::string path;       // the package
    std::string name;       // (its file's name without the extension)
    bool builtIn = false;   // the game's own: not deleted
};

namespace library {
std::string folder(LibKind k);                          // the player's own (made if missing)
std::string extension(LibKind k);                       // ".avatar", ".world", ".prop"
std::vector<std::string> importable(LibKind k);         // what Import takes (the package, or models)
// everything of a kind, the player's first, then the game's; query: only names holding it (any case)
std::vector<LibItem> list(LibKind k, const std::string& assetsDir, const std::string& query = "");
// a file brought in: a package checked and copied, any other model packed (a world: only .world, or a .forma level)
bool importFile(LibKind k, const std::string& path, std::string& outPath, std::string& error);
bool exportTo(const LibItem& item, const std::string& path, std::string& error);
bool remove(const LibItem& item, std::string& error);
} // namespace library

} // namespace spatia
