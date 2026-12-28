#include <ctime>
#include "common/forma_pack.hpp"
#include "client/gpu_times.hpp"
#include "common/ease.hpp"
#include "client/app.hpp"
#include "common/prop.hpp"
#include "common/game_rules.hpp"
#include <nlohmann/json.hpp>
#include "common/pack_check.hpp"
#include "engine/gl.hpp"
#include "engine/image.hpp"
#include "engine/voice.hpp"
#include "engine/vr.hpp"
#include "client/browser.hpp"
#include "client/binds.hpp"
#ifdef SPATIA_VULKAN
#include "engine/vk/vkgl.hpp"
#endif
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <cstring>
#include <iostream>
#include <chrono>
#include <thread>

namespace fs = std::filesystem;

namespace spatia {

constexpr uint32_t LEVEL_MIRROR = 0xF0000000u;   // (the level's own mirrors' ids, levelMirrors: no screen's)

namespace {
constexpr float WALK = 3.0f, RUN = 6.0f, GRAVITY = 18.0f, JUMP = 5.5f, REACH = 3.0f, HAND_REACH = 0.25f, BODY_RADIUS = 0.25f;
constexpr double POSE_RATE = 1.0 / 30, PROP_RATE = 1.0 / 20;

vec3 v(const V3& a) { return {a.x, a.y, a.z}; }
V3 V(const vec3& a) { return {a.x, a.y, a.z}; }
vec3 qrot(const Quat& q, vec3 p) { return quatMat(q).transformPoint(p); }
Quat qarr(const float q[4]) { return {q[0], q[1], q[2], q[3]}; }

// how far along a ray a box (centre c, half sizes h, turned by m) is met; < 0: missed
float rayBox(vec3 o, vec3 d, const mat4& world, vec3 lo, vec3 hi) {
    const mat4 inv = rigidInverse(world);
    // (a scaled world: undo the scale by hand)
    const float s = std::sqrt(world(0, 0) * world(0, 0) + world(1, 0) * world(1, 0) + world(2, 0) * world(2, 0));
    mat4 unscaled = world;
    for (int c = 0; c < 3; ++c)
        for (int r = 0; r < 3; ++r) unscaled(r, c) /= s;
    const mat4 invU = rigidInverse(unscaled);
    (void)inv;
    vec3 lo2 = invU.transformPoint(o), d2 = invU.transformPoint(o + d) - lo2;
    lo2 = lo2 * (1 / s), d2 = d2 * (1 / s);
    float t0 = 0, t1 = 1e9f;
    const float oo[3] = {lo2.x, lo2.y, lo2.z}, dd[3] = {d2.x, d2.y, d2.z}, a[3] = {lo.x, lo.y, lo.z}, b[3] = {hi.x, hi.y, hi.z};
    for (int i = 0; i < 3; ++i) {
        if (std::fabs(dd[i]) < 1e-9f) {
            if (oo[i] < a[i] || oo[i] > b[i]) return -1;
            continue;
        }
        float ta = (a[i] - oo[i]) / dd[i], tb = (b[i] - oo[i]) / dd[i];
        if (ta > tb) std::swap(ta, tb);
        t0 = std::max(t0, ta), t1 = std::min(t1, tb);
        if (t0 > t1) return -1;
    }
    return t0 * s;
}
} // namespace

struct Callbacks {
    static App* app(GLFWwindow* w) { return static_cast<App*>(glfwGetWindowUserPointer(w)); }
    static void chr(GLFWwindow* w, unsigned cp) {
        std::string& t = app(w)->typed_;
        if (cp < 0x80) t += char(cp);
        else if (cp < 0x800) t += char(0xC0 | cp >> 6), t += char(0x80 | (cp & 0x3F));
        else if (cp < 0x10000) t += char(0xE0 | cp >> 12), t += char(0x80 | (cp >> 6 & 0x3F)), t += char(0x80 | (cp & 0x3F));
        else t += char(0xF0 | cp >> 18), t += char(0x80 | (cp >> 12 & 0x3F)), t += char(0x80 | (cp >> 6 & 0x3F)), t += char(0x80 | (cp & 0x3F));
    }
    static void key(GLFWwindow* w, int k, int, int action, int) {
        if (action == GLFW_RELEASE) return;
        App* a = app(w);
        if (action == GLFW_PRESS) a->lastKey_ = k;
        if (k == GLFW_KEY_BACKSPACE) a->backspace_ = true;
        if (k == GLFW_KEY_ENTER || k == GLFW_KEY_KP_ENTER) a->enter_ = true;
        if (k == GLFW_KEY_ESCAPE && action == GLFW_PRESS) a->escape_ = true;
        if (k == GLFW_KEY_TAB) a->tab_ = true;
    }
    static void scroll(GLFWwindow* w, double, double dy) { app(w)->wheel_ += float(dy); }
};

App::App(const Config& c) : cfg(c) {}
App::~App() {
    session.close();
    if (host) host->stop();
    windows_.clear();
    models_.clear();
    avatars_.clear();
    defaultAvatar_ = Avatar(), myAvatar_ = Avatar();
    if (vr_) vr_->stop();
    vr_.reset();
    world_.flat();
    levelRenderer_.shutdown();   // (before the device it shares goes)
#ifdef SPATIA_VULKAN
    vkgl::shutdown();
#endif
    if (win_) glfwDestroyWindow(win_);
    glfwTerminate();
}

bool App::inVr() const { return vr_ && vr_->running(); }

// dev aid (SPATIA_STRESS=1): everything that makes and lets go of things, over and over, to find what is never let go
// (memory and the graphics card's): a world hosted and left, the test world and the flat one in turn; windows opened
// and closed; the avatar's choices and faces switched (its swapped textures made); the shadow map's size changed;
// the avatar browser's previews asked for
void App::stress() {
    static const bool on = std::getenv("SPATIA_STRESS") != nullptr;
    if (!on) return;
    static long n = 0;
    ++n;
    static const char* wins[] = {"menu", "avatar", "emotions", "players", "world", "settings", "video", "controls", "sound", "avatars", "worlds"};
    if (n % 7 == 0) {   // a window open, another closed
        closeAll();
        openWindow(wins[(n / 7) % (sizeof wins / sizeof *wins)]);
    }
    if (n % 15 == 0 && myAvatar_.gpu) {   // the avatar's menu
        AvatarConfig& c = myAvatar_.config;
        for (size_t i = 0; i < c.choices.size(); ++i) myAvatar_.setChoice(i, int((n / 15 + long(i)) % long(c.choices[i].options.size())));
        for (size_t i = 0; i < c.toggles.size(); ++i) myAvatar_.setToggle(i, ((n / 15) >> (i % 5)) & 1);
        for (size_t i = 0; i < c.puppets.size(); ++i) myAvatar_.setPuppet(i, std::sin(float(n) * 0.1f), std::cos(float(n) * 0.13f));
    }
    if (n % 90 == 0) settings.shadows = int(n / 90 % 4);   // (its map made again at each size)
    if (n % 240 == 0 && me) {   // a world hosted, then the other one
        HostConfig hc = hostCfg;
        hc.port = 0, hc.lan = false;
        hc.level = (n / 240) % 2 ? cfg.assetsDir + "/worlds/lobby.world" : "";
        startHost(hc, true);
    }
    if (n % 240 == 120 && screen == Page::World) leave("");   // (and left: home, or the start)
}

void App::setFullscreen(bool on) {
    if (!win_ || on == (glfwGetWindowMonitor(win_) != nullptr)) return;
    static int wx = 80, wy = 80, ww = 1280, wh = 760;
    if (on) {
        GLFWmonitor* mon = glfwGetPrimaryMonitor();
        const GLFWvidmode* mode = mon ? glfwGetVideoMode(mon) : nullptr;
        if (!mode) return;
        glfwGetWindowPos(win_, &wx, &wy), glfwGetWindowSize(win_, &ww, &wh);
        glfwSetWindowMonitor(win_, mon, 0, 0, mode->width, mode->height, mode->refreshRate);
    } else {
        glfwSetWindowMonitor(win_, nullptr, wx, wy, ww, wh, 0);
    }
    gl::swapInterval(settings.vsync ? 1 : 0);
}

bool App::initWindow() {
    glfwSetErrorCallback([](int code, const char* what) { std::cerr << "GLFW error " << code << ": " << what << "\n"; });
    // VR on Vulkan: OpenXR asked first for a headset, so the game's Vulkan can be made on its GPU; failing that (no
    // headset, a runtime without Vulkan, --opengl) VR draws with OpenGL, as Strata's
    [[maybe_unused]] bool vrVulkan = false;
#ifdef SPATIA_VULKAN
    if (cfg.vr && !cfg.vrSim && !cfg.opengl) {
        vr_ = std::make_unique<VR>();
        std::string err;
        if (vr_->prepareVulkan(err)) vrVulkan = true;
        else std::cerr << "VR on Vulkan: " << err << " (trying OpenGL)\n", vr_.reset();
    }
#endif
#if defined(__linux__) && defined(SPATIA_VR)
    if (cfg.vr && !cfg.vrSim && !vrVulkan) glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_X11);   // (OpenXR's GL binding: GLX)
#endif
    if (!glfwInit()) return std::cerr << "glfwInit failed\n", false;
#ifdef SPATIA_VULKAN
    bool vulkan = !cfg.opengl && (!cfg.vr || vrVulkan || cfg.vrSim);
#else
    bool vulkan = false;
#endif
    auto hints = [&] {
        glfwDefaultWindowHints();
        if (vulkan) return glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
        glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    };
    hints();
    win_ = glfwCreateWindow(1280, 760, "Spatia", nullptr, nullptr);
    if (!win_) return std::cerr << "could not create a window\n", false;
#ifdef SPATIA_VULKAN
    if (vulkan) {
        std::string err;
        if (!vkgl::init(win_, settings.vsync, err, vrVulkan ? static_cast<const vkgl::XrHooks*>(vr_->vulkanHooks()) : nullptr)) {
            std::cerr << "Vulkan: " << err << "; drawing with OpenGL\n";
            if (vrVulkan) vr_.reset(), vrVulkan = false;
            glfwDestroyWindow(win_);
            vulkan = false;
            hints();
            win_ = glfwCreateWindow(1280, 760, "Spatia", nullptr, nullptr);
            if (!win_) return std::cerr << "could not create an OpenGL 3.3 window\n", false;
        } else {
            std::cout << "Vulkan: " << vkgl::deviceName() << "\n";
        }
    }
#endif
    if (!vulkan) {
        glfwMakeContextCurrent(win_);
        if (!gl::loadFunctions(reinterpret_cast<void* (*)(const char*)>(glfwGetProcAddress)))
            return std::cerr << "this OpenGL lacks what the game needs (OpenGL 3.3 core)\n", false;
    }
    gl::swapInterval(settings.vsync ? 1 : 0);
    glfwSetWindowUserPointer(win_, this);
    glfwSetCharCallback(win_, Callbacks::chr);
    glfwSetKeyCallback(win_, Callbacks::key);
    glfwSetScrollCallback(win_, Callbacks::scroll);
    {
        Image icon;
        if (loadPng(cfg.assetsDir + "/textures/icon.png", icon) && icon.w > 0) {
            GLFWimage gi{icon.w, icon.h, icon.rgba.data()};
            if (glfwGetPlatform() != GLFW_PLATFORM_WAYLAND) glfwSetWindowIcon(win_, 1, &gi);
        }
    }
    if (cfg.vr) {
        if (!vr_) vr_ = std::make_unique<VR>();
        vr_->simulate = cfg.vrSim;
        std::string err;
        int fw, fh;
        glfwGetFramebufferSize(win_, &fw, &fh);
        vr_->setScale(float(settings.vrScale) / 100), vrScaleSeen_ = settings.vrScale;
        if (!vr_->start(win_, fw, fh, err)) {
            std::cerr << "VR: " << err << " (playing on the desktop)\n";
            vr_.reset();
        } else {
            gl::swapInterval(0);   // (the headset sets the pace)
            std::cout << "VR: drawing with " << (gl::vulkan() ? "Vulkan" : "OpenGL") << "\n";
        }
    }
    return true;
}

Window& App::window(const std::string& id, const std::string& title, float w, float h) {
    for (auto& x : windows_)
        if (x->id == id) return *x;
    windows_.push_back(std::make_unique<Window>(id, title, w, h));
    Window& n = *windows_.back();
    n.open = pendingOpen_.erase(id) > 0;   // (asked to open before it was first drawn)
    if (auto it = pendingFrom_.find(id); it != pendingFrom_.end()) {
        if (n.open) seat(n, it->second);
        pendingFrom_.erase(it);
    }
    int sw = 1280, sh = 760;
    if (win_) glfwGetWindowSize(win_, &sw, &sh);
    n.x = std::max(10.0f, (float(sw) - w) / 2 + float(windows_.size() % 5) * 24), n.y = std::max(10.0f, (float(sh) - h) / 2 + float(windows_.size() % 5) * 18);
    return n;
}

std::optional<App::Opener> App::openerOf(const std::string& id) const {
    // (the keyboard, the quick ring and the tools have places of their own)
    if (!inVr() || !drawing_ || drawing_->tool || drawing_->id == id || drawing_->id == "keyboard" || drawing_->id == "loading") return {};
    if (id == "keyboard" || id == "loading" || id == "emotions" || id == "editor" || id == "wand") return {};
    const Window& f = *drawing_;
    Opener o{f.id};
    if (auto it = uiIn_.find(f.id); it != uiIn_.end() && it->second.over)
        o.x = (it->second.x / f.w - 0.5f) * f.vrWidth, o.y = (0.5f - it->second.y / f.h) * f.vrWidth * f.h / f.w;
    return o;
}

void App::seat(Window& w, const Opener& from) {
    for (auto& f : windows_) {
        if (f->id != from.id || f.get() == &w) continue;
        if (!f->pile) f->pile = ++piles_, f->order = ++orders_;
        std::copy(f->vrPos, f->vrPos + 3, w.vrPos);
        std::copy(f->vrRot, f->vrRot + 4, w.vrRot);
        w.placed = f->placed;
        w.pile = f->pile, w.order = ++orders_;
        w.back = w.backV = w.shown = 0, w.fromX = from.x, w.fromY = from.y;
    }
}

int App::behind(const Window& w) const {
    int n = 0;
    if (w.pile)
        for (const auto& x : windows_) n += x->open && x->pile == w.pile && x->order > w.order;
    return n;
}

void App::settleWindows(float dt) {
    dt = std::min(dt, 1 / 30.0f);
    for (auto& w : windows_) {
        w->shown = std::clamp(w->shown + (w->open ? dt / 0.34f : -dt / 0.2f), 0.0f, 1.0f);
        if (!w->open) continue;   // (one going away goes from where it is)
        const float to = float(std::min(behind(*w), 4));
        w->backV += ((to - w->back) * 170 - w->backV * 18) * dt;
        w->back += w->backV * dt;
        if (std::fabs(to - w->back) < 0.001f && std::fabs(w->backV) < 0.01f) w->back = to, w->backV = 0;
    }
}

void App::openWindow(const std::string& id) {
    const std::optional<Opener> from = openerOf(id);
    for (auto& w : windows_)
        if (w->id == id) {
            if (from) seat(*w, *from);
            else if (!w->open) w->placed = false, w->pile = 0, w->back = w->backV = w->shown = w->fromX = w->fromY = 0;
            w->open = true;
            // to the front (drawn last, picked first)
            auto it = std::find_if(windows_.begin(), windows_.end(), [&](auto& p) { return p->id == id; });
            std::rotate(it, it + 1, windows_.end());
            return;
        }
    pendingOpen_.insert(id);
    if (from) pendingFrom_[id] = *from;
    else pendingFrom_.erase(id);
}
void App::closeAll() {
    for (auto& w : windows_)
        if (!w->tool) w->open = false;
    pendingOpen_.clear(), pendingFrom_.clear();
}

void App::closeWindow(const std::string& id) {
    pendingOpen_.erase(id), pendingFrom_.erase(id);
    for (auto& w : windows_)
        if (w->id == id) w->open = false;
}
bool App::isOpen(const std::string& id) const {
    for (auto& w : windows_)
        if (w->id == id) return w->open;
    return false;
}

void App::quit() { quit_ = true; }

