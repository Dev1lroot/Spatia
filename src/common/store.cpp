#include "common/store.hpp"
#include "common/model.hpp"
#include "engine/identity.hpp"
#include "common/archive.hpp"
#include <cstdio>
#include <cstring>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <thread>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace spatia {

static std::string home() {
#ifdef _WIN32
    const char* h = std::getenv("USERPROFILE");
#else
    const char* h = std::getenv("HOME");
#endif
    return h && *h ? h : ".";
}

std::string dataDir() {
    if (const char* d = std::getenv("SPATIA_DATA"); d && *d) return d;   // (tests, a second player on one machine)
#ifdef _WIN32
    if (const char* a = std::getenv("APPDATA"); a && *a) return std::string(a) + "/Spatia";
#endif
    if (const char* x = std::getenv("XDG_DATA_HOME"); x && *x) return std::string(x) + "/spatia";
    return home() + "/.local/share/spatia";
}

std::string userFolder(const std::string& kind) {
    std::string base;
    if (const char* d = std::getenv("SPATIA_DATA"); d && *d) base = std::string(d) + "/" + kind;   // (tests: kept with the rest)
#ifndef _WIN32
    if (base.empty()) {   // (the folder the desktop names: ~/.config/user-dirs.dirs, XDG_PICTURES_DIR="$HOME/Bilder")
        const char* x = std::getenv("XDG_CONFIG_HOME");
        std::ifstream f((x && *x ? std::string(x) : home() + "/.config") + "/user-dirs.dirs");
        const std::string key = kind == "Pictures" ? "XDG_PICTURES_DIR=" : "XDG_VIDEOS_DIR=";
        for (std::string line; std::getline(f, line);) {
            if (line.rfind(key, 0) != 0) continue;
            std::string v = line.substr(key.size());
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
            if (v.rfind("$HOME", 0) == 0) v = home() + v.substr(5);
            if (!v.empty() && v != home() && v != home() + "/") base = v;
        }
    }
#endif
    if (base.empty()) base = home() + "/" + kind;
    const std::string dir = base + "/Spatia";
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir;
}

std::string cacheDir() {
    if (const char* d = std::getenv("SPATIA_DATA"); d && *d) return std::string(d) + "/cache";
#ifdef _WIN32
    if (const char* a = std::getenv("LOCALAPPDATA"); a && *a) return std::string(a) + "/Spatia";
#endif
    if (const char* x = std::getenv("XDG_CACHE_HOME"); x && *x) return std::string(x) + "/spatia";
    return home() + "/.cache/spatia";
}

bool ensureDir(const std::string& path) {
    std::error_code ec;
    fs::create_directories(path, ec);
    return fs::is_directory(path, ec);
}

static bool readJson(const std::string& path, json& out) {
    std::ifstream f(path);
    if (!f) return false;
    out = json::parse(f, nullptr, false);
    return !out.is_discarded() && out.is_object();
}
static bool writeJson(const std::string& path, const json& j) {
    ensureDir(fs::path(path).parent_path().string());
    const std::string s = j.dump(2);
    return writeFileBytes(path, std::vector<uint8_t>(s.begin(), s.end()));
}
template <class T> static void take(const json& j, const char* key, T& v) {
    auto it = j.find(key);
    if (it == j.end()) return;
    try {
        v = it->get<T>();
    } catch (...) {
    }
}

std::string nowText() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char b[32];
    std::strftime(b, sizeof b, "%Y-%m-%d %H:%M", &tm);
    return b;
}

