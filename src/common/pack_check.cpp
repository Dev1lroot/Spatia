#include "common/game_rules.hpp"
#include "common/forma_pack.hpp"
#include "common/pack_check.hpp"
#include "common/pack_sign.hpp"
#include "common/prop.hpp"
#include "client/avatar_script.hpp"
#include "common/model.hpp"
#include "common/world_scripts.hpp"
#include "common/world_extras.hpp"
#include "engine/image.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <set>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace spatia {

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string base(const std::string& p) {
    std::string s = p;
    std::replace(s.begin(), s.end(), '\\', '/');
    const size_t k = s.find_last_of('/');
    return k == std::string::npos ? s : s.substr(k + 1);
}
bool isImage(const std::string& n) {
    const std::string l = lower(n);
    return l.ends_with(".png") || l.ends_with(".jpg") || l.ends_with(".jpeg");
}
bool isModel(const std::string& n) {
    const std::string l = lower(n);
    for (const char* e : {".scena", ".forma", ".fbx", ".obj", ".gltf", ".glb"})
        if (l.ends_with(e)) return true;
    return false;
}

// the keys an object may have: those not known are warned of
void keys(const json& o, const std::string& where, std::initializer_list<const char*> known, PackReport& r) {
    if (!o.is_object()) return;
    for (auto& [k, v] : o.items())
        if (std::none_of(known.begin(), known.end(), [&](const char* x) { return k == x; }))
            r.warnings.push_back(where + ": \"" + k + "\" isn't a key Spatia knows (ignored)");
}
bool want(const json& o, const char* key, bool (json::*is)() const noexcept, const char* what, const std::string& where, PackReport& r) {
    if (!o.contains(key)) return false;
    if (!(o[key].*is)()) {
        r.errors.push_back(where + ": \"" + key + "\" must be " + what);
        return false;
    }
    return true;
}
bool vec3(const json& v) { return v.is_array() && v.size() == 3 && std::all_of(v.begin(), v.end(), [](const json& x) { return x.is_number(); }); }

// a picture in the archive that decodes
void checkPicture(const Files& f, const std::string& name, const std::string& where, PackReport& r, std::set<std::string>& used) {
    const auto* d = findIn(f, name);
    if (!d) return r.errors.push_back(where + ": the texture \"" + name + "\" isn't there");
    for (const auto& [n, data] : f)
        if (&data == d) used.insert(n);
    Image img;
    if (!decodePng(*d, img) || img.w <= 0) r.errors.push_back(where + ": \"" + name + "\" isn't a picture Spatia reads (PNG or JPEG, 4096 at most)");
    else if (img.w > 4096 || img.h > 4096) r.warnings.push_back(where + ": \"" + name + "\" is very big");
}

// its picture for the menus
void checkPreview(const Files& f, const json& j, const std::string& J, PackReport& r, std::set<std::string>& used) {
    if (!j.contains("preview")) return;
    if (!j["preview"].is_string()) return r.errors.push_back(J + ": \"preview\" must be a picture's file name");
    const std::string name = j["preview"].get<std::string>();
    checkPicture(f, name, J + " preview", r, used);
    if (const auto* d = findIn(f, name); d && d->size() > MAX_PREVIEW_BYTES) r.errors.push_back(J + ": \"preview\" is more than 4 MB");
}

// the model, as the game reads it (its manifest applied); the textures it and the manifest's "materials" name
bool checkModel(const Files& f, const json& j, const std::string& J, const std::string& mp, Model& m, PackReport& r, std::set<std::string>& used) {
    // the model, as the game reads it (its avatar.json applied)
    std::string err;
    if (!loadModel(writeZip(f), m, err)) return r.errors.push_back("the model won't load: " + err), false;
    // the textures the model names itself: in the archive, unless avatar.json gives that material another
    std::set<std::string> overridden;
    if (j.contains("materials") && j["materials"].is_object())
        for (auto& [k, v] : j["materials"].items())
            if (v.is_object() && v.contains("texture")) overridden.insert(k);
    for (const auto& [mat, file] : modelFileRefs(f.at(mp), mp)) {
        if (findIn(f, file)) {
            for (const auto& [n, data] : f)
                if (&data == findIn(f, file)) used.insert(n);
            continue;
        }
        if (!mat.empty() && overridden.count(mat)) r.warnings.push_back("the model's material \"" + mat + "\" names \"" + base(file) + "\", not in it (" + J + " gives it another)");
        else r.errors.push_back("the model names \"" + base(file) + "\"" + (mat.empty() ? "" : " (material \"" + mat + "\")") + ", which isn't in it");
    }
    // materials
    if (want(j, "materials", &json::is_object, "an object of materials by name", J + "", r))
        for (auto& [k, v] : j["materials"].items()) {
            const std::string w = J + " materials \"" + k + "\"";
            if (std::none_of(m.materials.begin(), m.materials.end(), [&](const ModelMaterial& mm) { return mm.name == k; }))
                r.errors.push_back(w + ": the model has no material of that name");
            if (!v.is_object()) {
                r.errors.push_back(w + ": must be an object");
                continue;
            }
            keys(v, w, {"texture", "emission", "color", "cutout", "blend", "doubleSided"}, r);
            for (const char* t : {"texture", "emission"})
                if (want(v, t, &json::is_string, "a file name", w, r)) checkPicture(f, v[t].get<std::string>(), w, r, used);
            if (v.contains("color") && !(v["color"].is_array() && v["color"].size() >= 3)) r.errors.push_back(w + ": \"color\" must be [r, g, b] or [r, g, b, a]");
        }
    return true;
}