std::vector<std::string> App::formaFiles() const {
    std::vector<std::string> out;
    const char* h = std::getenv("HOME");
    const std::string home = h ? h : ".";
    const std::string dirs[] = {dataDir() + "/models", home + "/Documents", home + "/Desktop", home + "/Models", home,
                                cfg.assetsDir + "/avatars", cfg.assetsDir + "/levels", cfg.assetsDir + "/../../../../../Forma/samples"};
    std::error_code ec;
    for (const std::string& d : dirs)
        for (const auto& e : fs::directory_iterator(d, ec)) {
            if (isFormaName(e.path().string()) && out.size() < 400) out.push_back(fs::weakly_canonical(e.path(), ec).string());
        }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

void App::selectCharacter(const Character& c) {
    if (me && me->id != c.id && screen == Page::World) disconnect(), screen = Page::Start;
    me = c;
    settings.lastCharacter = c.id;
    settings.save();
    loadMyAvatar();
}

// my avatar as read (none: the robot), its menu as it was left
void App::wearMine(ModelRead* got) {
    myReading_ = false, myShownKey_ = "?";   // (what is worn stays till the new one is ready)
    dropScaling([](const std::string& n) { return n.rfind("me@", 0) == 0; });
    madeModels_.erase("me"), madePictures_.erase("me");
    for (auto it = scaledModels_.begin(); it != scaledModels_.end();)
        it = it->first.rfind("me@", 0) == 0 ? scaledModels_.erase(it) : std::next(it);
    if (got) madeModels_["me"] = std::make_shared<Model>(std::move(got->model)), madePictures_["me"] = got->pictures;
    myShownCm_ = 0, heightSent_ = -1;
    sizeMyAvatar();
    if (!myAvatar_.gpu) myAvatar_ = defaultAvatar_;
}

void App::takeMyAvatar() {
    if (!myReading_ || !me) return;
    ModelRead got;
    const std::string path = me->avatarPath();
    if (readBehind("me", [path](std::vector<uint8_t>& b) { return readFileBytes(path, b); }, got) != Read::Here) return;
    if (got.error.empty()) return wearMine(&got);
    status = "your avatar can't be read: " + got.error;
    wearMine(nullptr);
}

void App::loadMyAvatar() {
    if (!me) return;
    dropReading("me");
    if (myAvatarOf_ != me->id) myAvatar_ = defaultAvatar_;
    if (me->hasAvatar()) {   // (read behind: until it is here, what is worn stays)
        ModelRead none;
        readBehind("me", [path = me->avatarPath()](std::vector<uint8_t>& b) { return readFileBytes(path, b); }, none);
        myReading_ = true;
        if (myAvatarOf_ != me->id) wearMine(nullptr), myReading_ = true;
    } else wearMine(nullptr);
    myAvatarOf_ = me->id;
    if (screen == Page::World) offerMyAvatar();   // (the host checks it, then shows it to everyone)
}

void App::toStart(const std::string& characterId) {
    if (screen == Page::World) disconnect();
    screen = Page::Start;
    chars = characters::list();
    startPick = !characterId.empty() ? characterId : me ? me->id : settings.lastCharacter;
    if (std::none_of(chars.begin(), chars.end(), [&](const Character& c) { return c.id == startPick; })) startPick = chars.empty() ? "" : chars[0].id;
    closeAll();
    openWindow("start");
}

// ---- home ----
static std::string homeFile(const Character& c) { return c.homeDir() + "/home.json"; }

std::string App::homeWorld() const {
    std::vector<uint8_t> b;
    std::error_code ec;
    if (me && readFileBytes(homeFile(*me), b, 1u << 16)) {
        const auto j = nlohmann::json::parse(b.begin(), b.end(), nullptr, false);
        if (j.is_object() && j.contains("world") && j.at("world").is_string()) {
            const std::string p = j.at("world").get<std::string>();
            if (!p.empty() && fs::is_regular_file(p, ec)) return p;   // (gone from the disk: ours again)
        }
    }
    return cfg.assetsDir + "/worlds/home.world";
}

void App::setHomeWorld(const std::string& path) {
    if (!me) return;
    std::error_code ec;
    const bool ours = path.empty() || fs::equivalent(path, cfg.assetsDir + "/worlds/home.world", ec);
    fs::create_directories(me->homeDir(), ec);
    const std::string t = nlohmann::json{{"world", ours ? "" : path}}.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
    writeFileBytes(homeFile(*me), std::vector<uint8_t>(t.begin(), t.end()));
}

void App::goHome(bool open) {
    if (!me) return toStart();
    HostConfig c = hostCfg;
    applyGameRules(c, {}, {});   // (what the last world asked for isn't home's)
    c.level = homeWorld();
    std::error_code ec;
    if (!fs::is_regular_file(c.level, ec)) c.level.clear();   // (no world of ours to be found: the flat one)
    c.policy.serverName = me->name + "'s home";
    // (each world made home has its own things)
    const std::string which = fs::equivalent(c.level, cfg.assetsDir + "/worlds/home.world", ec) ? "own" : sha256Hex(std::vector<uint8_t>(c.level.begin(), c.level.end())).substr(0, 16);
    if (!startHost(c, !open, me->homeDir() + "/" + which)) toStart();
}

void App::pressEntity(int entity) {
    session.worldUse(entity);
    const std::string menu = world_.menuOf(entity);
    if (!menu.empty()) openWindow(menu);
}

bool App::changeWorld(const std::string& path) {
    if (!host) return false;
    std::string err;
    if (!host->setLevel(path, err)) {
        status = "can't change the world: " + err;
        return false;
    }
    hostCfg.level = path;
    saveInstance();
    status = path.empty() ? "the world is the flat world now" : "the world is " + fs::path(path).stem().string() + " now";
    return true;
}

void App::askRules(const std::string& world, bool again, const std::string& from,
                   std::function<void(const GameRules&, const GameRules&)> then) {
    RulesAsked R;
    if (again) R.asked = worldRules(world);
    if (R.asked.set.empty()) return then({}, R.asked);
    R.chosen = R.asked, R.world = fs::path(world).stem().string(), R.from = from, R.then = std::move(then);
    rulesAsked_ = std::move(R);
    openWindow("rules");
}

void App::saveInstance() {
    if (!host || singleplayer_ || instanceId.empty()) return;
    for (Instance in : instances::list())
        if (in.id == instanceId) {
            HostConfig c = host->config();
            in.cfg = c;
            in.lastPlayed = nowText();
            instances::save(in);
        }
}

void App::chooseFile(const std::string& title, const std::string& dir, std::vector<std::string> kinds, std::function<void(const std::string&)> done) {
    if (dialog_.busy()) return;
    if (!inVr() && FileDialog::available() && dialog_.start(false, title, dir, "", kinds)) {
        dialogDone_ = std::move(done);
        return;
    }
    picker.dir = dir;
    pickFile(title, std::move(kinds), std::move(done));
}

void App::chooseSave(const std::string& title, const std::string& dir, const std::string& name, std::vector<std::string> kinds,
                     std::function<void(const std::string&)> done) {
    if (dialog_.busy()) return;
    if (!inVr() && FileDialog::available() && dialog_.start(true, title, dir, name, kinds)) {
        dialogDone_ = std::move(done);
        return;
    }
    picker.dir = dir;
    pickFile(title, std::move(kinds), std::move(done));
    picker.saveName = name;
}

// An instance of our own: its host started on a thread of its own (it reads the world: seconds, for a big one), the
// loading screen up meanwhile; then we join it (updateLoading)
bool App::startHost(const HostConfig& hc, bool singleplayer, const std::string& keepIn) {
    if (!me) return false;
    disconnect();
    startingHost_ = std::make_unique<Host>();
    startingHost_->assetsDir = cfg.assetsDir;
    startingHost_->log = [](const std::string& s) { std::cout << "[host] " << s << "\n"; };   // (chat's once it runs: not from that thread)
    HostConfig c = hc;
    c.portMayMove = true;
    if (singleplayer) c.port = 0, c.lan = false, c.password.clear();
    singleplayer_ = singleplayer;
    startingCfg_ = c, startingSingle_ = singleplayer;
    startingLevel_ = c.level.empty() ? std::string() : fs::path(c.level).filename().string();
    startingHome_ = !keepIn.empty();
    startingKeep_ = keepIn;
    if (startingHome_) startingHost_->keepIn(keepIn);
    if (!singleplayer && !startingHome_) hostCfg = hc, hostCfg.save();
    Host* h = startingHost_.get();
    const std::string bind = singleplayer ? "127.0.0.1" : "0.0.0.0";
    hostStarting_ = std::async(std::launch::async, [h, c, bind] {
        std::string err;
        return h->start(c, err, bind) ? std::string() : (err.empty() ? std::string("it didn't start") : err);
    });
    closeAll();
    updateLoading();
    return true;
}

// Joining: the loading screen drawn first (reaching a host takes a moment, a few seconds when it isn't there), then
// connectNow
bool App::join(const std::string& addr, uint16_t port, const std::string& password) {
    if (!me) return false;
    disconnect();
    pendingJoin_ = PendingJoin{addr, password, port, 0};
    closeAll();
    updateLoading();
    return true;
}

void App::offerMyAvatar() {
    session.mayShow = [this](const std::string& uuid) {
        const PeerPrefs* p = peerBook.find(uuid);
        return settings.avatarProtection < 2 || (p && p->showAvatar);
    };
    std::vector<uint8_t> bytes;
    if (me && me->hasAvatar()) readFileBytes(me->avatarPath(), bytes);
    session.offerAvatar(bytes, settings.avatarProtection > 0, settings.avatarProtection > 2);
    if (!streams_) streams_ = std::make_unique<AvatarStreams>();
    streams_->attach(session);
}

void App::forgetSealedModels(bool all) {
    std::set<std::string> worn;
    if (!all)
        for (const auto& [id, p] : session.peers)
            if (p.avatarSealed) worn.insert(session.avatarKey(p));
    auto gone = [&](const auto& e) {   // (theirs are named "uuid/hash", and "@" its height after)
        return e.first.find('/') != std::string::npos && !worn.count(e.first.substr(0, e.first.find('@')));
    };
    for (auto it = reading_.begin(); it != reading_.end();)
        if (gone(*it)) unwanted_.push_back(std::move(it->second)), it = reading_.erase(it);
        else ++it;
    std::erase_if(madePictures_, gone);
    dropScaling([&](const std::string& n) { return gone(std::pair<std::string, int>(n, 0)); });
    std::erase_if(models_, gone), std::erase_if(modelErrors_, gone), std::erase_if(madeModels_, gone), std::erase_if(scaledModels_, gone);
}

bool App::connectNow(const std::string& addr, uint16_t port, const std::string& password) {
    if (!me) return false;
    session.blockList = peerBook.blocked();
    std::string err;
    if (!session.connect(addr, port, me->name, me->keyPath(), password, err)) {
        status = "can't reach " + addr + ":" + std::to_string(port) + ": " + err;
        const bool ourOwn = host != nullptr;
        if (host) host->stop(), host.reset();
        loading = {};
        if (ourOwn) toStart();   // (not even this computer: nowhere to go)
        else goHome();
        return false;
    }
    if (host) host->setAdmin(session.myUuid);
    // what we bring: our avatar (if we have one of our own)
    offerMyAvatar();
    status = "joining " + addr + ":" + std::to_string(port) + " ...";
    screen = Page::World;
    closeAll();
    worldHash_ = "-";
    world_.flat();
    feet_ = world_.spawn(&yaw_);
    yaw_ = 0, pitch_ = 0, vy_ = 0;
    held_[0] = held_[1] = 0;
    chatLog.clear();
    return true;
}

void App::disconnect() {
    cancelLoading();
    heightSent_ = -1, session.myHeightCm = 0;
    if (home_) keepLocalScreens();
    if (host && session.state() == Session::State::Joined) host->tick(now);   // (what we did last, heard before it stops)
    if (host) host->stop(), host.reset();   // (first: what is home's is kept while we are still in it)
    session.reset();
    avatars_.clear();
    forgetSealedModels(true);
    if (streams_) streams_->clear();
    browsers_.clear();
    for (auto& [id, t] : browserTex_) glDeleteTextures(1, &t);
    browserTex_.clear();
    browsing_ = 0;
    localScreens.clear();
    held_[0] = held_[1] = 0;
    magnetProp_ = 0;
    instanceId.clear(), home_ = false;
    if (editorOn) setEditor(false);   // (the editor is the world's: off with it)
    drawing_ = nullptr;               // (the menus come up before the eyes: the world, and its windows' places, are gone)
    screen = Page::Start;
}

void App::leave(const std::string& why) {
    const bool fromHome = home_ || startingHome_;   // (home itself, or on the way there)
    disconnect();
    startingHome_ = false;
    if (me && !fromHome && !quit_) goHome();
    else toStart();
    if (!why.empty()) status = why;
}

// our own screens (nobody else's to see), kept with our home as the host keeps the rest
static nlohmann::json screenJson(const Screen& s) {
    return {{"kind", int(s.kind)}, {"at", {s.xf.pos.x, s.xf.pos.y, s.xf.pos.z, s.xf.rot.x, s.xf.rot.y, s.xf.rot.z, s.xf.rot.w}}, {"w", s.w}, {"h", s.h}, {"url", s.url}, {"pinned", s.pinned}};
}
void App::keepLocalScreens() {
    if (homeDir_.empty() || !homeScreensRead_) return;
    nlohmann::json j = nlohmann::json::array();
    for (const Screen& s : localScreens) j.push_back(screenJson(s));
    const std::string t = j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    if (t == homeScreens_) return;
    homeScreens_ = t;
    std::error_code ec;
    fs::create_directories(homeDir_, ec);
    if (writeFileBytes(homeDir_ + "/screens.part", std::vector<uint8_t>(t.begin(), t.end()))) replaceFile(homeDir_ + "/screens.part", homeDir_ + "/screens.json");
}
void App::bringLocalScreens() {
    homeScreensRead_ = true, homeScreens_.clear();
    std::vector<uint8_t> b;
    if (!readFileBytes(homeDir_ + "/screens.json", b, 1u << 20)) return;
    homeScreens_.assign(b.begin(), b.end());
    const auto j = nlohmann::json::parse(b.begin(), b.end(), nullptr, false);
    if (!j.is_array()) return;
    try {
        for (size_t i = 0; i < j.size() && i < 32; ++i) {
            const auto& o = j.at(i);
            const std::vector<float> at = o.at("at").get<std::vector<float>>();
            if (at.size() != 7) continue;
            Screen s;
            s.kind = o.at("kind").get<int>() == int(ScreenKind::Browser) ? ScreenKind::Browser : ScreenKind::Mirror;
            s.xf.pos = {at[0], at[1], at[2]}, s.xf.rot.x = at[3], s.xf.rot.y = at[4], s.xf.rot.z = at[5], s.xf.rot.w = at[6];
            s.w = std::clamp(o.at("w").get<float>(), 0.1f, 8.0f), s.h = std::clamp(o.at("h").get<float>(), 0.1f, 8.0f);
            s.url = o.at("url").get<std::string>(), s.pinned = o.at("pinned").get<bool>();
            addLocalScreen(s);
        }
    } catch (const std::exception&) {
    }
}

void App::applyPeerPrefs(const std::string& uuid) {
    const PeerPrefs& p = peerBook.get(uuid);
    session.block(uuid, p.blocked);
    peerBook.save();
}

void App::placeProp(const std::string& path, float scale) {
    std::vector<uint8_t> bytes;
    if (!readFileBytes(path, bytes)) {
        status = "can't read " + path;
        return;
    }
    placePropBytes(bytes, scale, fs::path(path).filename().string());
}

void App::choosePhoto(const std::string& path) {
    photoPath = path, photoError.clear();
    if (photoTex) glDeleteTextures(1, &photoTex), photoTex = 0;
    photoImage = Image();
    std::vector<uint8_t> bytes;
    if (!readFileBytes(path, bytes, 64u << 20)) photoError = "can't read it (64 MB at most)";
    else if (!decodePng(bytes, photoImage) || photoImage.w <= 0) photoError = "not a picture Spatia reads (PNG or JPEG, 4096 pixels across at most)", photoImage = Image();
    else photoTex = textureFromBytes(bytes, false);
}

GLuint App::thumbnail(const std::string& path) {
    auto it = thumbs_.find(path);
    if (it == thumbs_.end()) {
        int loading = 0;
        for (auto& [p, t] : thumbs_) loading += !t.done && t.loading.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
        if (loading >= 4) return 0;   // (a few at a time: the rest when these are done)
        Thumb& t = thumbs_[path];
        t.loading = std::async(std::launch::async, [path] {
            // the picture made small (at most 256 across), in the middle of a square (the grid's cells), bottom row
            // first (as the grid draws pictures)
            Image out;
            std::vector<uint8_t> bytes;
            Image img;
            if (!readFileBytes(path, bytes, 64u << 20) || !decodePng(bytes, img) || img.w <= 0 || img.h <= 0) return out;
            constexpr int S = 256;
            const float k = std::min(1.0f, float(S) / float(std::max(img.w, img.h)));
            const int w = std::max(1, int(float(img.w) * k)), h = std::max(1, int(float(img.h) * k));
            out.w = out.h = S;
            out.rgba.assign(size_t(S) * S * 4, 0);
            const int ox = (S - w) / 2, oy = (S - h) / 2;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    // (each pixel the mean of those it covers)
                    const int x0 = x * img.w / w, x1 = std::max(x0 + 1, (x + 1) * img.w / w), y0 = y * img.h / h, y1 = std::max(y0 + 1, (y + 1) * img.h / h);
                    unsigned sum[4] = {0, 0, 0, 0}, n = 0;
                    for (int yy = y0; yy < y1; yy += std::max(1, (y1 - y0) / 4))
                        for (int xx = x0; xx < x1; xx += std::max(1, (x1 - x0) / 4), ++n)
                            for (int c = 0; c < 4; ++c) sum[c] += img.px(xx, yy)[c];
                    uint8_t* d = out.px(ox + x, S - 1 - (oy + y));
                    for (int c = 0; c < 4; ++c) d[c] = uint8_t(sum[c] / std::max(1u, n));
                }
            return out;
        });
        return 0;
    }
    Thumb& t = it->second;
    if (!t.done && t.loading.valid() && t.loading.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const Image img = t.loading.get();
        t.done = true;
        if (img.w > 0) {
            glGenTextures(1, &t.tex);
            glBindTexture(GL_TEXTURE_2D, t.tex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, img.w, img.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
    }
    return t.tex;
}

void App::dropThumbnails() {
    for (auto it = thumbs_.begin(); it != thumbs_.end();) {
        Thumb& t = it->second;
        if (!t.done && t.loading.valid() && t.loading.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            ++it;   // (still being made: kept till it is, dropped next time)
            continue;
        }
        if (it->second.tex) glDeleteTextures(1, &it->second.tex);
        it = thumbs_.erase(it);
    }
}

void App::placePropBytes(const std::vector<uint8_t>& bytes, float scale, const std::string& what) {
    if (session.state() == Session::State::Joined && !session.policy.interact) return void(status = "the host lets you only walk about here");
    Model m;
    std::string err;
    if (bytes.empty() || !loadModel(bytes, m, err, {}, true)) {
        status = what + ": " + (err.empty() ? "can't be made" : err);
        return;
    }
    // checked here first (the host checks again), so the player hears why at once
    if (const std::string why = checkProp(session.policy, m.stats, scale); !why.empty()) {
        status = "can't place that: " + why;
        chatLog.push_back("! " + status);
        return;
    }
    const Pose p = localPose();
    const vec3 ahead = qrot(p.headRot, {0, 0, -1});
    vec3 at = v(p.headPos) + normalize(vec3(ahead.x, 0, ahead.z)) * 1.0f;
    at.y = std::max(feet_.y + 0.2f, v(p.headPos).y - 0.4f);
    Transform xf;
    // its box's bottom middle where it goes
    xf.scale = scale;
    xf.pos = {at.x - (m.min.x + m.max.x) / 2 * scale, at.y - m.min.y * scale, at.z - (m.min.z + m.max.z) / 2 * scale};
    xf.rot = yawQuat(yaw_);
    session.placeProp(bytes, xf);
    status = "placing " + what + " ...", placing_ = status, placedOf_ = sha256Hex(bytes);
}

constexpr size_t SMALL_MODEL = 256u << 10;   // (bytes: read in a few milliseconds)

std::shared_ptr<GpuModel> App::modelFor(const std::string& hash) {
    if (hash.empty()) return defaultAvatar_.gpu;
    if (auto it = models_.find(hash); it != models_.end()) return it->second;
    if (modelErrors_.count(hash)) return nullptr;
    if (!session.want(hash)) return nullptr;
    std::vector<uint8_t> bytes;
    std::error_code ec;
    const auto size = fs::file_size(assets::path(hash), ec);
    ModelRead got;
    if (!reading_.count(hash) && !ec && size < SMALL_MODEL) {   // (at once: a shape edited is there the same frame)
        if (!assets::get(hash, bytes)) return nullptr;
        got = readModel(bytes);
    } else if (uploadedAt_ == now || readBehind(hash, [hash](std::vector<uint8_t>& b) { return assets::get(hash, b); }, got) != Read::Here) return nullptr;
    if (!got.error.empty()) {
        modelErrors_[hash] = got.error;
        return nullptr;
    }
    if (!ec && size >= SMALL_MODEL) uploadedAt_ = now;
    return models_[hash] = renderer_.upload(std::move(got.model));
}

App::ModelRead App::readModel(const std::vector<uint8_t>& bytes) {
    ModelRead r;
    if (!loadModel(bytes, r.model, r.error)) {
        if (r.error.empty()) r.error = "it can't be read";
        return r;
    }
    r.error.clear();
    r.pictures = decodeAhead(r.model);
    return r;
}

App::Read App::readBehind(const std::string& key, const std::function<bool(std::vector<uint8_t>&)>& bytes, ModelRead& out) {
    std::erase_if(unwanted_, [](auto& f) { return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
    auto it = reading_.find(key);
    if (it == reading_.end()) {
        if (reading_.size() + unwanted_.size() >= 3) return Read::No;   // (the rest wait their turn: asked again each frame)
        reading_[key] = std::async(std::launch::async, [bytes] {
            std::vector<uint8_t> b;
            ModelRead r;
            if (!bytes(b)) return r.error = "it isn't here", r;
            return readModel(b);
        });
        return Read::Coming;
    }
    static const bool at_once = std::getenv("SPATIA_READ_NOW") != nullptr;   // (dev aid: the game waiting for it, to compare)
    if (!at_once && it->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return Read::Coming;
    out = it->second.get();
    reading_.erase(it);
    return Read::Here;
}

void App::dropReading(const std::string& key) {
    if (auto it = reading_.find(key); it != reading_.end()) unwanted_.push_back(std::move(it->second)), reading_.erase(it);
}

mat4 App::playXf() const {
    // (VR, a posture held: the view lowered to where its eyes are, whatever the player's own height)
    float drop = 0;
    if (const AvatarPose* ap = myAvatar_.posture(posture); ap && inVr()) drop = (1 - ap->eye) * std::max(0.5f, myAvatar_.restEye.y);
    return mat4::translate(v(feet_) - vec3(0, drop, 0)) * mat4::rotateY(yaw_);
}

float App::postureMoves() {
    if (posture == 0) return 1;
    if (posture == 1) return 0.5f;   // (crouching)
    const AvatarPose* ap = myAvatar_.posture(posture);
    if (ap && ap->name == "Crawl") return 0.35f;
    setPosture(0);   // (sitting, lying: moving gets you up)
    return 1;
}

bool App::isCamera(const std::string& hash) {
    if (auto it = cameraHashes_.find(hash); it != cameraHashes_.end()) return it->second;
    std::vector<uint8_t> bytes;
    if (!assets::get(hash, bytes)) return false;   // (not here yet: asked again)
    PropConfig cfg;
    std::vector<uint8_t> forma;
    std::vector<std::pair<std::string, std::string>> scripts;
    return cameraHashes_[hash] = readProp(bytes, cfg, forma, scripts) && cfg.camera;
}

int App::cameraHand() {
    for (int h : {1, 0})
        if (held_[h])
            if (auto it = session.props.find(held_[h]); it != session.props.end() && isCamera(it->second.hash)) return h;
    return -1;
}

void App::cameraButton(bool down) {
    if (down && !camWas_) {
        camDownAt_ = now, camUsed_ = false;
        if (recCam_ && rec_.recording()) toggleRecording(), camUsed_ = true;   // (recording: this stops it)
    }
    if (down && !camUsed_ && now - camDownAt_ >= 1.0) {   // (held a second: a recording through it)
        camUsed_ = true;
        const int h = cameraHand();
        if (rec_.recording() || recWanted_) status = "already recording (F9 stops it)", chatLog.push_back("* " + status);
        else if (h >= 0) {
            const std::string path = userFolder("Videos") + "/" + [] {
                const std::time_t t = std::time(nullptr);
                char b[64];
                std::strftime(b, sizeof b, "Spatia_%Y-%m-%d_%H-%M-%S_camera", std::localtime(&t));
                return std::string(b);
            }() + ".avi";
            std::string err;
            if (rec_.start(path, cameraW(), cameraH(), now, err)) {
                recCam_ = held_[h];
                if (voice_ && voice_->ready()) voice_->recordSound(true);
                status = "the camera records ... (" + path + ")";
            } else status = "can't record: " + err;
            chatLog.push_back("* " + status);
        }
    }
    if (!down && camWas_ && !camUsed_) camShotWanted_ = true;   // (let go before that: a picture)
    camWas_ = down;
}

void App::waterView(PostFx& fx, vec3 eye) {   // (the eye in a level's water: seen through its shader)
    const ModelWater* w = screen == Page::World ? world_.waterAt({eye.x, eye.y, eye.z}) : nullptr;
    fx.underwater(w, float(now), session.policy.customShaders && settings.showCustomShaders);
}

void App::renderCamera() {
    // the camera held (else the one recording): its lens's view, into its picture
    camShown_ = 0;
    if (screen != Page::World) return;
    const int h = cameraHand();
    const uint32_t id = h >= 0 ? held_[h] : recCam_;
    auto it = id ? session.props.find(id) : session.props.end();
    if (it == session.props.end()) return;
    // its picture at the resolution set (a recording keeps the size it began with)
    const int W = recCam_ && rec_.recording() && (camRT_.w > 0) ? camRT_.w : cameraW(), H = recCam_ && rec_.recording() && (camRT_.w > 0) ? camRT_.h : cameraH();
    Target& t = camRT_;
    if (!t.fbo || t.w != W || t.h != H) {
        if (!t.fbo) glGenFramebuffers(1, &t.fbo), glGenTextures(1, &t.tex), glGenRenderbuffers(1, &t.depth);
        glBindTexture(GL_TEXTURE_2D, t.tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindRenderbuffer(GL_RENDERBUFFER, t.depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, W, H);
        glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, t.depth);
        t.w = W, t.h = H;
    }
    const Transform& xf = it->second.xf;
    View cv;
    cv.eye = transformMat(xf).transformPoint({0, CAMERA_LENS_Y, CAMERA_LENS_Z - 0.004f});
    cv.view = mat4::lookDir(cv.eye, qrot(xf.rot, {0, 0, -1}), qrot(xf.rot, {0, 1, 0}));
    cv.proj = mat4::perspective(CAMERA_FOV * 3.14159265f / 180, float(W) / float(H), 0.05f, 1000);   // (as the view's: its effects read the same depth)
    cv.width = W, cv.height = H;
    const int eyeWas = eye_;
    cameraPass_ = true, eye_ = 2;
    renderMirrors(cv);   // (mirrors as the lens sees them)
    // the same effects as the view's (Settings > Video > Effects: anti-aliasing, AO, bloom), through a chain of its own
    // (its own TAA history). DLSS keeps the window's or the eyes' histories only: DLAA and DLSS take TAA here
    int pw = 0, ph = 0;
    waterView(post_[2], cv.eye);
    const bool fx = post_[2].begin(W, H, drawn_, pw, ph, -1);
    if (!fx) {
        glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
        glViewport(0, 0, W, H);
        glClearColor(0.6f, 0.7f, 0.85f, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }
    View drawn = cv;
    if (fx) drawn.width = pw, drawn.height = ph, post_[2].jitter(drawn);
    drawScene(drawn, false);   // (our own head too: a picture of ourselves)
    if (fx) post_[2].end(t.fbo, W, H, drawn, drawn_);
    cameraPass_ = false, eye_ = eyeWas;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    camShown_ = id;
}

bool App::menusOpen() const {
    return std::any_of(windows_.begin(), windows_.end(), [](auto& w) { return w->open && !w->tool; });
}

bool App::quickOnly() const {
    bool any = false;
    for (const auto& w : windows_)
        if (w->open && !w->tool) {
            if (w->id != "emotions") return false;
            any = true;
        }
    return any;
}

GLuint App::avatarIcon(const std::string& file) {
    if (file.empty() || !myAvatar_.gpu) return 0;
    if (iconsOf_ != myAvatar_.gpu.get()) {   // (another avatar: its pictures, not the last one's)
        for (auto& [n, t] : iconTex_)
            if (t) glDeleteTextures(1, &t);
        iconTex_.clear();
        iconsOf_ = myAvatar_.gpu.get();
    }
    if (auto it = iconTex_.find(file); it != iconTex_.end()) return it->second;
    const auto& icons = myAvatar_.gpu->model.avatar.icons;
    auto it = icons.find(file);
    return iconTex_[file] = it != icons.end() ? textureFromBytes(it->second, false) : 0;   // (0 kept too: not tried again)
}

void App::setPosture(uint8_t p) {
    if (p != 0 && !myAvatar_.posture(p)) p = 0;
    posture = p;
    const AvatarPose* ap = myAvatar_.posture(p);
    status = ap ? std::string(ap->name) + (p == 1 ? " (C or a thumbstick's click: up again)" : " (move, or Stand up, to get up)") : "";
}
// The view's height: standing (or sitting) as when the room was centred, the eyes are the avatar's; ducking from there
// ducks. `standY_` is the head's height then, taken once it has been still a second (the headset may be on its way to
// the head); until it is known, the eyes stay at the avatar's.
mat4 App::trackXf() const {
    const float eye = eyeHeight(), head = horizon_.transformPoint(vr_->headPos).y;
    return playXf() * mat4::translate({0, eye - (standKnown_ ? standY_ : head), 0}) * horizon_;
}

float App::eyeHeight() const {
    const Avatar& a = myAvatar_.gpu ? myAvatar_ : defaultAvatar_;
    return a.gpu ? std::max(0.5f, a.restEye.y) : 1.6f;
}

void App::findHeight() {
    if (centredWas_ != vr_->centred) centredWas_ = vr_->centred, standKnown_ = false, stillSince_ = now;
    if (standKnown_) return;
    const float y = horizon_.transformPoint(vr_->headPos).y;
    const bool worn = !settings.horizon.empty() || (vr_->headPos.y > 0.7f && vr_->headPos.y < 2.3f);   // (levelled lying down: any height)
    if (!worn || std::fabs(y - standY_) > 0.05f) standY_ = y, stillSince_ = now;
    if (worn && now - stillSince_ > 1) standKnown_ = true;
}

void App::levelView() {
    if (!inVr()) return;
    resetView();
    // the head as it is (in the tracked space), turned to look straight ahead (-Z), upright: whatever it looks at now
    // is ahead from now on, and its top is up (lying on the back, the front, the side, reclining)
    mat4 R = inverseMat(VR::rotation(vr_->headRot));
    R(0, 3) = R(1, 3) = R(2, 3) = 0;
    // turned about the head (its height now is standing height: trackXf)
    const vec3 h = vr_->headPos;
    horizon_ = mat4::translate(h) * R * mat4::translate(-h);
    standY_ = h.y, standKnown_ = true;
    horizonQ_ = quatFromMat(R);
    settings.horizon.assign(horizon_.m, horizon_.m + 16);
    settings.save();
    for (auto& w : windows_) w->placed = false;   // (the windows: before the eyes again)
    status = "the view is level (hold the left stick to put it back)";
}

void App::resetView() {
    horizon_ = mat4();
    horizonQ_ = {0, 0, 0, 1};
    standKnown_ = false, stillSince_ = now;
    if (!settings.horizon.empty()) settings.horizon.clear(), settings.save();
    for (auto& w : windows_) w->placed = false;
}

Pose App::localPose() const {
    if (!inVr()) {
        Pose p = desktopPose(myAvatar_, feet_, yaw_, pitch_, held_[1] != 0, posture);
        // a pose that tips the body (lying, crawling): the view where its eyes are now (posed last frame)
        if (const AvatarPose* ap = myAvatar_.posture(posture); ap && ap->pitch != 0 && posedEyeSet_ && myAvatar_.humanoidBody()) p.headPos = posedEye_;
        addBody(p);
        return p;
    }
    Pose p;
    const mat4 play = trackXf();
    auto mulq = [](const Quat& a, const Quat& b) {
        return Quat{a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                    a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
    };
    const Quat playQ = mulq(yawQuat(yaw_), horizonQ_);
    const vec3 head = play.transformPoint(vr_->headPos);
    p.headPos = V(head);
    p.headRot = mulq(playQ, qarr(vr_->headRot));
    for (int h = 0; h < 2; ++h) {
        p.handPos[h] = V(play.transformPoint(vr_->hands[h].pos));
        p.handRot[h] = mulq(playQ, qarr(vr_->hands[h].rot));
    }
    // the body stands under the head, facing where it looks
    const vec3 fwd = qrot(p.headRot, {0, 0, -1});
    p.root = {head.x, feet_.y, head.z};
    p.yaw = std::atan2(-fwd.x, -fwd.z);
    p.flags = POSE_VR | (vr_->hands[0].active ? POSE_LEFT_TRACKED : 0) | (vr_->hands[1].active ? POSE_RIGHT_TRACKED : 0);
    p.posture = posture;
    for (int h = 0; h < 2; ++h) p.fingers[h][0] = vr_->hands[h].trigger ? 255 : 0, p.fingers[h][1] = vr_->hands[h].grip ? 255 : 0;
    if (editorPoints()) p.fingers[1][0] = 0, p.fingers[1][1] = 255;   // (the editor's tool: the finger points, whatever the trigger)
    for (int h = 0; h < 2; ++h) {   // (tracked fingers: each joint as it is)
        const VR::Hand& hd = vr_->hands[h];
        if (!hd.fingersTracked) continue;
        p.flags |= h ? POSE_FINGERS_R : POSE_FINGERS_L;
        for (int f = 0; f < 5; ++f) {
            for (int k = 0; k < 3; ++k) p.digits[h][f][k] = uint8_t(std::lround(std::clamp(hd.curl[f][k], 0.0f, 1.0f) * 255));
            p.digits[h][f][3] = uint8_t(std::lround(std::clamp(hd.splay[f], -1.0f, 1.0f) * 127 + 128));
        }
    }
    addBody(p);
    return p;
}

void App::grab(int hand, uint32_t only) {
    if (held_[hand]) return;
    if (session.state() == Session::State::Joined && !session.policy.interact) return void(status = "the host lets you only walk about here");
    const Pose p = localPose();
    const vec3 at = v(p.handPos[hand]);
    const vec3 eye = v(p.headPos), dir = qrot(p.headRot, {0, 0, -1});
    uint32_t best = 0;
    float bestD = 1e9f;
    for (const auto& [id, pr] : session.props) {
        if (pr.holder && pr.holder != session.myId) continue;
        auto g = modelFor(pr.hash);
        if (!g || (only && id != only)) continue;
        const mat4 xf = transformMat(pr.xf);
        float d;
        if (only) {
            best = id;
            break;
        }
        if (inVr()) {   // by the hand: what it is in (or nearly)
            const vec3 lo{g->model.min.x - HAND_REACH / pr.xf.scale, g->model.min.y - HAND_REACH / pr.xf.scale, g->model.min.z - HAND_REACH / pr.xf.scale};
            const vec3 hi{g->model.max.x + HAND_REACH / pr.xf.scale, g->model.max.y + HAND_REACH / pr.xf.scale, g->model.max.z + HAND_REACH / pr.xf.scale};
            d = rayBox(at, {0, 0.001f, 0}, xf, lo, hi);
            if (d < 0) continue;
            d = length(xf.transformPoint({(g->model.min.x + g->model.max.x) / 2, (g->model.min.y + g->model.max.y) / 2, (g->model.min.z + g->model.max.z) / 2}) - at);
        } else {        // by the eyes: what is looked at, in reach
            d = rayBox(eye, dir, xf, v(g->model.min), v(g->model.max));
            if (d < 0 || d > REACH) continue;
        }
        if (d < bestD) bestD = d, best = id;
    }
    if (!best) {   // a screen, by its frame
        float bestS = 1e9f;
        for (const Screen& sc : allScreens()) {
            if (sc.shared && sc.owner != session.myId && !host) continue;   // (only your own, or the host any)
            if (sc.pinned) continue;                                         // (pinned: it stays)
            const mat4 xf = transformMat(sc.xf);
            const float m = inVr() ? HAND_REACH : 0.0f;
            const ScreenFrame fr = screenFrame(sc);
            const vec3 lo{-sc.w / 2 - m, fr.bottom - m, -0.05f - m}, hi{sc.w / 2 + m, fr.top + m, 0.05f + m};
            const float d = inVr() ? rayBox(at, {0, 0.001f, 0}, xf, lo, hi) : rayBox(eye, dir, xf, lo, hi);
            if (d >= 0 && d < (inVr() ? 1.0f : REACH) && d < bestS) bestS = d, heldScreen_[hand] = sc.id;
        }
        if (heldScreen_[hand]) {
            for (const Screen& sc : allScreens())
                if (sc.id == heldScreen_[hand])
                    heldScreenOffset_[hand] = rigidInverse(transformMat({p.handPos[hand], p.handRot[hand], 1})) * transformMat(sc.xf);
        }
        return;
    }
    held_[hand] = best;
    const Session::Prop& pr = session.props[best];
    // where it is in the hand: the hand's frame -> the prop's (kept as it was grabbed)
    Transform hx;
    hx.pos = p.handPos[hand], hx.rot = p.handRot[hand];
    if (!inVr()) {   // (the desktop's hand comes up before the eyes: the prop comes with it)
        const Pose q = desktopPose(myAvatar_, feet_, yaw_, pitch_, true, posture);
        hx.pos = q.handPos[1], hx.rot = q.handRot[1];
        Transform px = pr.xf;
        auto g = modelFor(pr.hash);
        const vec3 c = g ? vec3((g->model.min.x + g->model.max.x) / 2, (g->model.min.y + g->model.max.y) / 2, (g->model.min.z + g->model.max.z) / 2) : vec3();
        vec3 at = v(hx.pos);
        if (isCamera(pr.hash))   // (a camera: held facing where we look, ahead of the hand, its screen to us)
            px.rot = hx.rot, at = at + qrot(hx.rot, {-0.06f, 0.07f, -0.16f});
        if (isPen(pr.hash)) {    // (a pen: its tip where we look, a little ahead, slanting in from the lower right)
            const vec3 eye = v(q.headPos);
            const mat4 r = quatMat(q.headRot) * mat4::rotateY(0.35f) * mat4::rotateX(0.45f);
            px.rot = quatFromMat(r);
            at = eye + qrot(q.headRot, {0, 0, -0.42f}) - r.transformPoint({0, 0, PEN_TIP_Z}) * px.scale;
            penFlipped_ = false;
        }
        const mat4 rot = quatMat(px.rot);
        const vec3 rc = rot.transformPoint(c * px.scale);
        px.pos = {at.x - rc.x, at.y - rc.y, at.z - rc.z};
        heldOffset_[hand] = rigidInverse(transformMat({hx.pos, hx.rot, 1})) * transformMat({px.pos, px.rot, 1});
    } else {
        heldOffset_[hand] = rigidInverse(transformMat({hx.pos, hx.rot, 1})) * transformMat({pr.xf.pos, pr.xf.rot, 1});
    }
    session.moveProp(best, pr.xf, hand + 1);
}

void App::release(int hand) {
    heldScreen_[hand] = 0;
    if (!held_[hand]) return;
    auto it = session.props.find(held_[hand]);
    if (it != session.props.end()) session.moveProp(held_[hand], it->second.xf, 0);
    held_[hand] = 0;
}

void App::updateWorld(double dt) {
    if (session.state() == Session::State::Joined)   // (our own mirrors and browsers: down when the host no longer allows them)
        for (const Screen& sc : std::vector<Screen>(localScreens))
            if ((sc.kind == ScreenKind::Mirror && !session.policy.mirrors) || (sc.kind == ScreenKind::Browser && !session.policy.browsers)) {
                removeScreen(sc);
                status = sc.kind == ScreenKind::Mirror ? "this instance doesn't allow mirrors" : "this instance doesn't allow browsers";
            }
    // the level the host plays in, once its model is here
    const std::string want = session.levelHash;
    if (want != worldHash_) {
        if (want.empty()) {
            world_.flat();
            renderer_.setLights({});
            worldHash_ = want;
            feet_ = world_.spawn(&yaw_);
            if (session.state() == Session::State::Joined) worldReadyAt_ = now;
        } else if (levelRead_ && levelRead_->hash == want) {   // read: built (on this thread: the GPU's), once the
            if (++levelBuildFrames_ >= 2) {                       // loading screen has said so
                std::shared_ptr<LevelRead> lr = std::move(levelRead_);
                std::string err = lr->error;
                if (lr->ok && world_.level(renderer_, lr->bytes, err, &lr->model)) {
                    feet_ = world_.spawn(&yaw_);
                    touchingEntities_.clear();
                    if (!world_.name.empty()) chatLog.push_back("* " + world_.name);
                }
                else status = "the level can't be read: " + err, world_.flat();
                worldHash_ = want;
                worldReadyAt_ = now;
            }
        } else if (levelReading_.valid()) {   // being read on a thread
            if (levelReading_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                std::shared_ptr<LevelRead> lr = levelReading_.get();
                if (lr->hash == want) levelRead_ = lr, levelBuildFrames_ = 0;   // (else the world changed meanwhile: read again)
            }
        } else if (session.want(want)) {   // here: read on a thread (the loading screen goes on meanwhile)
            levelReading_ = std::async(std::launch::async, [want] {
                auto lr = std::make_shared<LevelRead>();
                lr->hash = want;
                if (!assets::get(want, lr->bytes)) lr->error = "it isn't in the cache";
                else lr->ok = loadModel(lr->bytes, lr->model, lr->error);
                return lr;
            });
        }
    }
    // standing, falling
    if (!inVr() || true) {
        const float g = world_.groundAt(feet_.x, feet_.z, feet_.y);
        // in water (a level's func_water: a volume) up to the chest: floating. Jump held swims up to its surface (the
        // head out of it), Crouch held or looking down while moving dives, let go it sinks slowly; it is walked out of
        // up its bank, and a tank in the air is fallen out of from its bottom
        const float body = std::max(bodyHeight(), 0.8f);
        const V3 chest{feet_.x, feet_.y + body * 0.6f, feet_.z};
        const ModelWater* water = world_.waterAt(chest);
        swimming_ = water != nullptr;
        if (swimming_) {
            const float d = float(dt), surface = water->surfaceAbove(chest);
            if (swimUp_) vy_ = std::min(vy_ + 7.0f * d, 2.2f);
            else if (swimDown_) vy_ = std::max(vy_ - 7.0f * d, -2.2f);
            else vy_ = std::max(vy_ - 2.0f * d, -1.2f);
            vy_ *= std::max(0.0f, 1.0f - 1.5f * d);   // (the water holds it back)
            feet_.y += vy_ * d + swimDy_;
            const float top = surface - body * 0.82f;   // (as high as one floats: the head out of the water)
            if (std::isfinite(surface) && feet_.y > top && (vy_ > 0 || swimDy_ > 0)) feet_.y = std::max(top, feet_.y - std::max(vy_ * d + swimDy_, 0.0f)), vy_ = std::min(vy_, 0.0f);
            onGround_ = false;
            if (std::isfinite(g) && feet_.y < g) feet_.y = g, vy_ = std::max(vy_, 0.0f), onGround_ = true;
            // swum to the edge: up onto it (a pool's wall, a steep bank), as one pulls oneself out
            const float edge = world_.groundAt(feet_.x, feet_.z, feet_.y + body * 0.9f);
            if (std::isfinite(edge) && std::isfinite(surface) && edge > feet_.y + 0.3f && edge > surface - 0.4f) feet_.y = edge, vy_ = 0, onGround_ = true, swimming_ = false;
        } else if (std::isfinite(g) && feet_.y <= g + 0.02f && vy_ <= 0) feet_.y = g, vy_ = 0, onGround_ = true;
        else {
            vy_ -= GRAVITY * float(dt);
            feet_.y += vy_ * float(dt);
            onGround_ = false;
            if (std::isfinite(g) && feet_.y < g) feet_.y = g, vy_ = 0, onGround_ = true;
        }
        if (feet_.y < -200) feet_ = world_.spawn(&yaw_), vy_ = 0;   // (fell out of the level)
        swimDy_ = 0;
    }
    // the world's entities, where the host's scripts put them; and those we walk into
    for (const auto& [i, p] : session.worldPoses) world_.pose(renderer_, int(i), p);
    session.worldPoses.clear();
    for (const Session::PropPose& pp : session.propPoses) {   // (props' entities: kept, and shown where built)
        propPoseState_[pp.prop][int(pp.entity)] = pp.pose;
        if (auto it = propScenes_.find(pp.prop); it != propScenes_.end() && it->second.world) it->second.world->pose(renderer_, int(pp.entity), pp.pose);
    }
    session.propPoses.clear();
    for (auto it = propScenes_.begin(); it != propScenes_.end();)   // (those taken away: forgotten)
        if (!session.props.count(it->first)) propPoseState_.erase(it->first), it = propScenes_.erase(it);
        else ++it;
    if (world_.hasEntities() && session.state() == Session::State::Joined) {
        const std::set<int> now = world_.touching(feet_, std::max(0.5f, myAvatar_.restEye.y), 0.25f);
        for (int i : now)
            if (!touchingEntities_.count(i)) session.worldTouch(i, true);
        for (int i : touchingEntities_)
            if (!now.count(i)) session.worldTouch(i, false);
        touchingEntities_ = now;
    }
    // held props follow their hands
    const Pose p = localPose();
    for (int h = 0; h < 2; ++h) {
        if (!held_[h]) continue;
        auto it = session.props.find(held_[h]);
        if (it == session.props.end() || it->second.refused || (it->second.holder && it->second.holder != session.myId)) {
            if (it != session.props.end()) it->second.refused = false;
            held_[h] = 0;
            continue;
        }
        const mat4 m = transformMat({p.handPos[h], p.handRot[h], 1}) * heldOffset_[h];
        it->second.xf.pos = {m(0, 3), m(1, 3), m(2, 3)};
        it->second.xf.rot = quatFromMat(m);
        if (now - propSent_ > PROP_RATE) session.moveProp(held_[h], it->second.xf, h + 1);
    }
    for (int h = 0; h < 2; ++h) {   // held screens follow their hands
        if (!heldScreen_[h]) continue;
        for (Screen sc : allScreens())
            if (sc.id == heldScreen_[h]) {
                const mat4 m = transformMat({p.handPos[h], p.handRot[h], 1}) * heldScreenOffset_[h];
                sc.xf.pos = {m(0, 3), m(1, 3), m(2, 3)};
                sc.xf.rot = quatFromMat(m);   // (turned on every axis as the hand turns, as a prop is)
                if (!sc.shared) updateScreen(sc);
                else if (now - propSent_ > PROP_RATE) updateScreen(sc);
                else session.screens[sc.id].xf = sc.xf;
            }
    }
    if (now - propSent_ > PROP_RATE) propSent_ = now;
    if (session.state() == Session::State::Joined && now - poseSent_ > POSE_RATE) {
        Pose sp = p;
        if (voice_ && voice_->transmitting() && voice_->level() > -45) sp.flags |= POSE_TALKING;
        // the mouth: what the microphone hears (only while it is open to the others)
        if (voice_ && voice_->ready() && voice_->transmitting())
            for (int k = 0; k < VISEME_COUNT; ++k) sp.visemes[k] = uint8_t(std::clamp(lipsync_.weights()[size_t(k)], 0.0f, 1.0f) * 255);
        session.sendPose(sp);
        poseSent_ = now;
    }
    // my height: what I want, to the host; shown as the host says
    if (session.state() == Session::State::Joined && me && heightSent_ != me->heightCm) session.setHeight(me->heightCm), heightSent_ = me->heightCm;
    takeMyAvatar();
    sizeMyAvatar();
    // avatars: each player's (their own if it may be shown, else the default)
    if (streams_) streams_->update(session, renderer_, now);
    for (auto it = avatars_.begin(); it != avatars_.end();)
        it = session.peers.count(it->first) ? std::next(it) : avatars_.erase(it);
    for (auto& [id, peer] : session.peers) {
        const PeerPrefs* pp = peerBook.find(peer.uuid);
        const std::string hash = pp && pp->hideAvatar ? std::string() : session.avatarKey(peer);
        if (!hash.empty() && !madeModels_.count(hash))   // (theirs, as made: kept, to be scaled)
            if (!modelErrors_.count(hash) && (peer.avatarSealed || session.want(hash))) {
                ModelRead got;
                std::function<bool(std::vector<uint8_t>&)> from = [hash](std::vector<uint8_t>& b) { return assets::get(hash, b); };
                bool there = true;
                if (peer.avatarSealed && !reading_.count(hash)) {   // (protected: from the session's memory, never the disk)
                    auto bytes = std::make_shared<std::vector<uint8_t>>();
                    there = session.avatarBytes(peer, *bytes);
                    from = [bytes](std::vector<uint8_t>& b) { return b.swap(*bytes), true; };
                }
                if (there && uploadedAt_ != now && readBehind(hash, from, got) == Read::Here) {
                    if (got.error.empty()) madeModels_[hash] = std::make_shared<Model>(std::move(got.model)), madePictures_[hash] = got.pictures, uploadedAt_ = now;
                    else modelErrors_[hash] = got.error;
                }
            }
        auto g = madeModels_.count(hash) ? avatarAt(hash, peer.heightCm) : nullptr;
        Avatar& a = avatars_[id];
        std::string& shown = shownKeys_[id];
        if (g) shown = hash;
        else if (a.gpu && shown == hash) g = a.gpu;   // (at another height soon: as they were till then)
        else shown.clear();
        if (!g) g = avatarAt("", peer.heightCm);   // (while theirs comes)
        if (!g) g = defaultAvatar_.gpu;
        if (a.gpu != g) a.bind(g);
        if (peer.avatarHash.empty() || (!hash.empty() && shown == hash)) a.setParams(peer.params);
        else a.config = a.gpu->model.avatar;   // (the default in place of theirs: its own menu, not theirs)
        a.scriptsAllowed = session.policy.avatarScripts && settings.avatarScripts && (!pp || pp->scripts);
        const bool coming = !(pp && pp->hideAvatar) && !hash.empty() && shown != hash && !modelErrors_.count(hash);
        setAura(id, coming, session.avatarProgress(peer));
        if (peer.posed) peerBones_[id] = a.bones(peer.shown, float(dt));
    }
    static const bool auraShot = std::getenv("SPATIA_SHOT_AURA") && !cfg.screenshot.empty();   // (dev aid: mine never here)
    setAura(0, auraShot || (me && me->hasAvatar() && !mineShown()), auraShot ? 0.6f : 1.0f);
    std::erase_if(auras_, [&](const auto& e) { return e.first && !session.peers.count(e.first); });
    std::erase_if(shownKeys_, [&](const auto& e) { return !session.peers.count(e.first); });
    if (now - sealedCheckedAt_ > 1) forgetSealedModels(false), sealedCheckedAt_ = now;
    for (auto it = peerBones_.begin(); it != peerBones_.end();) it = avatars_.count(it->first) ? std::next(it) : peerBones_.erase(it);
    myAvatar_.scriptsAllowed = session.policy.avatarScripts && settings.avatarScripts;
    myBones_ = myAvatar_.gpu ? myAvatar_.bones(localPose(), float(dt)) : std::vector<mat4>();
    fingerKnown_ = false;
    if (inVr() && editorPoints()) {   // (its tool: where the finger is, from the hand)
        const Pose p = localPose();
        const mat4 inv = rigidInverse(transformMat({p.handPos[1], p.handRot[1], 1}));
        vec3 tip, dir;
        if (myAvatar_.fingertip(myBones_, 1, tip, dir)) {
            fingerAt_ = inv.transformPoint(tip), fingerDir_ = inv.transformPoint(tip + dir) - fingerAt_;
            fingerKnown_ = length(fingerAt_) < 0.6f;   // (an arm too short to reach the hand: the hand itself)
        }
    }
    posedEyeSet_ = !myBones_.empty() && myAvatar_.head >= 0;
    if (posedEyeSet_) posedEye_ = myAvatar_.posedEye(myBones_);
    // our avatar's menu, told to the others when it changes; kept with the character (not its faces: they pass)
    if (myAvatar_.gpu && mineShown() && session.state() == Session::State::Joined) {
        const std::vector<uint8_t> pr = myAvatar_.params();
        if (pr != paramsSent_) session.sendParams(pr), paramsSent_ = pr;
    }
    if (myAvatar_.gpu && me && mineShown() && now - paramsSavedAt_ > 2) {   // (not the robot's, while ours is read)
        std::vector<uint8_t> keep = myAvatar_.params();
        for (size_t i = 0; i < myAvatar_.config.toggles.size() && i < 64; ++i)
            if (myAvatar_.config.toggles[i].expression) keep[i / 8] &= uint8_t(~(1u << (i % 8)));
        if (keep != me->avatarParams) {
            characters::setAvatarParams(*me, keep);
            for (Character& c : chars)
                if (c.id == me->id) c.avatarParams = keep;
        }
        paramsSavedAt_ = now;
    }
    {   // the avatars' own lights (a cat's night vision), where their bones are now
        std::vector<ModelLight> lights;
        for (auto& [id, a] : avatars_)
            if (auto bt = peerBones_.find(id); bt != peerBones_.end())
                for (const ModelLight& l : a.lights(bt->second)) lights.push_back(l);
        for (const ModelLight& l : myAvatar_.lights(myBones_)) lights.push_back(l);
        if (!settings.avatarLights) lights.clear();
        renderer_.addLights(lights);
    }
    // what the session says
    while (!session.events.empty()) {
        const Session::Event e = session.events.front();
        session.events.pop_front();
        chatLog.push_back((e.kind == Session::Event::Error ? "! " : e.kind == Session::Event::Info ? "* " : "") + e.text);
        if (e.kind == Session::Event::Error) status = e.text;
    }
    if (chatLog.size() > 200) chatLog.erase(chatLog.begin(), chatLog.begin() + long(chatLog.size() - 200));
    for (auto& [id, peer] : session.peers) peerBook.get(peer.uuid).name = peer.name;
    if (!shotOpen_.empty() && session.state() == Session::State::Joined && !loading.on) {
        for (const std::string& w : shotOpen_) openWindow(w);
        shotOpen_.clear();
    }
    if (static const char* chain = std::getenv("SPATIA_SHOT_CHAIN"); chain && !cfg.screenshot.empty() && session.state() == Session::State::Joined && !loading.on) {
        static double next = 0;   // (dev aid: "menu,settings,video": each opened from the one before, 0.8 s apart; "-": the front one closed)
        static std::string rest = chain, last;
        if (next == 0) next = now + 0.8;
        if (now >= next && !rest.empty()) {
            const size_t c = rest.find(',');
            const std::string id = rest.substr(0, c);
            rest = c == std::string::npos ? "" : rest.substr(c + 1), next += 0.8;
            for (auto& w : windows_)
                if (w->id == last) drawing_ = w.get();
            if (id == "-") closeWindow(last);
            else openWindow(id), last = id;
            drawing_ = nullptr;
        }
    }
    if (noteJoin_ && session.state() == Session::State::Joined) settings.nowPlayed(noteJoin_->addr, noteJoin_->port, session.serverName), noteJoin_.reset();
    if (openMenuOnJoin_ && session.state() == Session::State::Joined) openWindow("menu"), openWindow("players"), openMenuOnJoin_ = false;
    if (const char* ps = std::getenv("SPATIA_SHOT_POSE"); ps && !cfg.screenshot.empty() && session.state() == Session::State::Joined && posture == 0) {
        static bool once = false;   // (dev aid: held as that pose, to see it)
        if (!once) setPosture(uint8_t(std::atoi(ps))), once = true;
    }
    if (const char* qt = std::getenv("SPATIA_SHOT_TAB"); qt && !cfg.screenshot.empty()) quickTab = std::atoi(qt);   // (dev aid: the quick panel's tab)
    if (const char* ph = std::getenv("SPATIA_SHOT_PHOTO"); ph && !cfg.screenshot.empty() && session.state() == Session::State::Joined && !loading.on) {
        static bool once = false;   // (dev aid: a picture put up as a photo before us)
        if (!once) choosePhoto(ph), placePropBytes(photoProp(photoImage, 0.8f), 1, "the photo"), once = true;
    }
    if (std::getenv("SPATIA_SHOT_PEN") && !cfg.screenshot.empty() && session.state() == Session::State::Joined && !loading.on) {
        static int step = 0;   // (dev aid: a pen placed, picked up, a spiral drawn with it, the palette by us)
        if (step == 0) placePropBytes(penProp(), 1, "a pen"), step = 1;
        else if (step == 1 && !session.props.empty()) {
            const Pose p = localPose();
            const V3 at = session.props.begin()->second.xf.pos;
            const float dx = at.x - p.headPos.x, dy = at.y - p.headPos.y, dz = at.z - p.headPos.z;
            pitch_ = std::atan2(dy, std::hypot(dx, dz)), yaw_ = std::atan2(-dx, -dz);
            grab(1, session.props.begin()->first), step = held_[1] ? 2 : 1;
        } else if (step >= 2 && step < 40 && held_[1]) {   // (the pen in hand: a spiral before us, a colour each turn)
            const Pose p = localPose();
            const vec3 eye = v(p.headPos), fwd = normalize(vec3(qrot(p.headRot, {0, 0, -1}).x, 0, qrot(p.headRot, {0, 0, -1}).z));
            const vec3 right = normalize(cross(fwd, {0, 1, 0}));
            std::vector<V3> pts;
            for (int i = 0; i < 40; ++i) {
                const float t = float((step - 2) * 40 + i) / 1520.0f, a = t * 6 * 6.2832f, r = 0.05f + t * 0.35f;
                const vec3 q = eye + fwd * (0.9f + t * 0.2f) + right * (std::cos(a) * r) + vec3(0, std::sin(a) * r - 0.1f, 0);
                pts.push_back(V(q));
            }
            static const uint32_t colours[3] = {0xe53935ffu, 0x43a047ffu, 0x1e88e5ffu};
            session.drawStroke(held_[1], 1000 + uint32_t(step - 2) / 13, colours[(step - 2) / 13], 0.008f, pts);
            ++step;
            if (std::string(std::getenv("SPATIA_SHOT_PEN")) == "moved") penPalPlaced_ = true, penPalOffset_ = vec3(0.2f, -0.12f, -0.55f);
        }
    }
    if (const char* sv = std::getenv("SPATIA_SHOT_VIEW"); sv && !cfg.screenshot.empty() && session.state() == Session::State::Joined && !loading.on) {
        float e[6] = {0, 0, 0, 0, 0, 1e6f};   // (dev aid: stood at x y (Forma's: Z up), looking at tx ty tz; under a height: indoors)
        if (std::sscanf(sv, "%f,%f,%f,%f,%f,%f", &e[0], &e[1], &e[2], &e[3], &e[4], &e[5]) >= 5) {
            feet_.x = e[0], feet_.z = -e[1];
            if (const float g = world_.groundAt(feet_.x, feet_.z, e[5]); std::isfinite(g)) feet_.y = g;
            const Pose p = localPose();
            const float dx = e[2] - p.headPos.x, dy = e[4] - p.headPos.y, dz = -e[3] - p.headPos.z;
            pitch_ = std::atan2(dy, std::hypot(dx, dz)), yaw_ = std::atan2(-dx, -dz);
        }
    }
    if (std::getenv("SPATIA_SHOT_PAINT") && !cfg.screenshot.empty() && session.state() == Session::State::Joined && !loading.on && !menusOpen()) {
        static int step = 0;   // (dev aid: a pen of the world's picked up, the wall before us painted with it: waves, as if clicked)
        static uint32_t taken = 0;
        static float yaw0 = 0, pitch0 = 0;
        if (!taken) {
            for (const auto& [id, pr] : session.props)
                if (isPen(pr.hash)) taken = id;
            yaw0 = yaw_, pitch0 = pitch_;
            if (taken) {
                const Pose p = localPose();
                const mat4 at = transformMat({p.headPos, p.headRot, 1}) * mat4::translate({0.2f, -0.2f, -0.5f});
                held_[1] = taken, heldOffset_[1] = rigidInverse(transformMat({p.headPos, p.headRot, 1})) * at;
            }
        } else if (step < 180) {
            const int line = step / 45;
            const float t = float(step % 45) / 44;
            static const uint32_t colours[4] = {0xffffffffu, 0xffd54fffu, 0xef5350ffu, 0x4fc3f7ffu};
            static const float widths[4] = {0.006f, 0.014f, 0.028f, 0.05f};
            penShot_ = step % 45 > 2, penColor_ = colours[line], penWidth_ = widths[line];
            yaw_ = yaw0 + 0.35f - t * 0.7f, pitch_ = pitch0 + 0.12f - float(line) * 0.08f + 0.03f * std::sin(t * 20);
            ++step;
        } else penShot_ = false, yaw_ = yaw0, pitch_ = pitch0;
    }
    if (const char* what = std::getenv("SPATIA_SHOT_EDIT"); what && !cfg.screenshot.empty() && session.state() == Session::State::Joined && !loading.on) {
        // (dev aid: the editor used: "rect" a rectangle under way on the floor's height, "push" it pulled into a box, "line" one drawn
        // on the box, "erase" an edge under the eraser; stopped there for the picture)
        static int f = 0;
        const std::string w = what;
        const int stage = w == "rect" ? 1 : w == "push" ? 2 : 3;
        ++f;
        auto look = [&](float x, float y, float z) {   // (at a point from our feet: right, up, ahead)
            const Pose p = localPose();
            const float dx = feet_.x + x - p.headPos.x, dy = feet_.y + y - p.headPos.y, dz = feet_.z - z - p.headPos.z;
            pitch_ = std::atan2(dy, std::hypot(dx, dz)), yaw_ = std::atan2(-dx, -dz);
        };
        editShot_ = false;
        if (f == 2) setEditor(true), setEditTool(w == "finger" ? EditTool::Draw : EditTool::Rectangle);
        if (w == "finger") f = std::min(f, 3);   // (only the tool in hand: VR's, out of the index finger)
        else if (f < 20) look(-0.45f, 0.6f, 1.1f), editShot_ = f == 15;
        else if (f < 40 || stage == 1) look(0.35f, 0.42f, 1.6f), editShot_ = f == 35 && stage > 1;
        else if (f < 80) look(0, 0.5f, 1.35f);
        else if (f < 200 && (stage > 1)) {
            if (f == 81) setEditTool(EditTool::PushPull);
            look(0, 0.5f + 0.35f * std::clamp(float(f - 90) / 60, 0.0f, 1.0f), 1.35f), editShot_ = f > 85 && (stage == 2 || f < 160);
        } else if (stage == 2) look(0, 0.85f, 1.35f), editShot_ = true;
        else if (w == "hole" || w == "circle") {   // (a circle on its top; "hole": pushed through)
            static const float top = std::getenv("SPATIA_SHOT_TOP") ? float(std::atof(std::getenv("SPATIA_SHOT_TOP"))) : 0.8f;
            if (f == 200) setEditTool(EditTool::Circle);
            if (f == 380) setEditTool(EditTool::PushPull);
            if (f < 250) look(0, top, 1.35f), editShot_ = f == 245;
            else if (f < 380) look(0.15f, top, 1.35f), editShot_ = f == 330 && w == "hole";
            else look(0, top - 0.7f * std::clamp(float(f - 400) / 60, 0.0f, 1.0f), 1.35f), editShot_ = f > 390 && f < 480;
        }
        else if (w == "line") {
            if (f == 200) setEditTool(EditTool::Draw);
            if (f < 260) look(-0.3f, 1.0f, 1.3f), editShot_ = f == 255;
            else look(0.1f, 1.0f, 1.302f);
        } else {
            if (f == 200) setEditTool(EditTool::Erase);
            look(0, 0.86f, 1.02f);
        }
    }
    if (std::getenv("SPATIA_SHOT_MAGNET") && !cfg.screenshot.empty() && session.state() == Session::State::Joined && !loading.on) {
        // (dev aid: a magnet in hand, a box lying 5 m off taken by it; "aim": only pointed at)
        static int f = 0;
        ++f;
        if (f == 2) placeProp(primitivePath(0), 1), placePropBytes(magnetProp(), 1, "a magnet");
        for (auto& [id, pr] : session.props) {
            if (propTraits(pr.hash).magnet) {
                if (f == 60) grab(1, id);
            } else if (pr.owner != session.myId) {   // (the world's own: left where they are)
            } else if (f == 40) {
                Transform x = pr.xf;
                x.pos = {feet_.x + 0.5f, feet_.y + 0.02f, feet_.z - 1.6f};
                session.moveProp(id, x, 0);
            } else if (f > 40 && !magnetProp_) {
                const Pose p = localPose();
                const float dx = pr.xf.pos.x - p.headPos.x, dy = pr.xf.pos.y + 0.18f - p.headPos.y, dz = pr.xf.pos.z - p.headPos.z;
                pitch_ = std::atan2(dy, std::hypot(dx, dz)) / (myAvatar_.humanoidBody() ? 0.7f : 1.0f), yaw_ = std::atan2(-dx, -dz);
            }
        }
        magnetShot_ = f > 90 && std::string(std::getenv("SPATIA_SHOT_MAGNET")) != "aim";
    }
    if (std::getenv("SPATIA_SHOT_MOP") && !cfg.screenshot.empty() && session.state() == Session::State::Joined && !loading.on) {
        // (dev aid: a mop in hand, a box before us pointed at; "take": taken away)
        static int f = 0;
        ++f;
        if (f == 2) placeProp(primitivePath(0), 1), placePropBytes(mopProp(), 1, "a mop");
        for (auto& [id, pr] : session.props) {
            if (propTraits(pr.hash).mop) {
                if (f == 60) grab(1, id);
            } else if (pr.owner == session.myId) {
                if (f == 40) {
                    Transform x = pr.xf;
                    x.pos = {feet_.x + 0.3f, feet_.y + 0.02f, feet_.z - 1.6f};
                    session.moveProp(id, x, 0);
                }
                const Pose p = localPose();
                const float dx = pr.xf.pos.x - p.headPos.x, dy = pr.xf.pos.y + 0.18f - p.headPos.y, dz = pr.xf.pos.z - p.headPos.z;
                pitch_ = std::atan2(dy, std::hypot(dx, dz)) / (myAvatar_.humanoidBody() ? 0.7f : 1.0f), yaw_ = std::atan2(-dx, -dz);
            }
        }
        mopShot_ = f > 110 && std::string(std::getenv("SPATIA_SHOT_MOP")) == "take";
    }
    if (std::getenv("SPATIA_SHOT_CAMERA") && !cfg.screenshot.empty() && session.state() == Session::State::Joined && !loading.on) {
        static int step = 0;   // (dev aid: a camera placed, then picked up, its picture taken: its viewfinder seen)
        if (step == 0) placePropBytes(cameraProp(), 1, "a camera"), step = 1;
        else if (step == 1 && !session.props.empty()) {   // (looked at, then picked up)
            const Pose p = localPose();
            const V3 at = session.props.begin()->second.xf.pos;
            const float dx = at.x - p.headPos.x, dy = at.y + 0.04f - p.headPos.y, dz = at.z - p.headPos.z;
            pitch_ = std::atan2(dy, std::hypot(dx, dz)), yaw_ = std::atan2(-dx, -dz);
            grab(1), step = held_[1] ? 2 : 1;
        }
        else if (step >= 2 && step < 40 && ++step == 40) camShotWanted_ = true;
    }
    if (std::getenv("SPATIA_SHOT_KEYBOARD") && !cfg.screenshot.empty() && session.state() == Session::State::Joined && !gui_.anyFocus()) {
        static bool once = false;   // (dev aid: the chat's line clicked, the floating keyboard up for it; typed into once)
        if (!once) openWindow("chat"), gui_.focus("chat/line"), settings.keyboardDesktop = true, chatLine = "hello from the keys", once = true;
    }
    if (const char* url = std::getenv("SPATIA_SHOT_BROWSER"); url && !cfg.screenshot.empty() && !browserShot_ && session.state() == Session::State::Joined && !loading.on) {
        placeScreen(ScreenKind::Browser, false);   // (dev aid: a browser before us, at this page)
        if (!localScreens.empty()) localScreens.back().url = url;
        browserShot_ = true;
    }
    if (const char* url = std::getenv("SPATIA_SHOT_SCREENURL"); url && !cfg.screenshot.empty() && !browserShot_ && !session.screens.empty())
        goToUrl(session.screens.begin()->first, url), browserShot_ = true;   // (dev aid: the first screen sent there)
    if (const char* f = std::getenv("SPATIA_SHOT_PICK"); f && !cfg.screenshot.empty() && !picked_) {   // (dev aid: the file browser, a file chosen)
        picked_ = true;
        pickFile("Choose an avatar", {".avatar", ".scena", ".fbx", ".obj", ".gltf", ".glb", ".forma"}, nullptr);
        picker.dir = std::filesystem::path(f).parent_path().string();
        picker.selected = f;
        std::vector<uint8_t> bytes;
        if (readFileBytes(f, bytes, 512u << 20)) {
            const PackReport r = checkPackage(bytes);
            picker.report = r.text(), picker.reportOk = r.ok();
        }
    }
    if (const char* n = std::getenv("SPATIA_SHOT_PRESS"); n && !cfg.screenshot.empty() && !pressed_ && world_.entityNamed(n) >= 0 && shots_ > 30) {
        pressEntity(world_.entityNamed(n));   // (dev aid: an entity pressed, to see it work)
        pressed_ = true;
    }
    if (const char* f = std::getenv("SPATIA_SHOT_PROP"); f && !cfg.screenshot.empty() && session.state() == Session::State::Joined && !loading.on) {
        static int stage = 0;   // (dev aid: a prop placed before us, up in the air; then, if asked, its first entity pressed)
        if (stage == 0) placeProp(f, 1), stage = 1;
        if (stage == 1 && shots_ > 100 && std::getenv("SPATIA_SHOT_PROPPRESS") && !session.props.empty())
            session.propUse(session.props.begin()->first, 0), stage = 2;
    }
    if (mirrorOnJoin_ && session.state() == Session::State::Joined && !loading.on) {   // (dev aid: a mirror before us, then turned to face it)
        placeScreen(ScreenKind::Mirror, false);
        if (!localScreens.empty()) {   // (far enough to see all of us, or close)
            Transform& at = localScreens.back().xf;
            const vec3 away = qrot(at.rot, {0, 0, std::getenv("SPATIA_SHOT_CLOSE") ? float(std::atof(std::getenv("SPATIA_SHOT_CLOSE"))) : -1.0f});
            at.pos.x += away.x, at.pos.y += away.y, at.pos.z += away.z;
        }
        if (!localScreens.empty() && std::getenv("SPATIA_SHOT_BACK")) {   // (and another beside it, turned away: its back)
            Screen b = localScreens.back();
            placeScreen(ScreenKind::Mirror, false);
            b.id = localScreens.back().id;
            b.xf.pos.x += 1.6f, b.w = 1.0f;
            b.xf.rot = yawQuat(float(M_PI) * 0.8f);
            localScreens.back() = b;
            localScreens.front().xf.pos.x -= 0.6f;
        }
        mirrorOnJoin_ = false;
    }
    if (home_ && session.state() == Session::State::Joined && !loading.on) {
        if (!homeScreensRead_) bringLocalScreens();
        else if (now - homeKeptAt_ > 3) homeKeptAt_ = now, keepLocalScreens();
    }
    if (session.state() == Session::State::Closed) leave(session.closedWhy.empty() ? "the session ended" : session.closedWhy);
    else if (session.state() == Session::State::Joined && status.rfind("joining", 0) == 0) status.clear();
    if (!placing_.empty()) {   // (there now: said no more)
        if (status != placing_) placing_.clear();
        else if (std::any_of(session.props.begin(), session.props.end(), [&](const auto& p) { return p.second.hash == placedOf_ && p.second.owner == session.myId; }))
            status.clear(), placing_.clear();
    }
}

void App::updateVoice() {
    if (!voice_ || !voice_->ready() || session.state() != Session::State::Joined) return;
    const bool talk = settings.micOn && (!settings.pushToTalk || (!gui_.anyFocus() && held(win_, settings, Act::Talk)));
    if (talk != voice_->transmitting()) voice_->transmit(talk);
    for (auto& pkt : voice_->takePackets()) session.sendVoice(pkt);
    // each voice from where its speaker is, as loud as set for them
    const Pose me = localPose();
    const vec3 head = v(me.headPos), right = qrot(me.headRot, {1, 0, 0});
    for (auto& [id, peer] : session.peers) {
        const PeerPrefs* pp = peerBook.find(peer.uuid);
        float g = pp ? (pp->muted ? 0 : pp->volume) : 1;
        const vec3 to = v(peer.shown.headPos) - head;
        const float d = length(to);
        g *= std::clamp(1.5f / std::max(d, 1.5f), 0.05f, 1.0f);
        const float pan = d > 0.01f ? dot(normalize(to), right) : 0;
        voice_->setGains(id, g * std::sqrt(0.5f * (1 - pan)) * 1.41f, g * std::sqrt(0.5f * (1 + pan)) * 1.41f);
    }
}

void App::input(double dt) {
    const bool menuOpen = menusOpen();
    if (screen != Page::World) {
        if (captured_) glfwSetInputMode(win_, GLFW_CURSOR, GLFW_CURSOR_NORMAL), captured_ = false;
        return;
    }
    if (escape_ && !gui_.anyFocus()) {
        if (menuOpen) {
            closeAll();
        } else openWindow("menu");
        escape_ = false;
    }
    if (inVr()) {
        // the left stick walks (where the head looks), the right one turns by steps
        const VR::Hand& L = vr_->hands[0];
        const VR::Hand& R = vr_->hands[1];
        const Pose p = localPose();
        vec3 fwd = qrot(p.headRot, {0, 0, -1});
        fwd = normalize(vec3(fwd.x, 0, fwd.z));
        const vec3 right = normalize(cross(fwd, {0, 1, 0}));
        float walk = holdingWith(0) ? 0.0f : 1.0f;   // (the left hand holding: its stick moves what it holds)
        if (walk > 0 && std::hypot(L.stick[0], L.stick[1]) > 0.3f) walk *= postureMoves();   // (crouched, crawling: slower; sitting, lying: up)
        const vec3 mv = (fwd * L.stick[1] + right * L.stick[0]) * (WALK * float(dt) * walk * (swimming_ ? 0.6f : 1.0f));
        if (swimming_) swimDy_ = qrot(p.headRot, {0, 0, -1}).y * L.stick[1] * WALK * 0.6f * float(dt) * walk;   // (in water: the way the head looks)
        world_.walk(feet_, mv, BODY_RADIUS, bodyHeight());   // (walls stop you, and you slide along them)
        keepOutOfProps();
        const float stepTurn = float(settings.vrTurnDegrees) * 3.14159265f / 180;
        // (the right hand holding: its stick rolls what it holds, it doesn't turn you)
        // (the quick ring open: the right stick points at its options instead)
        const bool ring = isOpen("emotions");
        quickStick_[0] = ring ? R.stick[0] : 0, quickStick_[1] = ring ? R.stick[1] : 0;
        const bool smooth = settings.vrSmoothTurn && std::fabs(R.stick[0]) > 0.2f && !holdingWith(1) && !ring;
        if (smooth || (!settings.vrSmoothTurn && !holdingWith(1) && !ring && std::fabs(R.stick[0]) > 0.7f && std::fabs(turnWas_) <= 0.7f)) {
            // turned about the head, so the view turns in place (by steps, or smoothly: degrees x 3 a second)
            const vec3 headW = v(p.headPos);
            yaw_ -= smooth ? R.stick[0] * stepTurn * 3 * float(dt) : (R.stick[0] > 0 ? stepTurn : -stepTurn);
            const vec3 headNow = trackXf().transformPoint(vr_->headPos);
            feet_.x += headW.x - headNow.x, feet_.z += headW.z - headNow.z;
        }
        turnWas_ = R.stick[0];
        if (menuTap_) {   // (a short press of the menu button: captureButtons)
            if (menuOpen) closeAll();
            else openWindow("menu");
        }
        for (int h = 0; h < 2; ++h) {
            const bool g = vr_->hands[h].grip;
            if (g && !gripWas_[h]) grab(h);
            if (!g && gripWas_[h]) release(h);
            gripWas_[h] = g;
        }
        swimUp_ = R.upper;
        swimDown_ = swimming_ && R.stick[1] < -0.7f && !holdingWith(1) && !ring;   // (in water: the right stick pulled back dives)
        if (R.upper && onGround_ && !swimming_) vy_ = JUMP;
        static bool emoWas = false;   // (the right lower button: the quick ring, on its four ways)
        if (R.lower && !emoWas) {
            if (isOpen("emotions")) closeWindow("emotions");
            else quickTab = -1, closeAll(), openWindow("emotions");
        }
        emoWas = R.lower;
        {   // the ring's press: the right trigger with the stick pointing (not a click on what the ray meets), or the stick's click
            static bool trigWas = false, clickWas = false;
            const bool aimed = std::hypot(R.stick[0], R.stick[1]) > 0.5f;
            if (isOpen("emotions") && ((R.trigger && !trigWas && aimed) || (R.stickClick && !clickWas))) quickPress_ = true;
            quickDown_ = isOpen("emotions") && (R.trigger || R.stickClick);
            if (isOpen("emotions") && R.trigger && aimed) trigBlocked_[1] = true;
            trigWas = R.trigger, clickWas = R.stickClick;
        }
        return;
    }
    // the desktop, browsing a page: the mouse over it (its ray through the view), its keys to it; Esc leaves
    if (browsing_) {
        const Screen* sc = nullptr;
        const std::vector<Screen> all = allScreens();
        for (const Screen& s : all)
            if (s.id == browsing_) sc = &s;
        auto bit = browsers_.find(browsing_);
        if (!sc || bit == browsers_.end() || escape_ || menuOpen) {
            browsing_ = 0;
            escape_ = false;
        } else {
            double mx, my;
            int sw, sh;
            glfwGetCursorPos(win_, &mx, &my);
            glfwGetWindowSize(win_, &sw, &sh);
            const mat4 inv = inverseMat(lastView_.proj * lastView_.view);
            const float nx = float(2 * mx / std::max(1, sw) - 1), ny = float(1 - 2 * my / std::max(1, sh));
            auto un = [&](float z) {
                const float* m = inv.m;
                const float x = m[0] * nx + m[4] * ny + m[8] * z + m[12], y = m[1] * nx + m[5] * ny + m[9] * z + m[13],
                            zz = m[2] * nx + m[6] * ny + m[10] * z + m[14], w = m[3] * nx + m[7] * ny + m[11] * z + m[15];
                return vec3(x / w, y / w, zz / w);
            };
            const vec3 a = un(-1), b = un(1);
            float u, vv;
            const bool over = pageAt(*sc, a, normalize(b - a), u, vv);
            const bool down = glfwGetMouseButton(win_, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
            bool overWindow = false;   // (a window over the page, the floating keyboard: its click, not the page's)
            for (auto& w : windows_)
                if (w->open && mx >= w->x && my >= w->y && mx < w->x + w->w && my < w->y + w->h) overWindow = true;
            if (over && down && !mouseWas_ && !overWindow) bit->second->click(u, vv), kbPage_ = browsing_, ++pageClicks_;
            if (over && wheel_ != 0) bit->second->scroll(u, vv, -wheel_ * 120);
            if (!typed_.empty()) bit->second->type(typed_);
            if (backspace_) bit->second->key("\uE003");
            if (enter_) bit->second->key("\uE007");
            if (tab_) bit->second->key("\uE004");
            mouseWas_ = down;
            typed_.clear(), backspace_ = enter_ = tab_ = false, wheel_ = 0;
            return;
        }
    }
    // typing a browser's address (its bar clicked): the keys are the address's; Enter goes, Esc leaves it
    if (editUrl_ && !inVr()) {
        if (captured_) glfwSetInputMode(win_, GLFW_CURSOR, GLFW_CURSOR_NORMAL), captured_ = false;
        urlText_ += typed_;
        if (backspace_ && !urlText_.empty()) {
            do urlText_.pop_back();
            while (!urlText_.empty() && (static_cast<unsigned char>(urlText_.back()) & 0xC0) == 0x80);
        }
        if (enter_) goToUrl(editUrl_, urlText_), editUrl_ = 0;
        if (escape_) editUrl_ = 0, escape_ = false;
        typed_.clear(), backspace_ = enter_ = tab_ = false;
        const bool down = glfwGetMouseButton(win_, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
        if (down && !mouseWas_) editUrl_ = 0;   // (a click: done typing; the next click looks round again)
        mouseWas_ = down;
        return;
    }
    // the emotions: Q opens their menu; 1 .. 9 switch the first nine (not while typing)
    if (!gui_.anyFocus() && !browsing_) {
        static bool qWas = false, numWas[9] = {};
        const bool q = held(win_, settings, Act::Emotions);
        if (q && !qWas) {
            if (isOpen("emotions")) closeWindow("emotions");
            else quickTab = -1, closeAll(), openWindow("emotions");
        }
        qWas = q;
        std::vector<size_t> faces;
        for (size_t i = 0; i < myAvatar_.config.toggles.size(); ++i)
            if (myAvatar_.config.toggles[i].expression) faces.push_back(i);
        for (int k = 0; k < 9; ++k) {
            const bool d = glfwGetKey(win_, GLFW_KEY_1 + k) == GLFW_PRESS;
            if (d && !numWas[k] && size_t(k) < faces.size()) myAvatar_.setToggle(faces[size_t(k)], !myAvatar_.config.toggles[faces[size_t(k)]].on);
            numWas[k] = d;
        }
    }
    // the desktop: the mouse looks while no window is open; the keys walk on while the quick panel is (it doesn't stop
    // the game: the mouse is its, the keys still yours)
    // (a tool's window open, the editor's: Alt held lets the mouse go to it)
    const bool toolOpen = std::any_of(windows_.begin(), windows_.end(), [](auto& w) { return w->open && w->tool; });
    const bool freed = toolOpen && glfwGetKey(win_, GLFW_KEY_LEFT_ALT) == GLFW_PRESS;
    const bool look = !menuOpen && !freed && !gui_.anyFocus() && !browsing_ && glfwGetWindowAttrib(win_, GLFW_FOCUSED);
    const bool walkOn = !look && quickOnly() && !gui_.anyFocus() && !browsing_ && glfwGetWindowAttrib(win_, GLFW_FOCUSED);
    if (look != captured_) {
        glfwSetInputMode(win_, GLFW_CURSOR, look ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
        if (look && glfwRawMouseMotionSupported()) glfwSetInputMode(win_, GLFW_RAW_MOUSE_MOTION, GLFW_TRUE);
        captured_ = look;
        glfwGetCursorPos(win_, &mouseX_, &mouseY_);
    }
    if (captured_) {
        double x, y;
        glfwGetCursorPos(win_, &x, &y);
        const float k = 0.0025f * settings.mouseSpeed;
        yaw_ -= float(x - mouseX_) * k;
        pitch_ = std::clamp(pitch_ - float(y - mouseY_) * k * (settings.invertY ? -1.0f : 1.0f), -1.5f, 1.5f);
        mouseX_ = x, mouseY_ = y;
    }
    if (captured_ || walkOn) {
        const bool run = held(win_, settings, Act::Run);
        const vec3 fwd{-std::sin(yaw_), 0, -std::cos(yaw_)}, right{std::cos(yaw_), 0, -std::sin(yaw_)};
        vec3 mv;
        if (held(win_, settings, Act::Forward)) mv += fwd;
        if (held(win_, settings, Act::Back)) mv += -fwd;
        const float ahead = mv.x * fwd.x + mv.z * fwd.z;   // (in water: forward goes the way one looks, up or down)
        if (held(win_, settings, Act::Right)) mv += right;
        if (held(win_, settings, Act::Left)) mv += -right;
        if (length(mv) > 0) mv = normalize(mv) * ((run && posture == 0 && !swimming_ ? RUN : WALK) * float(dt) * postureMoves() * (swimming_ ? 0.6f : 1.0f));
        // a step up a stair, never through a wall too high to climb
        const V3 next{feet_.x + mv.x, feet_.y, feet_.z + mv.z};
        const float g = world_.groundAt(next.x, next.z, feet_.y);
        if (!world_.isFlat() && std::isfinite(g) && g > feet_.y + pick::WALL_STEP + 0.01f) mv = {};
        if (swimming_ && ahead != 0) swimDy_ = std::sin(pitch_) * (ahead > 0 ? 1.0f : -1.0f) * WALK * 0.6f * float(dt) * postureMoves();
        world_.walk(feet_, mv, BODY_RADIUS, bodyHeight());   // (walls stop you, and you slide along them)
        world_.keepOutOfWalls(feet_, BODY_RADIUS, bodyHeight());   // (and what moved into you: a door, a lift)
        keepOutOfProps();
        swimUp_ = held(win_, settings, Act::Jump);
        swimDown_ = swimming_ && held(win_, settings, Act::Crouch);
        if (swimUp_ && onGround_ && !swimming_) vy_ = JUMP;
        static bool cWas = false, pWas = false;
        {   // C: crouch (again: up); P: the quick panel's poses (again, on them: closed)
            const bool c = held(win_, settings, Act::Crouch), pk = held(win_, settings, Act::Poses);
            if (c && !cWas && !swimming_) toggleCrouch();   // (in water it dives instead)
            if (pk && !pWas) {
                if (isOpen("emotions") && quickTab == 1) closeWindow("emotions");
                else quickTab = 1, openWindow("emotions");
            }
            cWas = c, pWas = pk;
        }
    }
    if (captured_) {
        static bool eWas = false, delWas = false, tWas = false;
        const bool e = held(win_, settings, Act::Grab), del = held(win_, settings, Act::Remove), t = held(win_, settings, Act::Chat);
        if (e && !eWas) {
            if (held_[1] || heldScreen_[1]) release(1);
            else if (pointedProp && pointedPropEntity_ >= 0) session.propUse(pointedProp, pointedPropEntity_);
            else if (pointedEntity_ >= 0 && !pointedProp && !pointedScreen_) pressEntity(pointedEntity_);
            else grab(1);
        }
        static bool clickWas = false;
        const bool clickRaw = glfwGetMouseButton(win_, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS && captured_;
        const bool camera = cameraHand() == 1;   // (a camera held: the click is its button)
        if (camera || camWas_) cameraButton(camera && clickRaw);
        static bool rightWas = false;
        const bool right = glfwGetMouseButton(win_, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS && captured_;
        if (camera && right && !rightWas)   // (the right button: it turns round, to take ourselves, and back)
            if (auto it = session.props.find(held_[1]); it != session.props.end())
                if (auto g = modelFor(it->second.hash)) {
                    const vec3 c = vec3((g->model.min.x + g->model.max.x) / 2, (g->model.min.y + g->model.max.y) / 2,
                                        (g->model.min.z + g->model.max.z) / 2) * it->second.xf.scale;
                    heldOffset_[1] = heldOffset_[1] * mat4::translate(c) * mat4::rotateY(3.14159265f) * mat4::translate(-c);
                }
        rightWas = right;
        const bool click = clickRaw && !camera;
        bool tookClick = false;
        {   // a screen's frame, aimed at: its bar moves it (with the view), its edges size it, its X takes it down
            const Pose hp = localPose();
            tookClick = screenPointer(2, v(hp.headPos), qrot(hp.headRot, {0, 0, -1}), transformMat({hp.headPos, hp.headRot, 1}), click && !clickWas, click);
        }
        bool pageUsable = true;
        for (const Screen& sc : allScreens())
            if (sc.id == pointedScreen_) pageUsable = canUse(sc);
        if (!tookClick && click && !clickWas && pointedScreen_ && !pointedProp && browsers_.count(pointedScreen_) && !pageUsable &&
            screenAim_[2].part == SpGlass)
            status = "that screen is locked: only its owner can use it";
        if (!tookClick && click && !clickWas && pointedScreen_ && !pointedProp && browsers_.count(pointedScreen_) && pageUsable &&
            screenAim_[2].part == SpGlass) {   // (into the page)
            browsing_ = pointedScreen_;
            glfwSetInputMode(win_, GLFW_CURSOR, GLFW_CURSOR_NORMAL), captured_ = false;
            mouseWas_ = true;
        }
        clickWas = click;
        if (del && !delWas && pointedScreen_ && !pointedProp)
            for (const Screen& sc : allScreens())
                if (sc.id == pointedScreen_ && (!sc.shared || sc.owner == session.myId || host)) removeScreen(sc);
        if (del && !delWas && pointedProp) {
            auto it = session.props.find(pointedProp);
            if (it != session.props.end() && (it->second.owner == session.myId || host)) session.removeProp(pointedProp);
        }
        if (t && !tWas) openWindow("chat"), typed_.clear();
        eWas = e, delWas = del, tWas = t;
    }
    // what is looked at (for E, Delete, and to show): the nearest of a prop, a button and a screen, along the aim;
    // nothing behind a wall
    pointedProp = 0, pointedEntity_ = -1, pointedPropEntity_ = -1, pointedScreen_ = 0;
    const Pose p = localPose();
    const vec3 eye = v(p.headPos), dir = qrot(p.headRot, {0, 0, -1});
    const float far = REACH * 3, wall = world_.rayHit(eye, dir, far);
    float best = wall >= 0 ? wall + World::PRESS_SLACK : far;
    for (const auto& [id, pr] : session.props) {
        mat4 sxf;
        float d = -1;
        if (World* scene = propScene(id, pr.hash, &sxf)) {   // (one with moving parts: by its triangles)
            const mat4 inv = inverseMat(sxf);
            const vec3 lo = inv.transformPoint(eye), ld = inv.transformPoint(eye + dir) - lo;
            d = scene->rayHit(lo, ld, best);
        } else if (auto g = modelFor(pr.hash)) {
            d = rayBox(eye, dir, transformMat(pr.xf), v(g->model.min), v(g->model.max));
        }
        if (d >= 0 && d < best) best = d, pointedProp = id;
    }
    {   // a button (the world's, a prop's) in reach, as near as what was found (a prop's own button: that prop's)
        uint32_t up = 0;
        int ue = -1;
        const float ut = usableAt(eye, dir, REACH, up, ue);
        if (ut >= 0 && ut <= best + World::PRESS_SLACK) {
            best = std::min(best, ut);
            if (up) pointedProp = up, pointedPropEntity_ = ue;
            else pointedProp = 0, pointedEntity_ = ue;
        }
    }
    for (const Screen& sc : allScreens()) {
        const ScreenFrame fr = screenFrame(sc);
        const float d = rayBox(eye, dir, transformMat(sc.xf), {-sc.w / 2, fr.bottom, -0.05f}, {sc.w / 2, fr.top, 0.05f});
        if (d >= 0 && d < best) best = d, pointedScreen_ = sc.id, pointedProp = 0, pointedEntity_ = -1, pointedPropEntity_ = -1;
    }
}

void App::pointer(double dt) {
    // every open window's input this frame: the mouse on the desktop, the controllers' rays in VR
    uiIn_.clear();
    for (auto& w : windows_) {
        UiInput in;
        in.time = now;
        uiIn_[w->id] = in;
    }
    if (!inVr()) {
        double mx, my;
        glfwGetCursorPos(win_, &mx, &my);
        const bool down = glfwGetMouseButton(win_, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
        // the frontmost window under the mouse (the one dragged keeps it)
        Window* over = nullptr;
        for (auto& w : windows_)
            if (w->open && !captured_ && mx >= w->x && my >= w->y && mx < w->x + w->w && my < w->y + w->h) over = w.get();
        if (!dragging_.empty() && down)
            for (auto& w : windows_)
                if (w->id == dragging_) over = w.get();
        if (!down) dragging_.clear();
        if (over) {
            UiInput& in = uiIn_[over->id];
            in.over = true;
            in.x = float(mx - over->x), in.y = float(my - over->y);
            in.down = down, in.pressed = down && !mouseWas_, in.released = !down && mouseWas_;
            in.wheel = wheel_;
            if (in.pressed && over != windows_.back().get()) openWindow(over->id);   // (clicked: to the front)
        }
        for (auto& w : windows_) {   // the keys go to every window (only a focused field takes them)
            UiInput& in = uiIn_[w->id];
            in.typed = typed_, in.backspace = backspace_, in.enter = enter_, in.escape = escape_, in.tab = tab_;
        }
        mouseWas_ = down;
        return;
    }
    // VR: each hand's ray against each window's panel; the nearest it meets
    settleWindows(float(dt));
    Window* raise = nullptr;
    for (int h = 0; h < 2; ++h) {
        const Pose p = localPose();
        const vec3 o = v(p.handPos[h]), d = qrot(p.handRot[h], {0, 0, -1});
        Window* hitWin = nullptr;
        float best = 1e9f, hx = 0, hy = 0;
        vrRayO_[h] = o, vrRayD_[h] = d;
        vrRayHit_[h] = -1;
        const bool trigNow = vr_->hands[h].trigger && !trigBlocked_[h];
        if (!dragging_.empty() && vrUiHand_ == h && trigNow) {   // (a window held: this hand keeps it, wherever its ray goes)
            for (auto& w : windows_)
                if (w->id == dragging_) hitWin = w.get(), hx = w->w / 2, hy = w->h / 2;
        }
        if (!hitWin && !dragging_.empty() && vrUiHand_ == h && !trigNow) dragging_.clear(), vrUiHand_ = -1;
        for (auto& w : windows_) {
            if (!w->open || (hitWin && hitWin->id == dragging_)) continue;
            const float height = w->vrWidth * w->h / w->w;
            const mat4 m = windowXf(*w);
            const mat4 inv = rigidInverse(m);
            const vec3 lo = inv.transformPoint(o), ld = inv.transformPoint(o + d) - lo;
            if (std::fabs(ld.z) < 1e-6f) continue;
            const float t = -lo.z / ld.z;
            if (t < 0 || t > best) continue;
            const vec3 at = lo + ld * t;
            if (std::fabs(at.x) > w->vrWidth / 2 || std::fabs(at.y) > height / 2) continue;
            best = t, hitWin = w.get(), hx = (at.x / w->vrWidth + 0.5f) * w->w, hy = (0.5f - at.y / height) * w->h;
            vrRayHit_[h] = t;
        }
        const bool trig = vr_->hands[h].trigger && !trigBlocked_[h];
        bool tookIt = false;
        if (!hitWin || screenHold_[h].id) {   // a screen's frame: held by its bar, sized by its edges, closed by its X
            tookIt = screenPointer(h, o, d, transformMat({p.handPos[h], p.handRot[h], 1}), trig && !triggerWas_[h], trig);
            if (tookIt) hitWin = nullptr;
        }
        if (!hitWin && !tookIt) {   // a browser's page, where the ray meets it: the trigger clicks it, the stick scrolls it
            for (const Screen& sc : allScreens()) {
                auto bit = browsers_.find(sc.id);
                float u, vv;
                if (bit == browsers_.end() || !pageAt(sc, o, d, u, vv)) continue;
                if (!canUse(sc)) {   // (locked by its owner: its page isn't ours to use)
                    if (trig && !triggerWas_[h]) status = "that screen is locked: only its owner can use it";
                    break;
                }
                if (trig && !triggerWas_[h]) bit->second->click(u, vv), kbPage_ = sc.id, ++pageClicks_;
                if (std::fabs(vr_->hands[h].stick[1]) > 0.3f) bit->second->scroll(u, vv, -vr_->hands[h].stick[1] * 40);
                break;
            }
        }
        // the laser: out to the window it points at, else to the first thing it meets
        laserProp_[h] = 0, laserEntity_[h] = -1;
        if (hitWin) vrLaser_[h] = vrRayHit_[h] > 0 ? vrRayHit_[h] : 0.5f, vrLaserAt_[h] = Laser::Ui;
        else vrLaser_[h] = laserReach(o, d, vrLaserAt_[h], h);
        // the trigger presses what the laser shows it would (green): the same test, so never another thing
        if (!hitWin && !tookIt && trig && !triggerWas_[h] && vrLaserAt_[h] == Laser::Usable) {
            if (laserProp_[h]) session.propUse(laserProp_[h], laserEntity_[h]);
            else if (laserEntity_[h] >= 0) pressEntity(laserEntity_[h]);
        }
        if (hitWin && trigNow && !triggerWas_[h] && dragging_.empty()) vrUiHand_ = h;
        if (hitWin) {
            // both hands on one window: where the one clicking (or holding, or letting go) points is the pointer's
            // place; the other only points while the first does nothing (else its click would land where the other is)
            UiInput& in = uiIn_[hitWin->id];
            const bool acting = trig || triggerWas_[h];
            const bool otherActing = in.over && (in.down || in.released);
            if (!in.over || acting || !otherActing) {
                in.x = hx, in.y = hy;
                if (!holdingWith(h) && std::fabs(vr_->hands[h].stick[1]) > std::fabs(in.wheel / 0.3f)) in.wheel = vr_->hands[h].stick[1] * 0.3f;
                if (wheel_ != 0 && in.wheel == 0) in.wheel = wheel_;   // (the PC's mouse wheel too, on the window a ray points at)
            }
            in.over = true;
            in.down = in.down || trig;
            in.pressed = in.pressed || (trig && !triggerWas_[h]);
            if (in.pressed && behind(*hitWin)) raise = hitWin;
            in.released = in.released || (!trig && triggerWas_[h]);
        }
        triggerWas_[h] = trig;
    }
    if (raise) raise->order = ++orders_;   // (one behind in its pile, pressed: to the front)
    for (auto& w : windows_) {   // the keys (the floating keyboard's, a keyboard on the desk) to every window
        UiInput& in = uiIn_[w->id];
        in.typed = typed_, in.backspace = backspace_, in.enter = enter_, in.escape = escape_, in.tab = tab_;
    }
}

DrawState App::avatarState(const Avatar& a, const std::vector<mat4>* bones, const std::vector<float>* morphs) const {
    DrawState st;
    st.bones = bones;
    st.morphs = morphs;
    st.parts = &a.parts();
    st.textures = &a.textures();
    st.hues = &a.hues();
    return st;
}

// my avatar as it is now, to those who see it without having it
void App::streamMyAvatar(int screenHeight) {
    if (!streams_ || screen != Page::World || settings.avatarProtection < 3 || !session.avatarProtected() || !myAvatar_.gpu || myBones_.empty()) return;
    if (settings.avatarProtection == 4 && streamModelOf_.lock() != myAvatar_.gpu && mineShown() && madeModels_.count("me")) {
        auto m = std::make_shared<Model>(*madeModels_["me"]);
        const float k = myAvatar_.gpu->model.stats.size.y / std::max(1e-6f, m->stats.size.y);
        const float M[16] = {k, 0, 0, 0, 0, k, 0, 0, 0, 0, k, 0, 0, 0, 0, 1};
        if (std::fabs(k - 1) > 1e-4f) transformModel(*m, M);
        streamModel_ = m, streamModelOf_ = myAvatar_.gpu;
    }
    Pose p = localPose();
    for (int k = 0; k < VISEME_COUNT; ++k) p.visemes[k] = uint8_t(std::clamp(lipsync_.weights()[size_t(k)], 0.0f, 1.0f) * 255);
    AvatarStreams::Mine mine;
    mine.mode = settings.avatarProtection, mine.avatar = &myAvatar_, mine.model = streamModel_, mine.bones = &myBones_;
    mine.state = avatarState(myAvatar_, &myBones_, &myAvatar_.morphs(p, now));
    mine.state.shaders = settings.showCustomShaders && session.policy.customShaders;
    mine.stand = {v(p.root), p.yaw};
    mine.root = myAvatar_.root(p), mine.screenHeight = screenHeight;
    streams_->send(session, renderer_, mine, now, float(now));
    static const bool log = std::getenv("SPATIA_STREAM_LOG") != nullptr;   // (dev aid: what it costs)
    if (log && now - streamLogAt_ > 2) {
        const AvatarStreams::Cost& c = streams_->cost;
        const double sec = now - streamLogAt_;
        std::fprintf(stderr, "[stream] %.1f a second, %.2f ms drawing, %.2f ms reading, thread %.0f %%, %.1f patches/s, %.0f KB/s up, %d left out\n", c.ticks / sec,
                     c.drawMs / std::max(1, c.ticks), c.readMs / std::max(1, c.ticks), c.threadUs / 10000.0 / sec, c.patches / sec, c.bytes / 1024 / sec, c.skipped);
        streams_->cost.reset(), streamLogAt_ = now;
    }
}

void App::castShadows(const View& view) {
    if (screen == Page::World) {
        renderer_.beginShadow(v(feet_) + vec3(0, 1, 0), float(drawn_.shadowDistance));
        drawScene(view, false, false, true);
    } else renderer_.beginShadow({0, 1, 0}, 3);   // (the start: nothing there)
    renderer_.endShadow();
}

void App::drawScene(const View& view, bool firstPerson, bool mirrorPass, bool shadow) {
    renderer_.beginScene(view, float(now));
    // the level: as Forma draws it (Animus' renderer, its sky with it), else Spatia's own drawing (and into the sun's
    // shadow map, for what stands on it)
    if (shadow) {   // (a level Animus draws casts its shadows there, not into ours: drawn twice was a frame lost)
        if (!levelRenderer_.ready(world_)) world_.draw(renderer_);
    } else if (!levelRenderer_.ready(world_) || !levelRenderer_.draw(world_, view, renderer_)) {
        renderer_.sky();
        world_.draw(renderer_);
    }
    if (shadow) firstPerson = false;   // (our head casts its shadow too)
    else gpuMark("level");
    if (!shadow && !mirrorPass)   // the level's own mirrors: their glass alone (none drawn for it, too far off: its face as it is)
        for (const Screen& sc : levelMirrors()) {
            auto it = mirrorRT_.find(uint64_t(sc.id) * 4 + uint64_t(eye_));
            const mat4 base = transformMat(sc.xf);
            const vec3 c = base.transformPoint({0, 0, 0}), n = base.transformPoint({0, 0, 1}) - c;
            if (it == mirrorRT_.end() || it->second.at != now || dot(view.eye - c, n) <= 0) continue;
            renderer_.mirror(it->second.tex, base * mat4::scale(vec3(sc.w, sc.h, 1)), {}, it->second.rect, &world_.mirrors()[sc.id - LEVEL_MIRROR].shape);
        }
    // the screens: mirrors show what their reflected view drew; browsers their page
    for (const Screen& sc : (shadow ? std::vector<Screen>() : allScreens())) {
        if (sc.kind == ScreenKind::Mirror && mirrorPass) continue;   // (mirrors aren't seen in mirrors: it would cover its own glass)
        const mat4 base = transformMat(sc.xf);
        const vec3 c = base.transformPoint({0, 0, 0}), n = base.transformPoint({0, 0, 1}) - c;
        const bool front = dot(view.eye - c, n) > 0;
        const ScreenFrame fr = screenFrame(sc);
        const float R = screenRadius(), H = fr.top - fr.bottom, midY = (fr.top + fr.bottom) / 2;
        // its back and frame: a board round the glass and the bar (all that shows from behind), its corners rounded
        const float back[4] = {0.11f, 0.12f, 0.15f, 1};
        renderer_.board(base * mat4::translate({0, midY, -0.006f}) * mat4::scale(vec3(sc.w + 0.03f, H + 0.03f, 1)), back,
                        {sc.w + 0.03f, H + 0.03f, R > 0 ? R + 0.015f : 0, 15});
        if (!front) continue;
        const mat4 m = base * mat4::scale(vec3(sc.w, sc.h, 1));
        const Renderer::Round glass{sc.w, sc.h, R, fr.below ? 4 | 8 : 1 | 2};   // (the corners away from the bar)
        if (sc.kind == ScreenKind::Mirror) {
            auto it = mirrorRT_.find(uint64_t(sc.id) * 4 + uint64_t(eye_));
            renderer_.mirror(it != mirrorRT_.end() && it->second.at == now ? it->second.tex : 0, m, glass, it != mirrorRT_.end() ? it->second.rect : nullptr);
        } else {
            renderer_.panel(browserTexture(sc), m, 1, glass);
        }
        if (auto b = screenBars_.find(sc.id); b != screenBars_.end())
            renderer_.panel(b->second->texture(), base * mat4::translate({0, fr.barY, 0.001f}) * mat4::scale(vec3(sc.w, SCREEN_BAR, 1)), 1,
                            {sc.w, SCREEN_BAR, R, fr.below ? 1 | 2 : 4 | 8});
        if (mirrorPass) continue;
        // the edge a pointer is on (or holds): lit
        for (int s = 0; s < 3; ++s) {
            const ScreenHold& hd = screenHold_[s];
            const ScreenAim& a = screenAim_[s];
            const bool held = hd.id == sc.id && hd.part == SpEdge;
            const int ex = held ? hd.ex : a.id == sc.id && a.part == SpEdge ? a.ex : 0, ey = held ? hd.ey : a.id == sc.id && a.part == SpEdge ? a.ey : 0;
            const float lit[4] = {0.3f, 0.6f, 1, 1};
            if (ex) renderer_.box(base * mat4::translate({float(ex) * (sc.w / 2 + 0.012f), midY, 0}) * mat4::scale(vec3(0.02f, H + 0.03f, 0.03f)), lit, 1.5f);
            if (ey) renderer_.box(base * mat4::translate({0, ey > 0 ? fr.top + 0.012f : fr.bottom - 0.012f, 0}) * mat4::scale(vec3(sc.w + 0.03f, 0.02f, 0.03f)), lit, 1.5f);
        }
    }
    const bool shadersHere = session.policy.customShaders && settings.showCustomShaders;
    // the props
    for (const auto& [id, pr] : session.props) {
        mat4 sxf;
        if (World* scene = propScene(id, pr.hash, &sxf)) {   // (a .prop with moving parts)
            scene->draw(renderer_, sxf);
            continue;
        }
        auto g = modelFor(pr.hash);
        if (!g) continue;
        const Session::Peer* owner = session.peers.count(pr.owner) ? &session.peers.at(pr.owner) : nullptr;
        const PeerPrefs* pp = owner ? peerBook.find(owner->uuid) : nullptr;
        const Transform& at = pr.shownSet ? pr.shown : pr.xf;
        renderer_.draw(*g, transformMat(at), nullptr, shadersHere && (!pp || pp->shaders), id == pointedProp && !inVr() && !cameraPass_ ? 0.85f : 1.0f);
        if (id == camShown_ && camRT_.tex && !cameraPass_ && !shadow)   // (a camera's viewfinder: what its lens sees, on its back)
            renderer_.panel(camRT_.tex, transformMat(at) * mat4::translate({0, CAMERA_SCREEN_Y, CAMERA_SCREEN_Z + 0.0004f}) *
                                            mat4::scale(vec3(CAMERA_SCREEN_W, CAMERA_SCREEN_H, 1)));
    }
    // the others
    for (auto& [id, a] : avatars_) {
        const Session::Peer& peer = session.peers[id];
        auto bt = peerBones_.find(id);
        if (!a.gpu || !peer.posed || bt == peerBones_.end()) continue;
        const PeerPrefs* pp = peerBook.find(peer.uuid);
        if (!(pp && pp->hideAvatar) && peer.avatarSealed && streams_ && session.avatarKey(peer).empty() && streams_->draw(id, renderer_, now, {v(peer.shown.root), peer.shown.yaw})) {
        } else {
            DrawState st = avatarState(a, &bt->second, &a.morphs(peer.shown, now));
            st.shaders = shadersHere && (!pp || pp->shaders);
            renderer_.draw(*a.gpu, a.root(peer.shown), st);
        }
        if (!shadow) drawAura(id, peer.shown.root, a.gpu->model.stats.size.y);
        if ((peer.shown.flags & POSE_TALKING) && !shadow) {   // (a light over the head while they talk)
            const float c[4] = {0.3f, 0.9f, 0.5f, 1};
            renderer_.box(mat4::translate(v(peer.shown.headPos) + vec3(0, 0.3f, 0)) * mat4::scale(0.04f), c, 1);
        }
    }
    // our own body: everything but the head (we look out of it), except in a mirror
    if (mirrorPass) firstPerson = false;
    if (myAvatar_.gpu && !myBones_.empty()) {
        const Pose p = localPose();
        if (!firstPerson && !shadow) drawAura(0, p.root, myAvatar_.gpu->model.stats.size.y);
        Pose shown = p;
        for (int k = 0; k < VISEME_COUNT; ++k) shown.visemes[k] = uint8_t(std::clamp(lipsync_.weights()[size_t(k)], 0.0f, 1.0f) * 255);
        std::vector<mat4> bones = myBones_;
        if (firstPerson && myAvatar_.head >= 0 && size_t(myAvatar_.head) < bones.size()) {
            // the head (and what hangs from it: ears, hair, eyes) shrunk away to where the eyes are
            const vec3 eye = v(p.headPos);
            const mat4 gone = mat4::translate(eye) * mat4::scale(0.0f);
            const Model& m = myAvatar_.gpu->model;
            for (size_t b = 0; b < bones.size(); ++b)
                for (int q = int(b); q >= 0; q = m.bones[size_t(q)].parent)
                    if (q == myAvatar_.head) {
                        bones[b] = gone;
                        break;
                    }
        }
        DrawState st = avatarState(myAvatar_, &bones, &myAvatar_.morphs(shown, now));
        st.shaders = settings.showCustomShaders && session.policy.customShaders;
        renderer_.draw(*myAvatar_.gpu, myAvatar_.root(p), st);
    }
    if (!shadow) drawPens(), drawEditor(), drawWand(), drawMagnet(), drawMop();
    if (inVr() && !mirrorPass && !shadow && !cameraPass_) drawPointers();
    if (inVr() && !mirrorPass && !shadow && !cameraPass_) drawWindows3D();
}

// what a hand's ray meets first, in the world (windows aside): a screen, a thing that can be pressed, a player, the
// level or a prop; how far (-1: nothing within reach)
float App::laserReach(vec3 o, vec3 d, Laser& what, int hand) {
    constexpr float REACH = 40, USE_REACH = 4;   // (as far as the trigger presses: World::entityAt in pointing)
    what = Laser::None;
    if (screen != Page::World) return -1;
    float best = REACH;
    for (const Screen& sc : allScreens()) {   // the screens: a browser's page is pressed, a mirror is a surface
        float u, vv, t;
        if (pageAt(sc, o, d, u, vv, &t) && t < best) best = t, what = sc.kind == ScreenKind::Browser ? Laser::Ui : Laser::Surface;
    }
    if (const float t = world_.rayHit(o, d, best); t >= 0) best = t, what = Laser::Surface;
    for (const auto& [pid, pr] : session.props) {
        mat4 xf;
        World* w = propScene(pid, pr.hash, &xf);
        if (!w) continue;
        const mat4 inv = inverseMat(xf);
        const vec3 lo = inv.transformPoint(o), ld = inv.transformPoint(o + d) - lo;
        if (const float t = w->rayHit(lo, ld, best); t >= 0) best = t, what = Laser::Surface;
    }
    for (const auto& [id, peer] : session.peers) {   // the players: each a capsule from the feet to the head
        if (id == session.myId || !peer.posed) continue;
        const vec3 a = v(peer.shown.root), b = v(peer.shown.headPos), ab = b - a;
        const float r = 0.22f, len2 = std::max(1e-6f, dot(ab, ab));
        // (the nearest the ray comes to the body's line: sampled along the ray where it passes)
        const vec3 w0 = o - a;
        const float bb = dot(d, ab), c = dot(d, d), dd = dot(d, w0), e = dot(ab, w0), den = c * len2 - bb * bb;
        float tr = std::fabs(den) < 1e-9f ? 0 : (bb * e - len2 * dd) / den;
        if (tr < 0 || tr > best) continue;
        const float s = std::clamp((e + bb * tr) / len2, 0.0f, 1.0f);
        const vec3 gap = (o + d * tr) - (a + ab * s);
        const float g2 = dot(gap, gap);
        if (g2 > r * r) continue;
        tr = std::max(0.0f, tr - std::sqrt(std::max(0.0f, r * r - g2)) / std::sqrt(c));   // (to its surface)
        if (tr < best) best = tr, what = Laser::Person;
    }
    {   // what is there can be pressed (a world's button, a prop's): the one the trigger would press
        uint32_t prop = 0;
        int ent = -1;
        const float t = usableAt(o, d, std::min(USE_REACH, best + World::PRESS_SLACK), prop, ent);
        if (t >= 0 && t <= best + World::PRESS_SLACK) {
            what = Laser::Usable, best = std::min(best, t);
            if (hand >= 0) laserProp_[hand] = prop, laserEntity_[hand] = ent;
        }
    }
    return what == Laser::None ? -1 : best;
}

// VR: each controller (where there is no avatar's hand to show it: the menus), and its laser. With windows open it
// points at them; in a world it is always there (unless turned off: then only with windows), out to what it meets,
// a dot there, its colour by what that is
void App::drawPointers() {
    const Pose p = localPose();
    const bool windowsOpen = std::any_of(windows_.begin(), windows_.end(), [](auto& w) { return w->open; });
    const bool always = screen == Page::World && settings.lasers;
    for (int h = 0; h < 2; ++h) {
        if (!vr_->hands[h].active) continue;
        const mat4 hand = transformMat({p.handPos[h], p.handRot[h], 1});
        if (screen != Page::World || myBones_.empty()) {   // (the controller itself)
            const float body[4] = {0.16f, 0.17f, 0.2f, 1}, ring[4] = {0.3f, 0.6f, 1, 1};
            renderer_.box(hand * mat4::translate({0, -0.01f, 0.05f}) * mat4::scale(vec3(0.035f, 0.03f, 0.12f)), body, 0);
            renderer_.box(hand * mat4::translate({0, 0, -0.012f}) * mat4::scale(vec3(0.05f, 0.012f, 0.012f)), ring, 1.2f);
        }
        if (h == 0 && (rec_.recording() || now - shotFlash_ < 0.3)) {   // (recording: a red light on the left wrist; a picture: a flash)
            const bool flash = now - shotFlash_ < 0.3;
            const float c[4] = {1, flash ? 1.0f : 0.15f, flash ? 1.0f : 0.15f, flash || std::fmod(now, 1.0) < 0.6 ? 1.0f : 0.35f};
            renderer_.box(hand * mat4::translate({0, 0.045f, 0.06f}) * mat4::scale(flash ? 0.03f : 0.014f), c, 2);
        }
        const Laser at = vrLaserAt_[h];
        if (!windowsOpen && !always) continue;
        if (screen == Page::World && at != Laser::Ui && ownBeam(h)) continue;   // (the tool's own beam instead)
        if (!always && at != Laser::Ui) {   // (windows open, the laser off in the world: as before, 2 m, faint)
            const float c[4] = {0.3f, 0.6f, 1, 0.6f};
            renderer_.box(hand * mat4::translate({0, 0, -1}) * mat4::scale(vec3(0.004f, 0.004f, 2)), c, 1.5f);
            continue;
        }
        const bool hit = vrLaser_[h] > 0;
        const float len = hit ? vrLaser_[h] : 6.0f;
        float c[4] = {0.3f, 0.6f, 1, 0.45f};   // (nothing met: faint, 6 m)
        if (at == Laser::Ui) c[1] = 0.75f, c[3] = 1;
        else if (at == Laser::Usable) c[0] = 0.35f, c[1] = 1, c[2] = 0.45f, c[3] = 1;
        else if (at == Laser::Person) c[0] = 1, c[1] = 0.45f, c[2] = 0.8f, c[3] = 0.9f;
        else if (at == Laser::Surface) c[3] = 0.7f;
        const float thick = 0.004f * std::clamp(len / 3, 1.0f, 3.0f);   // (thicker far off, to be seen)
        renderer_.box(hand * mat4::translate({0, 0, -len / 2}) * mat4::scale(vec3(thick, thick, len)), c, 1.5f);
        if (hit) {
            const float dot[4] = {1, 1, 1, 1};
            renderer_.box(hand * mat4::translate({0, 0, -len + 0.004f}) * mat4::scale(0.012f * std::clamp(len / 2, 1.0f, 6.0f)), dot, 2);
        }
    }
}

void App::renderMirrors(const View& view, PostFx* fx) {
    if (fx) fx->mirrors.clear();
    // those in view and before us, the biggest on screen first
    struct Seen { const Screen* sc; float x0, y0, x1, y1; vec3 n, c; };
    std::vector<Seen> seen;
    const mat4 vp = view.proj * view.view;
    std::vector<Screen> screens = allScreens();
    for (Screen& m : levelMirrors()) screens.push_back(std::move(m));
    for (const Screen& sc : screens) {
        if (sc.kind != ScreenKind::Mirror) continue;
        const mat4 xf = transformMat(sc.xf);
        const vec3 c = xf.transformPoint({0, 0, 0}), n = normalize(xf.transformPoint({0, 0, 1}) - c);
        if (dot(view.eye - c, n) <= 0.01f || length(view.eye - c) > 25) continue;   // (behind it, or far)
        // its glass on the screen: its corners, cut where it goes behind the eye
        float clip[4][4];
        const float q[4][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}};
        for (int k = 0; k < 4; ++k) {
            const vec3 p = xf.transformPoint({q[k][0] * sc.w, q[k][1] * sc.h, 0});
            for (int r = 0; r < 4; ++r) clip[k][r] = vp(r, 0) * p.x + vp(r, 1) * p.y + vp(r, 2) * p.z + vp(r, 3);
        }
        Seen s{&sc, 1, 1, -1, -1, n, c};
        auto add = [&](float x, float y, float w) {
            s.x0 = std::min(s.x0, x / w), s.x1 = std::max(s.x1, x / w), s.y0 = std::min(s.y0, y / w), s.y1 = std::max(s.y1, y / w);
        };
        constexpr float W = 0.02f;
        for (int k = 0; k < 4; ++k) {
            const float *a = clip[k], *b = clip[(k + 1) % 4];
            if (a[3] >= W) add(a[0], a[1], a[3]);
            if ((a[3] >= W) != (b[3] >= W)) {
                const float t = (W - a[3]) / (b[3] - a[3]);
                add(a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, W);
            }
        }
        s.x0 = std::max(s.x0, -1.0f), s.y0 = std::max(s.y0, -1.0f), s.x1 = std::min(s.x1, 1.0f), s.y1 = std::min(s.y1, 1.0f);
        if ((s.x1 - s.x0) * float(view.width) > 2 && (s.y1 - s.y0) * float(view.height) > 2) seen.push_back(s);
    }
    std::sort(seen.begin(), seen.end(), [](const Seen& a, const Seen& b) { return (a.x1 - a.x0) * (a.y1 - a.y0) > (b.x1 - b.x0) * (b.y1 - b.y0); });
    if (seen.size() > 3) seen.resize(3);
    for (const Seen& s : seen) {
        const Screen& sc = *s.sc;
        const vec3 n = s.n;
        const float d = dot(n, s.c);
        mat4 R;   // the view reflected in its plane (n . x = d)
        R(0, 0) = 1 - 2 * n.x * n.x, R(0, 1) = -2 * n.x * n.y, R(0, 2) = -2 * n.x * n.z, R(0, 3) = 2 * d * n.x;
        R(1, 0) = -2 * n.y * n.x, R(1, 1) = 1 - 2 * n.y * n.y, R(1, 2) = -2 * n.y * n.z, R(1, 3) = 2 * d * n.y;
        R(2, 0) = -2 * n.z * n.x, R(2, 1) = -2 * n.z * n.y, R(2, 2) = 1 - 2 * n.z * n.z, R(2, 3) = 2 * d * n.z;
        // its picture: the glass's part of the view, pixel for pixel (or fewer: Settings), kept a size while it does
        const float k = drawn_.mirrorQuality == 0 ? 0.5f : drawn_.mirrorQuality == 1 ? 0.75f : 1.0f;
        const float vw = float(view.width), vh = float(view.height);
        const int px = int(std::floor((s.x0 * 0.5f + 0.5f) * vw)), py = int(std::floor((s.y0 * 0.5f + 0.5f) * vh));
        const int nw = int(std::ceil((s.x1 * 0.5f + 0.5f) * vw)) - px, nh = int(std::ceil((s.y1 * 0.5f + 0.5f) * vh)) - py;
        const int needW = std::max(16, int(std::ceil(float(nw) * k))), needH = std::max(16, int(std::ceil(float(nh) * k)));
        Target& t = mirrorRT_[uint64_t(sc.id) * 4 + uint64_t(eye_)];
        auto fits = [](int have, int need) { return have >= need && have <= need * 5 / 4 + 160; };
        if (!fits(t.w, needW) || !fits(t.h, needH)) {
            const int w = (needW + 127) / 64 * 64, h = (needH + 127) / 64 * 64;
            if (!t.fbo) glGenFramebuffers(1, &t.fbo), glGenTextures(1, &t.tex), glGenTextures(1, &t.depth);
            for (const bool depth : {false, true}) {
                glBindTexture(GL_TEXTURE_2D, depth ? t.depth : t.tex);
                glTexImage2D(GL_TEXTURE_2D, 0, depth ? GL_DEPTH_COMPONENT32F : GL_RGBA8, w, h, 0, depth ? GL_DEPTH_COMPONENT : GL_RGBA,
                             depth ? GL_FLOAT : GL_UNSIGNED_BYTE, nullptr);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, depth ? GL_NEAREST : GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, depth ? GL_NEAREST : GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            }
            glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, t.depth, 0);
            t.w = w, t.h = h;
        }
        t.at = now;
        const float rx1 = float(px) + float(t.w) / k, ry1 = float(py) + float(t.h) / k;
        t.rect[0] = float(px) / vw * 2 - 1, t.rect[1] = float(py) / vh * 2 - 1, t.rect[2] = rx1 / vw * 2 - 1, t.rect[3] = ry1 / vh * 2 - 1;
        // the reflected view, left and right swapped (a view like any other then: every renderer draws it as it is), its
        // projection the glass's part of this one's
        mat4 swap, part;
        swap(0, 0) = -1;
        const float X0 = -t.rect[2], X1 = -t.rect[0];
        part(0, 0) = 2 / (X1 - X0), part(0, 3) = -(X0 + X1) / (X1 - X0);
        part(1, 1) = 2 / (t.rect[3] - t.rect[1]), part(1, 3) = -(t.rect[3] + t.rect[1]) / (t.rect[3] - t.rect[1]);
        View mv = view;
        mv.view = swap * view.view * R;
        mv.proj = part * swap * view.proj * swap;
        mv.eye = R.transformPoint(view.eye);
        mv.width = t.w, mv.height = t.h;
        mv.cut = true;   // (only what is before the glass)
        mv.plane[0] = n.x, mv.plane[1] = n.y, mv.plane[2] = n.z, mv.plane[3] = -d + 0.002f;
        t.toView = inverseMat(mv.cutProj());
        glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
        glViewport(0, 0, t.w, t.h);
        glClearColor(0.6f, 0.7f, 0.85f, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        drawScene(mv, false, true);
        if (fx) {
            PostFx::Mirror m;
            m.depth = t.depth, m.toView = t.toView;
            m.quad = transformMat(sc.xf) * mat4::scale(vec3(sc.w, sc.h, 1));
            std::copy(t.rect, t.rect + 4, m.rect);
            fx->mirrors.push_back(m);
        }
    }
    for (auto it = mirrorRT_.begin(); it != mirrorRT_.end();) {   // (not looked at for a while: its pictures given back)
        if (now - it->second.at < 5) {
            ++it;
            continue;
        }
        glDeleteFramebuffers(1, &it->second.fbo), glDeleteTextures(1, &it->second.tex), glDeleteTextures(1, &it->second.depth);
        it = mirrorRT_.erase(it);
    }
    gpuMark("mirrors");
}

GLuint App::browserTexture(const Screen& sc) {
    if (blockedPages_.count(sc.id))
        if (auto n = notices_.find(sc.id); n != notices_.end()) return n->second->texture();
    auto it = browserTex_.find(sc.id);
    if (it != browserTex_.end()) return it->second;
    static GLuint dark = 0;   // (until its page comes: a dark glass)
    if (!dark) {
        const uint8_t px[4] = {20, 22, 28, 255};
        glGenTextures(1, &dark);
        glBindTexture(GL_TEXTURE_2D, dark);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    return dark;
}

std::string App::browserStatus(uint32_t screen) const {
    auto it = browsers_.find(screen);
    if (it == browsers_.end()) return Browser::available(browserKind()) ? "" : browserKind() == BrowserKind::Raccoon
            ? "its program (spatia-raccoon) isn't beside the game: Settings > Browser has Firefox" : "it isn't installed: browsers need it, or Raccoon (Settings > Browser)";
    return it->second->status();
}

bool App::pageAllowed(const std::string& url) const {
    if (isStreamUrl(url)) return host || settings.hostStreams;
    return url.empty() || settings.unknownSources || knownSite(url);
}

void App::updateBrowsers() {
    const Pose p = localPose();
    std::set<uint32_t> keep;
    const BrowserKind kind = browserKind();
    const bool have = Browser::available(kind);
    std::erase_if(browsers_, [&](const auto& b) { return b.second->kind() != kind; });   // (switched: each page opened anew)
    for (const Screen& sc : allScreens()) {
        if (sc.kind != ScreenKind::Browser || !have) continue;
        if (!pageAllowed(sc.url)) {   // (an unknown source: a notice instead)
            blockedPages_.insert(sc.id);
            continue;
        }
        blockedPages_.erase(sc.id);
        const float d = length(v(sc.xf.pos) - v(p.headPos));
        if (d > 40 || browsers_.size() > 4) continue;   // (far off, or too many: none)
        keep.insert(sc.id);
        auto& b = browsers_[sc.id];
        if (!b) {   // its page as wide as 1280 pixels, as tall as the screen's shape says
            const int w = 1280, h = std::clamp(int(1280.0f * sc.h / std::max(0.1f, sc.w)), 240, 2048);
            b = std::make_unique<Browser>(w, h, kind);
        }
        b->anySite = settings.unknownSources;
        std::string url = sc.url;
        if (isStreamUrl(url)) url = session.streamAddress(url), b->allow(session.streamOrigin(sc.url));   // (through our door to it)
        if (b->url() != url && !url.empty()) b->open(url);
        std::vector<uint8_t> px;
        int w, h;
        if (b->takeFrame(px, w, h)) {   // (its rows the other way up: a texture's first row is at the bottom)
            std::vector<uint8_t> flip(px.size());
            for (int y = 0; y < h; ++y) std::memcpy(&flip[size_t(h - 1 - y) * size_t(w) * 4], &px[size_t(y) * size_t(w) * 4], size_t(w) * 4);
            GLuint& t = browserTex_[sc.id];
            if (!t) glGenTextures(1, &t);
            glBindTexture(GL_TEXTURE_2D, t);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, flip.data());
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
    }
    for (auto it = browsers_.begin(); it != browsers_.end();) {   // those gone (or far): their browser closed
        if (keep.count(it->first)) {
            ++it;
            continue;
        }
        if (auto t = browserTex_.find(it->first); t != browserTex_.end()) glDeleteTextures(1, &t->second), browserTex_.erase(t);
        if (browsing_ == it->first) browsing_ = 0;
        it = browsers_.erase(it);
    }
}

bool App::pageAt(const Screen& sc, vec3 o, vec3 d, float& u, float& vv, float* along) const {
    const mat4 m = transformMat(sc.xf), inv = rigidInverse(m);
    const vec3 lo = inv.transformPoint(o), ld = inv.transformPoint(o + d) - lo;
    if (std::fabs(ld.z) < 1e-6f) return false;
    const float t = -lo.z / ld.z;
    if (t < 0) return false;
    const vec3 at = lo + ld * t;
    u = at.x / sc.w + 0.5f, vv = 0.5f - at.y / sc.h;
    if (along) *along = t;
    return u >= 0 && u <= 1 && vv >= 0 && vv <= 1;
}

std::vector<Screen> App::levelMirrors() const {
    std::vector<Screen> out;
    for (const ModelMirror& m : world_.mirrors()) {
        Screen s;
        s.id = LEVEL_MIRROR + uint32_t(out.size());
        s.kind = ScreenKind::Mirror;
        mat4 R;
        for (int c = 0; c < 3; ++c) {
            const V3& a = c == 0 ? m.right : c == 1 ? m.up : m.normal;
            R(0, c) = a.x, R(1, c) = a.y, R(2, c) = a.z;
        }
        s.xf.rot = quatFromMat(R);
        s.xf.pos = {m.at.x + m.normal.x * 0.002f, m.at.y + m.normal.y * 0.002f, m.at.z + m.normal.z * 0.002f};   // (before its own face)
        s.w = m.w, s.h = m.h;
        out.push_back(s);
    }
    return out;
}

std::vector<Screen> App::allScreens() const {
    std::vector<Screen> out = localScreens;
    for (const auto& [id, sc] : session.screens) out.push_back(sc);
    return out;
}

void App::placeScreen(ScreenKind kind, bool forAll) {
    if (session.state() == Session::State::Joined && !session.policy.interact) return void(status = "the host lets you only walk about here");
    if (session.state() == Session::State::Joined && !(kind == ScreenKind::Mirror ? session.policy.mirrors : session.policy.browsers))
        return void(status = kind == ScreenKind::Mirror ? "this instance doesn't allow mirrors" : "this instance doesn't allow browsers");
    const Pose p = localPose();
    vec3 fwd = qrot(p.headRot, {0, 0, -1});
    fwd = normalize(vec3(fwd.x, 0, fwd.z));
    Screen sc;
    sc.kind = kind;
    if (kind == ScreenKind::Browser) sc.w = 1.6f, sc.h = 0.9f, sc.url = "https://www.youtube.com";
    const vec3 at = v(p.headPos) + fwd * (kind == ScreenKind::Mirror ? 1.6f : 2.0f);
    const float lift = settings.titleBarBelow ? SCREEN_BAR : 0;   // (a bar below: the mirror stands on it, not in the floor)
    sc.xf.pos = {at.x, kind == ScreenKind::Mirror ? feet_.y + sc.h / 2 + 0.05f + lift : v(p.headPos).y, at.z};
    sc.xf.rot = yawQuat(std::atan2(-fwd.x, -fwd.z));
    if (forAll) {
        if (session.state() != Session::State::Joined) return;
        session.placeScreen(sc);
    } else {
        addLocalScreen(sc);
    }
}

void App::addLocalScreen(Screen s) {
    s.id = nextLocalScreen_++, s.owner = session.myId, s.shared = false;
    localScreens.push_back(s);
}

void App::goToUrl(uint32_t id, const std::string& typed) {
    std::string url = normaliseUrl(typed);
    if (url.empty()) return;
    for (Screen sc : allScreens())
        if (sc.id == id && sc.kind == ScreenKind::Browser) {
            if (!canUse(sc)) {
                status = "that screen is locked: only its owner can change its page";
                return;
            }
            // on a screen for everyone, "localhost" is the host's computer (typed by the one who hosts): each sees it
            if (const std::string stream = localToStreamUrl(url); sc.shared && !stream.empty()) {
                if (!host) {
                    status = "only the host can show what runs on the host's computer";
                    return;
                }
                url = stream;
            }
            sc.url = url;
            if (sc.shared) session.updateScreen(sc);   // (anyone's: the host takes its address from anyone)
            else updateScreen(sc);
            if (!pageAllowed(url)) status = "that site is an unknown source: Settings > Browser lets it load";
        }
}

void App::updateScreen(const Screen& sc) {
    if (sc.shared) {
        session.updateScreen(sc);
        return;
    }
    for (Screen& l : localScreens)
        if (l.id == sc.id) l = sc;
}

void App::removeScreen(const Screen& sc) {
    if (sc.shared) session.removeScreen(sc.id);
    else std::erase_if(localScreens, [&](const Screen& l) { return l.id == sc.id; });
    for (int e = 0; e < 3; ++e)
        if (auto it = mirrorRT_.find(uint64_t(sc.id) * 4 + uint64_t(e)); it != mirrorRT_.end()) {
            glDeleteFramebuffers(1, &it->second.fbo), glDeleteTextures(1, &it->second.tex), glDeleteRenderbuffers(1, &it->second.depth);
            mirrorRT_.erase(it);
        }
}

mat4 App::windowXf(const Window& w) {
    // (behind others in its pile: farther off, a little higher, its title bar showing over theirs)
    return mat4::translate({w.vrPos[0], w.vrPos[1], w.vrPos[2]}) * quatMat({w.vrRot[0], w.vrRot[1], w.vrRot[2], w.vrRot[3]}) *
           mat4::translate({0, 0.05f * w.back, -0.22f * w.back});
}

void App::setWindowXf(Window& w, const mat4& m) {
    const Quat q = quatFromMat(m);
    w.vrPos[0] = m(0, 3), w.vrPos[1] = m(1, 3), w.vrPos[2] = m(2, 3);
    w.vrRot[0] = q.x, w.vrRot[1] = q.y, w.vrRot[2] = q.z, w.vrRot[3] = q.w;
}

mat4 App::handXf(int hand) const {
    const Pose p = localPose();
    return transformMat({p.handPos[hand], p.handRot[hand], 1});
}

void App::drawWindows3D() {
    const Pose p = localPose();
    int n = 0;
    std::set<int> counted;
    std::vector<Window*> shown;
    for (auto& w : windows_) {
        if (!w->open && w->shown > 0 && w->placed) shown.push_back(w.get());   // (going away)
        if (!w->open) continue;
        shown.push_back(w.get());
        if (!w->placed && w->id == "keyboard") placeKeyboard(*w);
        if (!w->placed && w->pile)   // (with the others of its pile)
            for (auto& o : windows_)
                if (o->open && o->placed && o->pile == w->pile && !w->placed)
                    std::copy(o->vrPos, o->vrPos + 3, w->vrPos), std::copy(o->vrRot, o->vrRot + 4, w->vrRot), w->placed = true;
        if (!w->placed) {   // before the eyes, a little to the side of the others open
            const vec3 fwd = normalize(vec3(qrot(p.headRot, {0, 0, -1}).x, 0, qrot(p.headRot, {0, 0, -1}).z));
            const float yaw = std::atan2(-fwd.x, -fwd.z) + float(n) * 0.45f;
            const vec3 at = v(p.headPos) + vec3(-std::sin(yaw), 0, -std::cos(yaw)) * 1.1f;
            w->vrPos[0] = at.x, w->vrPos[1] = v(p.headPos).y - 0.15f, w->vrPos[2] = at.z;
            const Quat q = yawQuat(yaw);
            w->vrRot[0] = q.x, w->vrRot[1] = q.y, w->vrRot[2] = q.z, w->vrRot[3] = q.w;
            w->placed = true;
        }
        n += !w->pile || counted.insert(w->pile).second;
        w->vrWidth = w->w / 900.0f * w->vrScale;   // (its size in pixels sets its size in the room: sizing it makes it bigger)
    }
    // the farthest back first (they blend); one opening swings out of the spot pressed, one closing sinks back and fades
    std::stable_sort(shown.begin(), shown.end(), [](const Window* a, const Window* b) { return a->back > b->back; });
    for (const Window* w : shown) {
        const float height = w->vrWidth * w->h / w->w, s = w->shown, left = 1 - s;
        mat4 m = windowXf(*w);
        float grow = 1, alpha = 1;
        if (s < 1 && w->open) {
            const float ease = left * left * left;                                    // (1 to 0, fast at first)
            grow = 0.2f + 0.8f * (1 - 2.2f * ease + 1.2f * left * left);              // (a little too big, then as it is)
            alpha = std::min(1.0f, s * 2.5f);
            const float tilt = 0.35f * ease;                                          // (half the angle it leans by)
            m = m * mat4::translate({w->fromX * ease, w->fromY * ease, 0.01f + 0.07f * std::sin(3.14159265f * s)}) *
                quatMat({std::sin(tilt), 0, 0, std::cos(tilt)});
        } else if (s < 1) {
            grow = 1 - 0.18f * left * left, alpha = s;
            m = m * mat4::translate({0, 0, -0.18f * left});
        }
        const float dim = 1 / (1 + 0.6f * std::max(0.0f, w->back)), tint[4] = {dim, dim, dim, 1};
        renderer_.panel(w->texture(), m * mat4::scale(vec3(w->vrWidth * grow, height * grow, 1)), alpha,
                        {w->vrWidth, height, w->frameless ? 0 : settings.cornerRadius * w->vrWidth / w->w, 15}, tint);
    }
}

void App::drawWindows2D(int sw, int sh) {
    static const bool clean = std::getenv("SPATIA_SHOT_CLEAN") && !cfg.screenshot.empty();
    if (clean) return;   // (dev aid: the world alone, for its picture)
    painter_.begin(sw, sh);
    for (auto& w : windows_) {   // (in VR they hang in the room instead: the window only mirrors the eye)
        if (!w->open || inVr()) continue;
        painter_.image(w->x, w->y, w->w, w->h, w->texture(), true, w->frameless ? 0 : settings.cornerRadius);
    }
    // the status line, the chat's last lines, the aim
    if (screen == Page::World) {
        if (!inVr() && captured_) {
            painter_.rect(float(sw) / 2 - 1, float(sh) / 2 - 6, 2, 12, {1, 1, 1, 0.7f});
            painter_.rect(float(sw) / 2 - 6, float(sh) / 2 - 1, 12, 2, {1, 1, 1, 0.7f});
            if (pointedEntity_ >= 0 && !pointedProp && !pointedScreen_) painter_.text(float(sw) / 2 + 14, float(sh) / 2 + 8, "E to press it", theme::dim);
            if (pointedScreen_ && !pointedProp)
                painter_.text(float(sw) / 2 + 14, float(sh) / 2 + 8,
                              heldScreen_[1] ? "E to let go"
                              : screenAim_[2].part == SpClose ? "click to take it down"
                              : screenAim_[2].part == SpEdge ? "drag to size it"
                              : screenAim_[2].part == SpBar || !browsers_.count(pointedScreen_) ? "drag to move it"
                              : "click to browse it; drag its bar to move it, its edges to size it",
                              theme::dim);
            if (penHand() == 1)
                painter_.text(float(sw) / 2 + 14, float(sh) / 2 + 8 + painter_.font().height(),
                              "click: draw, or paint the wall you look at; hold right: rub out (3 quick: all); the palette: click a colour, drag its bar to move it", theme::dim);
            if (cameraHand() == 1)
                painter_.text(float(sw) / 2 + 14, float(sh) / 2 + 8 + painter_.font().height(),
                              recCam_ ? "click to stop recording" : "click: a photo; hold: record; right click: turn it round", theme::dim);
            if (pointedProp) {
                auto it = session.props.find(pointedProp);
                std::string t = held_[1] == pointedProp ? "E to let go" : pointedPropEntity_ >= 0 ? "E to press it" : "E to pick up";
                if (it != session.props.end() && (it->second.owner == session.myId || host)) t += ", Delete to take away";
                painter_.text(float(sw) / 2 + 14, float(sh) / 2 + 8, t, theme::dim);
            }
        }
        const size_t from = isOpen("keyboard") && !inVr() ? chatLog.size() : chatLog.size() > 6 ? chatLog.size() - 6 : 0;   // (not under the keyboard)
        float y = float(sh) - 30 - float(chatLog.size() - from) * painter_.font().height();
        for (size_t i = from; i < chatLog.size(); ++i, y += painter_.font().height()) painter_.text(12, y, chatLog[i], {1, 1, 1, 0.85f});
        std::string top = session.serverName.empty() ? "" : session.serverName + " - " + std::to_string(session.peers.size() + 1) + " here";
        if (host) top += singleplayer_ ? std::string(home_ ? "  (only you)" : "  (singleplayer)") : "  (you host on port " + std::to_string(host->port()) + ")";
        if (voice_ && voice_->transmitting()) top += "  [mic]";
        painter_.text(12, 10, top, {1, 1, 1, 0.8f});
        if (browsing_) painter_.text(12, 10 + painter_.font().height(), "browsing the page: its keys and the mouse are its own, Esc to come back", {1, 0.85f, 0.5f, 1});
        else if (!captured_ && !menusOpen())
            painter_.text(12, 10 + painter_.font().height(), "click in the world to look around, Esc for the menu", theme::dim);
        else if (!inVr() && quickOnly())
            painter_.text(12, 10 + painter_.font().height(), "the game goes on: the keys walk while the ring is open", theme::dim);
    }
    if (rec_.recording()) {   // (not in the recording itself: it is taken before this)
        const int secs = int(rec_.seconds(now));
        char t[32];
        std::snprintf(t, sizeof t, "REC %d:%02d", secs / 60, secs % 60);
        const bool blink = std::fmod(now, 1.0) < 0.6;
        painter_.rect(float(sw) - 118, 12, 10, 10, {1, 0.2f, 0.2f, blink ? 1.0f : 0.3f});
        painter_.text(float(sw) - 102, 10, t, {1, 0.4f, 0.4f, 1});
    }
    if (now - shotFlash_ < 0.25) painter_.rect(0, 0, float(sw), float(sh), {1, 1, 1, float(0.35 * (1 - (now - shotFlash_) / 0.25))});
    if (!status.empty()) painter_.text(12, float(sh) - 24, status, theme::ok.r ? Rgba{1, 0.85f, 0.5f, 1} : theme::text);
    painter_.end();
}

void App::frame(double dt) {
    int sw, sh;
    glfwGetFramebufferSize(win_, &sw, &sh);
    glfwGetWindowSize(win_, &sw, &sh);
    int fw, fh;
    glfwGetFramebufferSize(win_, &fw, &fh);
    captureButtons();
    // the floating keyboard's keys (pressed last frame), as if typed
    typed_ += vkTyped_, backspace_ = backspace_ || vkBack_, enter_ = enter_ || vkEnter_, tab_ = tab_ || vkTab_;
    vkTyped_.clear(), vkBack_ = vkEnter_ = vkTab_ = false;
    input(dt);
    if (screen == Page::World) updatePen(dt), updateEditor(dt), updateWand(dt), updateMagnet(dt), updateMop();
    drawEditLabels();
    if (inVr()) {   // (on every page: the menus too)
        for (int s2 = 0; s2 < 2; ++s2) {   // a thumbstick held in a second: the right one levels the view, the left puts it back
            if (s2 == 1 && screen == Page::World && isOpen("emotions")) {   // (the quick ring open: the right stick's click is its)
                stickHeld_[1] = vr_->hands[1].stickClick ? 1e18 : -1;
                continue;
            }
            if (!vr_->hands[s2].stickClick) {   // (let go: a short click crouches, or stands up again)
                if (stickHeld_[s2] >= 0 && stickHeld_[s2] < 1e17 && now - stickHeld_[s2] < 0.4 && screen == Page::World) toggleCrouch();
                stickHeld_[s2] = -1;
            }
            else if (stickHeld_[s2] < 0) stickHeld_[s2] = now;
            else if (now - stickHeld_[s2] > 1.0) {
                if (s2 == 1) levelView();
                else resetView(), status = "the view is as the headset has it";
                stickHeld_[s2] = 1e18;   // (once, till let go)
            }
        }
    }
    if (levelAt > 0 && now >= levelAt) levelAt = 0, levelView();
    updateApi();
    updateOsc();
    {   // (dev aid: the view levelled at this frame)
        static const int levelShot = std::getenv("SPATIA_SHOT_LEVEL") ? std::atoi(std::getenv("SPATIA_SHOT_LEVEL")) : -1;
        static int frames = 0;
        if (++frames == levelShot) levelView();
    }   // (Settings' "Level the view": after a moment to look ahead)
    updateLoading();
    if (host) host->tick(now);
    session.tick(now);
    if (screen == Page::World) updateWorld(dt), updateVoice(), updateBrowsers();
    session.smooth(now, dt);   // (props drawn where they are going, between the host's word on them)
    if (voice_ && voice_->ready()) {   // the microphone cleaned (in the menus too: Settings shows it), then the mouth from it
        Voice::Processing& vp = voice_->processing;
        vp.echo = settings.echoCancel, vp.echoGuard = settings.echoGuard, vp.voiceOnly = settings.voiceOnly, vp.denoise = settings.denoise, vp.agc = settings.autoGain, vp.monitor = settings.hearMyself;
        vp.noiseDb = int(settings.noiseDb), vp.gateDb = settings.gateDb;
        std::copy(settings.eq, settings.eq + 5, vp.eq);
        voice_->micGain = settings.micGain;
        voice_->outGain = settings.masterVolume * settings.voiceVolume;
        voice_->process();
        lipsync_.update(voice_->recent(1024), float(dt));   // (silence unless a voice is going out: the mouth shut)
    }
    if (const char* f = std::getenv("SPATIA_TEST_VISEME"))   // (dev aid: a viseme held, to see the mouth)
        for (int k = 0; k < VISEME_COUNT; ++k)
            if (std::string(VISEME_NAMES[k]) == f) lipsync_.force(k, 1);
    pointer(dt);
    if (screen == Page::World || inVr()) pushHeld(dt);   // (what is held: nearer or farther)
    {   // the system's file dialog, closed: what it chose
        std::string chosen;
        if (dialog_.finished(chosen) && !chosen.empty() && dialogDone_) {
            auto done = std::move(dialogDone_);
            dialogDone_ = nullptr;
            done(chosen);
        }
    }
    easeGraphics(dt);
    {   // Settings > Video, as they are now (drawn_: eased where the graphics card can't keep up)
        Renderer::Look& lk = renderer_.look;
        lk.exposure = float(settings.brightness) / 100, lk.gamma = float(settings.gamma) / 100;
        lk.full = drawn_.lighting == 1, lk.fog = drawn_.fog, lk.soft = drawn_.softShadows;
        lk.shadowSize = drawn_.shadows == 0 ? 0 : 512 << drawn_.shadows;
        setTextureQuality(drawn_.textureQuality == 0 ? 512 : drawn_.textureQuality == 1 ? 1024 : 8192, drawn_.anisotropy);
        static bool f11Was = false;   // (F11: the whole screen, or a window)
        const bool f11 = glfwGetKey(win_, GLFW_KEY_F11) == GLFW_PRESS;
        if (f11 && !f11Was) settings.fullscreen = !settings.fullscreen, settings.save();
        f11Was = f11;
        setFullscreen(settings.fullscreen);
    }
    if (!shotOpen_.empty() && screen != Page::World && std::getenv("SPATIA_SHOT_MENUS")) {   // (dev aid: menus' windows in the picture)
        closeAll();
        for (const std::string& w : shotOpen_) openWindow(w);
        shotOpen_.clear();
    }
    stress();
    // the previews asked for (drawn into their pictures), then the windows' pictures
    updatePreviews();
    buildWindows();
    {   // (a click in the world, on the desktop, takes the mouse to look; beside the quick panel, it closes it first)
        static bool clickWas = false;
        const bool click = glfwGetMouseButton(win_, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
        if (screen == Page::World && !inVr() && !captured_ && !browsing_ && click) {
            double mx = 0, my = 0;
            glfwGetCursorPos(win_, &mx, &my);
            bool overWindow = false;
            for (auto& w : windows_)
                if (w->open && mx >= w->x && my >= w->y && mx < w->x + w->w && my < w->y + w->h) overWindow = true;
            const bool none = !menusOpen() && !overWindow;
            const bool beside = !clickWas && quickOnly() && !overWindow && !gui_.anyFocus();
            if (beside) closeAll();
            if (none || beside)
                glfwSetInputMode(win_, GLFW_CURSOR, GLFW_CURSOR_DISABLED), captured_ = true, glfwGetCursorPos(win_, &mouseX_, &mouseY_);
        }
        clickWas = click;
    }
    typed_.clear();
    backspace_ = enter_ = escape_ = tab_ = false;
    wheel_ = 0;

    levelRenderer_.beginFrame();
    levelRenderer_.occlusionAfter = drawn_.ambientOcclusion;   // (the post-processing's, over the whole frame)
    levelRenderer_.quality = {drawn_.shadows, drawn_.shadowDistance, drawn_.antialias, drawn_.softShadows, drawn_.reflections,
                              drawn_.globalIllumination, drawn_.foveation};
    GpuTimes::get().frame(now);
#ifdef SPATIA_VULKAN
    if (static const bool said = std::getenv("SPATIA_GPU_MEM") != nullptr; said) {   // (dev aid: what is in the GPU's memory, every 3 s)
        static double at = 0;
        if (now - at > 3) at = now, std::fprintf(stderr, "%s\n", vkgl::memoryReport().c_str());
    }
#endif
#ifdef SPATIA_VULKAN
    vkgl::dlssLight(inVr());   // (two big pictures a frame, 90 times a second: its lighter model takes less than half as long)
#endif
    if (inVr()) {
        // the computer's window: an eye at most 30 times a second, or nothing (said once a second, should it be covered or sized)
        const bool mirrored = settings.vrMirror > 0 || !cfg.screenshot.empty();
        const bool windowShown = !cfg.screenshot.empty() || now - windowAt_ >= (mirrored ? 1.0 / 30 : 1.0);
        const bool eyeShown = (mirrored && windowShown) || shotWanted_ || recWanted_ || (rec_.recording() && !recCam_);
        if (windowShown) windowAt_ = now;
        {   // the eyes' resolution (Settings > Video > Headset), once the slider has been let be
            if (settings.vrScale != vrScaleSeen_) vrScaleSeen_ = settings.vrScale, vrScaleAt_ = now;
            if (now - vrScaleAt_ > 0.6) vr_->setScale(float(settings.vrScale) / 100);
        }
        bool draw = false;
        if (vr_->beginFrame(draw)) {
            gpuFrame_.begin();
            findHeight();
            if (draw) castShadows(lastView_);
            gpuMark("shadow");
            if (draw)
                for (int e = 0; e < 2; ++e) {
                    VR::Eye& eye = vr_->eyes[e];
                    glBindFramebuffer(GL_FRAMEBUFFER, eye.fbo);
                    glViewport(0, 0, eye.width, eye.height);
                    glClearColor(0, 0, 0, 1);
                    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
                    View view;
                    const mat4 eyeWorld = trackXf() * mat4::translate(eye.pos) * VR::rotation(eye.rot);
                    view.view = rigidInverse(eyeWorld);
                    view.proj = VR::projection(eye.fov, 0.05f, 500);
                    view.eye = eyeWorld.transformPoint({0, 0, 0});
                    view.width = eye.width, view.height = eye.height, view.lens = true;
                    eye_ = e;
                    int pw = 0, ph = 0;
                    // (the effects: into a picture first; each eye has its own, DLSS's history too)
                    waterView(post_[e], view.eye);
                    const bool fx = post_[e].begin(eye.width, eye.height, drawn_, pw, ph, e, drawnRes_);
                    if (!fx) glBindFramebuffer(GL_FRAMEBUFFER, eye.fbo), glViewport(0, 0, eye.width, eye.height);
                    View drawn = view;
                    if (fx) drawn.width = pw, drawn.height = ph, post_[e].jitter(drawn);
                    renderMirrors(drawn, fx ? &post_[e] : nullptr);
                    if (fx) post_[e].bind();
                    else glBindFramebuffer(GL_FRAMEBUFFER, eye.fbo), glViewport(0, 0, eye.width, eye.height);
                    levelRenderer_.sameMoment = e == 1;
                    drawScene(drawn, true);
                    levelRenderer_.sameMoment = false;
                    gpuMark("things");
                    if (fx) post_[e].end(eye.fbo, eye.width, eye.height, drawn, drawn_);
                    gpuMark("effects");
                }
            if (eyeShown && draw) {   // the window (and what is taken from it: a screenshot, a video) shows an eye
                const VR::Eye& eye = vr_->eyes[settings.vrMirror == 2 ? 1 : 0];
                // (its middle, cut to the window's shape: not stretched)
                const float k = std::min(float(eye.width) / float(std::max(1, fw)), float(eye.height) / float(std::max(1, fh)));
                const int cw = int(float(fw) * k), ch = int(float(fh) * k), cx = (eye.width - cw) / 2, cy = (eye.height - ch) / 2;
                glBindFramebuffer(GL_READ_FRAMEBUFFER, eye.fbo);
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
                glBlitFramebuffer(cx, cy, cx + cw, cy + ch, 0, 0, fw, fh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
            }
            gpuMark("window");
            gpuFrame_.end();
            vr_->endFrame();
            gpuMark("headset");
        } else std::this_thread::sleep_for(std::chrono::milliseconds(8));   // (the headset off or not ready: nothing to draw, nothing to wait on)
        renderCamera();
        streamMyAvatar(1080);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, fw, fh);
        capture(fw, fh);
        if (settings.vrMirror > 0 || !cfg.screenshot.empty()) {
            if (eyeShown) drawWindows2D(sw, sh);
        } else if (windowShown) {
            glClearColor(0.05f, 0.06f, 0.08f, 1);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            painter_.begin(sw, sh);
            painter_.text(24, 24, "Playing in the headset", theme::text);
            painter_.text(24, 24 + painter_.font().height() * 1.4f, "To see it here too: Settings > Video > Headset", theme::dim);
            painter_.end();
        }
        shoot(fw, fh);
        gl::swapBuffers(win_, windowShown);
        return;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, fw, fh);
    glClearColor(0.05f, 0.06f, 0.08f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    {
        View view;
        if (screen == Page::World) {
            const Pose p = localPose();
            view.eye = v(p.headPos);
            view.view = mat4::lookDir(view.eye, qrot(p.headRot, {0, 0, -1}), {0, 1, 0});
        } else {   // (the start: black)
            view.eye = {0, 1.6f, 0};
            view.view = mat4::lookDir(view.eye, {0, 0, -1}, {0, 1, 0});
        }
        view.proj = mat4::perspective(float(settings.fov) * 3.14159265f / 180, float(fw) / float(std::max(1, fh)), 0.05f, 1000);
        view.width = fw, view.height = fh;
        gpuFrame_.begin();
        castShadows(view);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, fw, fh);
        if (screen == Page::World) eye_ = 0, lastView_ = view;
        // the effects (AO, bloom, anti-aliasing): the world drawn into a picture first, then through them
        int pw = 0, ph = 0;
        waterView(post_[0], view.eye);
        const bool fx = post_[0].begin(fw, fh, drawn_, pw, ph, 0, float(settings.renderScale) / 100 * drawnRes_);
        if (!fx) glBindFramebuffer(GL_FRAMEBUFFER, 0), glViewport(0, 0, fw, fh);
        if (fx) view.width = pw, view.height = ph, post_[0].jitter(view);
        if (screen == Page::World) {
            renderMirrors(view, fx ? &post_[0] : nullptr);
            if (fx) post_[0].bind();
            else glBindFramebuffer(GL_FRAMEBUFFER, 0), glViewport(0, 0, fw, fh);
            drawScene(view, true);
        }
        else {
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        }
        if (fx) post_[0].end(0, fw, fh, view, drawn_);
        gpuFrame_.end();
    }
    renderCamera();
    streamMyAvatar(1080);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, fw, fh);
    capture(fw, fh);
    drawWindows2D(sw, sh);
    shoot(fw, fh);
    gl::swapBuffers(win_);
}

// ---- the graphics eased by themselves (common/ease) ----

// this thread's own time on the processor (ms): waiting for the graphics card or the headset isn't in it
static double threadMs() {
#ifdef _WIN32
    FILETIME c, e, k, u;
    if (!GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u)) return 0;
    auto ms = [](const FILETIME& f) { return double((uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime) / 1e4; };
    return ms(k) + ms(u);
#else
    timespec t{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return double(t.tv_sec) * 1e3 + double(t.tv_nsec) / 1e6;
#endif
}

void App::easeGraphics(double dt) {
    const double cpu = threadMs(), took = cpu - easeCpuAt_;
    easeCpuAt_ = cpu;
    cpuMs_ += (std::clamp(took, 0.0, 200.0) - cpuMs_) * 0.05;
    static const int held = std::getenv("SPATIA_EASE") ? std::atoi(std::getenv("SPATIA_EASE")) : -1;   // (dev aid: held at this step)
    const int was = easeStep_;
    if (held >= 0) easeStep_ = held;
    else if (!settings.keepSmooth || !cfg.screenshot.empty()) {
        if (easeStep_) ease_.reset(now);
        easeStep_ = 0;
    } else {
        const double budget = inVr() ? vr_->period() * 1000 : 1000.0 / (settings.maxFps > 0 ? std::min(settings.maxFps, 60) : 60);
        // (the processor's to blame, or the world still coming in: a plainer picture wouldn't help)
        if (loading.on || screen != Page::World || cpuMs_ > budget * 0.85) ease_.pause(now);
        else ease_.frame(now, dt * 1000, budget, gpuFrame_.ms());
        if (now - easeMemoryAt_ > 1) {
            easeMemoryAt_ = now;
            int used = 0, total = 0, ramFree = 0, ramTotal = 0;
#ifdef SPATIA_VULKAN
            if (!vkgl::active() || !vkgl::vramBudget(used, total)) used = total = 0;
#endif
            if (!memoryNow(ramFree, ramTotal)) ramTotal = 0;
            if (ease_.memory(now, total - used, total, ramFree, ramTotal) && ease_.step() > was)
                chatLog.push_back(total > 0 && total - used < std::max(200, total / 20) ? "* Low on graphics memory: the graphics are lowered for now"
                                                                                      : "* Low on memory: the graphics are lowered for now");
        }
        easeStep_ = ease_.step();
    }
    if (easeStep_ != was) {
        std::cerr << "graphics eased: step " << was << " to " << easeStep_ << " (" << gpuFrame_.ms() << " ms on the graphics card)\n";
        if (easeStep_ > was && !easeSaid_ && !ease_.forMemory())
            easeSaid_ = true, chatLog.push_back("* The graphics are lowered a little to stay smooth (Settings > Video)");
    }
    drawn_ = eased(settings, easeStep_, PostFx::dlssHere(), drawnRes_);
}

// ---- screenshots and recordings ----

void App::captureButtons() {
    menuTap_ = false;
    if (static const char* rec = std::getenv("SPATIA_SHOT_RECORD"); rec) {   // (dev aid: "a,b": recorded from frame a to b, a picture at a)
        static int frames = 0, a = std::atoi(rec), b = std::strchr(rec, ',') ? std::atoi(std::strchr(rec, ',') + 1) : a + 60;
        ++frames;
        if (frames == a) toggleRecording(), shotWanted_ = true;
        if (frames == b) toggleRecording();
    }
    {   // the desktop's keys (Settings > Controls): F12 a picture, F9 a recording begun or ended
        static bool shotWas = false, recWas = false;
        const bool typing = gui_.anyFocus() || browsing_;
        const bool sk = !typing && held(win_, settings, Act::Screenshot), rk = !typing && held(win_, settings, Act::Record);
        if (sk && !shotWas) shotWanted_ = true;
        if (rk && !recWas) toggleRecording();
        shotWas = sk, recWas = rk;
    }
    if (!inVr()) return;
    const bool menu = vr_->hands[0].lower, trig = vr_->hands[0].trigger;
    if (menu && !menuWas_) menuDownAt_ = now, menuUsed_ = false;
    if (menu) {
        if (trig && !comboTrigWas_) {   // the trigger pressed, the menu button held
            comboTrigAt_ = now, comboTrigUsed_ = false, menuUsed_ = true;
            if (rec_.recording() || recWanted_) toggleRecording(), comboTrigUsed_ = true;   // (recording: this stops it)
        }
        if (trig && !comboTrigUsed_ && now - comboTrigAt_ >= 1.5) toggleRecording(), comboTrigUsed_ = true;   // (held: records)
        if (!trig && comboTrigWas_ && !comboTrigUsed_) shotWanted_ = true;   // (let go before that: a picture)
    }
    if (!menu && menuWas_ && !menuUsed_ && now - menuDownAt_ < 0.6) menuTap_ = true;
    menuWas_ = menu;
    if (menu && trig) trigBlocked_[0] = true;
    if (!trig) trigBlocked_[0] = false;
    comboTrigWas_ = menu && trig;
    if (!vr_->hands[1].trigger) trigBlocked_[1] = false;
    if (const int h = cameraHand(); h >= 0 && !(h == 0 && menu)) {   // (a camera in hand: its trigger is the camera's button)
        const bool t = vr_->hands[h].trigger;
        cameraButton(t);
        if (t) trigBlocked_[h] = true;   // (not a click on what its ray points at too)
    } else if (camWas_) cameraButton(false);
}

void App::toggleRecording() {
    if (recWanted_) {   // (asked for, not yet begun: no longer)
        recWanted_ = false;
        return;
    }
    if (!rec_.recording()) {
        recWanted_ = true;   // (begun by capture(), at the window's size)
        return;
    }
    const int secs = int(rec_.seconds(now));
    rec_.stop();
    recCam_ = 0;
    if (voice_ && voice_->ready()) voice_->recordSound(false);
    char len[32];
    std::snprintf(len, sizeof len, "%d:%02d", secs / 60, secs % 60);
    status = std::string("recording saved (") + len + "): " + rec_.path();
    chatLog.push_back("* " + status);
}

void App::capture(int fw, int fh) {
    if (const std::string e = rec_.error(); !e.empty()) status = e, chatLog.push_back("! " + e);
    auto stamp = [] {
        const std::time_t t = std::time(nullptr);
        char b[64];
        std::strftime(b, sizeof b, "Spatia_%Y-%m-%d_%H-%M-%S", std::localtime(&t));
        return std::string(b);
    };
    if (recWanted_) {
        recWanted_ = false;
        int w = fw, h = fh;
        if (w > 1920) h = int(int64_t(h) * 1920 / w), w = 1920;   // (at most 1920 wide)
        const std::string path = userFolder("Videos") + "/" + stamp() + ".avi";
        std::string err;
        if (rec_.start(path, w, h, now, err)) {
            if (voice_ && voice_->ready()) voice_->recordSound(true);
            status = "recording ... (" + path + ")";
        } else {
            status = "can't record: " + err;
        }
        chatLog.push_back("* " + status);
    }
    if (camShotWanted_ || (recCam_ && rec_.recording() && rec_.due(now))) {   // (through a camera's lens: its own picture)
        const bool shot = camShotWanted_ && camShown_ && camRT_.fbo, video = recCam_ && camShown_ == recCam_ && rec_.recording() && rec_.due(now);
        camShotWanted_ = false;
        if (shot || video) {
            Image img;
            img.w = camRT_.w, img.h = camRT_.h;
            img.rgba.resize(size_t(img.w) * size_t(img.h) * 4);
            glBindFramebuffer(GL_FRAMEBUFFER, camRT_.fbo);
            glReadPixels(0, 0, img.w, img.h, GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            for (size_t i = 3; i < img.rgba.size(); i += 4) img.rgba[i] = 255;   // (a picture, not see-through where the sky is)
            if (shot) {
                shotFlash_ = now;
                std::string path = userFolder("Pictures") + "/" + stamp() + "_camera";
                for (int n = 2; fs::exists(path + ".png"); ++n) path = userFolder("Pictures") + "/" + stamp() + "_camera_" + std::to_string(n);
                path += ".png";
                rec_.screenshot(video ? Image(img) : std::move(img), path);
                status = "photo: " + path;
                chatLog.push_back("* " + status);
            }
            if (video) {
                std::vector<float> heard, said;
                if (voice_ && voice_->ready()) voice_->takeSound(heard, said);
                rec_.frame(std::move(img), std::move(heard), std::move(said), now);
            }
        }
    }
    if (recCam_) {   // (the camera recording gone: the recording ends)
        if (!session.props.count(recCam_) && rec_.recording()) toggleRecording();
        if (!rec_.recording()) recCam_ = 0;
    }
    const bool shot = shotWanted_, video = !recCam_ && rec_.recording() && rec_.due(now);
    if (!shot && !video) return;
    Image img;
    img.w = fw, img.h = fh;
    img.rgba.resize(size_t(fw) * size_t(fh) * 4);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glReadPixels(0, 0, fw, fh, GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
    if (shot) {
        shotWanted_ = false, shotFlash_ = now;
        std::string path = userFolder("Pictures") + "/" + stamp();
        static std::string lastPath;
        static int same = 0;
        same = path == lastPath ? same + 1 : 0;   // (several in one second: _2, _3 ...)
        lastPath = path;
        if (same) path += "_" + std::to_string(same + 1);
        path += ".png";
        rec_.screenshot(video ? Image(img) : std::move(img), path);
        status = "screenshot: " + path;
        chatLog.push_back("* " + status);
    }
    if (video) {
        std::vector<float> heard, said;
        if (voice_ && voice_->ready()) voice_->takeSound(heard, said);
        rec_.frame(std::move(img), std::move(heard), std::move(said), now);
    }
}

void App::shoot(int fw, int fh) {
    if (static const bool log = std::getenv("SPATIA_STREAM_LOG") != nullptr; log) {   // (dev aid: how long frames take, with the avatar's stream's cost)
        static std::vector<float> ms;
        static double last = 0, told = 0;
        const double t = glfwGetTime();
        if (last > 0) ms.push_back(float((t - last) * 1000));
        last = t;
        if (t - told > 2 && !ms.empty()) {
            std::sort(ms.begin(), ms.end());
            std::fprintf(stderr, "[fps] %.0f a second, %.2f ms, the slowest hundredth %.2f ms, the slowest %.1f ms\n", double(ms.size()) / (t - told), ms[ms.size() / 2], ms[ms.size() * 99 / 100], ms.back());
#ifdef SPATIA_VULKAN
            if (vkgl::active()) {
                const vkgl::PresentStats p = vkgl::takeStats();
                const double n = std::max(1, p.frames);
                std::fprintf(stderr, "[fps] a frame: %.1f ms waiting for the GPU, %.1f submitting, %.1f handing over; %.0f draws, %.0f pipelines, %.0f renderings\n", p.fence / n,
                             p.submit / n, p.blit / n, double(p.draws) / n, double(p.pipelines) / n, double(p.renderings) / n);
            }
#endif
            ms.clear(), told = t;
        }
    }
    static const int at = std::getenv("SPATIA_SHOT_FRAMES") ? std::atoi(std::getenv("SPATIA_SHOT_FRAMES")) : 90;
    if (cfg.screenshot.empty()) return;
    // (with a view to stand at: the frames counted once in the world, not while it loads)
    if (std::getenv("SPATIA_SHOT_VIEW") && (session.state() != Session::State::Joined || loading.on)) return;
    {   // (dev aid: how long the frames took over the last third before the picture)
        static double since = 0;
        const double t = glfwGetTime();
        if (shots_ + 1 == at * 2 / 3) since = t;
        if (shots_ + 1 == at && since > 0) std::fprintf(stderr, "[shot] %.2f ms a frame\n", (t - since) * 1000 / (at - at * 2 / 3));
    }
    if (std::getenv("SPATIA_SHOT_CLEAN") && shots_ + 30 >= at && menusOpen()) closeAll();   // (dev aid: no window in the picture)
    if (++shots_ != at) return;   // dev aid: the window's picture, a moment in
    {   // (dev aid: where the picture was taken from, in Forma's coordinates (Z up), for its --view)
        const Pose p = localPose();
        const float cx = std::cos(pitch_), fx = -std::sin(yaw_) * cx, fy = std::sin(pitch_), fz = -std::cos(yaw_) * cx;
        std::fprintf(stderr, "[shot] from %.3f,%.3f,%.3f,%.3f,%.3f,%.3f\n", p.headPos.x, -p.headPos.z, p.headPos.y, p.headPos.x + fx, -(p.headPos.z + fz),
                     p.headPos.y + fy);
    }
    Image img;
    img.w = fw, img.h = fh;
    img.rgba.resize(size_t(fw) * size_t(fh) * 4);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glReadPixels(0, 0, fw, fh, GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
    Image flip = img;
    for (int y = 0; y < fh; ++y) std::copy(img.px(0, fh - 1 - y), img.px(0, fh - 1 - y) + size_t(fw) * 4, flip.px(0, y));
    savePng(cfg.screenshot, flip);
    quit_ = true;
}

int App::run() {
    settings.load();
    if (settings.horizon.size() == 16) {   // (the view as it was levelled last)
        std::copy(settings.horizon.begin(), settings.horizon.end(), horizon_.m);
        mat4 R = horizon_;
        R(0, 3) = R(1, 3) = R(2, 3) = 0;
        horizonQ_ = quatFromMat(R);
    }
    peerBook.load();
    modelHistory.load(dataDir() + "/model_history.json");
    hostCfg.load();
    if (!initWindow()) return 1;
    if (!painter_.init(cfg.assetsDir) || !renderer_.init()) {
        std::cerr << "can't set up drawing (shaders)\n";
        return 1;
    }
    {
        std::string err;
        if (levelRenderer_.init(err)) {
            std::cerr << "level: drawn by Animus (" << levelRenderer_.deviceName() << ")\n";
            world_.deferGpu = true;   // (Spatia's own copy of a level only if a mirror or the fallback asks for it)
        }
        else std::cerr << "level: drawn by Spatia (" << err << ")\n";
    }
    {
        Model m = loadDefaultAvatar(cfg.assetsDir);
        madeModels_[""] = std::make_shared<Model>(m);
        defaultAvatar_.bind(renderer_.upload(std::move(m)));
    }
    voice_ = std::make_unique<Voice>();
    std::string verr;
    if (voice_->init(verr)) {
        voice_->setInput(true, settings.micDevice);
        voice_->setOutput(true, settings.speakerDevice);
        session.onVoice = nullptr;
    } else {
        std::cerr << "voice: " << verr << "\n";
    }
    if (cfg.intro && !intro()) return 0;
    if (!cfg.screenshot.empty() && std::getenv("SPATIA_SHOT_MENU")) openMenuOnJoin_ = true;
    if (!cfg.screenshot.empty() && std::getenv("SPATIA_SHOT_MIRROR")) mirrorOnJoin_ = true;
    if (const char* w = std::getenv("SPATIA_SHOT_RULES"); w && !cfg.screenshot.empty()) askRules(w, true, "create", nullptr);   // (dev aid: a world's game rules asked)
    if (const char* o = std::getenv("SPATIA_SHOT_OPEN"); o && !cfg.screenshot.empty()) {   // (dev aid: windows open in the picture)
        std::string list = o;
        for (size_t a = 0, b; a < list.size(); a = b + 1) {
            b = list.find(',', a);
            if (b == std::string::npos) b = list.size();
            shotOpen_.push_back(list.substr(a, b - a));
        }
    }   // (dev aid: the menu in the picture)
    chars = characters::list();
    // a character from the command line, or the last one played
    for (const Character& c : chars)
        if ((!cfg.character.empty() && c.name == cfg.character) || (cfg.character.empty() && !cfg.join.empty() && c.id == settings.lastCharacter))
            selectCharacter(c);
    if (!me && !cfg.character.empty()) {
        std::string err;
        if (auto c = characters::create(cfg.character, err)) chars = characters::list(), selectCharacter(*c);
    }
    if (me && !cfg.avatar.empty()) {
        std::string err;
        if (characters::setAvatar(*me, cfg.avatar, err)) selectCharacter(*me);
        else std::cerr << "the avatar: " << err << "\n";
    }
    toStart();
    if (me) {
        if (cfg.join.empty() && !cfg.host && !cfg.single && !cfg.character.empty()) goHome();   // (said who: straight home)
        else if (!cfg.join.empty()) {
            const auto colon = cfg.join.rfind(':');
            join(cfg.join.substr(0, colon), colon == std::string::npos ? DEFAULT_PORT : uint16_t(std::atoi(cfg.join.c_str() + colon + 1)), cfg.password);
        } else if (cfg.host || cfg.single) {
            HostConfig hc = hostCfg;
            if (!cfg.level.empty()) hc.level = cfg.level;
            if (!cfg.password.empty()) hc.password = cfg.password;
            startHost(hc, cfg.single);
        }
    }
    double last = glfwGetTime();
    while (!quit_ && !glfwWindowShouldClose(win_)) {
        glfwPollEvents();
        now = glfwGetTime();
        const double dt = std::min(0.1, now - last);
        last = now;
        // voice from the others into the speakers
        if (voice_ && voice_->ready() && !session.onVoice)
            session.onVoice = [this](uint32_t from, const std::vector<uint8_t>& d) { voice_->receive(from, d.data(), d.size()); };
        frame(dt);
        if (settings.maxFps > 0 && !inVr()) {   // (a cap on frames a second: the rest of the frame's time slept)
            const double until = now + 1.0 / settings.maxFps;
            while (glfwGetTime() < until - 0.002) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    settings.save();
    peerBook.save();
    disconnect();
    return 0;
}

} // namespace spatia

namespace spatia {

App::ScreenFrame App::screenFrame(const Screen& sc) const {
    ScreenFrame f;
    f.below = settings.titleBarBelow;
    if (f.below) f.barY = -sc.h / 2 - SCREEN_BAR / 2, f.top = sc.h / 2, f.bottom = -sc.h / 2 - SCREEN_BAR;
    else f.barY = sc.h / 2 + SCREEN_BAR / 2, f.top = sc.h / 2 + SCREEN_BAR, f.bottom = -sc.h / 2;
    return f;
}

void App::setScreenPublic(const Screen& sc, bool pub) {
    for (ScreenHold& hd : screenHold_)
        if (hd.id == sc.id) hd = {};   // (it comes back with another id: let go of it)
    for (uint32_t& h : heldScreen_)
        if (h == sc.id) h = 0;
    if (pub && !sc.shared) {   // the eye opened: the host keeps it, everyone sees it
        if (session.state() != Session::State::Joined) return void(status = "not in an instance: nobody else to show it to");
        if (!session.policy.screens) return void(status = "this host doesn't allow screens for everyone");
        Screen copy = sc;
        removeScreen(sc);
        session.placeScreen(copy);
        status = "everyone sees it now";
    } else if (!pub && sc.shared && isOwner(sc)) {   // shut: only its owner's again, on this machine alone
        Screen copy = sc;
        copy.shared = false, copy.id = nextLocalScreen_++, copy.owner = session.myId;
        session.removeScreen(sc.id);
        session.screens.erase(sc.id);
        localScreens.push_back(copy);
        status = "only you see it now";
    }
}

bool App::holdingWith(int hand) const {
    return (magnetProp_ && magnetWas_ && held_[hand] && hand == const_cast<App*>(this)->magnetHand()) || screenHold_[hand].id || heldScreen_[hand] || (!dragging_.empty() && vrUiHand_ == hand && gui_.holding());
}

void App::pushHeld(double dt) {
    // along the pointer (its frame's -z): the held thing's offset moved, kept 30 cm .. 30 m (or where it already is)
    auto push = [](mat4& off, float delta) {
        if (delta == 0) return;
        const float d = -off(2, 3);
        const float nd = delta > 0 ? std::min(d + delta, std::max(d, 30.0f)) : std::max(d + delta, std::min(d, 0.3f));
        off = mat4::translate({0, 0, -(nd - d)}) * off;
    };
    // a barrel roll as the eyes see it: about the line from the eyes to its middle (radians; + clockwise as seen)
    const Pose me = localPose();
    const vec3 eye = v(me.headPos);
    auto roll = [&](mat4& off, const mat4& frame, float ang) {
        if (ang == 0) return;
        const mat4 world = frame * off;
        const vec3 c{world(0, 3), world(1, 3), world(2, 3)};
        vec3 k = c - eye;
        if (length(k) < 1e-4f) return;
        k = normalize(k);
        const float co = std::cos(ang), si = std::sin(ang), t = 1 - co;   // (Rodrigues: a turn about k)
        mat4 r;
        r(0, 0) = co + k.x * k.x * t, r(0, 1) = k.x * k.y * t - k.z * si, r(0, 2) = k.x * k.z * t + k.y * si;
        r(1, 0) = k.y * k.x * t + k.z * si, r(1, 1) = co + k.y * k.y * t, r(1, 2) = k.y * k.z * t - k.x * si;
        r(2, 0) = k.z * k.x * t - k.y * si, r(2, 1) = k.z * k.y * t + k.x * si, r(2, 2) = co + k.z * k.z * t;
        off = rigidInverse(frame) * (mat4::translate(c) * r * mat4::translate(-c) * world);
    };
    auto amount = [&](int hand, float d) -> float {   // (how far this frame: the wheel's notches, or the stick held)
        const float far = std::max(1.0f, d);
        if (!inVr()) return wheel_ * 0.15f * far;
        const float y = vr_->hands[hand].stick[1];
        return std::fabs(y) < 0.2f ? 0.0f : y * (1.0f + far * 0.8f) * float(dt);
    };
    auto turn = [&](int hand) -> float {   // (the stick left / right: slowly, 60 degrees a second at most)
        const float x = vr_->hands[hand].stick[0];
        return std::fabs(x) < 0.3f ? 0.0f : x * 1.05f * float(dt);
    };
    if (!inVr()) {   // the wheel: farther or nearer; with Ctrl, a roll (10 degrees a notch)
        if (wheel_ == 0) return;
        const bool ctrl = glfwGetKey(win_, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS || glfwGetKey(win_, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS;
        const float ang = ctrl ? wheel_ * 0.1745f : 0, dist = ctrl ? 0 : 1;
        ScreenHold& hd = screenHold_[2];
        if (hd.id && hd.part == SpBar) {
            push(hd.offset, amount(1, -hd.offset(2, 3)) * dist), roll(hd.offset, transformMat({me.headPos, me.headRot, 1}), ang), wheel_ = 0;
        } else if (heldScreen_[1]) {
            push(heldScreenOffset_[1], amount(1, -heldScreenOffset_[1](2, 3)) * dist);
            roll(heldScreenOffset_[1], transformMat({me.handPos[1], me.handRot[1], 1}), ang), wheel_ = 0;
        }
        return;
    }
    for (int h = 0; h < 2; ++h) {   // the holding controller's stick: forward away, back nearer; left / right a roll
        const mat4 hand = transformMat({me.handPos[h], me.handRot[h], 1});
        ScreenHold& hd = screenHold_[h];
        mat4* off = hd.id && hd.part == SpBar ? &hd.offset
                    : heldScreen_[h]          ? &heldScreenOffset_[h]
                    : !dragging_.empty() && vrUiHand_ == h && gui_.dragging(dragging_) ? &winHold_.offset
                                                                                       : nullptr;
        if (!off) continue;
        push(*off, amount(h, -(*off)(2, 3)));
        roll(*off, hand, turn(h));
    }
}

App::ScreenAim App::screenAt(vec3 o, vec3 d, float reach) const {
    ScreenAim best;
    best.t = reach;
    for (const Screen& sc : allScreens()) {
        const mat4 xf = transformMat(sc.xf);
        const mat4 inv = rigidInverse(xf);
        const vec3 lo = inv.transformPoint(o), ld = inv.transformPoint(o + d) - lo;
        if (std::fabs(ld.z) < 1e-6f || lo.z <= 0) continue;   // (from behind: only its back, nothing to hold)
        const float t = -lo.z / ld.z;
        if (t < 0 || t >= best.t) continue;
        const vec3 at = lo + ld * t;
        const ScreenFrame fr = screenFrame(sc);
        const float hw = sc.w / 2, bot = fr.bottom, top = fr.top, E = SCREEN_EDGE, B = SCREEN_BAR;
        if (at.x < -hw - E || at.x > hw + E || at.y < bot - E || at.y > top + E) continue;
        ScreenAim a;
        a.id = sc.id, a.t = t, a.lx = at.x, a.ly = at.y;
        const bool inBar = std::fabs(at.y - fr.barY) <= B / 2;
        // the bar's buttons, from the right (its very edge sizes it): X, eye, lock, pin, for those who may change it
        const float outer = fr.below ? bot : top;
        const int k = inBar && at.x > -hw && at.x < hw - E / 3 && std::fabs(at.y - outer) > E / 3 ? int((hw - at.x) / B) : -1;
        const int buttons = canChange(sc) ? 4 : 0;
        if (k >= 0 && k < buttons) a.part = k == 0 ? SpClose : k == 1 ? SpEye : k == 2 ? SpLock : SpPin;
        else {
            if (!sc.pinned) {   // (pinned: no edge sizes it)
                a.ex = at.x < -hw + E / 2 ? -1 : at.x > hw - E / 2 ? 1 : 0;
                a.ey = at.y < bot + E / 2 ? -1 : at.y > top - E / 2 ? 1 : 0;
            }
            a.part = a.ex || a.ey ? SpEdge : inBar ? SpBar : SpGlass;
            // a browser's bar: its grip at the left moves it, the rest (before the buttons) is its address
            if (a.part == SpBar && sc.kind == ScreenKind::Browser && at.x > -hw + B) a.part = SpAddress;
        }
        best = a;
    }
    if (!best.id) best.t = 0;
    return best;
}

bool App::screenPointer(int slot, vec3 o, vec3 d, const mat4& frame, bool pressed, bool down) {
    ScreenHold& hd = screenHold_[slot];
    screenAim_[slot] = screenAt(o, d, inVr() ? 6.0f : REACH * 2);
    const ScreenAim& a = screenAim_[slot];
    auto find = [&](uint32_t id) -> const Screen* {
        static Screen tmp;
        for (const Screen& sc : allScreens())
            if (sc.id == id) return &(tmp = sc);
        return nullptr;
    };
    if (hd.id && !down) {   // let go: where it ended up, sent
        if (const Screen* sc = find(hd.id)) updateScreen(*sc);
        hd = {};
        return false;
    }
    if (hd.id) {
        const Screen* cur = find(hd.id);
        if (!cur) return hd = {}, false;
        Screen sc = *cur;
        if (hd.part == SpEdge) {   // sized: the edge held follows the ray (on its plane as it was), the opposite one stays
            const mat4 xf0 = transformMat(hd.start.xf), inv = rigidInverse(xf0);
            const vec3 lo = inv.transformPoint(o), ld = inv.transformPoint(o + d) - lo;
            if (std::fabs(ld.z) > 1e-6f && -lo.z / ld.z > 0) {
                const vec3 at = lo + ld * (-lo.z / ld.z);
                const float dx = at.x - hd.lx, dy = at.y - hd.ly;
                float w = hd.start.w, h = hd.start.h, cx = 0, cy = 0;
                if (hd.ex) w = std::clamp(hd.start.w + float(hd.ex) * dx, 0.3f, 4.0f), cx = float(hd.ex) * (w - hd.start.w) / 2;
                if (hd.ey) h = std::clamp(hd.start.h + float(hd.ey) * dy, 0.3f, 4.0f), cy = float(hd.ey) * (h - hd.start.h) / 2;
                const vec3 p = xf0.transformPoint({cx, cy, 0});
                sc.w = w, sc.h = h, sc.xf.pos = {p.x, p.y, p.z};
            }
        } else {   // moved: kept where it was to the pointer, turned on every axis as it turns (as a held prop)
            const mat4 m = frame * hd.offset;
            sc.xf.pos = {m(0, 3), m(1, 3), m(2, 3)};
            sc.xf.rot = quatFromMat(m);
        }
        if (!sc.shared || now - propSent_ > PROP_RATE) updateScreen(sc);
        else session.screens[sc.id] = sc;   // (shown at once; sent at the props' rate)
        return true;
    }
    if (!pressed || !a.id) {
        if (pressed && editUrl_ && slot == 2) editUrl_ = 0;   // (a click elsewhere: the typing left)
        return false;
    }
    const Screen* sc = find(a.id);
    if (sc && a.part == SpAddress) {   // anyone may type another address (a shared one's too), unless it is locked
        if (!canUse(*sc)) {
            status = "that screen is locked: only its owner can change its page";
            return true;
        }
        if (inVr()) addressFor = sc->id, addressText = sc->url, openWindow("address");
        else editUrl_ = sc->id, urlText_ = sc->url, mouseWas_ = true;   // (the press that began it isn't a click away)
        return true;
    }
    if (pressed && editUrl_ && slot == 2) editUrl_ = 0;
    if (!sc || !canChange(*sc)) return false;
    if (a.part == SpClose) {
        removeScreen(*sc);
        return true;
    }
    if (a.part == SpPin || a.part == SpLock) {   // switched, and told (a shared one's: everyone sees it so)
        Screen c = *sc;
        if (a.part == SpPin) c.pinned = !c.pinned;
        else c.locked = !c.locked;
        updateScreen(c);
        status = a.part == SpPin ? (c.pinned ? "pinned: it stays where it is till unpinned" : "unpinned: it moves again")
                                 : (c.locked ? "locked: only you use it now" : "unlocked: anyone may use it");
        return true;
    }
    if (a.part == SpEye) {
        if (!isOwner(*sc)) status = "only its owner can hide it or show it";
        else setScreenPublic(*sc, !sc->shared);
        return true;
    }
    if (a.part == SpGlass && sc->kind == ScreenKind::Browser) return false;   // (the page's: clicked)
    if (sc->pinned) {   // (held by its bar, or a mirror's glass: it stays)
        status = "pinned: its pin on the title bar lets it move again";
        return true;
    }
    hd.id = sc->id, hd.part = a.part == SpEdge ? SpEdge : SpBar, hd.ex = a.ex, hd.ey = a.ey;
    hd.start = *sc, hd.lx = a.lx, hd.ly = a.ly;
    hd.offset = rigidInverse(frame) * transformMat(sc->xf);
    return true;
}

void App::drawScreenBars() {
    // each screen's title bar: what it is and whose, its X (lit when a pointer is on it); drawn into its own picture
    std::set<uint32_t> seen;
    for (const Screen& sc : allScreens()) {
        seen.insert(sc.id);
        auto& bw = screenBars_[sc.id];
        if (!bw) bw = std::make_unique<Window>("bar#" + std::to_string(sc.id), "", 400, 45);
        bw->w = std::clamp(std::round(sc.w * 320), 120.0f, 1400.0f), bw->h = std::round(SCREEN_BAR * 320);
        bool overBar = false;
        ScreenPart over = SpNone;   // (the button a pointer is on)
        for (int s = 0; s < 3; ++s) {
            const bool held = screenHold_[s].id == sc.id && screenHold_[s].part == SpBar;
            overBar = overBar || held || (screenAim_[s].id == sc.id && (screenAim_[s].part == SpBar || (screenAim_[s].part == SpGlass && sc.kind == ScreenKind::Mirror)));
            if (screenAim_[s].id == sc.id && (screenAim_[s].part == SpClose || screenAim_[s].part == SpPin || screenAim_[s].part == SpLock || screenAim_[s].part == SpEye))
                over = screenAim_[s].part;
        }
        std::string title = sc.kind == ScreenKind::Mirror ? "Mirror" : sc.url.empty() ? "Browser" : sc.url;
        if (sc.shared) title += sc.owner == session.myId ? "  (everyone sees it)" : session.peers.count(sc.owner) ? "  (" + session.peers.at(sc.owner).name + "'s)" : "  (shared)";
        int sw = 1280, sh = 760;
        glfwGetWindowSize(win_, &sw, &sh);
        bw->bind();
        painter_.begin(int(bw->w), int(bw->h));
        painter_.rect(0, 0, bw->w, bw->h, overBar ? theme::hover : theme::title);
        // the buttons, from the right: X, the eye, the lock, the pin (for those who may change it); for anyone else
        // only the lock, shown when it is locked
        const float B = SCREEN_BAR * bw->w / sc.w;   // (a button: as wide as the bar is high, in the bar's own pixels)
        const int buttons = canChange(sc) ? 4 : sc.locked ? 1 : 0;
        const float bx0 = bw->w - float(buttons) * B;   // (where the buttons begin)
        auto dot = [&](float x, float y, float r, Rgba c) { painter_.rect(x - r, y - r, 2 * r, 2 * r, c); };
        auto icon = [&](int k, ScreenPart part, bool on) {
            const float s = std::min(B, bw->h) - 6, x = bw->w - float(k + 1) * B + (B - s) / 2, y = (bw->h - s) / 2, cx = x + s / 2, cy = y + s / 2;
            const bool hot = over == part && part != SpNone;
            painter_.rect(x, y, s, s, part == SpClose ? (hot ? theme::bad : theme::button) : on ? theme::accent : hot ? theme::hover : theme::button);
            const Rgba ink = theme::text;
            if (part == SpClose) {
                for (int i = 0; i <= 10; ++i) {
                    const float t = s * (0.3f + 0.4f * float(i) / 10);
                    dot(x + t, y + t, 1.5f, ink), dot(x + s - t, y + t, 1.5f, ink);
                }
            } else if (part == SpEye) {   // an eye: open (everyone sees it), or shut (only its owner)
                for (int i = 0; i <= 16; ++i) {
                    const float u = float(i) / 16 * 2 - 1, dx = u * s * 0.36f, dy = (1 - u * u) * s * 0.22f;
                    if (on) dot(cx + dx, cy - dy, 1.2f, ink);
                    dot(cx + dx, cy + (on ? dy : dy * 0.6f), 1.2f, ink);
                }
                if (on) dot(cx, cy, s * 0.11f, ink);
                else
                    for (int l = -1; l <= 1; ++l) painter_.rect(cx + float(l) * s * 0.18f - 1, cy + s * 0.15f, 2, s * 0.13f, ink);
            } else if (part == SpLock || part == SpNone) {   // a padlock: shut, or its shackle up and open
                painter_.rect(cx - s * 0.26f, cy - s * 0.02f, s * 0.52f, s * 0.36f, ink);
                const float up = on ? 0 : s * 0.1f, top = cy - s * 0.3f - up;
                painter_.rect(cx - s * 0.18f, top, 2.5f, s * 0.3f, ink);
                if (on) painter_.rect(cx + s * 0.18f - 2.5f, top, 2.5f, s * 0.3f, ink);
                painter_.rect(cx - s * 0.18f, top, s * 0.36f, 2.5f, ink);
            } else if (part == SpPin) {   // a push pin: its head, its plate, its needle
                painter_.rect(cx - s * 0.12f, cy - s * 0.34f, s * 0.24f, s * 0.26f, ink);
                painter_.rect(cx - s * 0.25f, cy - s * 0.08f, s * 0.5f, 3, ink);
                painter_.rect(cx - 1, cy - s * 0.08f, 2, s * 0.42f, ink);
            }
        };
        if (canChange(sc)) icon(0, SpClose, false), icon(1, SpEye, sc.shared), icon(2, SpLock, sc.locked), icon(3, SpPin, sc.pinned);
        else if (sc.locked) icon(0, SpNone, true);
        if (sc.kind == ScreenKind::Browser) {   // a grip to hold it by, then its address (typed into where clicked)
            const float g = bw->h, fx = g + 2, fw = bx0 - 6 - fx;
            for (int k = 0; k < 3; ++k) painter_.rect(g * 0.25f, g * (0.3f + 0.2f * float(k)), g * 0.5f, 3, sc.pinned ? theme::accent : theme::dim);
            bool overAddr = false;
            for (int q = 0; q < 3; ++q) overAddr = overAddr || (screenAim_[q].id == sc.id && screenAim_[q].part == SpAddress);
            const bool typing = editUrl_ == sc.id;
            painter_.rect(fx, 5, fw, bw->h - 10, typing ? theme::field : overAddr && canUse(sc) ? theme::hover : Rgba{0.07f, 0.08f, 0.10f, 1});
            painter_.frame(fx, 5, fw, bw->h - 10, typing ? theme::accent : theme::line);
            std::string shown = typing ? urlText_ : sc.url.empty() ? "type an address" : sc.url;
            const float tw = painter_.font().width(shown), off = typing ? std::max(0.0f, tw - (fw - 24)) : 0;
            painter_.clip(fx + 4, 5, std::max(0.0f, fw - 8), bw->h - 10);
            painter_.text(fx + 8 - off, (bw->h - painter_.font().height()) / 2, shown, typing || !sc.url.empty() ? theme::text : theme::dim);
            if (typing && std::fmod(now, 1.0) < 0.6) painter_.rect(fx + 9 - off + tw, 10, 2, bw->h - 20, theme::text);
            painter_.unclip();
            if (sc.shared && !typing && fx + 16 + tw < fx + fw - 160) {
                const std::string whose = sc.owner == session.myId ? "everyone sees it" : session.peers.count(sc.owner) ? session.peers.at(sc.owner).name + "'s" : "shared";
                painter_.text(fx + fw - 8 - painter_.font().width(whose), (bw->h - painter_.font().height()) / 2, whose, theme::dim);
            }
        } else {
            painter_.clip(0, 0, std::max(0.0f, bx0 - 4), bw->h);
            painter_.text(12, (bw->h - painter_.font().height()) / 2, title, theme::text);
            painter_.unclip();
        }
        painter_.end();
        bw->unbind(sw, sh);
    }
    for (auto it = screenBars_.begin(); it != screenBars_.end();)
        it = seen.count(it->first) ? std::next(it) : screenBars_.erase(it);
    // a browser on an unknown site: what it would show, and why it doesn't
    for (const Screen& sc : allScreens()) {
        if (!blockedPages_.count(sc.id)) continue;
        auto& nw = notices_[sc.id];
        if (!nw) nw = std::make_unique<Window>("notice#" + std::to_string(sc.id), "", 800, 450);
        nw->w = 800, nw->h = std::clamp(std::round(800 * sc.h / std::max(0.1f, sc.w)), 200.0f, 1600.0f);
        int sw = 1280, sh = 760;
        glfwGetWindowSize(win_, &sw, &sh);
        nw->bind();
        painter_.begin(int(nw->w), int(nw->h));
        painter_.rect(0, 0, nw->w, nw->h, {0.10f, 0.08f, 0.08f, 1});
        float y = nw->h / 2 - 60;
        const bool stream = isStreamUrl(sc.url);
        for (const std::string& line : {std::string(stream ? "The host's own stream" : "An unknown source"), sc.url,
                                        std::string(stream ? "It runs on the host's computer: nothing of it loads until you say so." : "Only well-known sites load here."),
                                        std::string(stream ? "Settings > Browser > Show the host's streams plays it." : "Settings > Browser > Load unknown sources lets any site load.")}) {
            painter_.text((nw->w - painter_.font().width(line)) / 2, y, line, y == nw->h / 2 - 60 ? theme::bad : theme::text);
            y += painter_.lineH() + 6;
        }
        painter_.end();
        nw->unbind(sw, sh);
    }
    for (auto it = notices_.begin(); it != notices_.end();) it = blockedPages_.count(it->first) ? std::next(it) : notices_.erase(it);
}

} // namespace spatia

namespace spatia {

World* App::propScene(uint32_t id, const std::string& hash, mat4* xf) {
    auto it = propScenes_.find(id);
    if (it == propScenes_.end()) {
        if (!session.want(hash)) return nullptr;
        std::vector<uint8_t> bytes, forma;
        if (!assets::get(hash, bytes)) return nullptr;   // (not here yet: asked again next frame)
        PropScene ps;
        PropConfig cfg;
        std::vector<std::pair<std::string, std::string>> scripts;
        if (readProp(bytes, cfg, forma, scripts) && !forma.empty()) {
            auto w = std::make_unique<World>();
            std::string err;
            if (w->prop(renderer_, bytes, err) && w->hasEntities()) {
                ps.world = std::move(w), ps.scale = cfg.scale;
                for (const auto& [e, p] : propPoseState_[id]) ps.world->pose(renderer_, e, p);
            }
        }
        it = propScenes_.emplace(id, std::move(ps)).first;
    }
    if (!it->second.world) return nullptr;
    if (xf) {
        auto pr = session.props.find(id);
        *xf = (pr != session.props.end() ? transformMat(pr->second.shownSet ? pr->second.shown : pr->second.xf) : mat4()) * mat4::scale(it->second.scale);
    }
    return it->second.world.get();
}

int App::propEntityAt(uint32_t id, vec3 o, vec3 d, float reach, float* at) {
    if (at) *at = -1;
    auto pr = session.props.find(id);
    if (pr == session.props.end()) return -1;
    mat4 xf;
    World* w = propScene(id, pr->second.hash, &xf);
    if (!w) return -1;
    const mat4 inv = inverseMat(xf);
    const vec3 lo = inv.transformPoint(o), ld = inv.transformPoint(o + d) - lo;
    return w->entityAt(lo, ld, reach, true, at);
}

float App::usableAt(vec3 o, vec3 d, float reach, uint32_t& prop, int& entity) {
    prop = 0, entity = -1;
    if (session.state() == Session::State::Joined && !session.policy.interact) return -1;   // (only walking: nothing to press)
    float wt = -1;
    const int we = world_.entityAt(o, d, reach, true, &wt);
    // what is solid first: the level and its moving parts, and the props' (a button behind a prop isn't pressed)
    float wall = world_.rayHit(o, d, reach);
    if (wall < 0) wall = reach;
    struct Scene { uint32_t id; World* w; vec3 lo, ld; };
    std::vector<Scene> scenes;
    for (const auto& [pid, pr] : session.props) {
        mat4 xf;
        World* w = propScene(pid, pr.hash, &xf);
        if (!w) continue;
        const mat4 inv = inverseMat(xf);
        const vec3 lo = inv.transformPoint(o), ld = inv.transformPoint(o + d) - lo;
        scenes.push_back({pid, w, lo, ld});
        if (const float t = w->rayHit(lo, ld, wall); t >= 0 && t < wall) wall = t;
    }
    float best = std::min(reach, wall + World::PRESS_SLACK);
    if (we >= 0 && wt <= best) best = wt, entity = we;
    for (const Scene& sc : scenes) {
        float t;
        const int e = sc.w->entityAt(sc.lo, sc.ld, best, true, &t);
        if (e >= 0 && t <= best) best = t, prop = sc.id, entity = e;
    }
    return entity >= 0 ? best : -1;
}

} // namespace spatia

namespace spatia {

float App::bodyHeight() const {
    const AvatarPose* ap = myAvatar_.posture(posture);
    return std::clamp((myAvatar_.restEye.y + 0.12f) * (ap ? std::max(ap->eye, 0.25f) : 1.0f), 0.45f, 2.6f);
}

float App::madeCm(const std::string& key) const {
    auto it = madeModels_.find(key);
    return it != madeModels_.end() && it->second->stats.size.y > 0.05f ? it->second->stats.size.y * 100 : 170.0f;
}

std::shared_ptr<GpuModel> App::avatarAt(const std::string& key, float cm) {
    auto it = madeModels_.find(key);
    if (it == madeModels_.end()) return nullptr;
    const float made = madeCm(key);
    float k = cm > 0 ? cm / made : 1.0f;
    k = std::round(k * 200) / 200;   // (to half a percent: heights that near share one copy)
    const std::string name = key + "@" + std::to_string(int(k * 200));
    if (auto s = scaledModels_.find(name); s != scaledModels_.end()) return s->second;
    // the copy, made ready on a thread; then to the graphics card, one a frame
    std::erase_if(unscaled_, [](auto& f) { return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
    auto job = scaling_.find(name);
    if (job == scaling_.end()) {
        if (scaling_.size() + unscaled_.size() < 4)
            scaling_[name] = std::async(std::launch::async, [made = it->second, k] {
                Model m = *made;
                for (ModelMaterial& mt : m.materials) dropPictures(mt);
                m.extraTextures.clear(), m.lightmaps.clear();   // (the copy's pictures are shared)
                if (std::fabs(k - 1) >= 1e-4f) {   // scaled about its feet (the origin: where it stands)
                    const float M[16] = {k, 0, 0, 0, 0, k, 0, 0, 0, 0, k, 0, 0, 0, 0, 1};
                    transformModel(m, M);
                    m.stats.size = {m.stats.size.x * k, m.stats.size.y * k, m.stats.size.z * k};
                }
                packMorphs(m);
                return m;
            });
        return nullptr;
    }
    if (uploadedAt_ == now || job->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return nullptr;
    uploadedAt_ = now;
    if (scaledModels_.size() > 48) scaledModels_.clear();   // (never many: the heights in use)
    // its textures made once, for every height it is shown at: by a copy with no shape of its own
    std::shared_ptr<GpuModel>& base = scaledModels_[key + "@pictures"];
    if (!base) {
        const Model& all = *it->second;
        Model m;
        m.materials = all.materials, m.extraTextures = all.extraTextures, m.lightmaps = all.lightmaps, m.masks = all.masks;
        base = renderer_.upload(std::move(m));
        madePictures_.erase(key);   // (on the graphics card)
        return nullptr;   // (its shape the next frame)
    }
    Model m = job->second.get();
    scaling_.erase(job);
    return scaledModels_[name] = renderer_.upload(std::move(m), base);
}

void App::dropScaling(const std::function<bool(const std::string&)>& which) {
    for (auto it = scaling_.begin(); it != scaling_.end();)
        if (which(it->first)) unscaled_.push_back(std::move(it->second)), it = scaling_.erase(it);
        else ++it;
}

void App::sizeMyAvatar() {
    const std::string key = madeModels_.count("me") ? "me" : "";
    // the host's word once joined; else what I want, within the limits this host (or the default policy) sets
    const float want = me ? me->heightCm : 0;
    const float cm = session.state() == Session::State::Joined && session.myHeightCm > 0 ? session.myHeightCm
                                                                                          : avatarHeightCm(session.policy, madeCm(key), want);
    if (std::fabs(cm - myShownCm_) < 0.05f && myAvatar_.gpu && myShownKey_ == key) return;
    auto g = avatarAt(key, cm);
    if (!g) return;
    // (another avatar: its menu as it was left, not the last one's)
    const std::vector<uint8_t> params = myShownKey_ == key && myAvatar_.gpu ? myAvatar_.params() : me ? me->avatarParams : std::vector<uint8_t>{};
    myShownKey_ = key;
    myAvatar_ = Avatar();
    myAvatar_.bind(g);
    if (!params.empty()) myAvatar_.setParams(params);
    myShownCm_ = cm;
}

} // namespace spatia
