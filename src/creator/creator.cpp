#include "creator/creator.hpp"
#include "common/library.hpp"
#include "common/model.hpp"
#include "common/store.hpp"
#include "engine/gl.hpp"
#include "engine/image.hpp"
#include <GLFW/glfw3.h>
#include <algorithm>
#include <array>
#include <iterator>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <spawn.h>
extern char** environ;
#endif

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace spatia {

namespace {
constexpr float LEFT_W = 440, RIGHT_W = 400;
const char* TEST_CHARACTER = "Creator Test";   // (the game started as this one: nobody's own character changed)

Creator* self(GLFWwindow* w) { return static_cast<Creator*>(glfwGetWindowUserPointer(w)); }
std::string dropped;   // (a file dropped on the window, or named on the command line: taken next frame)

long long stampOf(const std::string& path) {
    std::error_code ec;
    if (path.empty() || !fs::exists(path, ec)) return 0;
    return (long long)fs::last_write_time(path, ec).time_since_epoch().count() ^ (long long)fs::file_size(path, ec);
}
std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
bool isPackageFile(const std::string& p) {
    const std::string e = lower(fs::path(p).extension().string());
    return e == ".avatar" || e == ".prop" || e == ".world";
}
vec3 v3of(const V3& a) { return {a.x, a.y, a.z}; }

// a program started beside this one, not waited for
bool startProgram(const std::string& exe, std::vector<std::string> args, std::string& error) {
    args.insert(args.begin(), exe);
#ifdef _WIN32
    std::wstring cl;
    for (const std::string& a : args) {
        std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, a.c_str(), -1, nullptr, 0)), L'\0');
        if (!w.empty()) MultiByteToWideChar(CP_UTF8, 0, a.c_str(), -1, w.data(), int(w.size())), w.pop_back();
        cl += (cl.empty() ? L"\"" : L" \"") + w + L"\"";
    }
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cl.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return error = "it wouldn't start", false;
    CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
    return true;
#else
    std::vector<char*> argv;
    for (std::string& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid;
    if (posix_spawnp(&pid, exe.c_str(), nullptr, nullptr, argv.data(), environ) != 0) return error = "it wouldn't start", false;
    return true;
#endif
}
// a file opened as the system opens it (a text editor for .json)
bool openInSystem(const std::string& path, std::string& error) {
#ifdef _WIN32
    std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0)), L'\0');
    if (!w.empty()) MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, w.data(), int(w.size())), w.pop_back();
    if (reinterpret_cast<intptr_t>(ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) return error = "no program opens it", false;
    return true;
#else
    return startProgram("xdg-open", {path}, error);
#endif
}
} // namespace

Creator::~Creator() = default;

Creator::GlfwGuard::~GlfwGuard() {
    if (w) glfwDestroyWindow(w), glfwTerminate();
}

bool Creator::init() {
    if (!glfwInit()) return std::fprintf(stderr, "glfwInit failed\n"), false;
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    win_ = glfw_.w = glfwCreateWindow(1400, 820, "Spatia Creator Companion", nullptr, nullptr);
    if (!win_) return std::fprintf(stderr, "could not create an OpenGL 3.3 window\n"), false;
    glfwMakeContextCurrent(win_);
    if (!gl::loadFunctions(reinterpret_cast<void* (*)(const char*)>(glfwGetProcAddress)))
        return std::fprintf(stderr, "this OpenGL lacks what Spatia needs (OpenGL 3.3 core)\n"), false;
    gl::swapInterval(1);
    glfwSetWindowUserPointer(win_, this);
    glfwSetCharCallback(win_, [](GLFWwindow* w, unsigned cp) {
        std::string& t = self(w)->typed_;
        if (cp < 0x80) t += char(cp);
        else if (cp < 0x800) t += char(0xC0 | cp >> 6), t += char(0x80 | (cp & 0x3F));
        else if (cp < 0x10000) t += char(0xE0 | cp >> 12), t += char(0x80 | (cp >> 6 & 0x3F)), t += char(0x80 | (cp & 0x3F));
        else t += char(0xF0 | cp >> 18), t += char(0x80 | (cp >> 12 & 0x3F)), t += char(0x80 | (cp >> 6 & 0x3F)), t += char(0x80 | (cp & 0x3F));
    });
    glfwSetKeyCallback(win_, [](GLFWwindow* w, int k, int, int action, int) {
        if (action == GLFW_RELEASE) return;
        Creator* a = self(w);
        if (k == GLFW_KEY_BACKSPACE) a->backspace_ = true;
        if (k == GLFW_KEY_ENTER || k == GLFW_KEY_KP_ENTER) a->enter_ = true;
        if (k == GLFW_KEY_ESCAPE && action == GLFW_PRESS) a->escape_ = true;
        if (k == GLFW_KEY_TAB) a->tab_ = true;
    });
    glfwSetScrollCallback(win_, [](GLFWwindow* w, double, double dy) { self(w)->wheel_ += float(dy); });
    glfwSetDropCallback(win_, [](GLFWwindow*, int n, const char** paths) {
        if (n > 0) dropped = paths[0];
    });
    {
        Image icon;
        if (loadPng(assets_ + "/textures/icon.png", icon) && icon.w > 0) {
            GLFWimage gi{icon.w, icon.h, icon.rgba.data()};
            if (glfwGetPlatform() != GLFW_PLATFORM_WAYLAND) glfwSetWindowIcon(win_, 1, &gi);
        }
    }
    if (!painter_.init(assets_) || !renderer_.init()) return std::fprintf(stderr, "the drawing couldn't start (assets: %s)\n", assets_.c_str()), false;
    left_.closable = right_.closable = false;
    left_.resizable = right_.resizable = false;
    return true;
}

