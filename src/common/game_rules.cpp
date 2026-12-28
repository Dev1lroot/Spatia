#include "common/game_rules.hpp"
#include "common/archive.hpp"
#include "common/model.hpp"
#include "common/store.hpp"
#include <algorithm>
#include <cmath>

namespace spatia {

using json = nlohmann::json;

const std::vector<GameRule>& gameRules() {
    static const std::vector<GameRule> R = {
        {"interact", "Pick up, press and move things", "off: players only walk about", false, 0, 1},
        {"props", "Place models", "", false, 0, 1},
        {"maxProps", "Models each may place", "", true, 0, 1000},
        {"magnet", "The Magnet", "things taken from afar", false, 0, 1},
        {"physWand", "The Phys Wand", "", false, 0, 1},
        {"pens", "Paint brushes", "", false, 0, 1},
        {"editor", "The editor", "", false, 0, 1},
        {"mirrors", "Mirrors", "", false, 0, 1},
        {"browsers", "Browsers", "", false, 0, 1},
        {"screens", "Screens for everyone", "", false, 0, 1},
        {"customAvatars", "Their own avatars", "off: everyone is the default one", false, 0, 1},
        {"avatarScripts", "Avatars' scripts", "", false, 0, 1},
        {"minAvatarCm", "Shortest player (cm)", "", true, 10, 2000},
        {"maxAvatarCm", "Tallest player (cm)", "", true, 10, 2000},
        {"maxPlayers", "Most players", "", true, 1, 256},
    };
    return R;
}

namespace {
const GameRule* ruleOf(const std::string& key) {
    for (const GameRule& r : gameRules())
        if (key == r.key) return &r;
    return nullptr;
}
bool* flagOf(HostConfig& c, const std::string& k) {
    Abilities& a = c.defaults;
    Policy& p = c.policy;
    return k == "interact" ? &a.interact : k == "props" ? &a.props : k == "magnet" ? &a.magnet : k == "physWand" ? &a.physWand : k == "pens" ? &a.pens
         : k == "editor" ? &a.editor : k == "mirrors" ? &a.mirrors : k == "browsers" ? &a.browsers : k == "screens" ? &p.screens
         : k == "customAvatars" ? &p.customAvatars : k == "avatarScripts" ? &p.avatarScripts : nullptr;
}
void put(HostConfig& c, const std::string& key, double v) {
    const GameRule* r = ruleOf(key);
    if (!r || !std::isfinite(v)) return;
    v = std::clamp(v, r->lo, r->hi);
    if (bool* f = flagOf(c, key)) *f = v != 0;
    else if (key == "maxProps") c.defaults.maxProps = uint32_t(v);
    else if (key == "maxPlayers") c.policy.maxPlayers = uint32_t(v);
    else if (key == "minAvatarCm") c.policy.minAvatarCm = float(v);
    else if (key == "maxAvatarCm") c.policy.maxAvatarCm = float(v);
}
} // namespace

double ruleValue(const HostConfig& c, const std::string& key) {
    if (const bool* f = flagOf(const_cast<HostConfig&>(c), key)) return *f ? 1 : 0;
    return key == "maxProps" ? c.defaults.maxProps : key == "maxPlayers" ? c.policy.maxPlayers : key == "minAvatarCm" ? double(c.policy.minAvatarCm)
         : key == "maxAvatarCm" ? double(c.policy.maxAvatarCm) : 0;
}

json GameRules::toJson() const {
    json j = json::object();
    for (const auto& [k, v] : set)
        if (const GameRule* r = ruleOf(k)) {
            if (r->number) j[k] = v;
            else j[k] = v != 0;
        }
    if (!note.empty()) j["note"] = note;
    return j;
}

GameRules readGameRules(const json& j, std::vector<std::string>& errors) {
    GameRules out;
    if (!j.is_object()) return errors.push_back("\"rules\" is an object"), out;
    for (const auto& [k, v] : j.items()) {
        if (k == "note") {
            if (v.is_string() && v.get_ref<const std::string&>().size() <= 500) out.note = v.get<std::string>();
            else errors.push_back("rules: \"note\" is a text of 500 letters at most");
            continue;
        }
        const GameRule* r = ruleOf(k);
        const std::string name = k.substr(0, 40);
        if (!r) errors.push_back("rules: there is no \"" + name + "\"");
        else if (!r->number && !v.is_boolean()) errors.push_back("rules: \"" + name + "\" is true or false");
        else if (r->number && (!v.is_number() || !std::isfinite(v.get<double>()) || v.get<double>() < r->lo || v.get<double>() > r->hi))
            errors.push_back("rules: \"" + name + "\" is a number, " + std::to_string(int(r->lo)) + " to " + std::to_string(int(r->hi)));
        else out.set[k] = r->number ? std::round(v.get<double>()) : v.get<bool>() ? 1 : 0;
    }
    if (out.set.count("minAvatarCm") && out.set.count("maxAvatarCm") && out.set["minAvatarCm"] > out.set["maxAvatarCm"])
        errors.push_back("rules: \"minAvatarCm\" is more than \"maxAvatarCm\""), out.set.erase("minAvatarCm"), out.set.erase("maxAvatarCm");
    return out;
}

GameRules worldRules(const std::vector<uint8_t>& package) {
    Files files;
    std::string model, err;
    if (!isPackage(package) || !readPackage(package, files, model, err)) return {};
    auto it = files.find("world.json");
    if (it == files.end()) return {};
    const json j = json::parse(it->second.begin(), it->second.end(), nullptr, false);
    std::vector<std::string> errors;
    return j.is_object() && j.contains("rules") ? readGameRules(j.at("rules"), errors) : GameRules{};
}

GameRules worldRules(const std::string& path) {
    std::vector<uint8_t> bytes;
    if (path.empty() || !readFileBytes(path, bytes)) return {};
    return worldRules(bytes);
}

void applyGameRules(HostConfig& c, const GameRules& confirmed, const GameRules& asked) {
    for (const auto& [k, v] : c.ownRules.set) put(c, k, v);   // (what the world before had changed: as the host had it)
    c.ownRules = {}, c.rulesSeen = asked;
    for (const auto& [k, v] : confirmed.set) c.ownRules.set[k] = ruleValue(c, k);
    for (const auto& [k, v] : confirmed.set) put(c, k, v);
    if (c.policy.minAvatarCm > c.policy.maxAvatarCm) {   // (only one of them the world's: the other gives way)
        const char* const other = confirmed.set.count("minAvatarCm") ? "maxAvatarCm" : "minAvatarCm";
        c.ownRules.set.try_emplace(other, ruleValue(c, other));
        put(c, other, ruleValue(c, confirmed.set.count("minAvatarCm") ? "minAvatarCm" : "maxAvatarCm"));
    }
}

} // namespace spatia