void checkAvatar(const Files& f, PackReport& r) {
    std::set<std::string> used{"avatar.json"};
    auto it = f.find("avatar.json");
    if (it == f.end()) return r.errors.push_back("no avatar.json");
    const json j = json::parse(it->second.begin(), it->second.end(), nullptr, false);
    if (!j.is_object()) return r.errors.push_back("avatar.json isn't valid JSON (an object)");
    keys(j, "avatar.json", {"model", "name", "author", "description", "scale", "rotate", "materials", "visemes", "blink", "bones", "physics",
                            "toggles", "sliders", "scripts", "choices", "puppets", "attachments", "lights", "shapes", "params", "poses", "preview"},
         r);
    checkPreview(f, j, "avatar.json", r, used);
    if (!want(j, "model", &json::is_string, "the model's file name", "avatar.json", r)) return r.errors.push_back("avatar.json: no \"model\"");
    const std::string mp = cleanPath(j["model"].get<std::string>());
    if (!f.count(mp)) return r.errors.push_back("avatar.json: the model \"" + mp + "\" isn't in it");
    used.insert(mp);
    want(j, "scale", &json::is_number, "a number", "avatar.json", r);
    if (j.contains("rotate") && !vec3(j["rotate"])) r.errors.push_back("avatar.json: \"rotate\" must be [x, y, z] (degrees)");
    Model m;
    if (!checkModel(f, j, "avatar.json", mp, m, r, used)) return;
    // what it names in the model
    auto morph = [&](const json& n, const std::string& w) {
        if (!n.is_string()) return r.errors.push_back(w + " must be a blend shape's name");
        if (m.morph(n.get<std::string>()) < 0) r.errors.push_back(w + ": the model has no blend shape \"" + n.get<std::string>() + "\"");
    };
    // an effect's names (avatar.json's toggles, choices' options, puppets' ways): all the model's, pictures there
    auto effectCheck = [&](const json& t, const std::string& w) {
        if (!t.is_object()) return;
        for (const char* key : {"parts", "hide"})
            if (want(t, key, &json::is_array, "an array of the model's parts", w, r))
                for (const json& p : t[key])
                    if (!p.is_string() || m.part(p.get<std::string>()) < 0)
                        r.errors.push_back(w + ": the model has no part " + p.dump() + " (its parts: its meshes' names, and attachments')");
        if (want(t, "shapes", &json::is_object, "an object of blend shapes and weights", w, r))
            for (auto& [k, v] : t["shapes"].items()) {
                if (m.morph(k) < 0) r.errors.push_back(w + ": the model has no blend shape \"" + k + "\"");
                if (!v.is_number()) r.errors.push_back(w + ": the weight of \"" + k + "\" must be a number");
            }
        if (want(t, "textures", &json::is_object, "an object of materials and pictures", w, r))
            for (auto& [k, v] : t["textures"].items()) {
                if (std::none_of(m.materials.begin(), m.materials.end(), [&](const ModelMaterial& mt) { return mt.name == k; }))
                    r.errors.push_back(w + ": the model has no material \"" + k + "\"");
                if (!v.is_string()) r.errors.push_back(w + ": textures \"" + k + "\" must be a picture's file name");
                else checkPicture(f, v.get<std::string>(), w, r, used);
            }
        if (want(t, "bones", &json::is_object, "an object of bones and turns", w, r))
            for (auto& [k, v] : t["bones"].items()) {
                if (m.bone(k) < 0) r.errors.push_back(w + ": the model has no bone \"" + k + "\"");
                if (!vec3(v)) r.errors.push_back(w + ": bones \"" + k + "\" must be [x, y, z] (degrees)");
            }
        if (want(t, "lights", &json::is_array, "an array of the avatar's lights' names", w, r))
            for (const json& l : t["lights"]) {
                bool found = false;
                if (j.contains("lights") && j["lights"].is_array())
                    for (const json& x : j["lights"]) found = found || (x.is_object() && l.is_string() && x.contains("name") && x["name"] == l);
                if (!found) r.errors.push_back(w + ": no light " + l.dump() + " in avatar.json \"lights\"");
            }
        if (t.contains("icon")) {
            if (!t["icon"].is_string()) r.errors.push_back(w + ": \"icon\" must be a picture's file name");
            else checkPicture(f, t["icon"].get<std::string>(), w, r, used);
        }
    };
    if (want(j, "visemes", &json::is_object, "an object", "avatar.json", r))
        for (auto& [k, v] : j["visemes"].items()) {
            if (std::none_of(VISEME_NAMES, VISEME_NAMES + VISEME_COUNT, [&](const char* x) { return lower(k) == lower(x); }))
                r.errors.push_back("avatar.json visemes: \"" + k + "\" isn't a viseme (sil PP FF TH DD kk CH SS nn RR aa E ih oh ou)");
            morph(v, "avatar.json visemes \"" + k + "\"");
        }
    if (j.contains("blink")) morph(j["blink"], "avatar.json \"blink\"");
    if (want(j, "shapes", &json::is_object, "an object of blend shapes and weights", "avatar.json", r))
        for (auto& [k, v] : j["shapes"].items()) {
            morph(json(k), "avatar.json shapes");
            if (!v.is_number()) r.errors.push_back("avatar.json shapes: the weight of \"" + k + "\" must be a number (0 .. 1)");
        }
    if (want(j, "bones", &json::is_object, "an object", "avatar.json", r))
        for (auto& [k, v] : j["bones"].items())
            if (m.bone(k) < 0) r.errors.push_back("avatar.json bones: the model has no bone \"" + k + "\"");
    if (want(j, "physics", &json::is_object, "an object of bones", "avatar.json", r))
        for (auto& [k, v] : j["physics"].items()) {
            const std::string w = "avatar.json physics \"" + k + "\"";
            if (m.bone(k) < 0) r.errors.push_back(w + ": the model has no bone of that name");
            keys(v, w, {"stiffness", "damping", "gravity", "chain"}, r);
            for (const char* n : {"stiffness", "damping", "gravity"})
                if (want(v, n, &json::is_number, "a number", w, r) && (v[n].get<double>() < -1 || v[n].get<double>() > 1))
                    r.errors.push_back(w + ": \"" + n + "\" must be within " + (std::string(n) == "gravity" ? "-1 .. 1" : "0 .. 1"));
        }
    if (want(j, "toggles", &json::is_array, "an array", "avatar.json", r))
        for (size_t i = 0; i < j["toggles"].size(); ++i) {
            const json& t = j["toggles"][i];
            const std::string w = "avatar.json toggles[" + std::to_string(i) + "]";
            if (!t.is_object()) {
                r.errors.push_back(w + ": must be an object");
                continue;
            }
            keys(t, w, {"name", "group", "parts", "shapes", "default", "expression", "icon", "hide", "textures", "bones", "lights"}, r);
            effectCheck(t, w);
            want(t, "expression", &json::is_boolean, "true or false", w, r);
            if (!t.contains("name") || !t["name"].is_string() || t["name"].get<std::string>().empty()) r.errors.push_back(w + ": needs a \"name\"");
            want(t, "default", &json::is_boolean, "true or false", w, r);
        }
    if (want(j, "sliders", &json::is_array, "an array", "avatar.json", r))
        for (size_t i = 0; i < j["sliders"].size(); ++i) {
            const json& s = j["sliders"][i];
            const std::string w = "avatar.json sliders[" + std::to_string(i) + "]";
            keys(s, w, {"name", "shape", "hue", "default"}, r);
            if (!s.is_object() || (!s.contains("shape") && !s.contains("hue"))) r.errors.push_back(w + ": needs a \"shape\" (or \"hue\": materials)");
            else if (s.contains("shape")) morph(s["shape"], w + " \"shape\"");
            else if (!s["hue"].is_array()) r.errors.push_back(w + ": \"hue\" must be an array of materials");
            else
                for (const json& h : s["hue"])
                    if (!h.is_string() || std::none_of(m.materials.begin(), m.materials.end(), [&](const ModelMaterial& mt) { return mt.name == h.get<std::string>(); }))
                        r.errors.push_back(w + ": the model has no material " + h.dump());
        }
    if (want(j, "choices", &json::is_array, "an array", "avatar.json", r))
        for (size_t i = 0; i < j["choices"].size(); ++i) {
            const json& c = j["choices"][i];
            const std::string w = "avatar.json choices[" + std::to_string(i) + "]";
            keys(c, w, {"name", "options", "default"}, r);
            if (!c.is_object() || !c.contains("options") || !c["options"].is_array() || c["options"].empty()) {
                r.errors.push_back(w + ": needs \"options\" (an array of what can be chosen)");
                continue;
            }
            for (size_t k = 0; k < c["options"].size(); ++k) {
                const std::string wo = w + " options[" + std::to_string(k) + "]";
                keys(c["options"][k], wo, {"name", "parts", "shapes", "hide", "textures", "bones", "lights", "icon"}, r);
                effectCheck(c["options"][k], wo);
            }
        }
    if (want(j, "puppets", &json::is_array, "an array", "avatar.json", r))
        for (size_t i = 0; i < j["puppets"].size(); ++i) {
            const json& p = j["puppets"][i];
            const std::string w = "avatar.json puppets[" + std::to_string(i) + "]";
            keys(p, w, {"name", "right", "left", "up", "down"}, r);
            for (const char* d : {"right", "left", "up", "down"})
                if (p.is_object() && p.contains(d)) {
                    keys(p[d], w + " " + d, {"name", "parts", "shapes", "hide", "textures", "bones", "lights"}, r);
                    effectCheck(p[d], w + " " + d);
                }
        }
    if (want(j, "params", &json::is_array, "an array", "avatar.json", r))
        for (size_t i = 0; i < j["params"].size(); ++i) {
            const json& pa = j["params"][i];
            const std::string w = "avatar.json params[" + std::to_string(i) + "]";
            keys(pa, w, {"name", "default"}, r);
            if (!pa.is_object() || !pa.contains("name") || !pa["name"].is_string() || pa["name"].get<std::string>().empty()) r.errors.push_back(w + ": needs a \"name\"");
            want(pa, "default", &json::is_number, "a number (0 .. 1)", w, r);
        }
    if (want(j, "poses", &json::is_array, "an array", "avatar.json", r))   // (its own poses: model.hpp's AvatarPose)
        for (size_t i = 0; i < j["poses"].size(); ++i) {
            const json& po = j["poses"][i];
            const std::string w = "avatar.json poses[" + std::to_string(i) + "]";
            keys(po, w, {"name", "hips", "eye", "pitch", "feet", "aims", "icon"}, r);
            AvatarPose parsed;
            if (!po.is_object() || !poseFromJson(po.dump(), parsed)) {
                r.errors.push_back(w + ": needs a \"name\"");
                continue;
            }
            for (const char* k : {"hips", "eye", "pitch"}) want(po, k, &json::is_number, "a number", w, r);
            if (po.contains("icon")) {
                if (!po["icon"].is_string()) r.errors.push_back(w + ": \"icon\" must be a picture's file name");
                else checkPicture(f, po["icon"].get<std::string>(), w, r, used);
            }
            if (want(po, "aims", &json::is_object, "an object of humanoid bones and directions", w, r))
                for (auto& [k, v] : po["aims"].items())
                    if (!vec3(v)) r.errors.push_back(w + ": aims \"" + k + "\" must be [x, y, z] (a direction: x right, y up, z ahead)");
        }
    if (want(j, "lights", &json::is_array, "an array", "avatar.json", r))
        for (size_t i = 0; i < j["lights"].size(); ++i) {
            const json& l = j["lights"][i];
            const std::string w = "avatar.json lights[" + std::to_string(i) + "]";
            keys(l, w, {"name", "bone", "offset", "color", "intensity", "range", "cone", "default", "switch"}, r);
            if (!l.is_object() || !l.contains("bone") || !l["bone"].is_string() || m.bone(l["bone"].get<std::string>()) < 0)
                r.errors.push_back(w + ": needs a \"bone\" of the model's");
        }
    if (want(j, "attachments", &json::is_array, "an array", "avatar.json", r))
        for (size_t i = 0; i < j["attachments"].size(); ++i) {
            const json& a = j["attachments"][i];
            const std::string w = "avatar.json attachments[" + std::to_string(i) + "]";
            keys(a, w, {"name", "model", "bone", "offset", "rotate", "scale", "center", "materials"}, r);
            if (!a.is_object()) continue;
            if (!a.contains("bone") || !a["bone"].is_string() || m.bone(a["bone"].get<std::string>()) < 0) r.errors.push_back(w + ": needs a \"bone\" of the model's");
            if (!a.contains("model") || !a["model"].is_string() || !findIn(f, a["model"].get<std::string>())) {
                r.errors.push_back(w + ": its \"model\" isn't in it");
                continue;
            }
            const std::string mp2 = cleanPath(a["model"].get<std::string>());
            used.insert(mp2);
            for (const auto& [mat, ref] : modelFileRefs(f.at(mp2), mp2))
                for (const auto& [n, d] : f)
                    if (lower(base(n)) == lower(base(ref))) used.insert(n);
            if (a.contains("materials") && a["materials"].is_object())
                for (auto& [k, v] : a["materials"].items())
                    for (const char* t : {"texture", "emission"})
                        if (v.is_object() && v.contains(t) && v[t].is_string()) checkPicture(f, v[t].get<std::string>(), w, r, used);
        }
    // scripts: there, and they run
    if (want(j, "scripts", &json::is_array, "an array of script files", "avatar.json", r)) {
        for (const json& s : j["scripts"]) {
            if (!s.is_string() || !findIn(f, s.get<std::string>())) {
                r.errors.push_back("avatar.json scripts: " + s.dump() + " isn't in it");
                continue;
            }
            used.insert(cleanPath(s.get<std::string>()));
        }
        AvatarScript sc;
        std::string se;
        if (!m.avatar.scripts.empty() && !sc.load(m, se)) r.errors.push_back("script: " + se);
        else if (!m.avatar.scripts.empty()) {
            AvatarScript::Inputs in;
            in.config = &m.avatar;
            for (int k = 0; k < 120 && sc.running(); ++k) in.time = k / 60.0, in.dt = 1.0f / 60, in.speaking = float(k % 30) / 30, sc.update(in);
            if (!sc.running() || !sc.lastError.empty()) r.errors.push_back("script, when run: " + sc.lastError);
        }
    }
    // what it is
    int vis = 0;
    for (int k = 1; k < VISEME_COUNT; ++k) vis += m.avatar.visemes[k] >= 0;
    char b[256];
    std::snprintf(b, sizeof b, "avatar: %u triangles, %zu bones, %zu blend shapes, %zu parts, %u textures, %.2f m tall", m.stats.triangles, m.bones.size(),
                  m.morphs.size(), m.parts.size(), m.stats.textures, m.stats.size.y);
    r.info.push_back(b);
    r.info.push_back("lipsync: " + std::to_string(vis) + " of 14 visemes" + (m.avatar.blink >= 0 ? ", blinks" : ", no blink"));
    if (!vis) r.warnings.push_back("no visemes found: the mouth won't move (name them in avatar.json \"visemes\")");
    if (m.stats.size.y < 0.2f || m.stats.size.y > 5) r.warnings.push_back("it is " + std::to_string(m.stats.size.y) + " m tall: \"scale\" in avatar.json?");
    for (const auto& [n, d] : f)
        if (!used.count(n)) r.warnings.push_back("\"" + n + "\" is in it, but nothing uses it");
}

