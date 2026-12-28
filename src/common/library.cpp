#include "common/forma_pack.hpp"
#include "common/library.hpp"
#include "common/model.hpp"
#include "common/pack_check.hpp"
#include "common/store.hpp"
#include <algorithm>
#include <cctype>
#include <filesystem>

namespace fs = std::filesystem;

namespace spatia::library {

namespace {
std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
const char* sub(LibKind k) { return k == LibKind::Avatar ? "avatars" : k == LibKind::World ? "worlds" : "props"; }
} // namespace

std::string folder(LibKind k) {
    const std::string d = dataDir() + "/" + sub(k);
    ensureDir(d);
    return d;
}
std::string extension(LibKind k) { return k == LibKind::Avatar ? ".avatar" : k == LibKind::World ? ".world" : ".prop"; }
std::vector<std::string> importable(LibKind k) {
    if (k == LibKind::World) return {".world", ".scena", ".forma"};
    return {extension(k), ".scena", ".fbx", ".obj", ".gltf", ".glb", ".forma"};
}

std::vector<LibItem> list(LibKind k, const std::string& assetsDir, const std::string& query) {
    std::vector<LibItem> out;
    const std::string q = lower(query);
    auto scan = [&](const std::string& dir, bool builtIn) {
        std::vector<LibItem> found;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
            const std::string ext = lower(e.path().extension().string());
            if (!e.is_regular_file(ec) || (ext != extension(k) && !(k == LibKind::World && isFormaName(ext)))) continue;
            LibItem it{e.path().string(), e.path().stem().string(), builtIn};
            if (builtIn && k == LibKind::Avatar && it.name == "default") continue;   // (its own cell: "Default")
            if (!q.empty() && lower(it.name).find(q) == std::string::npos) continue;
            found.push_back(it);
        }
        std::sort(found.begin(), found.end(), [](const LibItem& a, const LibItem& b) { return lower(a.name) < lower(b.name); });
        out.insert(out.end(), found.begin(), found.end());
    };
    scan(folder(k), false);
    if (!assetsDir.empty()) {
        scan(assetsDir + "/" + sub(k), true);
        if (k == LibKind::World) scan(assetsDir + "/levels", true);
    }
    return out;
}

bool importFile(LibKind k, const std::string& path, std::string& outPath, std::string& error) {
    const fs::path p(path);
    const std::string ext = lower(p.extension().string());
    std::vector<uint8_t> bytes;
    std::string outExt = extension(k);
    if (ext == extension(k)) {   // a package: checked as the game reads it
        if (!readFileBytes(path, bytes, 512u << 20)) return error = "can't read " + path, false;
        const PackReport r = checkPackage(bytes);
        if (!r.ok()) return error = r.errors.front(), false;
    } else if (k == LibKind::World) {   // a level made in Forma: kept as it is
        if (!isFormaName(ext)) return error = "a world is a .world (spatia-pack world) or a .scena or .forma level", false;
        Model m;
        if (!readFileBytes(path, bytes) || !loadModel(bytes, m, error, {}, true)) return error = "that level: " + error, false;
        outExt = ext;
    } else {   // any model, packed into a package of its own (its textures, its .json beside it)
        const PackReport r = k == LibKind::Avatar ? buildAvatar(path, bytes) : buildProp(path, bytes);
        if (!r.ok()) return error = r.errors.front(), false;
    }
    std::string stem = p.stem().string();
    if (stem.empty() || stem[0] == '.') stem = "imported";
    std::error_code ec;
    for (int n = 0;; ++n) {
        outPath = folder(k) + "/" + stem + (n ? " (" + std::to_string(n) + ")" : "") + outExt;
        if (!fs::exists(outPath, ec)) break;
    }
    if (!writeFileBytes(outPath, bytes)) return error = "can't write " + outPath, false;
    return true;
}

bool exportTo(const LibItem& item, const std::string& path, std::string& error) {
    std::vector<uint8_t> bytes;
    if (!readFileBytes(item.path, bytes, 512u << 20)) return error = "can't read " + item.path, false;
    if (!writeFileBytes(path, bytes)) return error = "can't write " + path, false;
    return true;
}

bool remove(const LibItem& item, std::string& error) {
    if (item.builtIn) return error = "the game's own can't be deleted", false;
    std::error_code ec;
    const fs::path f = fs::weakly_canonical(item.path, ec);
    // only a file within one of the player's library folders
    bool inside = false;
    for (LibKind k : {LibKind::Avatar, LibKind::World, LibKind::Prop})
        if (f.parent_path() == fs::weakly_canonical(folder(k), ec)) inside = true;
    if (!inside) return error = "not in your library", false;
    if (!fs::remove(f, ec)) return error = "can't delete it: " + ec.message(), false;
    return true;
}

} // namespace spatia::library
