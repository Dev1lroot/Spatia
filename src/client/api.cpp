// The local API's answers (docs/api.md): what the player's own programs may ask of the game, and do to the avatar
// their character wears. Everything here runs on the game's thread, between frames.
#include "client/app.hpp"
#include "engine/identity.hpp"
#include <GLFW/glfw3.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>

using json = nlohmann::json;

namespace spatia {

void App::updateApi() {
    static uint16_t port = 0;
    static bool lan = false;
    static std::string token;
    if (settings.apiOn && settings.apiToken.size() < 16) {   // (a token made the first time it is turned on)
        const std::vector<uint8_t> r = randomBytes(16);
        settings.apiToken = toHex(r.data(), r.size());
        settings.save();
    }
    const bool want = settings.apiOn;
    const bool changed = port != settings.apiPort || lan != settings.apiLan || token != settings.apiToken;
    if (api_.running() && (!want || changed)) api_.stop();
    if (want && !api_.running() && (changed || apiError.empty())) {
        port = settings.apiPort, lan = settings.apiLan, token = settings.apiToken;
        apiError.clear();
        if (!api_.start(port, lan, token, apiError)) std::fprintf(stderr, "the local API: %s\n", apiError.c_str());
    }
    if (!want) port = 0, apiError.clear();
    if (api_.running()) api_.serve([this](const ApiRequest& r) { return handleApi(r); });
}

void App::updateOsc() {
    static uint16_t port = 0;
    static bool lan = false;
    const bool want = settings.oscOn;
    const bool changed = port != settings.oscPort || lan != settings.oscLan;
    if (osc_.running() && (!want || changed)) osc_.stop();
    if (want && !osc_.running() && (changed || oscError.empty())) {
        port = settings.oscPort, lan = settings.oscLan;
        oscError.clear();
        if (!osc_.start(port, lan, oscError)) std::fprintf(stderr, "Spatia OSC: %s\n", oscError.c_str());
    }
    if (!want) port = 0, oscError.clear(), body_ = {};
    const double now = glfwGetTime();
    static double lastReply = -10;
    for (const OscMessage& m : osc_.poll()) {
        if (m.address == "/spatia/avatar/query") {   // (a tracker program asks what is worn: once a second at most)
            if (now - lastReply < 1.0) continue;
            lastReply = now;
            const std::vector<OscAvatarBone> bones = myAvatar_.gpu ? myAvatar_.tposeBones() : std::vector<OscAvatarBone>{};
            osc_.send(m.fromIp, m.fromPort, oscAvatarReply(me && myAvatar_.gpu ? me->avatarName : "", myAvatar_.restEye, bones));
            continue;
        }
        body_.apply(m, now);
    }
    body_.dropStale(now);
}

void App::addBody(Pose& p) const {
    if (body_.empty() || !myAvatar_.gpu) return;
    const Model& m = myAvatar_.gpu->model;
    for (const auto& [name, b] : body_.bones) {   // (by the avatar's own name, else its humanoid name: Hips, LeftUpperLeg ...)
        int i = m.bone(name);
        if (i < 0)
            if (const int h = humanoidOf(name); h >= 0) i = myAvatar_.hb[h];
        if (i < 0 || i > 0xFFFF || p.body.size() >= Pose::MAX_BODY_BONES) continue;
        p.body.push_back({uint16_t(i), b.rot});
    }
    if (body_.hips >= 0) p.bodyHips = uint8_t(std::lround(std::clamp(body_.hips, 0.0f, 1.25f) * 200));
    if (!p.body.empty() || p.bodyHips != 255) p.flags |= POSE_BODY;
}

namespace {
ApiResponse reply(int status, json j) {
    j["ok"] = status == 200;
    return {status, j.dump()};
}
ApiResponse fail(int status, const std::string& why) { return reply(status, {{"error", why}}); }
// (true, false, "toggle", 1, 0, "on", "off")
bool truth(const json& v, bool was) {
    if (v.is_boolean()) return v.get<bool>();
    if (v.is_number()) return v.get<double>() != 0;
    if (v.is_string()) {
        const std::string s = v.get<std::string>();
        if (s == "toggle" || s == "flip") return !was;
        return s == "1" || s == "true" || s == "on" || s == "yes";
    }
    return !was;   // (not said: switched)
}
float number(const json& v, float def) {
    if (v.is_number()) return v.get<float>();
    if (v.is_string()) try {
            return std::stof(v.get<std::string>());
        } catch (...) {
        }
    return def;
}
}   // namespace

ApiResponse App::handleApi(const ApiRequest& r) {
    // what was sent: a POST's JSON body, else the query (?name=Happy&on=1), as one object
    json in = json::object();
    if (!r.body.empty()) {
        in = json::parse(r.body, nullptr, false);
        if (!in.is_object()) return fail(400, "the body must be a JSON object");
    }
    for (const auto& [k, v] : r.query)
        if (k != "token" && !in.contains(k)) in[k] = v;
    const std::string path = r.path;
    const std::string name = in.contains("name") && in["name"].is_string() ? in["name"].get<std::string>() : "";
    const bool write = path != "/api/v1" && path != "/api/v1/status" && path != "/api/v1/avatar" && path != "/api/v1/emotions";
    if (write && r.method != "POST" && r.method != "GET") return fail(400, "POST (or GET with the query) it");

    if (path == "/api/v1") {
        return reply(200, {{"game", "Spatia"}, {"version", SPATIA_VERSION}, {"api", 1},
                           {"endpoints", {"GET /api/v1/status", "GET /api/v1/avatar", "GET /api/v1/emotions", "POST /api/v1/emotion",
                                          "POST /api/v1/emotions/clear", "POST /api/v1/avatar/toggle", "POST /api/v1/avatar/choice",
                                          "POST /api/v1/avatar/slider", "POST /api/v1/avatar/puppet", "POST /api/v1/avatar/param",
                                          "POST /api/v1/chat"}}});
    }
    if (path == "/api/v1/status") {
        json j = {{"page", screen == Page::World ? "world" : screen == Page::Main ? "play" : "characters"}};
        if (me) j["character"] = {{"name", me->name}, {"avatar", me->avatarName}, {"uuid", me->uuid}};
        if (screen == Page::World)
            j["world"] = {{"instance", session.serverName}, {"players", session.peers.size() + 1}, {"host", host != nullptr},
                          {"joined", session.state() == Session::State::Joined}};
        return reply(200, j);
    }
    // the rest: the avatar the character wears
    if (!me || !myAvatar_.gpu) return fail(409, "no character is being played (choose one, and Play)");
    Avatar& a = myAvatar_;
    AvatarConfig& c = a.config;
    if (path == "/api/v1/avatar" || path == "/api/v1/emotions") {
        json t = json::array(), ch = json::array(), sl = json::array(), pu = json::array(), pa = json::array(), li = json::array();
        for (const AvatarToggle& x : c.toggles)
            if (path == "/api/v1/avatar" || x.expression) t.push_back({{"name", x.name}, {"on", x.on}, {"emotion", x.expression}, {"group", x.group}});
        if (path == "/api/v1/emotions") return reply(200, {{"emotions", t}});
        for (const AvatarChoice& x : c.choices) ch.push_back({{"name", x.name}, {"options", x.options}, {"value", x.value}, {"chosen", x.options[size_t(x.value)]}});
        for (const AvatarSlider& x : c.sliders) sl.push_back({{"name", x.name}, {"value", x.value}});
        for (const AvatarPuppet& x : c.puppets)
            pu.push_back({{"name", x.name}, {"x", x.x}, {"y", x.y}, {"right", x.labels[0]}, {"left", x.labels[1]}, {"up", x.labels[2]}, {"down", x.labels[3]}});
        for (const AvatarParam& x : c.params) pa.push_back({{"name", x.name}, {"value", x.value}});
        return reply(200, {{"avatar", me->avatarName}, {"toggles", t}, {"choices", ch}, {"sliders", sl}, {"puppets", pu}, {"params", pa}});
    }
    auto findToggle = [&](bool emotion) -> int {
        for (size_t i = 0; i < c.toggles.size(); ++i)
            if (c.toggles[i].name == name && (!emotion || c.toggles[i].expression)) return int(i);
        return -1;
    };
    if (path == "/api/v1/emotion" || path == "/api/v1/avatar/toggle") {
        const int i = findToggle(path == "/api/v1/emotion");
        if (i < 0) return fail(404, "no " + std::string(path == "/api/v1/emotion" ? "emotion" : "toggle") + " called \"" + name + "\"");
        const bool on = truth(in.value("on", json()), c.toggles[size_t(i)].on);
        a.setToggle(size_t(i), on);
        return reply(200, {{"name", name}, {"on", on}});
    }
    if (path == "/api/v1/emotions/clear") {
        for (size_t i = 0; i < c.toggles.size(); ++i)
            if (c.toggles[i].expression) a.setToggle(i, false);
        return reply(200, json::object());
    }
    if (path == "/api/v1/avatar/choice") {
        for (size_t i = 0; i < c.choices.size(); ++i) {
            if (c.choices[i].name != name) continue;
            const json v = in.value("value", json());
            int k = -1;
            if (v.is_number_integer()) k = v.get<int>();
            else if (v.is_string()) {   // (an option's name, or its number as text)
                const std::string s = v.get<std::string>();
                for (size_t o = 0; o < c.choices[i].options.size(); ++o)
                    if (c.choices[i].options[o] == s) k = int(o);
                if (k < 0 && !s.empty() && std::all_of(s.begin(), s.end(), ::isdigit)) k = std::atoi(s.c_str());
            }
            if (k < 0 || k >= int(c.choices[i].options.size())) return fail(400, "\"" + name + "\" has no such option");
            a.setChoice(i, k);
            return reply(200, {{"name", name}, {"value", k}, {"chosen", c.choices[i].options[size_t(k)]}});
        }
        return fail(404, "no choice called \"" + name + "\"");
    }
    if (path == "/api/v1/avatar/slider" || path == "/api/v1/avatar/param") {
        const float v = std::clamp(number(in.value("value", json()), -1), 0.0f, 1.0f);
        if (!in.contains("value")) return fail(400, "a \"value\" (0 .. 1) is needed");
        if (path == "/api/v1/avatar/slider") {
            for (AvatarSlider& x : c.sliders)
                if (x.name == name) return x.value = v, reply(200, {{"name", name}, {"value", v}});
            return fail(404, "no slider called \"" + name + "\"");
        }
        for (AvatarParam& x : c.params)
            if (x.name == name) return x.value = v, reply(200, {{"name", name}, {"value", v}});
        return fail(404, "no param called \"" + name + "\" (avatar.json \"params\")");
    }
    if (path == "/api/v1/avatar/puppet") {
        for (size_t i = 0; i < c.puppets.size(); ++i)
            if (c.puppets[i].name == name) {
                const float x = std::clamp(number(in.value("x", json()), c.puppets[i].x), -1.0f, 1.0f);
                const float y = std::clamp(number(in.value("y", json()), c.puppets[i].y), -1.0f, 1.0f);
                a.setPuppet(i, x, y);
                return reply(200, {{"name", name}, {"x", x}, {"y", y}});
            }
        return fail(404, "no puppet called \"" + name + "\"");
    }
    if (path == "/api/v1/chat") {
        const std::string text = in.contains("text") && in["text"].is_string() ? in["text"].get<std::string>() : "";
        if (screen != Page::World || session.state() != Session::State::Joined) return fail(409, "not in a world");
        if (text.empty() || text.size() > 500) return fail(400, "a \"text\" (1 .. 500 characters) is needed");
        session.chat(text);
        return reply(200, json::object());
    }
    return fail(404, "no such endpoint (GET /api/v1 lists them)");
}

} // namespace spatia