void checkProp(const Files& f, PackReport& r) {
    std::set<std::string> used{"prop.json"};
    auto it = f.find("prop.json");
    if (it == f.end()) return r.errors.push_back("no prop.json");
    const json j = json::parse(it->second.begin(), it->second.end(), nullptr, false);
    if (!j.is_object()) return r.errors.push_back("prop.json isn't valid JSON (an object)");
    keys(j, "prop.json", {"model", "name", "author", "description", "scale", "rotate", "materials", "physics", "grab", "camera", "pen", "wand", "magnet", "mop", "scripts", "preview"}, r);
    checkPreview(f, j, "prop.json", r, used);
    if (!want(j, "model", &json::is_string, "the model's file name", "prop.json", r)) return r.errors.push_back("prop.json: no \"model\"");
    const std::string mp = cleanPath(j["model"].get<std::string>());
    if (!f.count(mp)) return r.errors.push_back("prop.json: the model \"" + mp + "\" isn't in it");
    used.insert(mp);
    want(j, "scale", &json::is_number, "a number", "prop.json", r);
    if (j.contains("rotate") && !vec3(j["rotate"])) r.errors.push_back("prop.json: \"rotate\" must be [x, y, z] (degrees)");
    want(j, "grab", &json::is_boolean, "true or false", "prop.json", r);
    want(j, "camera", &json::is_boolean, "true or false", "prop.json", r);
    Model m;
    if (!checkModel(f, j, "prop.json", mp, m, r, used)) return;
    if (want(j, "physics", &json::is_object, "an object", "prop.json", r)) {
        const json& p = j["physics"];
        keys(p, "prop.json physics", {"mass", "friction", "bounce", "gravity", "collision"}, r);
        if (want(p, "mass", &json::is_number, "kilograms", "prop.json physics", r) && (p["mass"].get<double>() < 0.01 || p["mass"].get<double>() > 10000))
            r.errors.push_back("prop.json physics: \"mass\" must be within 0.01 .. 10000 (kg)");
        for (const char* n : {"friction", "bounce"})
            if (want(p, n, &json::is_number, "a number", "prop.json physics", r) && (p[n].get<double>() < 0 || p[n].get<double>() > 1))
                r.errors.push_back(std::string("prop.json physics: \"") + n + "\" must be within 0 .. 1");
        want(p, "gravity", &json::is_boolean, "true or false", "prop.json physics", r);
        want(p, "collision", &json::is_boolean, "true or false", "prop.json physics", r);
    }
    // its scripts, and its entities' (a .forma's): compiled, then run for a few seconds, everything pressed once
    std::vector<std::pair<std::string, std::string>> scripts;
    if (want(j, "scripts", &json::is_array, "an array of script files", "prop.json", r))
        for (const json& s : j["scripts"]) {
            const auto* d = s.is_string() ? findIn(f, s.get<std::string>()) : nullptr;
            if (!d) {
                r.errors.push_back("prop.json scripts: " + s.dump() + " isn't in it");
                continue;
            }
            used.insert(cleanPath(s.get<std::string>()));
            const std::string code(d->begin(), d->end());
            std::string se;
            if (!checkEntityScript(code, true, se)) r.errors.push_back(s.get<std::string>() + ": " + se);
            scripts.push_back({s.get<std::string>(), code});
        }
    const bool forma = isFormaName(mp);
    WorldScripts ws;
    std::string se;
    const bool any = ws.load(forma ? f.at(mp) : std::vector<uint8_t>{}, scripts, se);
    if (!se.empty()) r.errors.push_back("its entities: " + se);
    int entities = 0, usable = 0;
    if (any) {
        for (int i = 0; i < ws.count(); ++i) {
            const auto& e = ws.world().entities[size_t(i)];
            if (!e.props.isEntity()) continue;
            ++entities, usable += ws.world().usable(i);
            std::string ee;
            const std::string code = e.props.script.empty() ? defaultEntityScript(e.props.classname) : e.props.script;
            if (!checkEntityScript(code, false, ee)) r.errors.push_back(e.props.classname + " " + e.props.targetname + ": " + ee);
        }
        for (int k = 0; k < 300; ++k) {
            if (k == 30)
                for (int i = 0; i < ws.count(); ++i) ws.use(i);
            ws.update(1.0 / 60);
        }
        for (const std::string& e : ws.errors) r.errors.push_back("script, when run: " + e);
    }
    PropConfig pc;
    readPropConfig(f, pc);
    char mass[64];
    std::snprintf(mass, sizeof mass, "falls, %.3g kg", pc.mass);
    char b[320];
    std::snprintf(b, sizeof b, "prop: %u triangles, %.2f x %.2f x %.2f m, %s, %d entities (%d to press), %zu scripts%s", m.stats.triangles, m.stats.size.x,
                  m.stats.size.y, m.stats.size.z, pc.gravity ? mass : "stays where it is put", entities, usable, scripts.size(),
                  pc.grab ? "" : ", only its owner moves it");
    r.info.push_back(b);
    if (!forma && entities == 0 && !scripts.empty()) r.warnings.push_back("scripts, but no .forma with entities for them to move");
    for (const auto& [n, d] : f)
        if (!used.count(n)) r.warnings.push_back("\"" + n + "\" is in it, but nothing uses it");
}

