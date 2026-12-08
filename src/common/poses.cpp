#include "common/model.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>

namespace spatia {

using json = nlohmann::json;

const std::vector<AvatarPose>& builtinPoses() {
    static const std::vector<AvatarPose> all = [] {
        std::vector<AvatarPose> v;
        auto pose = [&](const char* name, float hips, float eye, float pitch, bool feet, std::vector<std::pair<std::string, V3>> aims) {
            AvatarPose p;
            p.name = name, p.hips = hips, p.eye = eye, p.pitch = pitch, p.feet = feet, p.aims = std::move(aims);
            v.push_back(std::move(p));
        };
        // (crouch first: its toggle is the thumbstick's click, or C)
        pose("Crouch", 0.55f, 0.62f, 12, true, {});
        pose("Sit in the air", 0.55f, 0.68f, 0, false,
             {{"LeftUpperLeg", {-0.12f, 0, 1}}, {"RightUpperLeg", {0.12f, 0, 1}}, {"LeftLowerLeg", {-0.05f, -1, 0.15f}},
              {"RightLowerLeg", {0.05f, -1, 0.15f}}, {"LeftFoot", {0, -0.3f, 1}}, {"RightFoot", {0, -0.3f, 1}}});
        pose("Sit on the floor", 0.14f, 0.5f, 0, false,
             {{"LeftUpperLeg", {-0.3f, 0.05f, 1}}, {"RightUpperLeg", {0.3f, 0.05f, 1}}, {"LeftLowerLeg", {-0.12f, -0.08f, 1}},
              {"RightLowerLeg", {0.12f, -0.08f, 1}}, {"LeftFoot", {0, 1, 0.3f}}, {"RightFoot", {0, 1, 0.3f}}});
        pose("Lie face up", 0.12f, 0.14f, -90, false, {});
        pose("Lie face down", 0.12f, 0.14f, 90, false, {});
        pose("Crawl", 0.55f, 0.42f, 80, false,
             {{"LeftUpperLeg", {-0.1f, -1, 0}}, {"RightUpperLeg", {0.1f, -1, 0}}, {"LeftLowerLeg", {0, -0.05f, -1}},
              {"RightLowerLeg", {0, -0.05f, -1}}, {"LeftFoot", {0, -0.2f, -1}}, {"RightFoot", {0, -0.2f, -1}},
              {"LeftUpperArm", {-0.12f, -1, 0.15f}}, {"RightUpperArm", {0.12f, -1, 0.15f}}, {"LeftLowerArm", {0, -1, 0.1f}},
              {"RightLowerArm", {0, -1, 0.1f}}});
        return v;
    }();
    return all;
}

std::string poseToJson(const AvatarPose& p) {
    json j = {{"name", p.name}, {"hips", p.hips}, {"eye", p.eye}};
    if (p.pitch != 0) j["pitch"] = p.pitch;
    if (p.feet) j["feet"] = true;
    json aims = json::object();
    for (const auto& [n, d] : p.aims) aims[n] = {d.x, d.y, d.z};
    if (!aims.empty()) j["aims"] = aims;
    if (!p.icon.empty()) j["icon"] = p.icon;
    return j.dump();
}

bool poseFromJson(const std::string& text, AvatarPose& out) {
    const json j = json::parse(text, nullptr, false);
    if (!j.is_object()) return false;
    auto num = [&](const char* k, float d, float lo, float hi) {
        auto it = j.find(k);
        return it != j.end() && it->is_number() && std::isfinite(it->get<double>()) ? std::clamp(float(it->get<double>()), lo, hi) : d;
    };
    AvatarPose p;
    if (auto it = j.find("name"); it != j.end() && it->is_string()) p.name = it->get<std::string>().substr(0, 48);
    if (p.name.empty()) return false;
    p.hips = num("hips", 1, 0, 1.5f), p.eye = num("eye", 1, 0.05f, 1.5f), p.pitch = num("pitch", 0, -180, 180);
    if (auto it = j.find("feet"); it != j.end() && it->is_boolean()) p.feet = it->get<bool>();
    if (auto it = j.find("icon"); it != j.end() && it->is_string() && it->get<std::string>().size() <= 256) p.icon = it->get<std::string>();
    if (auto it = j.find("aims"); it != j.end() && it->is_object())
        for (auto& [k, v] : it->items()) {
            if (p.aims.size() >= 64 || !v.is_array() || v.size() != 3 || k.size() > 48) continue;
            V3 d;
            float* f[3] = {&d.x, &d.y, &d.z};
            bool ok = true;
            for (size_t i = 0; i < 3; ++i) {
                if (!v[i].is_number() || !std::isfinite(v[i].get<double>())) ok = false;
                else *f[i] = std::clamp(float(v[i].get<double>()), -1e3f, 1e3f);
            }
            if (ok && std::fabs(d.x) + std::fabs(d.y) + std::fabs(d.z) > 1e-6f) p.aims.push_back({k, d});
        }
    out = std::move(p);
    return true;
}

} // namespace spatia
