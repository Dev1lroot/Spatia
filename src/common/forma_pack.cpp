#include "common/forma_pack.hpp"
#include "common/archive.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <functional>

namespace spatia {

using json = nlohmann::json;

namespace {
std::string base64(const std::vector<uint8_t>& in) {
    static const char* A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((in.size() + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        const uint32_t v = uint32_t(in[i]) << 16 | uint32_t(in[i + 1]) << 8 | in[i + 2];
        out += A[v >> 18 & 63], out += A[v >> 12 & 63], out += A[v >> 6 & 63], out += A[v & 63];
    }
    if (i + 1 == in.size()) {
        const uint32_t v = uint32_t(in[i]) << 16;
        out += A[v >> 18 & 63], out += A[v >> 12 & 63], out += "==";
    } else if (i + 2 == in.size()) {
        const uint32_t v = uint32_t(in[i]) << 16 | uint32_t(in[i + 1]) << 8;
        out += A[v >> 18 & 63], out += A[v >> 12 & 63], out += A[v >> 6 & 63], out += '=';
    }
    return out;
}
} // namespace

std::vector<uint8_t> fromBase64(const std::string& s) {
    static const std::array<int8_t, 256> T = [] {
        std::array<int8_t, 256> t;
        t.fill(int8_t(-1));
        const char* A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i) t[uint8_t(A[i])] = int8_t(i);
        return t;
    }();
    std::vector<uint8_t> out;
    out.reserve(s.size() * 3 / 4);
    uint32_t acc = 0;
    int bits = 0;
    for (unsigned char c : s) {
        if (T[c] < 0) continue;
        acc = acc << 6 | uint32_t(T[c]);
        bits += 6;
        if (bits >= 8) bits -= 8, out.push_back(uint8_t(acc >> bits & 0xFF));
    }
    return out;
}

// A .scena put back together as the one model's JSON (as Forma's scenaToJson does): the body, its bones, each
// material from its .materia (that material's files joined to the scene's, under its own name), the scene's keys
bool scenaModel(Files& files, json& root, std::string& error) {
    auto parse = [&](const std::string& name, json& out) {
        auto it = files.find(cleanPath(name));
        if (it == files.end()) return false;
        out = json::parse(it->second.begin(), it->second.end(), nullptr, false);
        return out.is_object();
    };
    json scene;
    if (!parse("scene.json", scene)) return error = "the scene's scene.json isn't JSON", false;
    auto strAt = [](const json& o, const char* k, const char* def) {
        auto it = o.find(k);
        return it != o.end() && it->is_string() ? it->get<std::string>() : std::string(def);
    };
    if (!parse(strAt(scene, "body", "body.forma"), root)) return error = "the scene's body is missing", false;
    root["format"] = "Forma", root["version"] = 1;
    // components kept as .forma files of their own (Forma's Bake Materials: parts/): their geometry back in
    if (auto cs = root.find("components"); cs != root.end() && cs->is_array())
        for (json& c : *cs) {
            if (!c.is_object()) continue;
            auto f = c.find("file");
            if (f == c.end() || !f->is_string()) continue;
            json part;
            if (!parse(f->get<std::string>(), part)) return error = "the scene's part " + f->get<std::string>() + " is missing", false;
            for (auto& [k, v] : part.items())
                if (k != "format" && k != "version") c[k] = std::move(v);
            c.erase("file");
        }
    json spina;
    if (const std::string sk = strAt(scene, "skeleton", ""); !sk.empty() && parse(sk, spina)) {
        if (spina.contains("skeleton")) root["skeleton"] = spina["skeleton"];
        if (auto rigs = spina.find("components"); rigs != spina.end() && rigs->is_object() && root.contains("components") && root["components"].is_array())
            for (auto& [k, v] : rigs->items()) {
                char* end = nullptr;
                const long i = std::strtol(k.c_str(), &end, 10);
                if (*end || i < 0 || size_t(i) >= root["components"].size() || !root["components"][size_t(i)].is_object()) continue;
                root["components"][size_t(i)]["skeleton"] = v;
            }
    }
    if (auto ents = scene.find("entities"); ents != scene.end() && ents->is_object() && root.contains("instances") && root["instances"].is_array())
        for (auto& [k, v] : ents->items()) {
            char* end = nullptr;
            const long i = std::strtol(k.c_str(), &end, 10);
            if (*end || i < 0 || size_t(i) >= root["instances"].size() || !root["instances"][size_t(i)].is_object()) continue;
            root["instances"][size_t(i)]["entity"] = v;
        }
    json mats = json::array();
    size_t budget = 512u << 20;
    if (auto ml = scene.find("materials"); ml != scene.end() && ml->is_array()) {
        if (ml->size() > 4096) return error = "the scene has too many materials", false;
        for (size_t mi = 0; mi < ml->size(); ++mi) {
            json m = {{"name", "Missing"}};
            const json& mv = (*ml)[mi];
            auto mf = mv.is_string() ? files.find(cleanPath(mv.get<std::string>())) : files.end();
            Files mfiles;
            std::string merr;
            if (mf != files.end() && isZip(mf->second) && readZip(mf->second, mfiles, merr, budget, 4096)) {
                for (const auto& [n, b] : mfiles) budget -= std::min(budget, b.size());   // (all the materials: 512 MB at most)
                auto mj = mfiles.find("material.json");
                json parsed = mj == mfiles.end() ? json() : json::parse(mj->second.begin(), mj->second.end(), nullptr, false);
                if (parsed.is_object()) {
                    // its files, named apart from the scene's and every other material's
                    const std::string pre = "materia" + std::to_string(mi) + "/";
                    std::function<void(json&, int)> rename = [&](json& j, int depth) {
                        if (depth > 64) return;
                        if (j.is_object()) {
                            for (const char* key : {"file", "shaderFile"})
                                if (auto f = j.find(key); f != j.end() && f->is_string()) *f = pre + cleanPath(f->get<std::string>());
                            for (auto& [k, v] : j.items()) rename(v, depth + 1);
                        } else if (j.is_array())
                            for (json& v : j) rename(v, depth + 1);
                    };
                    rename(parsed, 0);
                    for (auto& [n, b] : mfiles)
                        if (n != "material.json") files[pre + n] = std::move(b);
                    parsed.erase("format"), parsed.erase("version");
                    m = std::move(parsed);
                }
            }
            mats.push_back(std::move(m));
        }
    }
    root["materials"] = std::move(mats);
    for (auto& [k, v] : scene.items())
        if (k != "format" && k != "version" && k != "body" && k != "skeleton" && k != "materials" && k != "entities") root[k] = v;
    return true;
}

bool isFormaName(const std::string& path) {
    std::string l = path;
    for (char& c : l) c = char(std::tolower((unsigned char)c));
    return l.ends_with(".scena") || l.ends_with(".forma") || l.ends_with(".gsketch");
}

bool isFormaPack(const std::vector<uint8_t>& b) {
    if (!isZip(b)) return false;
    // (the zip's names, from its central directory: model.json there, no package's manifest)
    bool model = false, manifest = false;
    for (size_t i = 0; i + 46 <= b.size(); ++i) {
        if (b[i] != 'P' || b[i + 1] != 'K' || b[i + 2] != 1 || b[i + 3] != 2) continue;
        const size_t n = size_t(b[i + 28]) | size_t(b[i + 29]) << 8;
        if (i + 46 + n > b.size()) break;
        const std::string name(b.begin() + long(i + 46), b.begin() + long(i + 46 + n));
        model = model || name == "model.json" || name == "scene.json";
        manifest = manifest || name == "avatar.json" || name == "prop.json" || name == "world.json";
        i += 45 + n;
    }
    return model && !manifest;
}

bool formaJson(const std::vector<uint8_t>& bytes, std::vector<uint8_t>& out, std::string& error) {
    if (!isFormaPack(bytes)) return out = bytes, true;
    Files files;
    if (!readZip(bytes, files, error, 512u << 20, 65536)) return false;
    json root;
    if (files.count("scene.json")) {
        if (!scenaModel(files, root, error)) return false;
    } else {
        auto it = files.find("model.json");
        if (it == files.end()) return error = "the .forma has no model.json", false;
        root = json::parse(it->second.begin(), it->second.end(), nullptr, false);
        if (!root.is_object()) return error = "the .forma's model.json isn't JSON", false;
    }
    // its files back into it: a texture's "file" its "data"; a shader's "shaderFile" its "shader"; the bake's pages
    std::function<void(json&, int)> inline_ = [&](json& j, int depth) {
        if (depth > 64) return;
        if (j.is_object()) {
            if (auto f = j.find("file"); f != j.end() && f->is_string() && !j.contains("data"))
                if (auto fi = files.find(cleanPath(f->get<std::string>())); fi != files.end()) j["data"] = base64(fi->second);
            if (auto f = j.find("shaderFile"); f != j.end() && f->is_string() && !j.contains("shader"))
                if (auto fi = files.find(cleanPath(f->get<std::string>())); fi != files.end()) j["shader"] = std::string(fi->second.begin(), fi->second.end());
            for (auto& [k, v] : j.items())
                if (k == "pages" && v.is_array()) {
                    for (json& p : v)
                        if (p.is_string())
                            if (auto fi = files.find(cleanPath(p.get<std::string>())); fi != files.end()) p = json{{"file", p}, {"data", base64(fi->second)}};
                } else inline_(v, depth + 1);
        } else if (j.is_array())
            for (json& v : j) inline_(v, depth + 1);
    };
    inline_(root, 0);
    const std::string s = root.dump();
    out.assign(s.begin(), s.end());
    return true;
}

} // namespace spatia