void checkWorld(const Files& f, PackReport& r) {
    std::set<std::string> used{"world.json"};
    auto it = f.find("world.json");
    if (it == f.end()) return r.errors.push_back("no world.json");
    const json j = json::parse(it->second.begin(), it->second.end(), nullptr, false);
    if (!j.is_object()) return r.errors.push_back("world.json isn't valid JSON (an object)");
    keys(j, "world.json", {"name", "author", "description", "level", "spawn", "objects", "scripts", "screens", "pens", "rules", "menus", "preview"}, r);
    checkPreview(f, j, "world.json", r, used);
    if (j.contains("rules")) {
        std::vector<std::string> wrong;
        const GameRules rules = readGameRules(j["rules"], wrong);
        for (const std::string& w : wrong) r.errors.push_back("world.json " + w);
        if (!rules.empty()) r.info.push_back("world: asks for " + std::to_string(rules.set.size()) + " game rules (its host confirms them)");
    }
    WorldExtras extras;
    readWorldExtrasJson(std::string(it->second.begin(), it->second.end()), extras, r.errors);
    for (const char* list : {"screens", "pens"})
        if (j.contains(list) && j[list].is_array())
            for (size_t i = 0; i < j[list].size(); ++i)
                keys(j[list][i], std::string("world.json ") + list + "[" + std::to_string(i) + "]", {"position", "turn", "tip", "kind", "width", "height", "url", "locked"}, r);
    if (!extras.screens.empty() || !extras.pens.empty())
        r.info.push_back("world: " + std::to_string(extras.screens.size()) + " screens, " + std::to_string(extras.pens.size()) + " pens of its own");
    if (!want(j, "level", &json::is_string, "the level's .scena or .forma", "world.json", r)) return r.errors.push_back("world.json: no \"level\"");
    const std::string lp = cleanPath(j["level"].get<std::string>());
    if (!f.count(lp)) return r.errors.push_back("world.json: the level \"" + lp + "\" isn't in it");
    if (!isFormaName(lp)) r.errors.push_back("world.json: the level must be a .scena or .forma (its entities and scripts are Forma's)");
    used.insert(lp);
    if (j.contains("spawn") && !vec3(j["spawn"])) r.errors.push_back("world.json: \"spawn\" must be [x, y, z] (metres, Forma's: Z up)");
    if (want(j, "objects", &json::is_array, "an array", "world.json", r))
        for (size_t i = 0; i < j["objects"].size(); ++i) {
            const json& o = j["objects"][i];
            const std::string w = "world.json objects[" + std::to_string(i) + "]";
            keys(o, w, {"model", "position", "turn", "scale"}, r);
            if (!o.is_object() || !o.contains("model") || !o["model"].is_string()) {
                r.errors.push_back(w + ": needs a \"model\"");
                continue;
            }
            const std::string mp = cleanPath(o["model"].get<std::string>());
            if (!f.count(mp)) r.errors.push_back(w + ": \"" + mp + "\" isn't in it");
            used.insert(mp);
            if (o.contains("position") && !vec3(o["position"])) r.errors.push_back(w + ": \"position\" must be [x, y, z]");
            want(o, "turn", &json::is_number, "degrees", w, r);
            want(o, "scale", &json::is_number, "a number", w, r);
            if (f.count(mp))
                for (const auto& [mat, file] : modelFileRefs(f.at(mp), mp)) {
                    if (!findIn(f, file)) r.errors.push_back(w + ": " + mp + " names \"" + base(file) + "\", which isn't in it");
                    else
                        for (const auto& [n, data] : f)
                            if (&data == findIn(f, file)) used.insert(n);
                }
        }
    // the whole of it, as the game reads it
    Model m;
    std::string err;
    if (!loadModel(writeZip(f), m, err)) return r.errors.push_back("the world won't load: " + err);
    // its scripts: the world's, and its entities' (each one compiled), all of it run for a few seconds
    std::vector<std::pair<std::string, std::string>> scripts;
    if (want(j, "scripts", &json::is_array, "an array of script files", "world.json", r))
        for (const json& s : j["scripts"]) {
            const auto* d = s.is_string() ? findIn(f, s.get<std::string>()) : nullptr;
            if (!d) {
                r.errors.push_back("world.json scripts: " + s.dump() + " isn't in it");
                continue;
            }
            used.insert(cleanPath(s.get<std::string>()));
            const std::string code(d->begin(), d->end());
            std::string se;
            if (!checkEntityScript(code, true, se)) r.errors.push_back(s.get<std::string>() + ": " + se);
            scripts.push_back({s.get<std::string>(), code});
        }
    WorldScripts ws;
    std::string se;
    const bool any = ws.load(f.at(lp), scripts, se);
    if (!se.empty()) r.errors.push_back("the level's entities: " + se);
    int entities = 0, usable = 0;
    if (any) {
        for (int i = 0; i < ws.count(); ++i) {
            const auto& e = ws.world().entities[size_t(i)];
            if (!e.props.isEntity()) continue;
            ++entities, usable += ws.world().usable(i);
            std::string ee;
            const std::string code = e.props.script.empty() ? defaultEntityScript(e.props.classname) : e.props.script;
            if (!checkEntityScript(code, false, ee)) r.errors.push_back(e.props.classname + " " + e.props.targetname + ": " + ee);
            if (e.states.size() < 2 && e.props.classname != "func_actor")
                r.warnings.push_back(e.props.classname + " " + e.props.targetname + " has " + std::to_string(e.states.size()) + " state(s): it can't move");
        }
        for (int k = 0; k < 300; ++k) {   // five seconds of it, everything pressed once
            if (k == 30)
                for (int i = 0; i < ws.count(); ++i) ws.use(i);
            ws.update(1.0 / 60);
        }
        for (const std::string& e : ws.errors) r.errors.push_back("script, when run: " + e);
    }
    if (want(j, "menus", &json::is_object, "an object (a part's targetname: the window it opens)", "world.json", r))
        for (const auto& [part, menu] : j["menus"].items()) {
            const auto& all = worldMenus();
            if (!menu.is_string() || std::find(all.begin(), all.end(), menu.get<std::string>()) == all.end()) {
                std::string names;
                for (const std::string& m : all) names += (names.empty() ? "" : ", ") + m;
                r.errors.push_back("world.json menus \"" + part + "\": must be one of " + names);
            }
            bool there = false;
            for (int i = 0; any && i < ws.count(); ++i) there = there || (ws.world().entities[size_t(i)].props.targetname == part && ws.world().usable(i));
            if (!there) r.errors.push_back("world.json menus: no part named \"" + part + "\" that can be pressed");
        }
    char b[256];
    std::snprintf(b, sizeof b, "world: %u triangles, %zu materials, %zu lights, %d entities (%d to press), %zu world scripts, %.0f x %.0f x %.0f m",
                  m.stats.triangles, m.materials.size(), m.lights.size(), entities, usable, scripts.size(), m.stats.size.x, m.stats.size.z, m.stats.size.y);
    r.info.push_back(b);
    for (const auto& [n, d] : f)
        if (!used.count(n) && !isImage(n)) r.warnings.push_back("\"" + n + "\" is in it, but nothing uses it");
}

