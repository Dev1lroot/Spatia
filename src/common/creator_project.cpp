#include "common/forma_pack.hpp"
#include "common/creator_project.hpp"
#include "common/model.hpp"
#include "engine/image.hpp"
#include <filesystem>
#include <set>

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

std::string Project::iconOf(const std::string& list, const std::string& name) const {
    const json m = manifest();
    if (m.is_object() && m.contains(list) && m.at(list).is_array())
        for (const json& e : m.at(list))
            if (e.is_object() && e.contains("name") && e.at("name") == name && e.contains("icon") && e.at("icon").is_string()) return e.at("icon").get<std::string>();
    return {};
}

bool Project::setIcon(const std::string& list, const std::string& name, const std::string& diskPath, std::string& error) {
    json m = manifest();
    if (!m.is_object() || !m.contains(list) || !m[list].is_array()) return error = std::string(manifestFile()) + " has no \"" + list + "\"", false;
    json* entry = nullptr;
    for (json& e : m[list])
        if (e.is_object() && e.contains("name") && e["name"] == name) entry = &e;
    if (!entry) return error = "no " + list + " entry called \"" + name + "\"", false;
    const std::string was = entry->contains("icon") && (*entry)["icon"].is_string() ? (*entry)["icon"].get<std::string>() : "";
    if (diskPath.empty()) entry->erase("icon");
    else {
        std::vector<uint8_t> d;
        Image img;
        if (!readFileBytes(diskPath, d, 1u << 20)) return error = "can't read " + diskPath + " (a picture of 1 MB at most)", false;
        if (!decodePng(d, img) || img.w <= 0) return error = diskPath + " isn't a PNG or JPEG Spatia reads", false;
        // in icons/, by its own name; another picture there by that name already: a name of its own
        const fs::path dp(diskPath);
        std::string file = cleanPath("icons/" + dp.filename().string());
        if (file.empty()) return error = "\"" + dp.filename().string() + "\" can't be a name in a package", false;
        for (int n = 2; files.count(file) && files[file] != d; ++n) file = cleanPath("icons/" + dp.stem().string() + "-" + std::to_string(n) + dp.extension().string());
        files[file] = std::move(d);
        (*entry)["icon"] = file;
    }
    setManifest(m);
    if (!was.empty() && files.count(was) && manifest().dump().find(json(was).dump()) == std::string::npos) files.erase(was);   // (nothing names it now)
    touch();
    return true;
}

std::string Project::previewFile() const {
    const json m = manifest();
    return m.is_object() && m.contains("preview") && m.at("preview").is_string() ? m.at("preview").get<std::string>() : "";
}

