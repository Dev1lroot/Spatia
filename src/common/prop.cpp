#include "common/forma_pack.hpp"
#include "common/prop.hpp"
#include <algorithm>
#include <cmath>
#include <nlohmann/json.hpp>
#include <algorithm>

namespace spatia {

using json = nlohmann::json;

bool readPropConfig(const Files& files, PropConfig& cfg) {
    auto it = files.find("prop.json");
    if (it == files.end()) return false;
    const json j = json::parse(it->second.begin(), it->second.end(), nullptr, false);
    if (!j.is_object()) return false;
    cfg = PropConfig();
    if (j.contains("name") && j.at("name").is_string()) cfg.name = j.at("name").get<std::string>();
    if (j.contains("scale") && j.at("scale").is_number()) cfg.scale = std::clamp(j.at("scale").get<float>(), 0.001f, 1000.0f);
    if (j.contains("grab") && j.at("grab").is_boolean()) cfg.grab = j.at("grab").get<bool>();
    if (j.contains("physics") && j.at("physics").is_object()) {
        const json& p = j.at("physics");
        cfg.gravity = true;   // (physics given: it falls, unless it says it doesn't)
        if (p.contains("gravity") && p.at("gravity").is_boolean()) cfg.gravity = p.at("gravity").get<bool>();
        if (p.contains("mass") && p.at("mass").is_number()) cfg.mass = std::clamp(p.at("mass").get<float>(), 0.01f, 10000.0f);
        if (p.contains("friction") && p.at("friction").is_number()) cfg.friction = std::clamp(p.at("friction").get<float>(), 0.0f, 1.0f);
        if (p.contains("bounce") && p.at("bounce").is_number()) cfg.bounce = std::clamp(p.at("bounce").get<float>(), 0.0f, 1.0f);
    }
    return true;
}

bool readProp(const std::vector<uint8_t>& bytes, PropConfig& cfg, std::vector<uint8_t>& forma, std::vector<std::pair<std::string, std::string>>& scripts) {
    Files f;
    std::string err;
    forma.clear(), scripts.clear();
    if (!isZip(bytes) || !readZip(bytes, f, err) || !readPropConfig(f, cfg)) return false;
    const json j = json::parse(f.at("prop.json").begin(), f.at("prop.json").end(), nullptr, false);
    if (j.contains("model") && j.at("model").is_string()) {
        const std::string m = cleanPath(j.at("model").get<std::string>());
        std::string low = m;
        std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (isFormaName(low) && f.count(m)) forma = f.at(m);
    }
    if (j.contains("scripts") && j.at("scripts").is_array())
        for (const json& s : j.at("scripts"))
            if (s.is_string())
                if (const auto* d = findIn(f, s.get<std::string>())) scripts.push_back({s.get<std::string>(), std::string(d->begin(), d->end())});
    return true;
}

bool stepPropFall(Transform& xf, V3& vel, const PropConfig& cfg, const ModelStats& stats, float dt,
                  const std::function<float(float x, float z, float fromY)>& groundAt) {
    vel.y -= 9.81f * dt;
    xf.pos = {xf.pos.x + vel.x * dt, xf.pos.y + vel.y * dt, xf.pos.z + vel.z * dt};
    float lowest = 1e30f;
    const V3 lo = stats.lo, sz = stats.size;
    for (int c = 0; c < 8; ++c) {
        const float x = lo.x + (c & 1 ? sz.x : 0), y = lo.y + (c & 2 ? sz.y : 0), z = lo.z + (c & 4 ? sz.z : 0);
        const Quat& q = xf.rot;   // (rotated: v + 2w(q x v) + 2 q x (q x v))
        const float tx = 2 * (q.y * z - q.z * y), ty = 2 * (q.z * x - q.x * z), tz = 2 * (q.x * y - q.y * x);
        const float ry = y + q.w * ty + (q.z * tx - q.x * tz);
        lowest = std::min(lowest, ry * xf.scale);
    }
    const float bottom = xf.pos.y + lowest;
    const float g = groundAt(xf.pos.x, xf.pos.z, bottom + 0.3f);
    bool rested = false;
    if (std::isfinite(g) && bottom <= g) {
        xf.pos.y += g - bottom;
        vel.y = vel.y < -1.0f ? -vel.y * cfg.bounce : 0.0f;
        const float keep = std::max(0.0f, 1.0f - (0.5f + 6 * cfg.friction) * dt);
        vel.x *= keep, vel.z *= keep;
        rested = vel.y == 0 && vel.x * vel.x + vel.z * vel.z < 0.0025f;
    }
    if (xf.pos.y < -200) rested = true;   // (fell out of the world: it stops there)
    if (rested) vel = {};
    return rested;
}

} // namespace spatia