// a file named, found near where it was named from: as named, in a textures folder, or one or two folders up
std::string findNear(const std::string& name, const std::vector<fs::path>& dirs) {
    std::error_code ec;
    std::string n = name;
    std::replace(n.begin(), n.end(), '\\', '/');
    for (const fs::path& d : dirs) {
        for (const fs::path& c : {d / n, d / base(n), d / "textures" / base(n), d / "Textures" / base(n)})
            if (fs::is_regular_file(c, ec)) return c.string();
    }
    for (const fs::path& d : dirs)   // (anywhere under them, by its name)
        for (auto it = fs::recursive_directory_iterator(d, fs::directory_options::skip_permission_denied, ec); it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            if (ec || it.depth() > 3) continue;
            if (it->is_regular_file(ec) && lower(it->path().filename().string()) == lower(base(n))) return it->path().string();
        }
    return {};
}

bool addFile(Files& files, const std::string& stored, const std::string& from, PackReport& r) {
    std::vector<uint8_t> d;
    if (!readFileBytes(from, d)) return r.errors.push_back("can't read " + from), false;
    files[stored] = std::move(d);
    return true;
}

} // namespace

std::string findBeside(const std::string& name, const std::string& modelPath) {
    const fs::path at = fs::path(modelPath).parent_path();
    return findNear(name, {at.empty() ? fs::path(".") : at});
}

