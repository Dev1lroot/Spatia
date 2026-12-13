#include "common/model_history.hpp"
#include "common/model.hpp"
#include <algorithm>
#include <cmath>
#include <nlohmann/json.hpp>

namespace spatia {

using json = nlohmann::json;

namespace {
bool before(const ModelUse& a, const ModelUse& b) { return a.uses != b.uses ? a.uses > b.uses : a.lastUsed > b.lastUsed; }
} // namespace

void ModelHistory::use(const std::string& path, double when) {
    if (path.empty()) return;
    auto it = std::find_if(uses_.begin(), uses_.end(), [&](const ModelUse& u) { return u.path == path; });
    if (it != uses_.end()) {
        if (it->uses < UINT32_MAX) ++it->uses;
        it->lastUsed = when;
        return;
    }
    if (uses_.size() >= MAX) uses_.erase(std::min_element(uses_.begin(), uses_.end(), [](const ModelUse& a, const ModelUse& b) { return before(b, a); }));
    uses_.push_back({path, 1, when});
}

bool ModelHistory::remove(const std::string& path) {
    return std::erase_if(uses_, [&](const ModelUse& u) { return u.path == path; }) > 0;
}

bool ModelHistory::has(const std::string& path) const {
    return std::any_of(uses_.begin(), uses_.end(), [&](const ModelUse& u) { return u.path == path; });
}

std::vector<ModelUse> ModelHistory::ordered() const {
    std::vector<ModelUse> out = uses_;
    std::stable_sort(out.begin(), out.end(), before);
    return out;
}

std::string ModelHistory::toJson() const {
    json a = json::array();
    for (const ModelUse& u : ordered()) a.push_back({{"path", u.path}, {"uses", u.uses}, {"last", u.lastUsed}});
    return json{{"models", a}}.dump(1);
}

bool ModelHistory::fromJson(const std::string& text) {
    const json j = json::parse(text, nullptr, false);
    if (!j.is_object() || !j.contains("models") || !j.at("models").is_array()) return false;
    uses_.clear();
    for (const json& e : j.at("models")) {
        if (uses_.size() >= MAX) break;
        if (!e.is_object() || !e.contains("path") || !e.at("path").is_string()) continue;
        ModelUse u;
        u.path = e.at("path").get<std::string>();
        if (u.path.empty() || u.path.size() > 4096 || has(u.path)) continue;
        if (e.contains("uses") && e.at("uses").is_number_unsigned()) u.uses = uint32_t(std::min<uint64_t>(e.at("uses").get<uint64_t>(), UINT32_MAX));
        if (e.contains("last") && e.at("last").is_number() && std::isfinite(e.at("last").get<double>())) u.lastUsed = e.at("last").get<double>();
        uses_.push_back(std::move(u));
    }
    return true;
}

bool ModelHistory::load(const std::string& file) {
    std::vector<uint8_t> bytes;
    if (!readFileBytes(file, bytes, 4u << 20)) return false;
    return fromJson(std::string(bytes.begin(), bytes.end()));
}

bool ModelHistory::save(const std::string& file) const {
    const std::string s = toJson();
    const std::string tmp = file + ".tmp";
    return writeFileBytes(tmp, std::vector<uint8_t>(s.begin(), s.end())) && replaceFile(tmp, file);
}

} // namespace spatia