int Creator::run(const std::string& openFirst) {
    dropped = openFirst;
    last_ = glfwGetTime();
    // dev aid: SPATIA_SHOT=file.png: the window's picture after SPATIA_SHOT_FRAMES frames (90), then quit;
    // SPATIA_SHOT_DEMO: an avatar walking and talking
    const char* shot = std::getenv("SPATIA_SHOT");
    const int shotAt = std::getenv("SPATIA_SHOT_FRAMES") ? std::atoi(std::getenv("SPATIA_SHOT_FRAMES")) : 90;
    for (int n = 1; !glfwWindowShouldClose(win_); ++n) {
        glfwPollEvents();
        frame();
        if (shot && n == shotAt) {
            int fw = 0, fh = 0;
            glfwGetFramebufferSize(win_, &fw, &fh);
            Image img;
            img.w = fw, img.h = fh;
            img.rgba.resize(size_t(fw) * size_t(fh) * 4);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glReadPixels(0, 0, fw, fh, GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
            Image flip = img;
            for (int y = 0; y < fh; ++y) std::copy(img.px(0, fh - 1 - y), img.px(0, fh - 1 - y) + size_t(fw) * 4, flip.px(0, y));
            savePng(shot, flip);
            break;
        }
        gl::swapBuffers(win_);
    }
    return 0;
}

// ---- the frame ----------------------------------------------------------------------------------------------------

void Creator::frame() {
    now_ = glfwGetTime();
    const float dt = float(std::clamp(now_ - last_, 0.0, 0.1));
    last_ = now_;
    int sw = 1400, sh = 820;
    glfwGetFramebufferSize(win_, &sw, &sh);
    if (sw <= 0 || sh <= 0) return;

    // what is waiting: a file dropped, a dialog closed, the model saved again in Forma, the manifest edited
    if (!dropped.empty()) {
        const std::string p = dropped;
        dropped.clear();
        if (isPackageFile(p)) {
            std::string err;
            if (Project::open(p, proj_, err)) haveProject_ = true, loaded("opened " + fs::path(p).filename().string());
            else status_ = err, statusBad_ = true;
        } else {
            pathField_ = p;   // (a model: what to make of it is asked)
            haveProject_ = false;
            status_ = "Make " + fs::path(p).filename().string() + " into an avatar, a prop or a world (left).";
            statusBad_ = false;
        }
    }
    if (dialogDone_) {
        std::string path;
        if (dialog_.finished(path)) {
            auto done = std::move(dialogDone_);
            dialogDone_ = nullptr;
            if (!path.empty()) done(path);
        }
    }
    watchModel();
    if (!manifestTemp_.empty() && stampOf(manifestTemp_) != manifestStamp_) {   // (saved in the text editor)
        manifestStamp_ = stampOf(manifestTemp_);
        std::vector<uint8_t> b;
        json j;
        if (readFileBytes(manifestTemp_, b, 4u << 20)) j = json::parse(b.begin(), b.end(), nullptr, false);
        if (j.is_object()) proj_.setManifest(j), loaded(std::string(proj_.manifestFile()) + " changed");
        else status_ = std::string(proj_.manifestFile()) + " as saved isn't JSON: fix it and save again", statusBad_ = true;
    }

    // the panels' input: the mouse over them, the keys to both (only a focused field takes them)
    double mx, my;
    glfwGetCursorPos(win_, &mx, &my);
    int ww = sw, wh = sh;
    glfwGetWindowSize(win_, &ww, &wh);
    const float sx = ww > 0 ? float(sw) / float(ww) : 1, sy = wh > 0 ? float(sh) / float(wh) : 1;
    mx *= sx, my *= sy;
    const bool down = glfwGetMouseButton(win_, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
    left_.x = 0, left_.y = 0, left_.w = LEFT_W, left_.h = float(sh);
    right_.x = float(sw) - RIGHT_W, right_.y = 0, right_.w = RIGHT_W, right_.h = float(sh);
    auto input = [&](Window& w) {
        UiInput in;
        in.time = now_;
        if (!orbiting_ && mx >= w.x && my >= w.y && mx < w.x + w.w && my < w.y + w.h) {
            in.over = true;
            in.x = float(mx - w.x), in.y = float(my - w.y);
            in.down = down, in.pressed = down && !mouseWas_, in.released = !down && mouseWas_;
            in.wheel = wheel_;
        }
        in.typed = typed_, in.backspace = backspace_, in.enter = enter_, in.escape = escape_, in.tab = tab_;
        return in;
    };
    const UiInput inL = input(left_), inR = input(right_);

    // the 3D view between the panels: orbited by the mouse, its model moved on
    const int vx = int(LEFT_W), vw = std::max(1, sw - int(LEFT_W + RIGHT_W));
    orbit(vx, 0, vw, sh);
    if (falling_ && dt > 0) {   // a prop dropped: the host's own falling, onto the floor (y 0)
        if (stepPropFall(propXf_, propVel_, propCfg_, gpu_ ? gpu_->model.stats : ModelStats{}, dt, [](float, float, float) { return 0.0f; }))
            falling_ = false;
    }
    if (scripts_) {   // its scripts (a world's, a prop's): run here as the host runs them
        scripts_->update(dt);
        for (int i : scripts_->takeChanged())
            if (i >= 0 && i < int(scripts_->poses().size())) world_.pose(renderer_, i, scripts_->poses()[size_t(i)]);
    }
    if (voice_ && voice_->ready()) {   // the microphone's sound, cleaned, made into visemes (nothing is sent anywhere)
        voice_->process();
        voice_->takePackets();
        lipsync_.update(voice_->recent(1024), dt);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, sw, sh);
    glClearColor(0.06f, 0.07f, 0.09f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    viewport(vx, 0, vw, sh);

    // the panels, drawn into their pictures, then laid over the screen
    for (auto [w, in, body] : {std::tuple<Window*, const UiInput*, int>{&left_, &inL, 0}, {&right_, &inR, 1}}) {
        w->bind();
        gui_.begin(*w, *in);
        if (body == 0) packagePanel(gui_);
        else testPanel(gui_);
        gui_.end();
        w->unbind(sw, sh);
    }
    glDisable(GL_DEPTH_TEST);
    painter_.begin(sw, sh);
    painter_.image(left_.x, left_.y, left_.w, left_.h, left_.texture(), true);
    painter_.image(right_.x, right_.y, right_.w, right_.h, right_.texture(), true);
    // the status line, over the view
    if (!status_.empty()) {
        painter_.rect(float(vx), float(sh) - painter_.lineH() - 8, float(vw), painter_.lineH() + 8, {0, 0, 0, 0.55f});
        painter_.text(float(vx) + 10, float(sh) - painter_.lineH() - 4, status_, statusBad_ ? theme::bad : theme::text);
    }
    if (!haveProject_) {
        const std::string s = "Drop a model (.forma, .fbx, .obj, .gltf, .glb) or a package (.avatar, .prop, .world) here";
        painter_.text(float(vx) + (float(vw) - painter_.font().width(s)) / 2, float(sh) / 2, s, theme::dim);
    } else if (!modelError_.empty()) {
        painter_.text(float(vx) + 16, 16, "Can't show it: " + modelError_, theme::bad);
    }
    painter_.end();

    mouseWas_ = down;
    typed_.clear(), backspace_ = enter_ = tab_ = escape_ = false, wheel_ = 0;
}

void Creator::orbit(int x, int y, int w, int h) {
    double mx, my;
    glfwGetCursorPos(win_, &mx, &my);
    int ww = 1, wh = 1, fw = 1, fh = 1;
    glfwGetWindowSize(win_, &ww, &wh);
    glfwGetFramebufferSize(win_, &fw, &fh);
    mx *= double(fw) / std::max(1, ww), my *= double(fh) / std::max(1, wh);
    const bool inside = mx >= x && mx < x + w && my >= y && my < y + h;
    const bool l = glfwGetMouseButton(win_, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS, r = glfwGetMouseButton(win_, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS,
               m = glfwGetMouseButton(win_, GLFW_MOUSE_BUTTON_MIDDLE) == GLFW_PRESS;
    if (!orbiting_ && inside && (l || r || m) && !mouseWas_) orbiting_ = true, orbitX_ = mx, orbitY_ = my;
    if (orbiting_ && !(l || r || m)) orbiting_ = false;
    if (orbiting_) {
        const float dx = float(mx - orbitX_), dy = float(my - orbitY_);
        orbitX_ = mx, orbitY_ = my;
        if (l) camYaw_ -= dx * 0.008f, camPitch_ = std::clamp(camPitch_ + dy * 0.006f, -1.4f, 1.5f);
        else {   // panning: the point looked at moves across the view
            const vec3 right{std::cos(camYaw_), 0, -std::sin(camYaw_)};
            camAt_ = camAt_ - right * (dx * camDist_ * 0.0015f) + vec3(0, 1, 0) * (dy * camDist_ * 0.0015f);
        }
    }
    if (inside && wheel_ != 0) camDist_ = std::clamp(camDist_ * std::pow(0.88f, wheel_), 0.2f, 2000.0f);
}

void Creator::viewport(int x, int y, int w, int h) {
    glViewport(x, y, w, h);
    glEnable(GL_SCISSOR_TEST);
    glScissor(x, y, w, h);
    View v;
    v.width = w, v.height = h;
    v.eye = camAt_ + vec3(std::sin(camYaw_) * std::cos(camPitch_), std::sin(camPitch_), std::cos(camYaw_) * std::cos(camPitch_)) * camDist_;
    v.view = mat4::lookDir(v.eye, normalize(camAt_ - v.eye), {0, 1, 0});
    v.proj = mat4::perspective(0.9f, float(w) / float(std::max(1, h)), std::max(0.02f, camDist_ * 0.01f), std::max(500.0f, camDist_ * 40));
    renderer_.beginScene(v, float(now_));
    renderer_.sky();
    if (!worldShown_) renderer_.floor(60);
    if (haveProject_ && proj_.kind == PackKind::World && worldShown_) {
        world_.draw(renderer_);
        const float mark[4] = {0.2f, 0.9f, 0.4f, 1};   // the spawn: where players start
        const V3 s = world_.spawn();
        renderer_.box(mat4::translate({s.x, s.y + 0.9f, s.z}) * mat4::scale(vec3(0.35f, 1.8f, 0.35f)), mark, 0.6f);
    } else if (haveProject_ && proj_.kind == PackKind::Avatar && gpu_) {
        // how it moves: standing, walking round, turning on the spot
        V3 feet{0, 0, 0};
        float yaw = 0;
        if (motion_ == 1) {   // round a circle as wide as it is tall (a little more), at a walking pace for its size
            const float tall = std::max(0.3f, gpu_->model.max.y - gpu_->model.min.y), R = tall * 1.2f;
            walkAngle_ = std::fmod(float(now_) * 0.9f, 6.2832f);
            feet = {R * std::cos(walkAngle_), 0, -R * std::sin(walkAngle_)}, yaw = walkAngle_;
        } else if (motion_ == 2) yaw = float(now_) * 0.8f;
        Pose p = desktopPose(avatar_, feet, yaw, 0, false);
        // the mouth
        std::array<float, VISEME_COUNT> vis{};
        if (mouth_ == 1) vis = lipsync_.weights();
        else if (mouth_ == 2) {   // a demo: one viseme after another, opening and closing as speech does
            static const int seq[] = {V_AA, V_E, V_IH, V_OH, V_OU, V_PP, V_FF, V_TH, V_DD, V_KK, V_CH, V_SS, V_NN, V_RR};
            const double t = now_ * 3.0;
            const int k = int(t) % int(std::size(seq));
            vis[size_t(seq[k])] = float(std::sin((t - std::floor(t)) * 3.14159));
        } else if (mouth_ == 3) vis[size_t(std::clamp(viseme_, 0, VISEME_COUNT - 1))] = 1;
        float talk = 0;
        for (int k = 0; k < VISEME_COUNT; ++k) p.visemes[k] = uint8_t(std::clamp(vis[size_t(k)], 0.0f, 1.0f) * 255), talk = std::max(talk, vis[size_t(k)]);
        if (talk > 0.1f) p.flags |= POSE_TALKING;
        static double lastPose = 0;
        const float pdt = float(std::clamp(now_ - lastPose, 0.0, 0.1));
        lastPose = now_;
        const std::vector<mat4> bones = avatar_.bones(p, pdt);
        renderer_.setLights({});
        renderer_.addLights(avatar_.lights(bones));
        DrawState st;
        st.bones = &bones, st.morphs = &avatar_.morphs(p, now_), st.parts = &avatar_.parts(), st.textures = &avatar_.textures(), st.hues = &avatar_.hues();
        st.shaders = true;
        renderer_.draw(*gpu_, avatar_.root(p), st);
    } else if (haveProject_ && proj_.kind == PackKind::Prop && gpu_) {
        renderer_.setLights({});
        if (propEntities_) world_.draw(renderer_, transformMat(propXf_));
        else renderer_.draw(*gpu_, transformMat(propXf_), nullptr, true);
    }
    glDisable(GL_SCISSOR_TEST);
}

// ---- the package --------------------------------------------------------------------------------------------------

void Creator::ask(bool save, const std::string& title, const std::string& name, const std::vector<std::string>& kinds,
                  std::function<void(const std::string&)> done) {
    std::string dir = proj_.path.empty() ? (proj_.modelSource.empty() ? std::string() : fs::path(proj_.modelSource).parent_path().string())
                                         : fs::path(proj_.path).parent_path().string();
    if (FileDialog::available() && dialog_.start(save, title, dir, name, kinds)) {
        dialogDone_ = std::move(done);
        return;
    }
    // no system dialog: the path typed
    typingPath_ = true, pathSave_ = save, pathDone_ = std::move(done);
    pathField_ = dir.empty() ? name : (fs::path(dir) / name).string();
}

void Creator::newFrom(PackKind k) {
    auto make = [this, k](const std::string& model) {
        std::string err;
        Project p;
        if (!Project::create(k, model, p, err)) return void((status_ = err, statusBad_ = true));
        proj_ = std::move(p);
        haveProject_ = true;
        modelStamp_ = stampOf(model);
        loaded(std::string("a new ") + Project::kindName(k) + " from " + fs::path(model).filename().string());
    };
    if (!pathField_.empty() && !typingPath_ && fs::is_regular_file(pathField_)) {   // (the model dropped)
        const std::string m = pathField_;
        pathField_.clear();
        return make(m);
    }
    const std::vector<std::string> kinds = k == PackKind::World ? std::vector<std::string>{".forma"}
                                                                : std::vector<std::string>{".forma", ".fbx", ".obj", ".gltf", ".glb"};
    ask(false, k == PackKind::World ? "The world's level (.forma)" : "The model", "", kinds, make);
}

void Creator::openPackage() {
    ask(false, "Open a package", "", {".avatar", ".prop", ".world"}, [this](const std::string& p) {
        std::string err;
        if (!Project::open(p, proj_, err)) return void((status_ = err, statusBad_ = true));
        haveProject_ = true;
        loaded("opened " + fs::path(p).filename().string());
    });
}

void Creator::loaded(const std::string& what) {
    status_ = what, statusBad_ = false;
    fileSel_ = -1;
    showModel();
    recheck();
}

void Creator::recheck() {
    report_ = proj_.check();
    checkedAt_ = now_;
}

void Creator::showModel() {
    gpu_.reset();
    scripts_.reset();
    world_.flat();
    worldShown_ = propEntities_ = falling_ = false;
    modelError_.clear();
    const std::vector<uint8_t> bytes = proj_.bytes();
    std::string err;
    if (proj_.kind == PackKind::World) {
        Model m;
        if (!world_.level(renderer_, bytes, err)) return void(modelError_ = err);
        worldShown_ = true;
        if (loadModel(bytes, m, err, {}, true)) {   // (its box: the camera put over it)
            camAt_ = (v3of(m.min) + v3of(m.max)) * 0.5f;
            camDist_ = std::max(4.0f, length(v3of(m.max) - v3of(m.min)) * 0.8f), camPitch_ = 0.6f;
        }
        // its scripts: the level's entities and the world's own
        const json wj = proj_.manifest();
        std::vector<std::pair<std::string, std::string>> ws;
        if (wj.contains("scripts") && wj.at("scripts").is_array())
            for (const json& s : wj.at("scripts"))
                if (s.is_string())
                    if (auto it = proj_.files.find(s.get<std::string>()); it != proj_.files.end())
                        ws.push_back({it->first, std::string(it->second.begin(), it->second.end())});
        auto lv = proj_.files.find(proj_.modelFile());
        auto sc = std::make_unique<WorldScripts>();
        if (lv != proj_.files.end() && sc->load(lv->second, ws, err)) scripts_ = std::move(sc);
        return;
    }
    Model m;
    if (!loadModel(bytes, m, err)) return void(modelError_ = err);
    const V3 lo = m.min, hi = m.max;
    gpu_ = renderer_.upload(std::move(m));
    if (proj_.kind == PackKind::Avatar) {
        avatar_ = Avatar();
        avatar_.bind(gpu_);
        camAt_ = {0, std::max(0.3f, (hi.y - lo.y) * 0.55f), 0};
        camDist_ = std::max(1.2f, (hi.y - lo.y) * 1.8f), camYaw_ = 3.14159f + 0.5f, camPitch_ = 0.1f;
        motion_ = 0;
        if (std::getenv("SPATIA_SHOT_DEMO")) {   // (dev aid: walking and talking, the camera back to see it)
            motion_ = 1, mouth_ = 2;
            const float tall = std::max(0.3f, hi.y - lo.y);
            camAt_ = {0, tall * 0.5f, 0}, camDist_ = tall * 4.2f, camPitch_ = 0.45f;
        }
        return;
    }
    // a prop: where it stands, its entities and scripts
    std::vector<uint8_t> forma;
    std::vector<std::pair<std::string, std::string>> scripts;
    propCfg_ = PropConfig();
    readProp(bytes, propCfg_, forma, scripts);
    propXf_ = Transform();
    propXf_.scale = propCfg_.scale;
    propVel_ = {};
    if (!forma.empty() && world_.prop(renderer_, bytes, err) && world_.hasEntities()) propEntities_ = true;
    auto sc = std::make_unique<WorldScripts>();
    if (!forma.empty() && sc->load(forma, scripts, err)) scripts_ = std::move(sc);
    const float size = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z}) * propCfg_.scale;
    camAt_ = {0, (hi.y + lo.y) * 0.5f * propCfg_.scale, 0};
    camDist_ = std::max(1.0f, size * 2.2f), camYaw_ = 0.7f, camPitch_ = 0.35f;
}

void Creator::watchModel() {
    if (!haveProject_ || !watch_ || proj_.modelSource.empty()) return;
    static double lastLook = 0;
    if (now_ - lastLook < 1) return;
    lastLook = now_;
    const long long st = stampOf(proj_.modelSource);
    if (st == 0 || st == modelStamp_) return;
    if (modelStamp_ == 0) return void(modelStamp_ = st);
    modelStamp_ = st;
    std::string err;
    if (proj_.reloadModel(err)) loaded(fs::path(proj_.modelSource).filename().string() + " was saved again: read again");
    else status_ = err, statusBad_ = true;
}

void Creator::editManifest() {
    const std::string dir = cacheDir() + "/creator";
    ensureDir(dir);
    manifestTemp_ = dir + "/" + proj_.manifestFile();
    const std::string s = proj_.manifest().dump(2);
    writeFileBytes(manifestTemp_, std::vector<uint8_t>(s.begin(), s.end()));
    manifestStamp_ = stampOf(manifestTemp_);
    std::string err;
    if (openInSystem(manifestTemp_, err)) status_ = std::string("editing ") + proj_.manifestFile() + ": save it there and it is read back here", statusBad_ = false;
    else status_ = "can't open an editor (" + err + "): " + manifestTemp_, statusBad_ = true;
}

std::string Creator::signer() const {
    const std::vector<Character> cs = characters::list();
    if (signWith_ >= 1 && signWith_ <= int(cs.size())) return cs[size_t(signWith_ - 1)].file();
    if (signWith_ == int(cs.size()) + 1) return signFile_;
    return {};
}

void Creator::save(bool as) {
    auto write = [this](const std::string& to) {
        std::string err;
        PackReport r;
        std::string target = to;
        if (fs::path(target).extension() != Project::extension(proj_.kind)) target += Project::extension(proj_.kind);
        if (!proj_.save(target, signer(), r, err)) return void((status_ = err, statusBad_ = true));
        report_ = r, checkedAt_ = now_;
        status_ = "saved " + fs::path(target).filename().string() + " (" + proj_.signature.text() + ")" + (r.ok() ? "" : ": it has errors"),
        statusBad_ = !r.ok();
    };
    if (!as && !proj_.path.empty()) return write(proj_.path);
    const std::string base = !proj_.modelSource.empty() ? fs::path(proj_.modelSource).stem().string() : std::string(Project::kindName(proj_.kind));
    ask(true, std::string("Save the ") + Project::kindName(proj_.kind), base + Project::extension(proj_.kind), {Project::extension(proj_.kind)}, write);
}

void Creator::playInSpatia() {
    if (proj_.path.empty() || proj_.dirty) return void((status_ = "save it first", statusBad_ = true));
    if (!report_.ok()) return void((status_ = "it has errors: the game would refuse it", statusBad_ = true));
#ifdef _WIN32
    const std::string game = (fs::path(programDir_) / "spatia.exe").string();
#else
    const std::string game = (fs::path(programDir_) / "spatia").string();
#endif
    std::vector<std::string> args = {"--no-intro", "--character", TEST_CHARACTER};
    std::string err;
    if (proj_.kind == PackKind::Avatar) args.insert(args.end(), {"--avatar", proj_.path, "--single"});
    else if (proj_.kind == PackKind::World) args.insert(args.end(), {"--single", "--level", proj_.path});
    else {   // a prop: into the player's props, then placed from the game's Place menu
        std::string kept;
        if (!library::importFile(LibKind::Prop, proj_.path, kept, err)) return void((status_ = err, statusBad_ = true));
        args.push_back("--single");
    }
    if (!startProgram(game, args, err)) return void((status_ = "Spatia " + err + " (" + game + ")", statusBad_ = true));
    status_ = proj_.kind == PackKind::Prop ? "Spatia started: place it with Esc > Place > Props" : "Spatia started, as \"" + std::string(TEST_CHARACTER) + "\"";
    statusBad_ = false;
}

void Creator::packagePanel(Gui& g) {
    if (typingPath_) {   // (no system file dialog here: the path typed)
        g.heading(pathSave_ ? "Save as" : "Open");
        g.field("path", pathField_, false, "a file's full path");
        g.row(2);
        if (g.button("Cancel")) typingPath_ = false, pathField_.clear();
        if (g.button("OK", !pathField_.empty(), theme::accent)) {
            typingPath_ = false;
            auto done = std::move(pathDone_);
            const std::string p = pathField_;
            pathField_.clear();
            if (done) done(p);
        }
        g.endRow();
        return;
    }
    if (dialog_.busy()) g.note("A file dialog is open.");
    if (!haveProject_) {
        g.heading("Make a package");
        if (!pathField_.empty()) g.note("From " + fs::path(pathField_).filename().string() + ":", theme::text);
        if (g.bigButton("New Avatar", "it walks, talks and has its own menu")) newFrom(PackKind::Avatar);
        if (g.bigButton("New Prop", "players place it: it falls, has buttons")) newFrom(PackKind::Prop);
        if (g.bigButton("New World", "a level from Forma: doors, lifts, scripts")) newFrom(PackKind::World);
        g.separator();
        if (g.bigButton("Open a Package", "change one, sign it, try it out")) openPackage();
        g.note("Save a model from Forma, then drop it on this window.");
        return;
    }
    const std::string kind = Project::kindName(proj_.kind);
    g.heading(std::string(1, char(std::toupper(kind[0]))) + kind.substr(1) + (proj_.dirty ? "  (changed)" : ""));
    g.label(proj_.path.empty() ? "not saved yet" : fs::path(proj_.path).filename().string(), theme::dim);
    const PackSignature& s = proj_.signature;
    g.note(s.text(), s.state == PackSignature::Valid ? theme::ok : s.state == PackSignature::Broken ? theme::bad : theme::dim);

    g.separator();
    g.label(proj_.kind == PackKind::World ? "Level: " + proj_.modelFile() : "Model: " + proj_.modelFile());
    if (!proj_.modelSource.empty()) g.note("from " + proj_.modelSource);
    g.check("Read it again when it is saved", watch_);
    g.row(2);
    if (g.button("Read Again", !proj_.modelSource.empty())) {
        std::string err;
        if (proj_.reloadModel(err)) loaded("model read again");
        else status_ = err, statusBad_ = true;
    }
    if (g.button("Other Model...")) {
        ask(false, "The model", "", proj_.kind == PackKind::World ? std::vector<std::string>{".forma"} : std::vector<std::string>{".forma", ".fbx", ".obj", ".gltf", ".glb"},
            [this](const std::string& p) {
                std::string err;
                if (proj_.reloadModel(err, p)) modelStamp_ = stampOf(p), loaded("model now " + fs::path(p).filename().string());
                else status_ = err, statusBad_ = true;
            });
    }
    g.endRow();

    // the manifest's usual fields; all of it in a text editor
    g.separator();
    g.label(proj_.manifestFile());
    json m = proj_.manifest();
    bool changed = false;
    auto num = [&](const char* key, const char* label, double def, double lo, double hi, int dec) {
        double v = m.contains(key) && m.at(key).is_number() ? m.at(key).get<double>() : def;
        g.row(2);
        g.label(label);
        if (g.number(std::string("m.") + key, v, lo, hi, dec)) m[key] = v, changed = true;
        g.endRow();
    };
    if (proj_.kind == PackKind::Avatar) {
        num("scale", "Scale", 1, 0.001, 1000, 3);
        g.note("as Unity's import scale: 0.19 shows a model made 5 units tall at 1 m");
    } else if (proj_.kind == PackKind::Prop) {
        const bool hadPhysics = m.contains("physics") && m.at("physics").is_object();
        json& ph = m["physics"];
        if (!ph.is_object()) ph = json::object();
        num("scale", "Scale", 1, 0.001, 1000, 3);
        auto pnum = [&](const char* key, const char* label, double def, double lo, double hi) {
            double v = ph.contains(key) && ph.at(key).is_number() ? ph.at(key).get<double>() : def;
            g.row(2);
            g.label(label);
            if (g.number(std::string("p.") + key, v, lo, hi, 2)) ph[key] = v, changed = true;
            g.endRow();
        };
        pnum("mass", "Mass (kg)", 1, 0.01, 10000);
        pnum("friction", "Friction", 0.5, 0, 1);
        pnum("bounce", "Bounce", 0.2, 0, 1);
        // (as common/prop reads it: "physics" given means it falls, unless it says "gravity": false)
        bool grav = ph.contains("gravity") && ph.at("gravity").is_boolean() ? ph.at("gravity").get<bool>() : hadPhysics;
        bool grab = m.value("grab", true);
        if (g.check("Falls (gravity)", grav)) ph["gravity"] = grav, changed = true;
        if (g.check("Anyone can pick it up", grab)) m["grab"] = grab, changed = true;
        if (ph.empty()) m.erase("physics");
    } else {
        json& sp = m["spawn"];
        if (!sp.is_array() || sp.size() != 3) sp = json::array({0, 0, 0});
        g.label("Spawn (where players start, Forma's x y z)", theme::dim);
        g.row(3);
        for (int k = 0; k < 3; ++k) {
            double v = sp[size_t(k)].is_number() ? sp[size_t(k)].get<double>() : 0;
            if (g.number("spawn" + std::to_string(k), v, -100000, 100000, 2)) sp[size_t(k)] = v, changed = true;
        }
        g.endRow();
    }
    if (changed) {
        proj_.setManifest(m);
        status_ = std::string(proj_.manifestFile()) + " changed", statusBad_ = false;
        if (proj_.kind == PackKind::Prop) showModel();
    }
    const char* more = proj_.kind == PackKind::Avatar ? " (toggles, visemes, scripts ...)" : proj_.kind == PackKind::Prop ? " (name, materials, scripts ...)"
                                                                                                                  : " (objects, scripts ...)";
    if (g.button("Edit " + std::string(proj_.manifestFile()) + more)) editManifest();

    // the files in it
    g.separator();
    std::vector<std::string> rows;
    std::vector<std::string> names;
    for (const auto& [n, d] : proj_.files) rows.push_back(n + "   " + humanBytes(d.size())), names.push_back(n);
    g.label("Files (" + std::to_string(rows.size()) + ")");
    const int k = g.list("files", rows, fileSel_, 7);
    if (k >= 0) fileSel_ = k;
    g.row(3);
    if (g.button("Add File...")) {
        ask(false, "A file to put in it", "", {}, [this](const std::string& p) {
            std::string err;
            const std::string e = lower(fs::path(p).extension().string());
            const std::string name = e == ".js" ? "scripts/" + fs::path(p).filename().string()
                                   : (e == ".png" || e == ".jpg" || e == ".jpeg") ? "textures/" + fs::path(p).filename().string() : "";
            if (!proj_.addFile(p, name, err)) return void((status_ = err, statusBad_ = true));
            if (e == ".js") {   // a script: run as it is named in the manifest's "scripts"
                json mm = proj_.manifest();
                if (!mm.contains("scripts") || !mm.at("scripts").is_array()) mm["scripts"] = json::array();
                const std::string n = name.empty() ? fs::path(p).filename().string() : name;
                if (std::find(mm["scripts"].begin(), mm["scripts"].end(), n) == mm["scripts"].end()) mm["scripts"].push_back(n);
                proj_.setManifest(mm);
            }
            loaded("added " + fs::path(p).filename().string());
        });
    }
    const bool canRemove = fileSel_ >= 0 && fileSel_ < int(names.size()) && names[size_t(fileSel_)] != proj_.manifestFile() &&
                           names[size_t(fileSel_)] != proj_.modelFile();
    if (g.button("Remove", canRemove)) proj_.removeFile(names[size_t(fileSel_)]), loaded("removed " + names[size_t(fileSel_)]);
    if (g.button("Check")) recheck(), status_ = report_.ok() ? "checked: fine" : "checked: it has errors", statusBad_ = !report_.ok();
    g.endRow();

    // what the game will say of it
    g.separator();
    if (checkedAt_ >= 0) {
        g.label(report_.ok() ? "The game takes it" : "The game would refuse it", report_.ok() ? theme::ok : theme::bad);
        size_t shown = 0;
        for (const auto& e : report_.errors)
            if (shown++ < 12) g.note(e, theme::bad);
        for (const auto& w : report_.warnings)
            if (shown++ < 18) g.note(w, {1, 0.8f, 0.35f, 1});
        for (const auto& i : report_.info)
            if (shown++ < 26) g.note(i);
    }

    // signed and saved
    g.separator();
    std::vector<std::string> who = {"Not signed"};
    for (const Character& c : characters::list()) who.push_back(c.name);
    who.push_back(signFile_.empty() ? "A .character file..." : fs::path(signFile_).filename().string());
    const int before = signWith_;
    signWith_ = std::clamp(signWith_, 0, int(who.size()) - 1);
    g.stepper("Sign as", who, signWith_);
    if (signWith_ != before && signWith_ == int(who.size()) - 1 && signFile_.empty())
        ask(false, "The character that signs it", "", {".character"}, [this](const std::string& p) { signFile_ = p; });
    g.note("Signing says it is yours, with your character's own key. Never share a .character file.");
    g.row(2);
    if (g.button("Save", true, theme::accent)) save(false);
    if (g.button("Save As...")) save(true);
    g.endRow();
    g.row(2);
    if (g.button("Into My Library", !proj_.path.empty() && !proj_.dirty)) {
        std::string err, kept;
        const LibKind lk = proj_.kind == PackKind::Avatar ? LibKind::Avatar : proj_.kind == PackKind::Prop ? LibKind::Prop : LibKind::World;
        if (library::importFile(lk, proj_.path, kept, err)) status_ = "in your Spatia library: " + kept, statusBad_ = false;
        else status_ = err, statusBad_ = true;
    }
    if (g.button("Play in Spatia", !proj_.path.empty() && !proj_.dirty)) playInSpatia();
    g.endRow();
    g.separator();
    if (g.button("Close")) haveProject_ = false, proj_ = Project(), gpu_.reset(), scripts_.reset(), world_.flat(), worldShown_ = false, status_.clear();
}

// ---- trying it out ------------------------------------------------------------------------------------------------

void Creator::testPanel(Gui& g) {
    if (!haveProject_) {
        g.heading("Try it out");
        g.note("Make or open a package: it is shown here, and every feature of it can be tried.");
        g.separator();
        g.note("The view: drag to turn round it, right-drag to move, the wheel to come nearer.");
        return;
    }
    // the press buttons of its entities (a world's, a prop's): pressed as a player would
    auto entities = [&] {
        if (!scripts_) return;
        const WorldEntities& w = scripts_->world();
        int n = 0;
        for (int i = 0; i < scripts_->count(); ++i)
            if (w.usable(i)) {
                if (!n++) g.label("Press (as a player would)");
                const auto& pr = w.entities[size_t(i)].props;
                if (g.button(pr.targetname.empty() ? pr.classname + " " + std::to_string(i) : pr.targetname)) scripts_->use(i);
            }
        if (!n) g.note("No entities to press.");
        for (size_t k = scripts_->errors.size() > 6 ? scripts_->errors.size() - 6 : 0; k < scripts_->errors.size(); ++k) g.note(scripts_->errors[k], theme::bad);
    };
    if (proj_.kind == PackKind::World) {
        g.heading("World");
        if (!worldShown_) return g.note("It couldn't be shown.", theme::bad);
        const V3 s = world_.spawn();
        char b[96];
        std::snprintf(b, sizeof b, "Spawn (green): %.1f %.1f %.1f", s.x, s.y, s.z);
        g.label(b, theme::dim);
        if (g.button("Look at the spawn")) camAt_ = {s.x, s.y + 1, s.z}, camDist_ = 6;
        g.separator();
        entities();
        return;
    }
    if (!gpu_) return g.note("It couldn't be shown.", theme::bad);
    const Model& m = gpu_->model;
    char b[160];
    std::snprintf(b, sizeof b, "%u triangles, %zu bones, %zu materials, %u textures", m.stats.triangles, m.bones.size(), m.materials.size(), m.stats.textures);
    g.note(b);
    std::snprintf(b, sizeof b, "%.2f x %.2f x %.2f m", m.max.x - m.min.x, m.max.y - m.min.y, m.max.z - m.min.z);
    g.note(b);
    if (proj_.kind == PackKind::Prop) {
        g.heading("Prop");
        std::snprintf(b, sizeof b, "%.2f kg, friction %.2f, bounce %.2f%s%s", propCfg_.mass, propCfg_.friction, propCfg_.bounce,
                      propCfg_.gravity ? ", falls" : ", stays where put", propCfg_.grab ? "" : ", only its owner moves it");
        g.note(b);
        g.row(3);
        if (g.button("Drop")) {
            propXf_.pos = {0, 1.5f, 0}, propVel_ = {}, falling_ = propCfg_.gravity;
            if (!propCfg_.gravity) status_ = "it doesn't fall (gravity off in prop.json)", statusBad_ = false;
        }
        if (g.button("Throw")) {
            propXf_.pos = {0, 1.2f, 0}, propVel_ = {2.5f, 3.0f, -1.5f}, falling_ = propCfg_.gravity;
            if (!propCfg_.gravity) status_ = "it doesn't fall (gravity off in prop.json)", statusBad_ = false;
        }
        if (g.button("Reset")) propXf_.pos = {}, propVel_ = {}, falling_ = false;
        g.endRow();
        g.separator();
        entities();
        return;
    }

    // an avatar: how it moves, its mouth, its menu
    g.heading("Avatar");
    std::snprintf(b, sizeof b, "%s, %s", avatar_.humanoidBody() ? "a humanoid body (arms, legs: walks)" : "head and hands only",
                  avatar_.config.blink >= 0 ? "blinks" : "doesn't blink");
    g.note(b);
    int vis = 0;
    for (int k = 0; k < VISEME_COUNT; ++k) vis += avatar_.config.visemes[k] >= 0;
    std::snprintf(b, sizeof b, "visemes: %d of %d found%s", vis, int(VISEME_COUNT), vis ? "" : " (the mouth won't move)");
    g.note(b, vis ? theme::dim : theme::bad);
    if (avatar_.script) g.note(avatar_.script->running() ? "its scripts run" : "its scripts stopped: " + avatar_.script->lastError,
                               avatar_.script->running() ? theme::dim : theme::bad);
    if (g.stepper("Motion", {"Standing", "Walking round", "Turning"}, motion_) || (motion_ == 1 && camDist_ < 1)) {
        const float tall = std::max(0.3f, m.max.y - m.min.y);   // (the camera back far enough to see the circle walked)
        camAt_ = {0, tall * 0.5f, 0};
        camDist_ = motion_ == 1 ? tall * 4.2f : std::max(1.2f, tall * 1.8f);
        camPitch_ = motion_ == 1 ? 0.45f : 0.1f;
    }
    const int mouthWas = mouth_;
    g.stepper("Mouth", {"Shut", "Microphone", "Demo talking", "One viseme"}, mouth_);
    if (mouth_ == 1 && mouthWas != 1 && !voice_) {   // the microphone, opened only when it is asked for
        voice_ = std::make_unique<Voice>();
        if (!voice_->init(voiceError_)) voice_.reset();
        else voice_->setInput(true, ""), voice_->transmit(true);
    }
    if (mouth_ != 1 && voice_) voice_.reset();
    if (mouth_ == 1) {
        if (!voice_) g.note("no microphone: " + voiceError_, theme::bad);
        else g.meter("Voice", voice_->voiceLevel());
    }
    if (mouth_ == 3) {
        std::vector<std::string> names(VISEME_NAMES, VISEME_NAMES + VISEME_COUNT);
        g.stepper("Viseme", names, viseme_);
        if (avatar_.config.visemes[viseme_] < 0) g.note("this avatar has no shape for it", theme::bad);
    }
    AvatarConfig& c = avatar_.config;
    if (!c.toggles.empty()) {
        g.separator();
        g.label("Toggles");
        for (size_t i = 0; i < c.toggles.size(); ++i) {
            bool on = c.toggles[i].on;
            if (g.check(c.toggles[i].name + (c.toggles[i].expression ? "  (face)" : ""), on)) avatar_.setToggle(i, on);
        }
    }
    if (!c.choices.empty()) {
        g.separator();
        for (size_t i = 0; i < c.choices.size(); ++i) {
            int v = c.choices[i].value;
            if (g.stepper(c.choices[i].name, c.choices[i].options, v)) avatar_.setChoice(i, v);
        }
    }
    if (!c.sliders.empty()) {
        g.separator();
        for (AvatarSlider& s : c.sliders) g.slider(s.name, s.value, 0, 1);
    }
    for (size_t i = 0; i < c.puppets.size(); ++i) {
        g.separator();
        g.label(c.puppets[i].name);
        float x = c.puppets[i].x, y = c.puppets[i].y;
        if (g.pad("puppet" + std::to_string(i), x, y, c.puppets[i].labels, 180)) avatar_.setPuppet(i, x, y);
    }
    bool anyLight = false;
    for (AvatarLight& l : c.lights)
        if (l.own) {
            if (!anyLight) g.separator(), g.label("Lights"), anyLight = true;
            g.check(l.name, l.on);
        }
    if (!c.params.empty()) {
        g.separator();
        g.label("Params (what its scripts read; the local API sets them)");
        for (AvatarParam& p : c.params) g.slider(p.name, p.value, 0, 1);
    }
}

} // namespace spatia