bool packagePicture(const std::vector<uint8_t>& bytes, Image& out) {
    Files files;
    std::string err;
    if (!isPackage(bytes) || !readZip(bytes, files, err)) return false;
    for (const char* m : {"world.json", "avatar.json", "prop.json"}) {
        auto it = files.find(m);
        if (it == files.end()) continue;
        const json j = json::parse(it->second.begin(), it->second.end(), nullptr, false);
        if (!j.is_object() || !j.contains("preview") || !j.at("preview").is_string()) return false;
        const std::vector<uint8_t>* f = findIn(files, j.at("preview").get<std::string>());
        return f && f->size() <= MAX_PREVIEW_BYTES && decodePng(*f, out) && out.w > 0 && out.h > 0;
    }
    return false;
}

const std::vector<std::string>& worldMenus() {
    static const std::vector<std::string> all{"avatars", "play", "settings", "players"};
    return all;
}

std::string PackReport::text() const {
    std::string s;
    for (const auto& e : errors) s += "error: " + e + "\n";
    for (const auto& w : warnings) s += "warning: " + w + "\n";
    for (const auto& i : info) s += i + "\n";
    return s;
}

PackKind packKind(const Files& f) {
    if (f.count("world.json")) return PackKind::World;
    if (f.count("avatar.json")) return PackKind::Avatar;
    if (f.count("prop.json")) return PackKind::Prop;
    return PackKind::Unknown;
}

