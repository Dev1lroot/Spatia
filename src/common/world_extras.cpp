#include "common/world_extras.hpp"
#include "common/archive.hpp"
#include "common/model.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <functional>
#include <cmath>

namespace spatia {

using json = nlohmann::json;

namespace {
bool number(const json& o, const char* k, float lo, float hi, float& out) {
    if (!o.contains(k)) return true;
    if (!o.at(k).is_number()) return false;
    const float v = o.at(k).get<float>();
    if (!std::isfinite(v) || v < lo || v > hi) return false;
    out = v;
    return true;
}
// "position" [x, y, z] (metres, Forma's: Z up) and "turn", "tip" (degrees: about the up axis, then back from upright)
bool placed(const json& o, Transform& xf, std::string& why) {
    if (!o.contains("position") || !o.at("position").is_array() || o.at("position").size() != 3) return why = "needs a \"position\" [x, y, z]", false;
    float p[3];
    for (size_t i = 0; i < 3; ++i) {
        const json& v = o.at("position").at(i);
        if (!v.is_number() || !std::isfinite(p[i] = v.get<float>()) || std::fabs(p[i]) > 1e5f) return why = "needs a \"position\" [x, y, z]", false;
    }
    float turn = 0, tip = 0;
    if (!number(o, "turn", -3600, 3600, turn) || !number(o, "tip", -180, 180, tip)) return why = "\"turn\" and \"tip\" are degrees", false;
    const float a = turn * 3.14159265f / 360, b = -tip * 3.14159265f / 360;
    xf.pos = {p[0], p[2], -p[1]};
    xf.rot = {std::cos(a) * std::sin(b), std::sin(a) * std::cos(b), -std::sin(a) * std::sin(b), std::cos(a) * std::cos(b)};   // (up's, then its own right's)
    return true;
}
} // namespace

void readWorldExtrasJson(const std::string& text, WorldExtras& out, std::vector<std::string>& errors) {
    const json j = json::parse(text, nullptr, false);
    if (!j.is_object()) return;
    auto each = [&](const char* key, size_t most, const std::function<std::string(const json&)>& take) {
        if (!j.contains(key)) return;
        const json& list = j.at(key);
        if (!list.is_array()) return errors.push_back(std::string("world.json: \"") + key + "\" is a list");
        if (list.size() > most) errors.push_back(std::string("world.json: at most ") + std::to_string(most) + " " + key);
        for (size_t i = 0; i < std::min(list.size(), most); ++i) {
            const std::string why = list.at(i).is_object() ? take(list.at(i)) : "is an object";
            if (!why.empty()) errors.push_back(std::string("world.json ") + key + "[" + std::to_string(i) + "]: " + why);
        }
    };
    each("screens", WorldExtras::MAX_SCREENS, [&](const json& o) -> std::string {
        Screen s;
        std::string why, kind = "browser";
        if (!placed(o, s.xf, why)) return why;
        if (o.contains("kind")) kind = o.at("kind").is_string() ? o.at("kind").get<std::string>() : "";
        if (kind != "browser" && kind != "mirror") return "\"kind\" is \"browser\" or \"mirror\"";
        s.kind = kind == "mirror" ? ScreenKind::Mirror : ScreenKind::Browser;
        s.w = 1.6f, s.h = 0.9f;
        if (!number(o, "width", 0.1f, 8, s.w) || !number(o, "height", 0.1f, 8, s.h)) return "\"width\" and \"height\" are metres, 0.1 to 8";
        if (o.contains("url")) {
            if (!o.at("url").is_string()) return "\"url\" is an address";
            s.url = o.at("url").get<std::string>();
            if ((s.url.rfind("https://", 0) != 0 && s.url.rfind("http://", 0) != 0) || s.url.size() > 2000) return "\"url\" is a site's address (https://...)";
        }
        if (o.contains("locked") && !o.at("locked").is_boolean()) return "\"locked\" is true or false";
        s.locked = o.contains("locked") && o.at("locked").get<bool>();
        s.pinned = true, s.shared = true;
        out.screens.push_back(s);
        return "";
    });
    each("pens", WorldExtras::MAX_PENS, [&](const json& o) -> std::string {
        Transform xf;
        std::string why;
        if (!placed(o, xf, why)) return why;
        out.pens.push_back(xf);
        return "";
    });
}

bool readWorldExtras(const std::vector<uint8_t>& package, WorldExtras& out) {
    Files files;
    std::string model, err;
    if (!isPackage(package) || !readPackage(package, files, model, err)) return false;
    auto it = files.find("world.json");
    if (it == files.end()) return false;
    std::vector<std::string> errors;
    readWorldExtrasJson(std::string(it->second.begin(), it->second.end()), out, errors);
    return !out.screens.empty() || !out.pens.empty();
}

} // namespace spatia