bool Project::setPreview(const std::string& diskPath, std::string& error) {
    json m = manifest();
    if (!m.is_object()) m = json::object();
    const std::string was = previewFile();
    std::vector<uint8_t> d;
    std::string file;
    if (!diskPath.empty()) {
        Image img;
        if (!readFileBytes(diskPath, d, MAX_PREVIEW_BYTES)) return error = "can't read " + diskPath + " (a picture of 4 MB at most)", false;
        if (!decodePng(d, img) || img.w <= 0) return error = diskPath + " isn't a PNG or JPEG Spatia reads", false;
        const std::string ext = d.size() > 1 && d[0] == 0xff ? ".jpg" : ".png";
        file = "preview" + ext;
        for (int n = 2; files.count(file) && file != was; ++n) file = "preview-" + std::to_string(n) + ext;
    }
    m.erase("preview");
    if (!was.empty() && m.dump().find(json(was).dump()) == std::string::npos) files.erase(was);
    if (!file.empty()) files[file] = std::move(d), m["preview"] = file;
    setManifest(m);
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

// ---- a world's places ----

bool Project::hasSpawn() const {
    const json j = manifest();
    return kind == PackKind::World && j.contains("spawn") && j.at("spawn").is_array() && j.at("spawn").size() == 3;
}

std::array<double, 3> Project::spawn() const {
    std::array<double, 3> at{0, 0, 0};
    if (!hasSpawn()) return at;
    const json j = manifest();
    const json& sp = j.at("spawn");
    for (size_t k = 0; k < 3; ++k) at[k] = sp.at(k).is_number() ? sp.at(k).get<double>() : 0;
    return at;
}

void Project::setSpawn(const std::array<double, 3>& at) {
    if (kind != PackKind::World) return;
    json j = manifest();
    j["spawn"] = json::array({at[0], at[1], at[2]});
    setManifest(j);
}

void Project::clearSpawn() {
    json j = manifest();
    if (kind != PackKind::World || !j.contains("spawn")) return;
    j.erase("spawn");
    setManifest(j);
}

size_t Project::objectCount() const {
    const json j = manifest();
    return kind == PackKind::World && j.contains("objects") && j.at("objects").is_array() ? j.at("objects").size() : 0;
}

bool Project::addObject(const std::string& diskPath, const std::array<double, 3>& at, std::string& error, size_t* index) {
    if (kind != PackKind::World) return error = "only a world has objects", false;
    std::vector<uint8_t> bytes;
    if (!readFileBytes(diskPath, bytes, 256u << 20)) return error = "can't read " + diskPath, false;
    // its name in the package: models/<its file's name>, another if a different one is called that already
    const fs::path dp(diskPath);
    std::string name;
    for (int n = 1; n < 1000 && name.empty(); ++n) {
        const std::string c = cleanPath("models/" + (n == 1 ? dp.filename().string() : dp.stem().string() + "-" + std::to_string(n) + dp.extension().string()));
        if (c.empty()) return error = "\"" + dp.filename().string() + "\" can't be a name in a package", false;
        auto it = files.find(c);
        if (it == files.end() || it->second == bytes) name = c;
    }
    if (name.empty()) return error = "too many models called " + dp.filename().string(), false;
    // what it names (its textures), from beside it on disk; one not found is said by the check
    std::vector<std::pair<std::string, std::vector<uint8_t>>> extra;
    for (const auto& [mat, file] : modelFileRefs(bytes, name)) {
        if (findIn(files, file)) continue;
        const std::string from = findBeside(file, diskPath);
        std::vector<uint8_t> d;
        if (!from.empty() && readFileBytes(from, d, 64u << 20)) extra.push_back({cleanPath("textures/" + fs::path(from).filename().string()), std::move(d)});
    }
    files[name] = std::move(bytes);
    for (auto& [n, d] : extra)
        if (!n.empty() && !files.count(n)) files[n] = std::move(d);
    json j = manifest();
    if (!j.contains("objects") || !j.at("objects").is_array()) j["objects"] = json::array();
    j["objects"].push_back(json{{"model", name}, {"position", json::array({at[0], at[1], at[2]})}});
    if (index) *index = j["objects"].size() - 1;
    setManifest(j);
    return true;
}

void Project::removeObject(size_t i) {
    json j = manifest();
    if (kind != PackKind::World || !j.contains("objects") || !j.at("objects").is_array() || i >= j.at("objects").size()) return;
    const json gone = j["objects"][i];
    j["objects"].erase(i);
    setManifest(j);
    if (!gone.is_object() || !gone.contains("model") || !gone.at("model").is_string()) return;
    const std::string mp = cleanPath(gone.at("model").get<std::string>());
    // what is still used: the level, the other objects' models, and all they name
    std::set<const std::vector<uint8_t>*> used;
    auto use = [&](const std::string& model) {
        const auto* d = findIn(files, model);
        if (!d) return;
        used.insert(d);
        for (const auto& [mat, file] : modelFileRefs(*d, model))
            if (const auto* t = findIn(files, file)) used.insert(t);
    };
    use(modelFile());
    for (const json& o : j["objects"])
        if (o.is_object() && o.contains("model") && o.at("model").is_string()) use(o.at("model").get<std::string>());
    for (const json& s : j.value("scripts", json::array()))
        if (s.is_string()) use(s.get<std::string>());
    const auto* d = findIn(files, mp);
    if (!d || used.count(d)) return;
    std::vector<std::string> drop;
    for (const auto& [mat, file] : modelFileRefs(*d, mp))
        if (const auto* t = findIn(files, file); t && !used.count(t))
            for (const auto& [n, data] : files)
                if (&data == t) drop.push_back(n);
    for (const auto& [n, data] : files)
        if (&data == d) drop.push_back(n);
    for (const std::string& n : drop) files.erase(n);
}

} // namespace spatia