// ---- characters ----
// A .character is a zip: character.json, identity.key, the avatar (its own name, the manifest's "avatar"), and
// character.sig: the key's Ed25519 signature over the SHA-256 of the manifest and of the avatar. Played, it is
// opened into characters/.open/<id>/ (the key, the avatar, the manifest, and the file's size and time it was opened
// from: it is opened again when the file changes).
namespace {
constexpr const char* SEAL_TAG = "spatia-character-1";
std::string charsDir() { return dataDir() + "/characters"; }
std::string stampOf(const std::string& path) {
    std::error_code ec;
    const auto t = fs::last_write_time(path, ec);
    const auto n = fs::file_size(path, ec);
    return std::to_string(n) + ":" + std::to_string(t.time_since_epoch().count());
}
std::vector<uint8_t> sealMessage(const std::vector<uint8_t>& manifest, const std::vector<uint8_t>& avatar) {
    std::vector<uint8_t> m(SEAL_TAG, SEAL_TAG + std::strlen(SEAL_TAG));
    uint8_t h[32];
    sha256(manifest.data(), manifest.size(), h);
    m.insert(m.end(), h, h + 32);
    sha256(avatar.data(), avatar.size(), h);
    m.insert(m.end(), h, h + 32);
    return m;
}
std::vector<uint8_t> bytesOf(const std::string& s) { return {s.begin(), s.end()}; }
bool fromHex(const std::string& hex, uint8_t* out, size_t n) {
    if (hex.size() != n * 2) return false;
    for (size_t i = 0; i < n; ++i) {
        unsigned v = 0;
        if (std::sscanf(hex.c_str() + i * 2, "%2x", &v) != 1) return false;
        out[i] = uint8_t(v);
    }
    return true;
}
// a key's PEM read (through a file: Identity reads from one), in a folder of its own
bool keyFromPem(const std::vector<uint8_t>& pem, const std::string& dir, Identity& id, std::string& error) {
    ensureDir(dir);
    const std::string kp = dir + "/identity.key";
    if (!writeFileBytes(kp, pem)) return error = "can't write " + kp, false;
    std::error_code ec;
    fs::permissions(kp, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
    return id.loadOrCreate(kp, error);
}
std::string safeId(const std::string& name) {
    std::string id;
    for (char ch : name) id += std::isalnum(static_cast<unsigned char>(ch)) ? char(std::tolower(static_cast<unsigned char>(ch))) : '_';
    return id.empty() ? std::string("character") : id;
}
std::string freeId(const std::string& name) {
    std::error_code ec;
    for (int n = 0;; ++n) {
        const std::string id = safeId(name) + (n ? "_" + std::to_string(n) : "");
        if (!fs::exists(charsDir() + "/" + id + ".character", ec) && !fs::exists(charsDir() + "/" + id, ec)) return id;
    }
}
} // namespace

std::string Character::file() const { return charsDir() + "/" + id + ".character"; }
std::string Character::homeDir() const { return dataDir() + "/homes/" + uuid; }   // (by its signature: a renamed one's too)
std::string Character::dir() const { return charsDir() + "/.open/" + id; }
std::string Character::avatarPath() const {
    std::error_code ec;
    if (!avatarName.empty() && fs::is_regular_file(dir() + "/avatar.avatar", ec)) return dir() + "/avatar.avatar";
    return {};
}
std::string Character::keyPath() const { return dir() + "/identity.key"; }
bool Character::hasAvatar() const { return !avatarPath().empty(); }

namespace characters {

std::string folder() { return charsDir(); }

std::string cleanName(const std::string& name) {
    std::string o;
    for (unsigned char c : name)
        if (c >= 32 && c != 127) o += char(c);   // (UTF-8 kept as it is)
    while (!o.empty() && o.back() == ' ') o.pop_back();
    while (!o.empty() && o.front() == ' ') o.erase(o.begin());
    if (o.size() > MAX_NAME) o.resize(MAX_NAME);
    return o;
}

static json manifestOf(const Character& c) {
    return {{"format", "Spatia character"}, {"version", 1}, {"name", c.name}, {"created", c.created}, {"uuid", c.uuid},
            {"avatar", c.avatarName.empty() ? std::string() : c.avatarName},
            {"settings", {{"heightCm", c.heightCm}, {"avatarParams", toHex(c.avatarParams.data(), c.avatarParams.size())}}}};
}
static void fromManifest(const json& j, Character& c) {
    take(j, "name", c.name);
    take(j, "created", c.created);
    take(j, "uuid", c.uuid);
    take(j, "avatar", c.avatarName);
    if (auto it = j.find("settings"); it != j.end() && it->is_object()) {
        take(*it, "heightCm", c.heightCm);
        std::string hex;
        take(*it, "avatarParams", hex);
        c.avatarParams.assign(std::min<size_t>(hex.size() / 2, 512), 0);
        if (!fromHex(hex.substr(0, c.avatarParams.size() * 2), c.avatarParams.data(), c.avatarParams.size())) c.avatarParams.clear();
    }
    c.heightCm = std::clamp(c.heightCm, 0.0f, 2000.0f);
    c.avatarName = fs::path(c.avatarName).filename().string();
}

// the character's file written from its opened folder (the key, the avatar there) and its fields, sealed
static bool write(Character& c, std::string& error) {
    std::vector<uint8_t> key, avatar;
    {   // (the key: its player's alone)
        std::error_code ec;
        fs::permissions(c.keyPath(), fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
    }
    if (!readFileBytes(c.keyPath(), key, 1u << 16)) return error = "its key is missing (" + c.keyPath() + ")", false;
    if (!c.avatarName.empty() && !readFileBytes(c.dir() + "/avatar.avatar", avatar)) c.avatarName.clear();
    Identity id;
    if (!id.loadOrCreate(c.keyPath(), error)) return false;
    c.uuid = uuidFromKey(id.publicKey());
    json mj = manifestOf(c);
    mj["publicKey"] = toHex(id.publicKey().data(), id.publicKey().size());
    const std::vector<uint8_t> manifest = bytesOf(mj.dump(2));
    const Signature sig = id.sign(sealMessage(manifest, avatar));
    Files f;
    f["character.json"] = manifest;
    f["identity.key"] = key;
    if (!c.avatarName.empty()) f[c.avatarName] = avatar;
    f["character.sig"] = bytesOf(toHex(sig.data(), sig.size()));
    const std::vector<uint8_t> zip = writeZip(f);
    ensureDir(charsDir());
    const std::string tmp = c.file() + ".part";
    if (!writeFileBytes(tmp, zip)) return error = "can't write " + c.file(), false;
    std::error_code ec;
    fs::permissions(tmp, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
    if (!replaceFile(tmp, c.file())) return error = "can't write " + c.file(), false;
    writeJson(c.dir() + "/character.json", mj);
    const std::string st = stampOf(c.file());
    writeFileBytes(c.dir() + "/stamp", bytesOf(st));
    return true;
}

bool read(const std::vector<uint8_t>& bytes, Character& c, std::vector<uint8_t>& key, std::vector<uint8_t>& avatar, std::string& error) {
    Files f;
    if (!readZip(bytes, f, error, 300u << 20, 16)) return false;
    auto get = [&](const std::string& n) -> const std::vector<uint8_t>* {
        auto it = f.find(n);
        return it == f.end() ? nullptr : &it->second;
    };
    const auto* man = get("character.json");
    const auto* k = get("identity.key");
    const auto* sigHex = get("character.sig");
    if (!man || !k || !sigHex) return error = "not a Spatia character (it needs character.json, identity.key and character.sig)", false;
    const json j = json::parse(man->begin(), man->end(), nullptr, false);
    if (!j.is_object() || !(j.contains("format") && j.at("format") == "Spatia character")) return error = "its character.json isn't a Spatia character's", false;
    fromManifest(j, c);
    if (cleanName(c.name).empty()) return error = "it has no name", false;
    c.name = cleanName(c.name);
    avatar.clear();
    if (!c.avatarName.empty()) {
        const auto* a = get(c.avatarName);
        if (!a) return error = "its avatar " + c.avatarName + " isn't in it", false;
        avatar = *a;
    }
    // the seal: the key in it signed the manifest and the avatar, and is the one the manifest names
    PublicKey pub{};
    Signature sig{};
    if (!j.contains("publicKey") || !j.at("publicKey").is_string() || !fromHex(j.at("publicKey").get<std::string>(), pub.data(), pub.size())) return error = "its manifest names no key", false;
    if (!fromHex(std::string(sigHex->begin(), sigHex->end()), sig.data(), sig.size())) return error = "its seal is unreadable", false;
    if (!verifySignature(pub, sealMessage(*man, avatar), sig)) return error = "its seal is broken: it was changed after it was made", false;
    if (!c.uuid.empty() && c.uuid != uuidFromKey(pub)) return error = "its uuid isn't its key's", false;
    c.uuid = uuidFromKey(pub);
    key = *k;
    return true;
}

// a character's file opened into its folder, unless it is already (as the file is now)
static bool open(Character& c, std::string& error) {
    const std::string st = stampOf(c.file());
    std::vector<uint8_t> was;
    json j;
    if (readFileBytes(c.dir() + "/stamp", was, 256) && std::string(was.begin(), was.end()) == st && readJson(c.dir() + "/character.json", j)) {
        fromManifest(j, c);
        return !cleanName(c.name).empty() || (error = "it has no name", false);
    }
    std::vector<uint8_t> bytes, key, avatar;
    if (!readFileBytes(c.file(), bytes, 300u << 20)) return error = "can't read " + c.file(), false;
    if (!read(bytes, c, key, avatar, error)) return false;
    std::error_code ec;
    fs::remove_all(c.dir(), ec);
    Identity id;
    if (!keyFromPem(key, c.dir(), id, error)) return false;
    if (uuidFromKey(id.publicKey()) != c.uuid) return error = "its key isn't the one it was sealed with", false;
    if (!c.avatarName.empty() && !writeFileBytes(c.dir() + "/avatar.avatar", avatar)) return error = "can't open its avatar", false;
    writeJson(c.dir() + "/character.json", manifestOf(c));
    writeFileBytes(c.dir() + "/stamp", bytesOf(st));
    return true;
}

// characters kept as folders (before .character files): each made into a file, the folder put aside (.old/)
static void migrate() {
    std::error_code ec;
    std::vector<fs::path> old;
    for (const auto& e : fs::directory_iterator(charsDir(), ec))
        if (e.is_directory() && e.path().filename().string()[0] != '.' && fs::is_regular_file(e.path() / "character.json", ec)) old.push_back(e.path());
    for (const fs::path& d : old) {
        json j;
        if (!readJson((d / "character.json").string(), j) || !fs::is_regular_file(d / "identity.key", ec)) continue;
        Character c;
        take(j, "name", c.name);
        take(j, "created", c.created);
        take(j, "heightCm", c.heightCm);
        if (cleanName(c.name).empty()) continue;
        c.id = d.filename().string();
        if (fs::exists(c.file(), ec)) continue;
        ensureDir(c.dir());
        fs::copy_file(d / "identity.key", c.keyPath(), fs::copy_options::overwrite_existing, ec);
        for (const char* a : {"avatar.spatia", "avatar.forma"})
            if (fs::is_regular_file(d / a, ec)) {
                fs::copy_file(d / a, c.dir() + "/avatar.avatar", fs::copy_options::overwrite_existing, ec);
                c.avatarName = c.name + ".avatar";
                break;
            }
        std::string err;
        if (!write(c, err)) continue;
        ensureDir(charsDir() + "/.old");
        fs::rename(d, charsDir() + "/.old/" + c.id, ec);
    }
}

std::vector<Character> list() {
    std::vector<Character> out;
    std::error_code ec;
    migrate();
    for (const auto& e : fs::directory_iterator(charsDir(), ec)) {
        if (!e.is_regular_file() || e.path().extension() != ".character") continue;
        Character c;
        c.id = e.path().stem().string();
        if (c.id.empty() || c.id[0] == '.') continue;
        std::string err;
        if (!open(c, err)) {
            std::fprintf(stderr, "%s: %s\n", e.path().string().c_str(), err.c_str());
            continue;
        }
        out.push_back(c);
    }
    std::sort(out.begin(), out.end(), [](const Character& a, const Character& b) { return a.created > b.created; });
    return out;
}

std::optional<Character> create(const std::string& nameIn, std::string& error) {
    const std::string name = cleanName(nameIn);
    if (name.empty()) return error = "a character needs a name", std::nullopt;
    Character c;
    c.name = name;
    c.created = nowText();
    c.id = freeId(name);
    std::error_code ec;
    fs::remove_all(c.dir(), ec);
    if (!ensureDir(c.dir())) return error = "can't make " + c.dir(), std::nullopt;
    Identity id;
    if (!id.loadOrCreate(c.keyPath(), error)) return std::nullopt;
    if (!write(c, error)) return std::nullopt;
    return c;
}

std::optional<Character> importFile(const std::string& path, std::string& error) {
    std::vector<uint8_t> bytes, key, avatar;
    if (!readFileBytes(path, bytes, 300u << 20)) return error = "can't read " + path, std::nullopt;
    Character c;
    if (!read(bytes, c, key, avatar, error)) return std::nullopt;
    std::error_code ec;
    for (const Character& o : list())
        if (o.uuid == c.uuid) {
            if (fs::equivalent(o.file(), path, ec)) return o;   // (it is one of ours already)
            return error = "you have this character already: " + o.name, std::nullopt;
        }
    c.id = freeId(c.name);
    fs::remove_all(c.dir(), ec);
    Identity id;
    if (!keyFromPem(key, c.dir(), id, error)) return std::nullopt;
    if (uuidFromKey(id.publicKey()) != c.uuid) return error = "its key isn't the one it was sealed with", std::nullopt;
    if (!c.avatarName.empty() && !writeFileBytes(c.dir() + "/avatar.avatar", avatar)) return error = "can't keep its avatar", std::nullopt;
    if (!write(c, error)) return std::nullopt;
    return c;
}

bool exportTo(const Character& c, const std::string& path, std::string& error) {
    std::vector<uint8_t> bytes;
    if (!readFileBytes(c.file(), bytes, 300u << 20)) return error = "can't read " + c.file(), false;
    if (!writeFileBytes(path, bytes)) return error = "can't write " + path, false;
    std::error_code ec;
    fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);   // (it holds the key)
    return true;
}

bool setHeight(Character& c, float cm) {
    c.heightCm = std::clamp(cm, 0.0f, 2000.0f);
    std::string err;
    return write(c, err);
}

bool setAvatarParams(Character& c, const std::vector<uint8_t>& params) {
    c.avatarParams = params;
    std::string err;
    return write(c, err);
}

bool rename(Character& c, const std::string& name) {
    const std::string n = cleanName(name);
    if (n.empty()) return false;
    c.name = n;
    std::string err;
    return write(c, err);
}

bool setAvatar(Character& c, const std::string& path, std::string& error) {
    const std::string dst = c.dir() + "/avatar.avatar";
    std::error_code ec;
    if (path.empty()) {
        fs::remove(dst, ec);
        c.avatarName.clear(), c.avatarParams.clear();
        return write(c, error);
    }
    // an .avatar as it is; any other model packed with its textures and its avatar.json; read once to be sure it can be
    std::vector<uint8_t> bytes;
    if (!packModelFile(path, bytes, error)) return false;
    Model m;
    if (!loadModel(bytes, m, error, {}, true)) return false;
    if (!writeFileBytes(dst, bytes)) return error = "can't write " + dst, false;
    c.avatarParams.clear();   // (another avatar: another menu)
    std::string name = fs::path(path).stem().string();
    if (name.empty() || name[0] == '.') name = "avatar";
    if (name == "character" || name == "identity") name += "_avatar";
    c.avatarName = name + ".avatar";
    return write(c, error);
}

bool remove(const Character& c) {
    std::error_code ec;
    if (c.id.empty() || c.id.find('/') != std::string::npos || c.id.find("..") != std::string::npos) return false;
    fs::remove_all(c.dir(), ec);
    if (c.uuid.size() == 36 && c.uuid.find_first_not_of("0123456789abcdef-") == std::string::npos) fs::remove_all(c.homeDir(), ec);
    return fs::remove(c.file(), ec);
}

} // namespace characters

// ---- peers ----
void PeerBook::load() {
    peers_.clear();
    json j;
    if (!readJson(dataDir() + "/peers.json", j)) return;
    for (auto& [uuid, v] : j.items()) {
        if (!v.is_object()) continue;
        PeerPrefs p;
        take(v, "name", p.name);
        take(v, "volume", p.volume);
        take(v, "muted", p.muted);
        take(v, "hideAvatar", p.hideAvatar);
        take(v, "shaders", p.shaders);
        take(v, "scripts", p.scripts);
        take(v, "blocked", p.blocked);
        take(v, "showAvatar", p.showAvatar);
        p.volume = std::clamp(p.volume, 0.0f, 2.0f);
        peers_[uuid] = p;
    }
}

void PeerBook::save() const {
    json j = json::object();
    for (const auto& [uuid, p] : peers_)
        j[uuid] = {{"name", p.name}, {"volume", p.volume}, {"muted", p.muted}, {"hideAvatar", p.hideAvatar}, {"shaders", p.shaders}, {"scripts", p.scripts},
                   {"blocked", p.blocked}, {"showAvatar", p.showAvatar}};
    writeJson(dataDir() + "/peers.json", j);
}

PeerPrefs& PeerBook::get(const std::string& uuid) { return peers_[uuid]; }
const PeerPrefs* PeerBook::find(const std::string& uuid) const {
    auto it = peers_.find(uuid);
    return it == peers_.end() ? nullptr : &it->second;
}
std::vector<std::string> PeerBook::blocked() const {
    std::vector<std::string> out;
    for (const auto& [uuid, p] : peers_)
        if (p.blocked) out.push_back(uuid);
    return out;
}

// ---- settings ----
void Settings::load() {
    json j;
    if (!readJson(dataDir() + "/settings.json", j)) return;
    take(j, "lastCharacter", lastCharacter);
    take(j, "joinHost", joinHost);
    if (auto it = j.find("played"); it != j.end() && it->is_array())
        for (const auto& p : *it)
            if (p.is_object() && played.size() < 6 && p.contains("host") && p["host"].is_string()) {
                Played g;
                take(p, "host", g.host), take(p, "name", g.name), take(p, "port", g.port);
                played.push_back(g);
            }
    take(j, "joinPort", joinPort);
    take(j, "hostPort", hostPort);
    take(j, "hostLevel", hostLevel);
    take(j, "showCustomShaders", showCustomShaders);
    take(j, "avatarScripts", avatarScripts);
    take(j, "masterVolume", masterVolume);
    take(j, "voiceVolume", voiceVolume);
    take(j, "micGain", micGain);
    take(j, "pushToTalk", pushToTalk);
    take(j, "micOn", micOn);
    take(j, "micDevice", micDevice);
    take(j, "echoCancel", echoCancel), take(j, "denoise", denoise), take(j, "autoGain", autoGain);
    take(j, "echoGuard", echoGuard), take(j, "voiceOnly", voiceOnly);
    take(j, "noiseDb", noiseDb), take(j, "gateDb", gateDb);
    if (j.contains("eq") && j.at("eq").is_array())
        for (size_t i = 0; i < 5 && i < j.at("eq").size(); ++i)
            if (j.at("eq").at(i).is_number()) eq[i] = std::clamp(j.at("eq").at(i).get<float>(), -12.0f, 12.0f);
    take(j, "speakerDevice", speakerDevice);
    take(j, "vsync", vsync);
    take(j, "mouseSpeed", mouseSpeed);
    take(j, "unknownSources", unknownSources), take(j, "penWalls", penWalls), take(j, "browser", browser), take(j, "hostStreams", hostStreams);
    take(j, "avatarProtection", avatarProtection);
    avatarProtection = std::clamp(avatarProtection, 0, 4);
    take(j, "editUnit", editUnit), take(j, "editStep", editStep), take(j, "editSides", editSides);
    editSides = std::clamp(editSides, 3, 24);
    if (editUnit != "mm" && editUnit != "m") editUnit = "cm";
    editStep = std::isfinite(editStep) ? std::clamp(editStep, 0.0f, 1.0f) : 0.01f;
    if (browser != "raccoon") browser = "firefox";
    take(j, "fov", fov), take(j, "fullscreen", fullscreen), take(j, "maxFps", maxFps), take(j, "brightness", brightness), take(j, "gamma", gamma);
    take(j, "shadows", shadows), take(j, "shadowDistance", shadowDistance), take(j, "softShadows", softShadows), take(j, "lighting", lighting);
    take(j, "reflections", reflections), take(j, "globalIllumination", globalIllumination);
    globalIllumination = std::clamp(globalIllumination, 0, 3);
    reflections = std::clamp(reflections, 0, 3);
    take(j, "avatarLights", avatarLights), take(j, "fog", fog), take(j, "mirrorQuality", mirrorQuality), take(j, "textureQuality", textureQuality);
    take(j, "anisotropy", anisotropy), take(j, "invertY", invertY), take(j, "vrTurnsSmoothly", vrSmoothTurn), take(j, "lasers", lasers), take(j, "keyboardDesktop", keyboardDesktop), take(j, "titleBarBelow", titleBarBelow), take(j, "cornerRadius", cornerRadius), take(j, "antialias", antialias), take(j, "sharpen", sharpen), take(j, "ambientOcclusion", ambientOcclusion), take(j, "bloom", bloom), take(j, "aoStrength", aoStrength), take(j, "bloomStrength", bloomStrength), take(j, "vrTurnDegrees", vrTurnDegrees);
    take(j, "taaBlend", taaBlend), take(j, "aoRadius", aoRadius), take(j, "cameraRes", cameraRes);
    take(j, "renderScale", renderScale), take(j, "vrScale", vrScale), take(j, "vrMirror", vrMirror), take(j, "foveation", foveation), take(j, "keepSmooth", keepSmooth);
    renderScale = std::clamp(renderScale, 50, 150), vrScale = std::clamp(vrScale, 50, 150), vrMirror = std::clamp(vrMirror, 0, 2), foveation = std::clamp(foveation, 0, 3);
    taaBlend = std::isfinite(taaBlend) ? std::clamp(taaBlend, 0.03f, 0.3f) : 0.1f;
    aoRadius = std::isfinite(aoRadius) ? std::clamp(aoRadius, 0.15f, 1.5f) : 0.45f;
    cameraRes = std::clamp(cameraRes, 0, 2);
    fov = std::clamp(fov, 40, 120), brightness = std::clamp(brightness, 25, 250), gamma = std::clamp(gamma, 50, 200);
    shadows = std::clamp(shadows, 0, 3), shadowDistance = std::clamp(shadowDistance, 5, 80), lighting = std::clamp(lighting, 0, 1);
    mirrorQuality = std::clamp(mirrorQuality, 0, 2), textureQuality = std::clamp(textureQuality, 0, 2), anisotropy = std::clamp(anisotropy, 1, 16);
    vrTurnDegrees = std::clamp(vrTurnDegrees, 10, 90);
    cornerRadius = std::isfinite(cornerRadius) ? std::clamp(cornerRadius, 0.0f, 40.0f) : 10.0f;
    antialias = std::clamp(antialias, 0, 9);
    sharpen = std::isfinite(sharpen) ? std::clamp(sharpen, 0.0f, 1.0f) : 0.2f;
    aoStrength = std::isfinite(aoStrength) ? std::clamp(aoStrength, 0.0f, 1.5f) : 0.8f;
    bloomStrength = std::isfinite(bloomStrength) ? std::clamp(bloomStrength, 0.0f, 2.0f) : 0.6f;
    take(j, "horizon", horizon);
    take(j, "apiOn", apiOn), take(j, "apiLan", apiLan), take(j, "apiPort", apiPort), take(j, "apiToken", apiToken);
    take(j, "oscOn", oscOn), take(j, "oscLan", oscLan), take(j, "oscPort", oscPort);
    if (horizon.size() != 16 || !std::all_of(horizon.begin(), horizon.end(), [](float f) { return std::isfinite(f) && std::fabs(f) < 100; }))
        horizon.clear();
    if (auto it = j.find("controls"); it != j.end() && it->is_object())
        for (auto& [k, v] : it->items())
            if (v.is_array() && v.size() == 2 && v[0].is_number_integer() && v[1].is_number_integer()) binds[k] = {v[0].get<int>(), v[1].get<int>()};
}

int Settings::profile(bool dlss) const {
    for (int p = 0; p < PROFILES; ++p) {
        Settings t = *this;
        t.setProfile(p, dlss);
        if (t.shadows == shadows && t.shadowDistance == shadowDistance && t.softShadows == softShadows && t.lighting == lighting &&
            t.reflections == reflections && t.globalIllumination == globalIllumination &&
            t.mirrorQuality == mirrorQuality && t.textureQuality == textureQuality && t.anisotropy == anisotropy && t.avatarLights == avatarLights &&
            t.antialias == antialias && t.ambientOcclusion == ambientOcclusion && t.bloom == bloom)
            return p;
    }
    return -1;
}

void Settings::setProfile(int p, bool dlss) {
    static const struct {
        int shadows, dist;
        bool soft;
        int lighting, mirror, tex, aniso;
        bool lights;
        int aa;
        bool ao, bloom;
    } P[PROFILES] = {{0, 12, false, 0, 0, 1, 1, false, 0, false, false}, {1, 14, true, 1, 1, 2, 4, true, 1, false, false},
                     {2, 18, true, 1, 2, 2, 8, true, 7, true, false}, {3, 30, true, 1, 2, 2, 16, true, 6, true, true}};   // (medium DLSS, high DLAA)
    const auto& q = P[std::clamp(p, 0, PROFILES - 1)];
    shadows = q.shadows, shadowDistance = q.dist, softShadows = q.soft, lighting = q.lighting, mirrorQuality = q.mirror, textureQuality = q.tex;
    anisotropy = q.aniso, avatarLights = q.lights, antialias = q.aa, ambientOcclusion = q.ao, bloom = q.bloom;
    reflections = std::clamp(p, 0, 3);   // (off, low, medium, high: as the profile)
    globalIllumination = std::clamp(p, 0, 3);
    if (dlss && p < 3) antialias = p == 0 ? 9 : p == 1 ? 8 : 7;   // (performance, balanced, quality: faster than the pixels it stands in for)
}
void Settings::nowPlayed(const std::string& host, uint16_t port, const std::string& name) {
    std::erase_if(played, [&](const Played& p) { return p.host == host && p.port == port; });
    played.insert(played.begin(), {host, name, port});
    if (played.size() > 6) played.resize(6);
    save();
}
void Settings::save() const {
    json games = json::array();
    for (const Played& p : played) games.push_back({{"host", p.host}, {"port", p.port}, {"name", p.name}});
    writeJson(dataDir() + "/settings.json",
              {{"lastCharacter", lastCharacter}, {"joinHost", joinHost}, {"joinPort", joinPort}, {"played", games}, {"hostPort", hostPort},
               {"hostLevel", hostLevel}, {"showCustomShaders", showCustomShaders}, {"avatarScripts", avatarScripts}, {"masterVolume", masterVolume},
               {"voiceVolume", voiceVolume}, {"micGain", micGain}, {"pushToTalk", pushToTalk}, {"micOn", micOn},
               {"micDevice", micDevice}, {"speakerDevice", speakerDevice},
               {"echoCancel", echoCancel}, {"echoGuard", echoGuard}, {"voiceOnly", voiceOnly}, {"denoise", denoise}, {"autoGain", autoGain}, {"noiseDb", noiseDb}, {"gateDb", gateDb},
               {"eq", {eq[0], eq[1], eq[2], eq[3], eq[4]}}, {"vsync", vsync}, {"mouseSpeed", mouseSpeed},
               {"unknownSources", unknownSources}, {"penWalls", penWalls}, {"editUnit", editUnit}, {"editStep", editStep}, {"editSides", editSides}, {"browser", browser}, {"hostStreams", hostStreams}, {"avatarProtection", avatarProtection}, {"fov", fov}, {"fullscreen", fullscreen}, {"maxFps", maxFps}, {"brightness", brightness},
               {"gamma", gamma}, {"shadows", shadows}, {"shadowDistance", shadowDistance}, {"softShadows", softShadows}, {"lighting", lighting},
               {"reflections", reflections}, {"globalIllumination", globalIllumination}, {"foveation", foveation}, {"avatarLights", avatarLights}, {"fog", fog}, {"mirrorQuality", mirrorQuality}, {"textureQuality", textureQuality},
               {"anisotropy", anisotropy}, {"invertY", invertY}, {"vrTurnsSmoothly", vrSmoothTurn}, {"lasers", lasers}, {"keyboardDesktop", keyboardDesktop}, {"titleBarBelow", titleBarBelow}, {"cornerRadius", cornerRadius}, {"antialias", antialias}, {"sharpen", sharpen}, {"ambientOcclusion", ambientOcclusion}, {"bloom", bloom}, {"aoStrength", aoStrength}, {"bloomStrength", bloomStrength}, {"vrTurnDegrees", vrTurnDegrees}, {"taaBlend", taaBlend}, {"aoRadius", aoRadius}, {"cameraRes", cameraRes}, {"renderScale", renderScale}, {"vrScale", vrScale}, {"vrMirror", vrMirror}, {"keepSmooth", keepSmooth}, {"horizon", horizon}, {"apiOn", apiOn}, {"apiLan", apiLan}, {"apiPort", apiPort}, {"apiToken", apiToken}, {"oscOn", oscOn}, {"oscLan", oscLan}, {"oscPort", oscPort},
               {"controls", [&] {
                    json c = json::object();
                    for (const auto& [k, v] : binds) c[k] = {v[0], v[1]};
                    return c;
                }()}});
}

// ---- assets ----
namespace assets {
bool validHash(const std::string& h) {
    return h.size() == 64 && std::all_of(h.begin(), h.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
std::string path(const std::string& hash) { return cacheDir() + "/assets/" + hash + ".forma"; }
bool has(const std::string& hash) {
    std::error_code ec;
    return validHash(hash) && fs::is_regular_file(path(hash), ec);
}
std::string put(const std::vector<uint8_t>& bytes) {
    const std::string h = sha256Hex(bytes);
    putAs(h, bytes);
    return h;
}
void putAs(const std::string& h, const std::vector<uint8_t>& bytes) {
    if (has(h)) return;
    ensureDir(cacheDir() + "/assets");
    static std::atomic<unsigned> n{0};   // (whole when it has its name: read on other threads, by other games)
    const std::string part = path(h) + "." + std::to_string(std::hash<std::thread::id>()(std::this_thread::get_id()) % 100000) + "-" + std::to_string(n++) + ".part";
    std::error_code ec;
    if (!writeFileBytes(part, bytes) || !replaceFile(part, path(h))) fs::remove(part, ec);
}
bool get(const std::string& hash, std::vector<uint8_t>& out) {
    if (!validHash(hash) || !readFileBytes(path(hash), out)) return false;
    if (sha256Hex(out) != hash) {   // (spoilt on disk: as if it were not there)
        std::error_code ec;
        fs::remove(path(hash), ec);
        return false;
    }
    return true;
}
} // namespace assets

// ---- the host's ----
void HostConfig::fromJson(const json& j) {
    take(j, "password", password);
    take(j, "port", port);
    take(j, "level", level);
    take(j, "lan", lan);
    if (auto it = j.find("policy"); it != j.end() && it->is_object()) {
        const json& p = *it;
        take(p, "serverName", policy.serverName);
        take(p, "maxPlayers", policy.maxPlayers);
        take(p, "customAvatars", policy.customAvatars), take(p, "protectedAvatars", policy.protectedAvatars);
        take(p, "maxAvatarBytes", policy.maxAvatarBytes);
        take(p, "maxAvatarTriangles", policy.maxAvatarTriangles);
        take(p, "minAvatarCm", policy.minAvatarCm), take(p, "maxAvatarCm", policy.maxAvatarCm);
        take(p, "props", policy.props);
        take(p, "maxPropBytes", policy.maxPropBytes);
        take(p, "maxPropTriangles", policy.maxPropTriangles);
        std::vector<float> sz;
        take(p, "maxPropSize", sz);
        if (sz.size() == 3) policy.maxPropSize = {sz[0], sz[1], sz[2]};
        take(p, "maxPropsPerPlayer", policy.maxPropsPerPlayer);
        take(p, "customShaders", policy.customShaders);
        take(p, "avatarScripts", policy.avatarScripts);
        take(p, "propScripts", policy.propScripts);
        take(p, "screens", policy.screens);
        take(p, "maxScreensPerPlayer", policy.maxScreensPerPlayer);
        take(p, "mirrors", policy.mirrors), take(p, "browsers", policy.browsers), take(p, "pens", policy.pens);
        take(p, "editor", policy.editor);
    }
    {
        std::vector<std::string> wrong;
        if (j.contains("rulesSeen")) rulesSeen = readGameRules(j.at("rulesSeen"), wrong);
        if (j.contains("ownRules")) ownRules = readGameRules(j.at("ownRules"), wrong);
    }
    // what players may do: the defaults, and each one the admin set (by signature)
    auto abilities = [](const json& o, Abilities& a) {
        take(o, "interact", a.interact), take(o, "props", a.props), take(o, "maxProps", a.maxProps);
        take(o, "maxPropTriangles", a.maxPropTriangles);
        std::vector<float> sz;
        take(o, "maxPropSize", sz);
        if (sz.size() == 3) a.maxPropSize = {sz[0], sz[1], sz[2]};
        take(o, "mirrors", a.mirrors), take(o, "browsers", a.browsers), take(o, "pens", a.pens);
        take(o, "editor", a.editor), take(o, "physWand", a.physWand), take(o, "magnet", a.magnet);
    };
    if (auto it = j.find("abilities"); it != j.end() && it->is_object()) {
        if (auto d = it->find("defaults"); d != it->end() && d->is_object()) abilities(*d, defaults);
        if (auto ps = it->find("players"); ps != it->end() && ps->is_object())
            for (auto e = ps->begin(); e != ps->end() && players.size() < 10000; ++e) {
                if (!e.value().is_object() || e.key().empty() || e.key().size() > 128) continue;
                Known k;
                k.abilities = defaults;
                take(e.value(), "name", k.name);
                abilities(e.value(), k.abilities);
                players[e.key()] = k;
            }
    }
}
json HostConfig::abilitiesJson() const {
    auto one = [](const Abilities& a) {
        return json{{"interact", a.interact}, {"props", a.props}, {"maxProps", a.maxProps}, {"maxPropTriangles", a.maxPropTriangles},
                    {"maxPropSize", {a.maxPropSize.x, a.maxPropSize.y, a.maxPropSize.z}}, {"mirrors", a.mirrors}, {"browsers", a.browsers},
                    {"pens", a.pens}, {"editor", a.editor}, {"physWand", a.physWand}, {"magnet", a.magnet}};
    };
    json ps = json::object();
    for (const auto& [uuid, k] : players) {
        json o = one(k.abilities);
        o["name"] = k.name;
        ps[uuid] = o;
    }
    return {{"defaults", one(defaults)}, {"players", ps}};
}
json HostConfig::toJson() const {
    const Policy& p = policy;
    return {{"password", password}, {"port", port}, {"level", level}, {"lan", lan},
            {"policy",
             {{"serverName", p.serverName}, {"maxPlayers", p.maxPlayers}, {"customAvatars", p.customAvatars}, {"protectedAvatars", p.protectedAvatars},
              {"maxAvatarBytes", p.maxAvatarBytes}, {"maxAvatarTriangles", p.maxAvatarTriangles},
              {"minAvatarCm", p.minAvatarCm}, {"maxAvatarCm", p.maxAvatarCm}, {"props", p.props},
              {"maxPropBytes", p.maxPropBytes}, {"maxPropTriangles", p.maxPropTriangles},
              {"maxPropSize", {p.maxPropSize.x, p.maxPropSize.y, p.maxPropSize.z}}, {"maxPropsPerPlayer", p.maxPropsPerPlayer},
              {"customShaders", p.customShaders}, {"avatarScripts", p.avatarScripts}, {"propScripts", p.propScripts}, {"screens", p.screens},
              {"maxScreensPerPlayer", p.maxScreensPerPlayer}, {"mirrors", p.mirrors}, {"browsers", p.browsers}, {"pens", p.pens}, {"editor", p.editor}}}, {"abilities", abilitiesJson()}, {"rulesSeen", rulesSeen.toJson()}, {"ownRules", ownRules.toJson()}};
}
void HostConfig::load() {
    json j;
    if (readJson(dataDir() + "/host.json", j)) fromJson(j);
}
void HostConfig::save() const { writeJson(dataDir() + "/host.json", toJson()); }

// ---- instances ----
namespace instances {
static std::string dir() { return dataDir() + "/instances"; }
std::vector<Instance> list() {
    std::vector<Instance> out;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir(), ec)) {
        if (e.path().extension() != ".json") continue;
        json j;
        if (!readJson(e.path().string(), j)) continue;
        Instance in;
        in.id = e.path().stem().string();
        take(j, "name", in.name);
        take(j, "lastPlayed", in.lastPlayed);
        if (auto it = j.find("host"); it != j.end() && it->is_object()) in.cfg.fromJson(*it);
        if (in.name.empty()) in.name = in.cfg.policy.serverName.empty() ? in.id : in.cfg.policy.serverName;
        out.push_back(in);
    }
    std::sort(out.begin(), out.end(), [](const Instance& a, const Instance& b) { return a.lastPlayed > b.lastPlayed; });
    return out;
}
bool save(Instance& in) {
    std::error_code ec;
    if (in.id.empty())
        for (int n = 0;; ++n) {
            std::string id;
            for (char ch : in.name) id += std::isalnum(static_cast<unsigned char>(ch)) ? char(std::tolower(static_cast<unsigned char>(ch))) : '_';
            if (id.empty()) id = "instance";
            if (n) id += "_" + std::to_string(n);
            if (!fs::exists(dir() + "/" + id + ".json", ec)) {
                in.id = id;
                break;
            }
        }
    return writeJson(dir() + "/" + in.id + ".json", {{"name", in.name}, {"lastPlayed", in.lastPlayed}, {"host", in.cfg.toJson()}});
}
bool remove(const Instance& in) {
    std::error_code ec;
    if (in.id.empty() || in.id.find('/') != std::string::npos || in.id.find("..") != std::string::npos) return false;
    return fs::remove(dir() + "/" + in.id + ".json", ec);
}
} // namespace instances

void BanList::load() {
    bans_.clear();
    json j;
    if (!readJson(file.empty() ? dataDir() + "/bans.json" : file, j)) return;
    if (auto it = j.find("bans"); it != j.end() && it->is_array())
        for (const json& b : *it) {
            Ban x;
            take(b, "uuid", x.uuid);
            take(b, "name", x.name);
            take(b, "reason", x.reason);
            take(b, "when", x.when);
            if (!x.uuid.empty()) bans_.push_back(x);
        }
}
void BanList::save() const {
    json a = json::array();
    for (const Ban& b : bans_) a.push_back({{"uuid", b.uuid}, {"name", b.name}, {"reason", b.reason}, {"when", b.when}});
    writeJson(file.empty() ? dataDir() + "/bans.json" : file, {{"bans", a}});
}
bool BanList::banned(const std::string& uuid) const {
    return std::any_of(bans_.begin(), bans_.end(), [&](const Ban& b) { return b.uuid == uuid; });
}
void BanList::add(const Ban& b) {
    if (!banned(b.uuid)) bans_.push_back(b);
    save();
}
bool BanList::remove(const std::string& uuid) {
    const size_t n = bans_.size();
    std::erase_if(bans_, [&](const Ban& b) { return b.uuid == uuid; });
    if (n != bans_.size()) save();
    return n != bans_.size();
}

} // namespace spatia
