// What its admin has put in a world, kept between runs (Host::keepIn: a player's home): their props where they are, with
// the physics they were given, the lines drawn with their pens, their screens. In a folder: things.json, and
// models/<hash>, each prop's bytes. Read back when the admin comes in, written a little after anything changed (on a
// thread of its own) and when the host stops.
#include "common/model.hpp"
#include "engine/identity.hpp"
#include "server/host.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>

namespace spatia {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {
constexpr size_t MAX_PROPS = 5000, MAX_SCREENS = 64;
constexpr double EVERY = 3;

struct Hash {   // (FNV: has anything changed?)
    uint64_t h = 1469598103934665603ull;
    void bytes(const void* p, size_t n) {
        for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<const uint8_t*>(p)[i]) * 1099511628211ull;
    }
    void floats(std::initializer_list<float> f) {
        for (float x : f) {
            const int32_t v = int32_t(std::lround(std::clamp(x, -1e5f, 1e5f) * 1000));   // (a millimetre's move, no less)
            bytes(&v, sizeof v);
        }
    }
    void place(const Transform& t) { floats({t.pos.x, t.pos.y, t.pos.z, t.rot.x, t.rot.y, t.rot.z, t.rot.w, t.scale}); }
    void text(const std::string& s) { bytes(s.data(), s.size()); }
};

double tidy(float v) { return std::round(double(v) * 1e5) / 1e5; }
json placeOf(const Transform& t) {
    return {tidy(t.pos.x), tidy(t.pos.y), tidy(t.pos.z), tidy(t.rot.x), tidy(t.rot.y), tidy(t.rot.z), tidy(t.rot.w), tidy(t.scale)};
}
bool numbers(const json& o, const char* k, std::vector<float>& out, size_t most) {
    out.clear();
    if (!o.contains(k) || !o.at(k).is_array() || o.at(k).size() > most) return false;
    for (const json& v : o.at(k)) {
        if (!v.is_number() || !std::isfinite(v.get<float>())) return false;
        out.push_back(v.get<float>());
    }
    return true;
}
bool placeFrom(const json& o, Transform& t) {
    std::vector<float> f;
    if (!numbers(o, "at", f, 8) || f.size() != 8) return false;
    const float len = std::sqrt(f[3] * f[3] + f[4] * f[4] + f[5] * f[5] + f[6] * f[6]);
    if (len < 1e-3f || std::fabs(f[0]) > 1e5f || std::fabs(f[1]) > 1e5f || std::fabs(f[2]) > 1e5f || f[7] < 1e-3f || f[7] > 1e3f) return false;
    t.pos = {f[0], f[1], f[2]}, t.scale = f[7];
    t.rot.x = f[3] / len, t.rot.y = f[4] / len, t.rot.z = f[5] / len, t.rot.w = f[6] / len;
    return true;
}
float number(const json& o, const char* k, float d, float lo, float hi) {
    return o.contains(k) && o.at(k).is_number() && std::isfinite(o.at(k).get<float>()) ? std::clamp(o.at(k).get<float>(), lo, hi) : d;
}
bool flag(const json& o, const char* k, bool d) { return o.contains(k) && o.at(k).is_boolean() ? o.at(k).get<bool>() : d; }
} // namespace

void Host::keepIn(const std::string& dir) {
    keepDir_ = dir;
    keptBack_ = false, keptHash_ = 0, keepAt_ = 0;
}

// what is the admin's here, as it would be kept
void Host::gatherKept(const Peer& admin, Kept& k) const {
    std::map<uint32_t, size_t> pens;   // (a pen's id: its place in the list)
    for (const auto& [id, pr] : props_)
        if (pr.owner == admin.id) pens[id] = k.props.size(), k.props.push_back({pr.hash, pr.xf, pr.cfg});
    for (const auto& [id, s] : strokes_)
        if (auto it = pens.find(s.pen); it != pens.end()) k.strokes.push_back(s), k.strokes.back().pen = uint32_t(it->second);
    for (const auto& [id, sc] : screens_)
        if (sc.owner == admin.id) k.screens.push_back(sc);
}

