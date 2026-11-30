#include "common/forma_pack.hpp"
#include "common/creator_project.hpp"
#include "common/model.hpp"
#include <filesystem>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace spatia {

namespace {
// a model made into an avatar or a prop as spatia-pack makes it: its files
bool buildFrom(PackKind kind, const std::string& modelPath, Files& out, std::string& error) {
    std::vector<uint8_t> bytes;
    const PackReport r = kind == PackKind::Prop ? buildProp(modelPath, bytes) : buildAvatar(modelPath, bytes);
    if (bytes.empty()) return error = r.errors.empty() ? "it couldn't be packed" : r.errors.front(), false;
    return readZip(bytes, out, error);
}
} // namespace

const char* Project::kindName(PackKind k) {
    return k == PackKind::Avatar ? "avatar" : k == PackKind::Prop ? "prop" : k == PackKind::World ? "world" : "package";
}
const char* Project::extension(PackKind k) {
    return k == PackKind::Avatar ? ".avatar" : k == PackKind::Prop ? ".prop" : k == PackKind::World ? ".world" : ".zip";
}
const char* Project::manifestFile() const {
    return kind == PackKind::Prop ? "prop.json" : kind == PackKind::World ? "world.json" : "avatar.json";
}

json Project::manifest() const {
    auto it = files.find(manifestFile());
    if (it == files.end()) return json::object();
    json j = json::parse(it->second.begin(), it->second.end(), nullptr, false);
    return j.is_object() ? j : json::object();
}

void Project::setManifest(const json& j) {
    const std::string s = j.dump(2);
    files[manifestFile()] = std::vector<uint8_t>(s.begin(), s.end());
    touch();
}

std::string Project::modelFile() const {
    const json j = manifest();
    const char* key = kind == PackKind::World ? "level" : "model";
    return j.contains(key) && j.at(key).is_string() ? j.at(key).get<std::string>() : std::string();
}

bool Project::create(PackKind kind, const std::string& modelPath, Project& out, std::string& error) {
    out = Project();
    out.kind = kind;
    out.modelSource = modelPath;
    out.dirty = true;
    if (kind == PackKind::World) {   // a world: its level, as it is (more models, scripts and a spawn are added after)
        if (!isFormaName(modelPath)) return error = "a world's level is a .scena or .forma (save it from Forma)", false;
        std::vector<uint8_t> level;
        if (!readFileBytes(modelPath, level, 256u << 20)) return error = "can't read " + modelPath, false;
        const std::string name = fs::path(modelPath).filename().string();
        out.files[name] = level;
        out.setManifest(json{{"level", name}});
        return true;
    }
    if (kind != PackKind::Avatar && kind != PackKind::Prop) return error = "make an avatar, a prop or a world", false;
    return buildFrom(kind, modelPath, out.files, error);
}

bool Project::open(const std::string& packagePath, Project& out, std::string& error) {
    out = Project();
    std::vector<uint8_t> bytes;
    if (!readFileBytes(packagePath, bytes, 512u << 20)) return error = "can't read " + packagePath, false;
    if (!readZip(bytes, out.files, error)) return false;
    out.signature = verifyPackage(out.files);
    unsign(out.files);
    out.kind = packKind(out.files);
    if (out.kind == PackKind::Unknown) return error = "not a Spatia package (no avatar.json, prop.json or world.json in it)", false;
    out.path = packagePath;
    return true;
}

bool Project::reloadModel(std::string& error, const std::string& from) {
    const std::string src = from.empty() ? modelSource : from;
    if (src.empty()) return error = "where its model came from isn't known: pick the model", false;
    json j = manifest();
    if (kind == PackKind::World) {
        std::vector<uint8_t> level;
        if (!readFileBytes(src, level, 256u << 20)) return error = "can't read " + src, false;
        const std::string old = modelFile(), name = fs::path(src).filename().string();
        if (!old.empty() && old != name) files.erase(old);
        files[name] = level;
        j["level"] = name;
    } else {
        // made again from the model (its textures found again too); this package's manifest kept, but for "model"
        Files fresh;
        if (!buildFrom(kind, src, fresh, error)) return false;
        const json made = [&] {
            auto it = fresh.find(manifestFile());
            if (it == fresh.end()) return json::object();
            json m = json::parse(it->second.begin(), it->second.end(), nullptr, false);
            return m.is_object() ? m : json::object();
        }();
        const std::string old = modelFile();
        const std::string name = made.contains("model") && made.at("model").is_string() ? made.at("model").get<std::string>() : std::string();
        if (name.empty()) return error = "the model couldn't be packed again", false;
        if (!old.empty() && old != name) files.erase(old);
        for (auto& [n, d] : fresh)
            if (n != manifestFile()) files[n] = std::move(d);
        j["model"] = name;
    }
    modelSource = src;
    setManifest(j);
    return true;
}

bool Project::addFile(const std::string& diskPath, const std::string& nameInPackage, std::string& error) {
    const std::string name = cleanPath(nameInPackage.empty() ? fs::path(diskPath).filename().string() : nameInPackage);
    if (name.empty()) return error = "\"" + nameInPackage + "\" can't be a name in a package", false;
    if (name == SIGNATURE_FILE || name == manifestFile()) return error = name + " is made by the creator itself", false;
    std::vector<uint8_t> d;
    if (!readFileBytes(diskPath, d, 256u << 20)) return error = "can't read " + diskPath, false;
    files[name] = std::move(d);
    touch();
    return true;
}

void Project::removeFile(const std::string& name) {
    if (files.erase(name)) touch();
}

bool Project::save(const std::string& to, const std::string& characterFile, PackReport& report, std::string& error) {
    const std::string target = to.empty() ? path : to;
    if (target.empty()) return error = "where to save it?", false;
    Files out = files;
    PackSignature sig;
    if (!characterFile.empty() && !signWithCharacter(out, characterFile, error, &sig)) return false;
    const std::vector<uint8_t> bytes = writeZip(out);
    if (!writeFileBytes(target, bytes)) return error = "can't write " + target, false;
    report = checkPackage(bytes);
    path = target;
    signature = sig;
    dirty = false;
    return true;
}

} // namespace spatia