PackReport checkPackage(const std::vector<uint8_t>& bytes, PackKind* kind) {
    PackReport r;
    Files f;
    std::string err;
    if (!readZip(bytes, f, err)) {
        r.errors.push_back(err);
        return r;
    }
    // who made it (signature.json): a signature that doesn't hold is an error, none is fine
    const PackSignature sig = verifyPackage(f);
    if (sig.state == PackSignature::Broken) r.errors.push_back(sig.text());
    else r.info.push_back(sig.text());
    unsign(f);   // (the rest checked as it would be unsigned: the signature is no file of its)
    const PackKind k = packKind(f);
    if (kind) *kind = k;
    if (k == PackKind::World) checkWorld(f, r);
    else if (k == PackKind::Avatar) checkAvatar(f, r);
    else if (k == PackKind::Prop) checkProp(f, r);
    else r.errors.push_back("no avatar.json, prop.json or world.json in it");
    return r;
}

namespace {
PackReport buildModelPackage(const std::string& source, const std::string& J, std::vector<uint8_t>& out) {
    PackReport r;
    std::error_code ec;
    Files f;
    fs::path dir;
    json cfg = json::object();
    if (fs::is_directory(source, ec)) {
        dir = source;
        std::vector<uint8_t> d;
        if (!readFileBytes((dir / J).string(), d, 1u << 20)) {
            r.errors.push_back("no " + J + " in " + source);
            return r;
        }
        cfg = json::parse(d.begin(), d.end(), nullptr, false);
        if (!cfg.is_object()) {
            r.errors.push_back(J + " isn't valid JSON");
            return r;
        }
    } else if (fs::is_regular_file(source, ec) && isModel(source)) {   // a model alone: its manifest beside it, if it has one
        dir = fs::absolute(source, ec).parent_path();   // (absolute: "model.scena" alone has no folder to be relative to)
        for (const fs::path& c : {fs::path(source + ".json"), dir / (fs::path(source).stem().string() + ".json"), dir / J}) {
            std::vector<uint8_t> d;
            if (fs::is_regular_file(c, ec) && readFileBytes(c.string(), d, 1u << 20)) {
                cfg = json::parse(d.begin(), d.end(), nullptr, false);
                break;
            }
        }
        if (!cfg.is_object()) cfg = json::object();
        if (!cfg.contains("model")) cfg["model"] = fs::relative(fs::absolute(source, ec), dir, ec).generic_string();
        if (cfg.size() == 1) r.warnings.push_back("no " + J + " beside the model: only the model (and what is found by name)");
    } else {
        r.errors.push_back(source + " is neither a folder with " + J + " nor a model");
        return r;
    }
    if (!cfg.contains("model") || !cfg["model"].is_string()) {
        r.errors.push_back(J + ": no \"model\"");
        return r;
    }
    // the model, stored by its name
    const std::string modelFrom = findNear(cfg["model"].get<std::string>(), {dir});
    if (modelFrom.empty()) {
        r.errors.push_back("the model \"" + cfg["model"].get<std::string>() + "\" isn't found");
        return r;
    }
    const std::string model = base(modelFrom);
    cfg["model"] = model;
    addFile(f, model, modelFrom, r);
    const std::vector<fs::path> near = {dir, fs::path(modelFrom).parent_path(), fs::path(modelFrom).parent_path().parent_path()};
    // the textures the manifest names, and those the model names (where the manifest gives none instead), under textures/
    std::set<std::string> overridden;
    if (cfg.contains("materials") && cfg["materials"].is_object())
        for (auto& [k, v] : cfg["materials"].items()) {
            if (!v.is_object()) continue;
            for (const char* key : {"texture", "emission"}) {
                if (!v.contains(key) || !v[key].is_string()) continue;
                if (std::string(key) == "texture") overridden.insert(k);
                const std::string from = findNear(v[key].get<std::string>(), near);
                if (from.empty()) {
                    r.errors.push_back(J + " materials \"" + k + "\": \"" + v[key].get<std::string>() + "\" isn't found");
                    continue;
                }
                const std::string stored = "textures/" + base(from);
                addFile(f, stored, from, r);
                v[key] = stored;
            }
        }
    for (const auto& [mat, file] : modelFileRefs(f[model], model)) {
        if (!mat.empty() && overridden.count(mat)) continue;
        const std::string from = findNear(file, near);
        if (from.empty()) continue;   // (the check below says it is missing)
        addFile(f, isImage(from) ? "textures/" + base(from) : base(from), from, r);
    }
    // what the avatar's menu names: its icons, the pictures its choices swap in, the models it wears (and theirs)
    auto file = [&](json& v, const std::string& folder, const std::string& what) {
        if (!v.is_string()) return std::string();
        const std::string from = findNear(v.get<std::string>(), near);
        if (from.empty()) return r.errors.push_back(J + " " + what + ": \"" + v.get<std::string>() + "\" isn't found"), std::string();
        addFile(f, folder + base(from), from, r);
        v = folder + base(from);
        return from;
    };
    auto effect = [&](json& t, const std::string& w) {
        if (!t.is_object()) return;
        if (t.contains("icon")) file(t["icon"], "icons/", w + " icon");
        if (t.contains("textures") && t["textures"].is_object())
            for (auto& [k, v] : t["textures"].items()) file(v, "textures/", w + " textures \"" + k + "\"");
    };
    if (cfg.contains("preview")) file(cfg["preview"], "", "preview");
    if (cfg.contains("toggles") && cfg["toggles"].is_array())
        for (json& t : cfg["toggles"]) effect(t, "toggles");
    if (cfg.contains("choices") && cfg["choices"].is_array())
        for (json& c : cfg["choices"])
            if (c.is_object() && c.contains("options") && c["options"].is_array())
                for (json& o : c["options"]) effect(o, "choices \"" + (c.contains("name") && c["name"].is_string() ? c["name"].get<std::string>() : std::string()) + "\"");
    if (cfg.contains("puppets") && cfg["puppets"].is_array())
        for (json& p : cfg["puppets"])
            if (p.is_object())
                for (const char* d : {"right", "left", "up", "down"})
                    if (p.contains(d)) effect(p[d], "puppets");
    if (cfg.contains("poses") && cfg["poses"].is_array())
        for (json& p : cfg["poses"])
            if (p.is_object() && p.contains("icon")) file(p["icon"], "icons/", "poses icon");
    if (cfg.contains("attachments") && cfg["attachments"].is_array())
        for (json& a : cfg["attachments"]) {
            if (!a.is_object() || !a.contains("model")) continue;
            const std::string from = file(a["model"], "attachments/", "attachments model");
            if (from.empty()) continue;
            const std::string stored = a["model"].get<std::string>();
            for (const auto& [mat, ref] : modelFileRefs(f[stored], stored)) {
                const std::string rf = findNear(ref, {fs::path(from).parent_path(), dir});
                if (!rf.empty()) addFile(f, isImage(rf) ? "textures/" + base(rf) : "attachments/" + base(rf), rf, r);
            }
            if (a.contains("materials") && a["materials"].is_object())
                for (auto& [k, v] : a["materials"].items())
                    if (v.is_object())
                        for (const char* key : {"texture", "emission"})
                            if (v.contains(key)) file(v[key], "textures/", "attachments materials \"" + k + "\"");
        }
    if (cfg.contains("scripts") && cfg["scripts"].is_array())
        for (json& s : cfg["scripts"]) {
            if (!s.is_string()) continue;
            const std::string from = findNear(s.get<std::string>(), {dir});
            if (from.empty()) {
                r.errors.push_back(J + " scripts: \"" + s.get<std::string>() + "\" isn't found");
                continue;
            }
            addFile(f, "scripts/" + base(from), from, r);
            s = "scripts/" + base(from);
        }
    const std::string cs = cfg.dump(2);
    f[J].assign(cs.begin(), cs.end());
    out = writeZip(f);
    const PackReport whole = checkPackage(out);
    for (const auto& e : whole.errors) r.errors.push_back(e);
    for (const auto& w : whole.warnings) r.warnings.push_back(w);
    for (const auto& i : whole.info) r.info.push_back(i);
    return r;
}

} // namespace