void Host::keepTick(double now, bool last) {
    if (keepDir_.empty()) return;
    const Peer* admin = nullptr;
    for (const auto& p : peers_)
        if (p->stage == Peer::Joined && !p->closing && p->uuid == adminUuid_) admin = p.get();
    if (!admin) return;   // (their things go with them: what was kept stands)
    if (!keptBack_) return;
    if (!last && now - keepAt_ < EVERY) return;
    if (keeping_.valid()) {
        if (!last && keeping_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        keeping_.get();
    }
    keepAt_ = now;
    Kept k;
    gatherKept(*admin, k);
    Hash h;
    for (const auto& p : k.props) h.text(p.hash), h.place(p.xf), h.floats({p.cfg.mass, p.cfg.friction, p.cfg.bounce, float(p.cfg.gravity), float(p.cfg.collide)});
    for (const auto& s : k.strokes) h.bytes(&s.id, sizeof s.id), h.floats({float(s.pts.size())});
    for (const auto& s : k.screens) h.place(s.xf), h.text(s.url), h.floats({s.w, s.h, float(s.pinned), float(s.locked), float(int(s.kind))});
    if (h.h == keptHash_) return;
    keptHash_ = h.h;
    keeping_ = std::async(std::launch::async, [k = std::move(k), dir = keepDir_] {
        json out = {{"format", "Things"}, {"version", 1}, {"props", json::array()}, {"strokes", json::array()}, {"screens", json::array()}};
        std::error_code ec;
        fs::create_directories(dir + "/models", ec);
        std::set<std::string> used;
        for (const auto& p : k.props) {
            const std::string to = dir + "/models/" + p.hash;
            if (used.insert(p.hash).second && !fs::exists(to, ec)) {
                fs::copy_file(assets::path(p.hash), to + ".part", fs::copy_options::overwrite_existing, ec);
                if (ec || !replaceFile(to + ".part", to)) return false;   // (kept as it was: tried again with the next change)
            }
            out["props"].push_back({{"model", p.hash}, {"at", placeOf(p.xf)}, {"mass", tidy(p.cfg.mass)}, {"friction", tidy(p.cfg.friction)},
                                    {"bounce", tidy(p.cfg.bounce)}, {"gravity", p.cfg.gravity}, {"collision", p.cfg.collide}});
        }
        auto points = [](const std::vector<V3>& v) {
            json a = json::array();
            for (const V3& p : v) a.push_back(tidy(p.x)), a.push_back(tidy(p.y)), a.push_back(tidy(p.z));
            return a;
        };
        for (const Stroke& s : k.strokes) {
            json j = {{"pen", s.pen}, {"color", s.rgba}, {"width", tidy(s.width)}, {"points", points(s.pts)}};
            if (s.wall) j["normals"] = points(s.normals);
            out["strokes"].push_back(std::move(j));
        }
        for (const Screen& s : k.screens)
            out["screens"].push_back({{"kind", s.kind == ScreenKind::Mirror ? "mirror" : "browser"}, {"at", placeOf(s.xf)}, {"width", tidy(s.w)}, {"height", tidy(s.h)},
                                      {"url", s.url}, {"pinned", s.pinned}, {"locked", s.locked}});
        const std::string text = out.dump(-1, ' ', false, json::error_handler_t::replace);
        if (!writeFileBytes(dir + "/things.part", std::vector<uint8_t>(text.begin(), text.end())) || !replaceFile(dir + "/things.part", dir + "/things.json")) return false;
        for (auto it = fs::directory_iterator(dir + "/models", ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {   // (models nothing uses now)
            const std::string n = it->path().filename().string();
            std::error_code gone;
            if (assets::validHash(n) && !used.count(n)) fs::remove(it->path(), gone);
        }
        return true;
    });
    if (last && keeping_.valid() && !keeping_.get()) {
        if (log) log("what is in this world could not all be kept in " + keepDir_);
    }
}

// the admin is in: their things back where they were
void Host::bringKept(Peer& admin) {
    if (keepDir_.empty() || keptBack_) return;
    keptBack_ = true;
    std::vector<uint8_t> bytes;
    if (!readFileBytes(keepDir_ + "/things.json", bytes, 128u << 20)) return;
    const json j = json::parse(bytes.begin(), bytes.end(), nullptr, false);
    auto list = [&](const char* k) -> const json& {
        static const json none = json::array();
        return j.is_object() && j.contains(k) && j.at(k).is_array() ? j.at(k) : none;
    };
    if (!j.is_object()) {
        std::error_code ec;   // (spoilt: set aside, not written over)
        fs::rename(keepDir_ + "/things.json", keepDir_ + "/things.spoilt.json", ec);
        if (log) log("what was kept here can't be read: set aside as things.spoilt.json");
        return;
    }
    std::vector<uint32_t> ids;   // (by their place in the list; 0: not brought back)
    size_t lost = 0;
    for (const json& o : list("props")) {
        ids.push_back(0);
        if (ids.size() > MAX_PROPS) break;
        Transform xf;
        ModelStats st;
        std::string err;
        if (!o.is_object() || !o.contains("model") || !o.at("model").is_string() || !placeFrom(o, xf)) { ++lost; continue; }
        const std::string hash = o.at("model").get<std::string>();
        if (!assets::validHash(hash)) { ++lost; continue; }
        if (!statsCache_.count(hash)) {
            if (!readFileBytes(keepDir_ + "/models/" + hash, bytes, 512u << 20) || sha256Hex(bytes) != hash) { ++lost; continue; }
            assets::put(bytes);
        }
        if (!statsOf(hash, st, err)) { ++lost; continue; }
        spawnProp(admin, PendingProp{0, hash, st.bytes, xf}, st);
        Prop& pr = props_.rbegin()->second;
        pr.cfg.mass = number(o, "mass", pr.cfg.mass, 0.01f, 10000), pr.cfg.friction = number(o, "friction", pr.cfg.friction, 0, 1);
        pr.cfg.bounce = number(o, "bounce", pr.cfg.bounce, 0, 1);
        pr.cfg.gravity = flag(o, "gravity", pr.cfg.gravity), pr.cfg.collide = flag(o, "collision", pr.cfg.collide);
        physicsProp(pr);
        sendPhysics(nullptr, pr);
        ids.back() = pr.id;
    }
    for (const json& o : list("strokes")) {
        std::vector<float> pts, normals;
        if (!o.is_object() || !o.contains("pen") || !o.at("pen").is_number_unsigned() || !numbers(o, "points", pts, MAX_STROKE_POINTS * 3) || pts.size() < 3) continue;
        const size_t pen = o.at("pen").get<size_t>();
        if (pen >= ids.size() || !ids[pen]) continue;
        Stroke s;
        s.wall = o.contains("normals");
        if (s.wall && (!numbers(o, "normals", normals, MAX_STROKE_POINTS * 3) || normals.size() != pts.size())) continue;
        if (strokePoints_ + pts.size() / 3 > MAX_ALL_POINTS) break;
        s.id = nextStroke_++, s.pen = ids[pen], s.author = admin.id, s.key = 0x80000000u + s.id;   // (numbers their game never gives)
        s.rgba = o.contains("color") && o.at("color").is_number_unsigned() ? o.at("color").get<uint32_t>() : 0xffffffffu;
        s.width = number(o, "width", 0.006f, 0.001f, 0.05f);
        for (size_t i = 0; i + 2 < pts.size(); i += 3) s.pts.push_back({pts[i], pts[i + 1], pts[i + 2]});
        for (size_t i = 0; i + 2 < normals.size(); i += 3) s.normals.push_back({normals[i], normals[i + 1], normals[i + 2]});
        strokePoints_ += s.pts.size();
        strokeOf_[{s.pen, s.author, s.key}] = s.id;
        strokes_[s.id] = s;
        sendStroke(nullptr, s, 0);
    }
    size_t screens = 0;
    for (const json& o : list("screens")) {
        Screen s;
        if (++screens > MAX_SCREENS) break;
        if (!o.is_object() || !placeFrom(o, s.xf) || !o.contains("kind") || !o.at("kind").is_string()) continue;
        s.kind = o.at("kind") == "mirror" ? ScreenKind::Mirror : ScreenKind::Browser;
        s.w = number(o, "width", 1.2f, 0.1f, 8), s.h = number(o, "height", 1.8f, 0.1f, 8);
        if (o.contains("url") && o.at("url").is_string()) s.url = o.at("url").get<std::string>().substr(0, 2000);
        s.pinned = flag(o, "pinned", false), s.locked = flag(o, "locked", false);
        s.id = nextScreen_++, s.owner = admin.id, s.shared = true;
        screens_[s.id] = s;
        for (auto& q : peers_)
            if (q->stage == Peer::Joined && !q->closing && sees(*q, admin)) sendScreen(*q, s);
    }
    if (log) log("brought back: " + std::to_string(ids.size() - lost) + " props, " + std::to_string(strokes_.size()) + " lines, " + std::to_string(screens) + " screens" +
                 (lost ? " (" + std::to_string(lost) + " could not be read)" : ""));
}

} // namespace spatia