PackReport buildAvatar(const std::string& source, std::vector<uint8_t>& out) { return buildModelPackage(source, "avatar.json", out); }
PackReport buildProp(const std::string& source, std::vector<uint8_t>& out) { return buildModelPackage(source, "prop.json", out); }

PackReport buildWorld(const std::string& folder, std::vector<uint8_t>& out) {
    PackReport r;
    const fs::path dir(folder);
    std::vector<uint8_t> d;
    if (!readFileBytes((dir / "world.json").string(), d, 1u << 20)) {
        r.errors.push_back("no world.json in " + folder);
        return r;
    }
    json cfg = json::parse(d.begin(), d.end(), nullptr, false);
    if (!cfg.is_object()) {
        r.errors.push_back("world.json isn't valid JSON");
        return r;
    }
    Files f;
    // what it names: the level, the objects' models (each with what it names), the scripts; kept at their paths
    auto take = [&](const std::string& rel, const std::string& what) {
        const std::string clean = cleanPath(rel);
        if (clean.empty()) return r.errors.push_back(what + " \"" + rel + "\": a path out of the folder");
        const fs::path p = dir / clean;
        std::error_code ec;
        if (!fs::is_regular_file(p, ec)) return r.errors.push_back(what + " \"" + rel + "\" isn't there");
        if (!addFile(f, clean, p.string(), r)) return;
        for (const auto& [mat, file] : modelFileRefs(f[clean], clean)) {
            const std::string from = findNear(file, {p.parent_path(), dir});
            if (!from.empty()) addFile(f, "textures/" + base(from), from, r);
        }
    };
    if (cfg.contains("level") && cfg["level"].is_string()) take(cfg["level"].get<std::string>(), "world.json level");
    if (cfg.contains("objects") && cfg["objects"].is_array())
        for (const json& o : cfg["objects"])
            if (o.is_object() && o.contains("model") && o["model"].is_string()) take(o["model"].get<std::string>(), "world.json objects model");
    if (cfg.contains("scripts") && cfg["scripts"].is_array())
        for (const json& s : cfg["scripts"])
            if (s.is_string()) take(s.get<std::string>(), "world.json scripts");
    if (cfg.contains("preview") && cfg["preview"].is_string()) take(cfg["preview"].get<std::string>(), "world.json preview");
    f["world.json"] = d;
    out = writeZip(f);
    const PackReport whole = checkPackage(out);
    for (const auto& e : whole.errors) r.errors.push_back(e);
    for (const auto& w : whole.warnings) r.warnings.push_back(w);
    for (const auto& i : whole.info) r.info.push_back(i);
    return r;
}

} // namespace spatia
