#include "common/game_rules.hpp"
#include "common/forma_pack.hpp"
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
// Forma, where it is: FORMA_PROGRAM, beside this program, on the PATH, where Forma installs itself (~/.local/bin), or a
// build of it beside Spatia's sources ("" none)
std::string formaProgram(const std::string& programDir) {
#ifdef _WIN32
    const char* exe = "forma.exe";
    const char sep = ';';
#else
    const char* exe = "forma";
    const char sep = ':';
#endif
    std::error_code ec;
    auto runnable = [&](const fs::path& p) { return fs::is_regular_file(p, ec); };
    if (const char* f = std::getenv("FORMA_PROGRAM"); f && runnable(f)) return f;
    if (runnable(fs::path(programDir) / exe)) return (fs::path(programDir) / exe).string();
    if (const char* path = std::getenv("PATH"))
        for (std::string rest = path; !rest.empty();) {
            const size_t k = rest.find(sep);
            const std::string dir = rest.substr(0, k);
            rest = k == std::string::npos ? "" : rest.substr(k + 1);
            if (!dir.empty() && runnable(fs::path(dir) / exe)) return (fs::path(dir) / exe).string();
        }
#ifdef _WIN32
    for (const char* v : {"ProgramFiles", "LOCALAPPDATA"})
        if (const char* d = std::getenv(v); d && runnable(fs::path(d) / "Forma" / exe)) return (fs::path(d) / "Forma" / exe).string();
#else
    if (const char* home = std::getenv("HOME"); home && runnable(fs::path(home) / ".local/bin" / exe)) return (fs::path(home) / ".local/bin" / exe).string();
#endif
    if (runnable(fs::path(SPATIA_SOURCE_ASSETS) / "../../Forma/build" / exe)) return fs::weakly_canonical(fs::path(SPATIA_SOURCE_ASSETS) / "../../Forma/build" / exe, ec).string();
    return "";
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
        // (SPATIA_SHOT_WHEN=file: the picture whenever that file appears, which is then taken away; the program goes on)
        static const char* when = std::getenv("SPATIA_SHOT_WHEN");
        std::error_code wec;
        const bool asked = when && fs::exists(when, wec);
        if (shot && (asked || (!when && n == shotAt))) {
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
            if (!when) break;
            fs::remove(when, wec);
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
    watchFormaEdits();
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
        const std::string s = "Drop a model (.scena, .forma, .fbx, .obj, .glb) or a package here";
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
    // the poser: a bone clicked, a gizmo dragged (else the view turns as ever)
    if (inside && wheel_ != 0) camDist_ = std::clamp(camDist_ * std::pow(0.88f, wheel_), 0.2f, 2000.0f), wheel_ = 0;
    if (const char* dr = std::getenv("SPATIA_POSER_DRAG"); dr && posing_ && !poseBones_.empty()) {
        // (dev aid: "x y dx dy", window pixels: pressed at x, y, moved by dx, dy ten frames, let go; as the mouse would)
        static int step = -30;
        float px = 0, py = 0, dx = 0, dy = 0;
        if (std::sscanf(dr, "%f %f %f %f", &px, &py, &dx, &dy) == 4 && step <= 12) {
            const int k = std::clamp(step, 0, 10);
            const float sx = float(fw) / float(std::max(1, ww)), sy = float(fh) / float(std::max(1, wh));
            if (step >= 0) poserMouse((px + dx * float(k)) * sx, (py + dy * float(k)) * sy, step <= 10, step == 0);
            ++step;
            return;
        }
    }
    if (posing_ && !orbiting_ && (inside || poseDrag_) && poserMouse(mx, my, l, l && !mouseWas_ && inside)) return;
    if (placing_) {   // (a world's spawn or object being placed: the click puts it where it points; Esc or right-click, not)
        if (escape_ || (inside && r && !mouseWas_)) {
            placing_ = 0, status_ = "not placed", statusBad_ = false;
            return;
        }
        if (!orbiting_ && inside && l && !mouseWas_) {
            vec3 at;
            if (groundUnder(mx, my, at)) placeAt(at);
            else status_ = "nothing there to stand on: click on the level", statusBad_ = true;
            return;
        }
    }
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
    poseView_ = v, vpX_ = x, vpW_ = w, vpH_ = h;
    renderer_.sky();
    if (!worldShown_) renderer_.floor(60);
    if (haveProject_ && proj_.kind == PackKind::World && worldShown_) {
        world_.draw(renderer_);
        // the spawn (where players start: world.json's, else each of the level's spawn points, a nose the way it faces)
        const float mark[4] = {0.2f, 0.9f, 0.4f, 1}, nose[4] = {0.1f, 0.6f, 0.25f, 1};
        auto pillar = [&](V3 s, float yaw, bool facing) {
            renderer_.box(mat4::translate({s.x, s.y + 0.9f, s.z}) * mat4::scale(vec3(0.35f, 1.8f, 0.35f)), mark, 0.6f);
            if (facing)   // (0 faces -Z)
                renderer_.box(mat4::translate({s.x - std::sin(yaw) * 0.3f, s.y + 1.5f, s.z - std::cos(yaw) * 0.3f}) * mat4::scale(vec3(0.15f, 0.15f, 0.15f)), nose, 0.8f);
        };
        if (world_.spawnPoints().empty()) pillar(world_.spawn(), 0, false);
        for (const ModelSpawn& sp : world_.spawnPoints()) pillar(sp.pos, sp.yaw, true);
        // the object chosen: a yellow post where it stands
        const json objs = proj_.manifest().value("objects", json::array());
        if (objSel_ >= 0 && objs.is_array() && size_t(objSel_) < objs.size() && objs[size_t(objSel_)].is_object()) {
            const json pos = objs[size_t(objSel_)].value("position", json::array({0, 0, 0}));
            auto c = [&](size_t k) { return pos.is_array() && k < pos.size() && pos[k].is_number() ? pos[k].get<float>() : 0.0f; };
            const float sel[4] = {1, 0.8f, 0.2f, 1};
            renderer_.box(mat4::translate({c(0), c(2) + 1.5f, -c(1)}) * mat4::scale(vec3(0.08f, 3, 0.08f)), sel, 0.8f);
            renderer_.box(mat4::translate({c(0), c(2), -c(1)}) * mat4::scale(vec3(0.6f, 0.04f, 0.6f)), sel, 0.6f);
        }
    } else if (haveProject_ && proj_.kind == PackKind::Avatar && gpu_) {
        // how it moves: standing, walking round, turning on the spot
        V3 feet{0, 0, 0};
        float yaw = 0;
        if (motion_ == 1) {   // round a circle as wide as it is tall (a little more), at a walking pace for its size
            const float tall = std::max(0.3f, gpu_->model.max.y - gpu_->model.min.y), R = tall * 1.2f;
            walkAngle_ = std::fmod(float(now_) * 0.9f, 6.2832f);
            feet = {R * std::cos(walkAngle_), 0, -R * std::sin(walkAngle_)}, yaw = walkAngle_;
        } else if (motion_ == 2) yaw = float(now_) * 0.8f;
        uint8_t posture = 0;
        if (posing_) avatar_.previewPose = editPose_, posture = Avatar::PREVIEW_POSE;
        else if (poseShown_ > 0 && poseShown_ <= int(builtinPoses().size())) posture = uint8_t(poseShown_);
        else if (poseShown_ > int(builtinPoses().size())) posture = uint8_t(64 + poseShown_ - int(builtinPoses().size()) - 1);
        Pose p = desktopPose(avatar_, feet, yaw, 0, false, posture);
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
        poseYaw_ = yaw;
        if (posing_) drawPoser(bones);
        else poseBones_.clear(), poseSel_ = -1;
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
    const std::vector<std::string> kinds = k == PackKind::World ? std::vector<std::string>{".scena", ".forma"}
                                                                : std::vector<std::string>{".scena", ".forma", ".fbx", ".obj", ".gltf", ".glb"};
    ask(false, k == PackKind::World ? "The world's level (.scena or .forma)" : "The model", "", kinds, make);
}

void Creator::openPackage() {
    ask(false, "Open a package", "", {".avatar", ".prop", ".world"}, [this](const std::string& p) {
        std::string err;
        if (!Project::open(p, proj_, err)) return void((status_ = err, statusBad_ = true));
        haveProject_ = true;
        loaded("opened " + fs::path(p).filename().string());
    });
}

void Creator::loaded(const std::string& what, bool keepView) {
    status_ = what, statusBad_ = false;
    fileSel_ = -1;
    if (!keepView) placing_ = 0, objSel_ = -1;
    showModel(keepView);
    recheck();
}

void Creator::recheck() {
    report_ = proj_.check();
    checkedAt_ = now_;
}

void Creator::showModel(bool keepView) {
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
        if (!keepView && loadModel(bytes, m, err, {}, true)) {   // (its box: the camera put over it)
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
        camAt_ = {0, std::max(0.3f, lo.y + (hi.y - lo.y) * 0.55f), 0};   // (its middle: a head and hands float at head height)
        camDist_ = std::max(1.2f, (hi.y - lo.y) * 1.8f), camYaw_ = 3.14159f + 0.5f, camPitch_ = 0.1f;
        motion_ = 0;
        if (const char* fe = std::getenv("SPATIA_SHOT_FORMA_EDIT"); fe && formaEdits_.empty()) editInForma(fe);   // (dev aid: as double-clicked)
        if (const char* ps = std::getenv("SPATIA_SHOT_POSE")) poseShown_ = std::atoi(ps), camYaw_ = 3.14159f + 1.2f;
        if (const char* pz = std::getenv("SPATIA_SHOT_POSER")) {   // (dev aid: making a pose, a bone chosen: its gizmo)
            posing_ = true, editPose_ = builtinPoses()[2], editPose_.name = "Test", poseSel_ = std::atoi(pz);
            camYaw_ = 3.14159f + 0.7f;
        }   // (dev aid: a pose, seen from the side)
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

void Creator::editInForma(const std::string& name) {
    auto it = proj_.files.find(name);
    if (it == proj_.files.end()) return;
    const std::string forma = formaProgram(programDir_);
    if (forma.empty()) return void((status_ = "Forma isn't installed (or set FORMA_PROGRAM to where it is)", statusBad_ = true));
    // a copy of it to work on (its name kept: Forma shows it), read back whenever Forma saves it
    const std::string dir = cacheDir() + "/creator/forma";
    ensureDir(dir);
    // (as a .scena, what Forma saves: its Save then writes it back here, not asking where)
    const std::string temp = dir + "/" + fs::path(name).stem().string() + ".scena";
    if (!writeFileBytes(temp, it->second)) return void((status_ = "can't write " + temp, statusBad_ = true));
    formaEdits_[name] = {temp, stampOf(temp)};
    std::string err;
    if (startProgram(forma, {temp}, err)) status_ = "editing " + name + " in Forma: each save there is put back in the package", statusBad_ = false;
    else status_ = "Forma wouldn't start: " + err, statusBad_ = true;
}

void Creator::watchFormaEdits() {
    static double lastLook = 0;
    if (formaEdits_.empty() || now_ - lastLook < 1) return;
    lastLook = now_;
    for (auto& [name, e] : formaEdits_) {
        const long long st = stampOf(e.temp);
        if (st == 0 || st == e.stamp) continue;
        e.stamp = st;
        std::vector<uint8_t> b;
        if (!readFileBytes(e.temp, b, 512u << 20) || b.empty()) continue;   // (being written: the next look)
        if (proj_.files.count(name) && proj_.files[name] == b) continue;
        proj_.files[name] = std::move(b);
        proj_.touch();
        loaded(name + " was saved in Forma: put back in");
    }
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
        ask(false, "The model", "", proj_.kind == PackKind::World ? std::vector<std::string>{".scena", ".forma"} : std::vector<std::string>{".scena", ".forma", ".fbx", ".obj", ".gltf", ".glb"},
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
    }
    if (changed) {
        proj_.setManifest(m);
        status_ = std::string(proj_.manifestFile()) + " changed", statusBad_ = false;
        if (proj_.kind == PackKind::Prop) showModel();
    }
    const char* more = proj_.kind == PackKind::Avatar ? " (toggles, visemes, scripts ...)" : proj_.kind == PackKind::Prop ? " (name, materials, scripts ...)"
                                                                                                                  : " (scripts ...)";
    {   // its picture in the game's menus
        const std::string pic = proj_.previewFile();
        g.note(pic.empty() ? "Picture in the menus: the game draws one." : "Picture in the menus: " + pic, theme::dim);
        g.row(2);
        if (g.button("Choose its picture...", !dialog_.busy()))
            ask(false, "Its picture in the menus (PNG or JPEG, 4 MB at most)", "", {".png", ".jpg", ".jpeg"}, [this](const std::string& path) {
                std::string err;
                if (proj_.setPreview(path, err)) loaded("it has its picture", true);
                else status_ = err, statusBad_ = true;
            });
        if (g.button("Take the picture off", !pic.empty())) {
            std::string err;
            if (proj_.setPreview("", err)) loaded("the game draws its picture", true);
        }
        g.endRow();
    }
    if (proj_.kind == PackKind::World) worldRules(g), worldPlaces(g);
    if (g.button("Edit " + std::string(proj_.manifestFile()) + more)) editManifest();

    // the files in it
    g.separator();
    std::vector<std::string> rows;
    std::vector<std::string> names;
    for (const auto& [n, d] : proj_.files) rows.push_back(n + "   " + humanBytes(d.size())), names.push_back(n);
    g.label("Files (" + std::to_string(rows.size()) + ")");
    const int k = g.list("files", rows, fileSel_, 7);
    if (k >= 0) {   // (a .scena or .forma double-clicked: opened in Forma)
        if (k == lastListRow_ && now_ - lastListClick_ < 0.45 && isFormaName(names[size_t(k)]))
            editInForma(names[size_t(k)]), lastListClick_ = -1;
        else lastListClick_ = now_, lastListRow_ = k;
        fileSel_ = k;
    }
    {
        const bool isForma = fileSel_ >= 0 && fileSel_ < int(names.size()) && isFormaName(names[size_t(fileSel_)]);
        if (g.button("Open in Forma", isForma)) editInForma(names[size_t(fileSel_)]);
        g.note(isForma ? "Or double-click it. Save in Forma: it is put back in the package (save the package to keep it)."
                       : "A .scena or .forma in it: double-click it to edit it in Forma.", theme::dim);
    }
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
    if (g.button("Close")) placing_ = 0, objSel_ = -1, haveProject_ = false, proj_ = Project(), gpu_.reset(), scripts_.reset(), world_.flat(), worldShown_ = false, status_.clear();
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
    posesPanel(g);
    AvatarConfig& c = avatar_.config;
    if (!c.toggles.empty()) {
        g.separator();
        g.label("Toggles");
        for (size_t i = 0; i < c.toggles.size(); ++i) {
            bool on = c.toggles[i].on;
            if (g.check(c.toggles[i].name + (c.toggles[i].expression ? "  (face)" : ""), on)) avatar_.setToggle(i, on);
        }
    }
    iconsPanel(g);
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

// ---- the pictures on its tiles: each toggle's (an emotion's too) and each of its own poses' ----
void Creator::iconsPanel(Gui& g) {
    std::vector<std::pair<std::string, std::string>> items;   // (list, name)
    std::vector<std::string> labels;
    for (const AvatarToggle& t : avatar_.config.toggles) items.push_back({"toggles", t.name}), labels.push_back((t.expression ? "Emotion: " : "Toggle: ") + t.name);
    if (gpu_)
        for (const AvatarPose& p : gpu_->model.avatar.poses) items.push_back({"poses", p.name}), labels.push_back("Pose: " + p.name);
    if (items.empty()) return;
    g.separator();
    g.label("Tile pictures (the game's quick panel: Q)");
    iconFor_ = std::clamp(iconFor_, 0, int(items.size()) - 1);
    g.stepper("For", labels, iconFor_);
    const std::string list = items[size_t(iconFor_)].first, name = items[size_t(iconFor_)].second;
    const std::string now = proj_.iconOf(list, name);
    g.note(now.empty() ? "No picture: the game draws an icon for it." : "Its picture: " + now, now.empty() ? theme::dim : theme::ok);
    g.row(2);
    if (g.button("Choose a picture...", !dialog_.busy()))
        ask(false, "A picture for its tile (PNG or JPEG, square, 1 MB at most)", "", {".png", ".jpg", ".jpeg"}, [this, list, name](const std::string& path) {
            std::string err;
            if (proj_.setIcon(list, name, path, err)) loaded("the tile of " + name + " has its picture", true);
            else status_ = err, statusBad_ = true;
        });
    if (g.button("Take it off", !now.empty())) {
        std::string err;
        if (proj_.setIcon(list, name, "", err)) loaded("the tile of " + name + " has no picture", true);
        else status_ = err, statusBad_ = true;
    }
    g.endRow();
}

// ---- poses: tried on, and made (each limb aimed: a turn about the body's up and a tilt, in the body's frame) ----
void Creator::posesPanel(Gui& g) {
    g.separator();
    g.heading("Poses");
    const std::vector<AvatarPose>& own = gpu_ ? gpu_->model.avatar.poses : std::vector<AvatarPose>();
    std::vector<std::string> names{"Standing"};
    for (const AvatarPose& p : builtinPoses()) names.push_back(p.name);
    for (const AvatarPose& p : own) names.push_back(p.name + " (its own)");
    if (!posing_) {
        poseShown_ = std::clamp(poseShown_, 0, int(names.size()) - 1);
        g.stepper("Pose", names, poseShown_);
        if (!avatar_.humanoidBody()) g.note("Poses need a humanoid body (arms and legs found by their names).", theme::bad);
        g.row(2);
        if (g.button("New pose")) {
            const size_t b = builtinPoses().size();
            editPose_ = poseShown_ == 0 ? AvatarPose() : poseShown_ <= int(b) ? builtinPoses()[size_t(poseShown_ - 1)] : own[size_t(poseShown_) - b - 1];
            editPose_.name = poseShown_ > int(b) ? editPose_.name : "My pose";
            posing_ = true, poseBone_ = 0;
        }
        const bool mine = poseShown_ > int(builtinPoses().size());
        if (g.button("Edit it", mine)) editPose_ = own[size_t(poseShown_) - builtinPoses().size() - 1], posing_ = true, poseBone_ = 0;
        g.endRow();
        g.note("Its own poses are in its avatar.json (\"poses\"); players find them in the pose menu after the built-in ones.", theme::dim);
        return;
    }
    // making one: the bones in the view (click one; drag its rings to turn it, its yellow handle to point it; the
    // hips' arrow raises and lowers them, their ring tips the body)
    g.field("posename", editPose_.name, false, "its name");
    g.slider("Eyes height", editPose_.eye, 0.05f, 1.2f, "%.2f");
    g.check("Feet on the ground (crouching: the legs bend to reach it)", editPose_.feet);
    if (poseSel_ < 0) g.note("Click a bone in the view to pose it.", theme::dim);
    else {
        const std::string name = humanoidName(poseSel_);
        if (poseSel_ == H_HIPS) {
            char b[96];
            std::snprintf(b, sizeof b, "Hips: %.0f%% high, the body tipped %.0f deg", editPose_.hips * 100, editPose_.pitch);
            g.label(b);
            if (g.button("Hips back as standing")) editPose_.hips = 1, editPose_.pitch = 0;
        } else {
            const bool aimed = std::any_of(editPose_.aims.begin(), editPose_.aims.end(), [&](const auto& a) { return a.first == name; });
            g.label(name + (aimed ? " (aimed)" : " (as the rest of the pose takes it)"));
            if (g.button("Clear its aim", aimed))
                editPose_.aims.erase(std::remove_if(editPose_.aims.begin(), editPose_.aims.end(), [&](const auto& a) { return a.first == name; }), editPose_.aims.end());
        }
    }
    g.note("Drag a ring to turn the bone about it, the yellow handle to point it. The hips: their arrow, their ring.", theme::dim);
    g.row(3);
    if (g.button("Save pose", !editPose_.name.empty(), theme::accent)) savePose(false);
    if (g.button("Delete it")) savePose(true);
    if (g.button("Cancel")) posing_ = false;
    g.endRow();
    g.note("Shown as it is made. Saved into its avatar.json: save the package to keep it.", theme::dim);
}

void Creator::savePose(bool remove) {
    nlohmann::json m = proj_.manifest();
    if (!m.is_object()) m = nlohmann::json::object();
    nlohmann::json list = nlohmann::json::array();
    if (m.contains("poses") && m["poses"].is_array())
        for (const auto& p : m["poses"])
            if (!(p.is_object() && p.contains("name") && p["name"] == editPose_.name)) list.push_back(p);
    if (!remove) list.push_back(nlohmann::json::parse(poseToJson(editPose_)));
    m["poses"] = list;
    proj_.setManifest(m);
    proj_.touch();
    posing_ = false;
    const std::string n = editPose_.name;
    loaded(remove ? "the pose " + n + " is gone" : "the pose " + n + " is in its avatar.json");
    const size_t b = builtinPoses().size();
    poseShown_ = 0;
    if (!remove && gpu_)
        for (size_t i = 0; i < gpu_->model.avatar.poses.size(); ++i)
            if (gpu_->model.avatar.poses[i].name == n) poseShown_ = int(b + 1 + i);
}

// ---- the poser ----
namespace {
const int POSER_BONES[] = {H_HIPS, H_SPINE, H_CHEST, H_UPPER_CHEST, H_NECK, H_SHOULDER_L, H_UPPER_ARM_L, H_LOWER_ARM_L, H_HAND_L,
                           H_SHOULDER_R, H_UPPER_ARM_R, H_LOWER_ARM_R, H_HAND_R, H_UPPER_LEG_L, H_LOWER_LEG_L, H_FOOT_L,
                           H_UPPER_LEG_R, H_LOWER_LEG_R, H_FOOT_R};
int nextOf(int h) {   // (the bone a humanoid one runs to)
    switch (h) {
    case H_HIPS: return H_SPINE;
    case H_SPINE: return H_CHEST;
    case H_CHEST: return H_UPPER_CHEST;
    case H_UPPER_CHEST: return H_NECK;
    case H_NECK: return H_HEAD;
    case H_SHOULDER_L: return H_UPPER_ARM_L;
    case H_UPPER_ARM_L: return H_LOWER_ARM_L;
    case H_LOWER_ARM_L: return H_HAND_L;
    case H_SHOULDER_R: return H_UPPER_ARM_R;
    case H_UPPER_ARM_R: return H_LOWER_ARM_R;
    case H_LOWER_ARM_R: return H_HAND_R;
    case H_UPPER_LEG_L: return H_LOWER_LEG_L;
    case H_LOWER_LEG_L: return H_FOOT_L;
    case H_FOOT_L: return H_TOES_L;
    case H_UPPER_LEG_R: return H_LOWER_LEG_R;
    case H_LOWER_LEG_R: return H_FOOT_R;
    case H_FOOT_R: return H_TOES_R;
    default: return -1;
    }
}
vec3 turned(vec3 v, vec3 k, float a) {   // (v turned about the unit axis k by a, Rodrigues)
    return v * std::cos(a) + cross(k, v) * std::sin(a) + k * (dot(k, v) * (1 - std::cos(a)));
}
// a ring about axis a, centre c, radius r, as a flat band (triangles)
void ring(std::vector<vec3>& out, vec3 c, vec3 a, float r, float w) {
    const vec3 u = normalize(std::fabs(a.y) < 0.9f ? cross(a, {0, 1, 0}) : cross(a, {1, 0, 0})), v = cross(a, u);
    constexpr int N = 48;
    for (int i = 0; i < N; ++i) {
        const float t0 = float(i) / N * 6.2831853f, t1 = float(i + 1) / N * 6.2831853f;
        const vec3 d0 = u * std::cos(t0) + v * std::sin(t0), d1 = u * std::cos(t1) + v * std::sin(t1);
        const vec3 a0 = c + d0 * (r - w), b0 = c + d0 * (r + w), a1 = c + d1 * (r - w), b1 = c + d1 * (r + w);
        out.insert(out.end(), {a0, b0, b1, a0, b1, a1});
    }
}
void diamond(std::vector<vec3>& out, vec3 c, float s) {   // (an octahedron: a handle)
    const vec3 p[6] = {c + vec3(s, 0, 0), c - vec3(s, 0, 0), c + vec3(0, s, 0), c - vec3(0, s, 0), c + vec3(0, 0, s), c - vec3(0, 0, s)};
    const int f[8][3] = {{0, 2, 4}, {2, 1, 4}, {1, 3, 4}, {3, 0, 4}, {2, 0, 5}, {1, 2, 5}, {3, 1, 5}, {0, 3, 5}};
    for (auto& t : f) out.insert(out.end(), {p[t[0]], p[t[1]], p[t[2]]});
}
// the nearest a ray (o + d t, d of unit length) comes to the segment a .. b: how near, and t there
float rayToSegment(vec3 o, vec3 d, vec3 a, vec3 b, float& t) {
    const vec3 ab = b - a, w0 = o - a;
    const float A = dot(ab, ab), B = dot(ab, d), D = dot(ab, w0), E = dot(d, w0), den = A - B * B;
    float s = den > 1e-9f ? std::clamp((D - B * E) / den, 0.0f, 1.0f) : 0.0f;
    t = std::max(0.0f, B * s - E);
    s = A > 1e-12f ? std::clamp(dot(o + d * t - a, ab) / A, 0.0f, 1.0f) : 0.0f;
    return length((o + d * t) - (a + ab * s));
}
} // namespace

vec3 Creator::bodyAxis(int k) const {   // (x right, y up, z ahead: ahead is -Z turned by the body's yaw)
    const mat4 yaw = mat4::rotateY(poseYaw_);
    return normalize(yaw.transformPoint(k == 0 ? vec3(1, 0, 0) : k == 1 ? vec3(0, 1, 0) : vec3(0, 0, -1)));
}

void Creator::setAim(int h, vec3 w) {
    if (length(w) < 1e-6f) return;
    w = normalize(w);
    const V3 d{dot(w, bodyAxis(0)), dot(w, bodyAxis(1)), dot(w, bodyAxis(2))};   // (into the body's frame)
    const std::string name = humanoidName(h);
    for (auto& [n, a] : editPose_.aims)
        if (n == name) return void(a = d);
    editPose_.aims.push_back({name, d});
}

void Creator::drawPoser(const std::vector<mat4>& bones) {
    const Model& m = gpu_->model;
    poseBones_.clear();
    auto headOf = [&](int b) {
        const float* r = m.bones[size_t(b)].rest;
        return bones[size_t(b)].transformPoint({r[12], r[13], r[14]});
    };
    for (int h : POSER_BONES) {
        const int b = avatar_.hb[h];
        if (b < 0 || size_t(b) >= bones.size() || size_t(b) >= m.bones.size()) continue;
        const vec3 head = headOf(b);
        vec3 tail;
        const int n = nextOf(h);
        const int nb = n >= 0 ? avatar_.hb[n] : -1;
        if (nb < 0 && n == H_NECK) continue;
        if (nb >= 0 && size_t(nb) < bones.size()) tail = headOf(nb);
        else tail = bones[size_t(b)].transformPoint({m.bones[size_t(b)].tail.x, m.bones[size_t(b)].tail.y, m.bones[size_t(b)].tail.z});
        if (length(tail - head) < 1e-4f) tail = head + bodyAxis(1) * 0.08f;
        poseBones_.push_back({h, head, tail, length(tail - head)});
    }
    // the bones: a tetrahedron each, its base round the root, its point at the end; the chosen one less see-through,
    // those aimed in orange
    for (const PoseBone& pb : poseBones_) {
        const vec3 dir = normalize(pb.tail - pb.head);
        const vec3 u = normalize(std::fabs(dir.y) < 0.9f ? cross(dir, {0, 1, 0}) : cross(dir, {1, 0, 0})), v = cross(dir, u);
        const float r = std::max(0.01f, pb.len * 0.14f);
        const vec3 base = pb.head + dir * (pb.len * 0.12f);
        vec3 c[3];
        for (int k = 0; k < 3; ++k) {
            const float a = float(k) * 2.0943951f;
            c[k] = base + (u * std::cos(a) + v * std::sin(a)) * r;
        }
        const std::vector<vec3> t = {pb.head, c[0], c[1], pb.head, c[1], c[2], pb.head, c[2], c[0],   // (the root's side)
                                     c[0], c[1], pb.tail, c[1], c[2], pb.tail, c[2], c[0], pb.tail};
        const bool sel = pb.h == poseSel_;
        const bool aimed = std::any_of(editPose_.aims.begin(), editPose_.aims.end(), [&](const auto& a) { return a.first == humanoidName(pb.h); });
        const float col[4] = {aimed ? 1.0f : 0.55f, aimed ? 0.6f : 0.75f, aimed ? 0.2f : 1.0f, sel ? 0.8f : 0.28f};
        renderer_.overlay(t, col);
    }
    // the chosen one's gizmo
    const PoseBone* s = nullptr;
    for (const PoseBone& pb : poseBones_)
        if (pb.h == poseSel_) s = &pb;
    if (!s) return;
    const float R = std::max(0.08f, s->len * 0.55f), W = R * 0.035f;
    const int active = poseDrag_ ? poseDrag_ : poseHover_;
    if (std::getenv("SPATIA_POSER_PRINT")) {   // (dev aid: where the chosen bone's handle and its rings' tops are on screen, in window pixels)
        int ww = 1, wh = 1, fw = 1, fh = 1;
        glfwGetWindowSize(win_, &ww, &wh), glfwGetFramebufferSize(win_, &fw, &fh);
        auto at = [&](vec3 p) {
            const mat4 vp = poseView_.proj * poseView_.view;
            const float* m = vp.m;
            const float x = m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12], y = m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
                        w = m[3] * p.x + m[7] * p.y + m[11] * p.z + m[15];
            const float sx = (float(vpX_) + (x / w * 0.5f + 0.5f) * float(vpW_)) * float(ww) / float(fw), sy = (0.5f - y / w * 0.5f) * float(vpH_) * float(wh) / float(fh);
            return std::to_string(int(sx)) + " " + std::to_string(int(sy));
        };
        std::fprintf(stderr, "POSER handle %s ring0 %s head %s\n", at(s->tail).c_str(), at(s->head + normalize(cross(bodyAxis(0), {0, 1, 0}).x == 0 ? bodyAxis(2) : bodyAxis(2)) * R).c_str(),
                     at(s->head).c_str());
    }
    if (s->h == H_HIPS) {   // the hips: an arrow up and down (their height), a ring about the side (the body tipped)
        std::vector<vec3> arrow;
        const vec3 up = bodyAxis(1), side = bodyAxis(0) * W * 1.5f, top = s->head + up * R * 1.4f, bot = s->head - up * R * 1.4f;
        arrow.insert(arrow.end(), {bot - side, bot + side, top + side, bot - side, top + side, top - side});
        diamond(arrow, top, W * 5), diamond(arrow, bot, W * 5);
        const float yc[4] = {0.3f, 1, 0.35f, active == 5 ? 1.0f : 0.75f};
        renderer_.overlay(arrow, yc);
        std::vector<vec3> rr;
        ring(rr, s->head, bodyAxis(0), R, W);
        const float xc[4] = {1, 0.3f, 0.3f, active == 1 ? 1.0f : 0.7f};
        renderer_.overlay(rr, xc);
        return;
    }
    for (int k = 0; k < 3; ++k) {
        std::vector<vec3> rr;
        ring(rr, s->head, bodyAxis(k), R, W);
        const float c[4] = {k == 0 ? 1.0f : 0.3f, k == 1 ? 1.0f : 0.3f, k == 2 ? 1.0f : 0.35f, active == k + 1 ? 1.0f : 0.65f};
        renderer_.overlay(rr, c);
    }
    std::vector<vec3> hd;
    diamond(hd, s->tail, std::max(0.012f, s->len * 0.09f));
    const float yc[4] = {1, 0.9f, 0.2f, active == 4 ? 1.0f : 0.8f};
    renderer_.overlay(hd, yc);
}

int Creator::poserHit(vec3 o, vec3 d, vec3* at) {
    const PoseBone* s = nullptr;
    for (const PoseBone& pb : poseBones_)
        if (pb.h == poseSel_) s = &pb;
    if (!s) return 0;
    const float R = std::max(0.08f, s->len * 0.55f);
    int best = 0;
    float bestT = 1e30f;
    auto onRing = [&](int part, vec3 axis) {
        const float den = dot(d, axis);
        if (std::fabs(den) < 1e-5f) return;
        const float t = dot(s->head - o, axis) / den;
        if (t <= 0) return;
        const vec3 p = o + d * t;
        if (std::fabs(length(p - s->head) - R) < R * 0.12f && t < bestT) bestT = t, best = part, *at = p;
    };
    vec3 tmp;
    if (!at) at = &tmp;
    if (s->h == H_HIPS) {
        onRing(1, bodyAxis(0));
        float t;
        const vec3 up = bodyAxis(1);
        if (rayToSegment(o, d, s->head - up * R * 1.5f, s->head + up * R * 1.5f, t) < R * 0.12f && t < bestT) bestT = t, best = 5, *at = o + d * t;
        return best;
    }
    for (int k = 0; k < 3; ++k) onRing(k + 1, bodyAxis(k));
    float t;
    if (rayToSegment(o, d, s->tail, s->tail, t) < std::max(0.02f, s->len * 0.15f) && t < bestT) bestT = t, best = 4, *at = o + d * t;
    return best;
}

// ---- a world's game rules: what its game needs on or off; whoever hosts it is shown them, and may correct them -----
void Creator::worldRules(Gui& g) {
    g.separator();
    static bool open = false;
    json m = proj_.manifest();
    json rules = m.contains("rules") && m.at("rules").is_object() ? m.at("rules") : json::object();
    g.row(2);
    g.label("Game rules (" + std::to_string(rules.size() - rules.count("note")) + ")");
    if (g.button(open ? "Done" : "Set...")) open = !open;
    g.endRow();
    if (!open) return;
    g.note("What your world's game needs. Whoever hosts it sees these first, and confirms or corrects them. Leave the rest to them.", theme::dim);
    bool changed = false;
    for (const GameRule& r : gameRules()) {
        const bool set = rules.contains(r.key);
        g.row(2);
        g.label(r.label, set ? theme::text : theme::dim);
        if (r.number) {
            double v = set && rules.at(r.key).is_number() ? rules.at(r.key).get<double>() : 0;
            // (0, or less than it may be: the host's choice)
            if (g.number(std::string("rule/") + r.key, v, 0, r.hi)) {
                if (v < r.lo || (v == 0 && r.lo > 0)) rules.erase(r.key);
                else rules[r.key] = v;
                changed = true;
            }
        } else {
            const bool on = set && rules.at(r.key).is_boolean() && rules.at(r.key).get<bool>();
            if (g.button(!set ? "The host's choice" : on ? "On" : "Off", true, !set ? theme::button : on ? theme::accent : Rgba{0.45f, 0.2f, 0.18f, 1})) {   // (the host's, on, off, and round again)
                if (!set) rules[r.key] = true;
                else if (on) rules[r.key] = false;
                else rules.erase(r.key);
                changed = true;
            }
        }
        g.endRow();
    }
    g.note("Numbers: 0 leaves it to the host.", theme::dim);
    std::string note = rules.contains("note") && rules.at("note").is_string() ? rules.at("note").get<std::string>() : "";
    const std::string was = note;
    g.field("rulesnote", note, false, "why, in a line: Hide and seek, no peeking");
    if (note != was) {
        note.resize(std::min<size_t>(note.size(), 500));
        if (note.empty()) rules.erase("note");
        else rules["note"] = note;
        changed = true;
    }
    if (!changed) return;
    if (rules.empty()) m.erase("rules");
    else m["rules"] = rules;
    proj_.setManifest(m);
}

// ---- a world's places: its spawn, its objects ------------------------------------------------------------------

namespace {
// Spatia's (Y up) to Forma's (Z up), as world.json has it, to the centimetre; and back
std::array<double, 3> formaAt(const vec3& p) {
    auto cm = [](double v) { return std::round(v * 100) / 100; };
    return {cm(p.x), cm(-p.z), cm(p.y)};
}
vec3 spatiaAt(const json& pos) {
    auto c = [&](size_t k) { return pos.is_array() && k < pos.size() && pos[k].is_number() ? pos[k].get<float>() : 0.0f; };
    return {c(0), c(2), -c(1)};
}
} // namespace

void Creator::viewRay(double mx, double my, vec3& o, vec3& d) const {
    const mat4 inv = inverseMat(poseView_.proj * poseView_.view);
    const float nx = float(2 * (mx - vpX_) / std::max(1, vpW_) - 1), ny = float(1 - 2 * my / std::max(1, vpH_));
    auto un = [&](float z) {
        const float* m = inv.m;
        const float x = m[0] * nx + m[4] * ny + m[8] * z + m[12], y = m[1] * nx + m[5] * ny + m[9] * z + m[13],
                    zz = m[2] * nx + m[6] * ny + m[10] * z + m[14], w = m[3] * nx + m[7] * ny + m[11] * z + m[15];
        return vec3(x / w, y / w, zz / w);
    };
    o = un(-1), d = normalize(un(1) - o);
}

bool Creator::groundUnder(double mx, double my, vec3& at) const {
    vec3 o, d;
    viewRay(mx, my, o, d);
    if (const float t = world_.rayHit(o, d, 100000); t >= 0) return at = o + d * t, true;
    if (d.y < -1e-6f && o.y > 0) return at = o + d * (-o.y / d.y), true;   // (nothing there: the floor, y 0)
    return false;
}

void Creator::placeAt(const vec3& at) {
    const std::array<double, 3> f = formaAt(at);
    char b[128];
    if (placing_ == 1) {
        proj_.setSpawn(f);
        std::snprintf(b, sizeof b, "spawn placed at %.2f %.2f %.2f", f[0], f[1], f[2]);
    } else if (placing_ == 2) {
        json m = proj_.manifest();
        if (!m.contains("objects") || !m["objects"].is_array() || objSel_ < 0 || size_t(objSel_) >= m["objects"].size() || !m["objects"][size_t(objSel_)].is_object())
            return void(placing_ = 0);
        m["objects"][size_t(objSel_)]["position"] = json::array({f[0], f[1], f[2]});
        proj_.setManifest(m);
        std::snprintf(b, sizeof b, "object placed at %.2f %.2f %.2f", f[0], f[1], f[2]);
    } else return;
    placing_ = 0;
    loaded(b, true);
}

void Creator::worldPlaces(Gui& g) {
    auto startPlacing = [&](int what) {
        placing_ = placing_ == what ? 0 : what;
        if (placing_) status_ = std::string("Click in the view where ") + (what == 1 ? "players start" : "it goes") + " (Esc or right-click: not)", statusBad_ = false;
    };
    // the middle of the view, on what is there (where a new thing goes first)
    auto middle = [&] {
        vec3 at = camAt_;
        if (!groundUnder(vpX_ + vpW_ / 2.0, vpH_ / 2.0, at)) at = camAt_;
        return at;
    };

    // the spawn
    g.separator();
    g.label("Spawn: where players start");
    bool own = proj_.hasSpawn();
    if (g.check("Placed here (else the level's spawn points)", own)) {
        if (own) {
            const V3 s = world_.spawn();
            proj_.setSpawn(formaAt({s.x, s.y, s.z}));
            loaded("the world's own spawn: click in the view to place it", true);
            startPlacing(1);
        } else {
            placing_ = placing_ == 1 ? 0 : placing_;
            proj_.clearSpawn();
            loaded("the level's spawn points (set in Forma), else over its middle", true);
        }
    }
    if (own) {
        std::array<double, 3> sp = proj_.spawn();
        bool moved = false;
        g.row(3);
        for (size_t k = 0; k < 3; ++k) moved |= g.number("spawn" + std::to_string(k), sp[k], -100000, 100000, 2);
        g.endRow();
        if (moved) proj_.setSpawn(sp), loaded("spawn moved", true);
    } else {
        g.note(world_.spawnPoints().empty() ? "The level has none: players start over its middle." : std::to_string(world_.spawnPoints().size()) + " in the level (set in Forma), one at random.");
    }
    g.row(2);
    if (g.button(placing_ == 1 ? "Click in the View..." : "Place by Clicking", true, placing_ == 1 ? theme::accent : theme::button)) {
        if (!own) proj_.setSpawn(formaAt(middle())), loaded("the world's own spawn", true);
        startPlacing(1);
    }
    if (g.button("Look at It")) {
        const V3 s = world_.spawn();
        camAt_ = {s.x, s.y + 1, s.z}, camDist_ = 6;
    }
    g.endRow();

    // the objects: models placed in it
    g.separator();
    json m = proj_.manifest();
    json objs = m.contains("objects") && m.at("objects").is_array() ? m.at("objects") : json::array();
    g.label("Objects (" + std::to_string(objs.size()) + "): models placed in it");
    std::vector<std::string> rows;
    for (const json& o : objs) {
        const std::string mp = o.is_object() && o.contains("model") && o.at("model").is_string() ? o.at("model").get<std::string>() : "?";
        const vec3 p = spatiaAt(o.is_object() ? o.value("position", json::array()) : json::array());
        char b[96];
        std::snprintf(b, sizeof b, "   %.1f %.1f %.1f", p.x, -p.z, p.y);
        rows.push_back(fs::path(mp).filename().string() + b);
    }
    if (objSel_ >= int(objs.size())) objSel_ = -1;
    if (const int k = g.list("objects", rows, objSel_, 4); k >= 0) {
        objSel_ = k;
        if (placing_ == 2) placing_ = 0;
    }
    g.row(2);
    if (g.button("Add Model...")) {
        const vec3 at = middle();
        ask(false, "A model to place in the world", "", {".scena", ".forma", ".fbx", ".obj", ".gltf", ".glb"}, [this, at](const std::string& p) {
            std::string err;
            size_t i = 0;
            if (!proj_.addObject(p, formaAt(at), err, &i)) return void((status_ = err, statusBad_ = true));
            objSel_ = int(i);
            loaded("added " + fs::path(p).filename().string() + ": click in the view where it goes", true);
            placing_ = 2;
        });
    }
    const bool sel = objSel_ >= 0 && size_t(objSel_) < objs.size() && objs[size_t(objSel_)].is_object();
    if (g.button("Remove", sel)) {
        proj_.removeObject(size_t(objSel_));
        objSel_ = -1, placing_ = 0;
        loaded("object removed", true);
        return;
    }
    g.endRow();
    if (!sel) return g.note("Add a model, then click in the view where it goes.", theme::dim);
    json& o = objs[size_t(objSel_)];
    bool changed = false;
    json pos = o.value("position", json::array({0, 0, 0}));
    if (!pos.is_array() || pos.size() != 3) pos = json::array({0, 0, 0});
    g.label("Where (Forma's x y z: metres, Z up)", theme::dim);
    g.row(3);
    for (size_t k = 0; k < 3; ++k) {
        double v = pos[k].is_number() ? pos[k].get<double>() : 0;
        if (g.number("obj" + std::to_string(k), v, -100000, 100000, 2)) pos[k] = v, changed = true;
    }
    g.endRow();
    double turn = o.contains("turn") && o.at("turn").is_number() ? o.at("turn").get<double>() : 0;
    double scale = o.contains("scale") && o.at("scale").is_number() ? o.at("scale").get<double>() : 1;
    g.row(4);
    g.label("Turn", theme::dim);
    if (g.number("objturn", turn, -360, 360, 1)) o["turn"] = turn, changed = true;
    g.label("Scale", theme::dim);
    if (g.number("objscale", scale, 0.001, 1000, 3)) o["scale"] = scale, changed = true;
    g.endRow();
    g.row(4);
    if (g.button("-45")) o["turn"] = std::fmod(turn - 45, 360.0), changed = true;
    if (g.button("+45")) o["turn"] = std::fmod(turn + 45, 360.0), changed = true;
    if (g.button("Smaller")) o["scale"] = std::max(0.001, scale / 1.25), changed = true;
    if (g.button("Bigger")) o["scale"] = std::min(1000.0, scale * 1.25), changed = true;
    g.endRow();
    g.row(2);
    if (g.button(placing_ == 2 ? "Click in the View..." : "Place by Clicking", true, placing_ == 2 ? theme::accent : theme::button)) startPlacing(2);
    if (g.button("Look at It")) {
        const vec3 p = spatiaAt(pos);
        camAt_ = {p.x, p.y + 1, p.z}, camDist_ = std::max(4.0f, camDist_ * 0.5f);
    }
    g.endRow();
    if (changed) {
        o["position"] = pos;
        m["objects"] = objs;
        proj_.setManifest(m);
        loaded("object moved", true);
    }
}

bool Creator::poserMouse(double mx, double my, bool down, bool pressed) {
    vec3 o, d;
    viewRay(mx, my, o, d);
    const PoseBone* s = nullptr;
    for (const PoseBone& pb : poseBones_)
        if (pb.h == poseSel_) s = &pb;
    if (poseDrag_ && !down) return poseDrag_ = 0, true;   // (let go)
    if (poseDrag_ && s) {
        if (poseDrag_ == 5) {   // the hips: as high as the arrow is dragged to
            float t;
            const vec3 up = bodyAxis(1);
            rayToSegment(o, d, dragCenter_ - up * 100.0f, dragCenter_ + up * 100.0f, t);
            const float y = dot(o + d * t - dragCenter_, up);
            editPose_.hips = std::clamp(dragHips0_ + (y - dragY0_) / std::max(0.1f, avatar_.hipsHeight), 0.0f, 1.5f);
            return true;
        }
        if (poseDrag_ == 4) {   // the end's handle: on the plane facing the eye through where it was, the bone pointed at it
            const vec3 n = normalize(poseView_.eye - dragFrom_);
            const float den = dot(d, n);
            if (std::fabs(den) > 1e-5f) setAim(s->h, o + d * (dot(dragFrom_ - o, n) / den) - s->head);
            return true;
        }
        // a ring: turned about its axis by how far round the mouse has gone
        const vec3 axis = s->h == H_HIPS ? bodyAxis(0) : bodyAxis(poseDrag_ - 1);
        const float den = dot(d, axis);
        if (std::fabs(den) < 1e-5f) return true;
        const vec3 p = o + d * (dot(dragCenter_ - o, axis) / den);
        vec3 v0 = dragFrom_ - dragCenter_, v1 = p - dragCenter_;
        v0 = v0 - axis * dot(v0, axis), v1 = v1 - axis * dot(v1, axis);
        if (length(v0) < 1e-6f || length(v1) < 1e-6f) return true;
        v0 = normalize(v0), v1 = normalize(v1);
        const float a = std::atan2(dot(cross(v0, v1), axis), dot(v0, v1));
        if (s->h == H_HIPS) editPose_.pitch = std::clamp(dragPitch0_ - a * 180 / 3.14159265f, -180.0f, 180.0f);   // (forward: about the side, backwards)
        else setAim(s->h, turned(dragAim0_, axis, a));
        return true;
    }
    vec3 at;
    poseHover_ = poserHit(o, d, &at);
    if (!pressed) return poseHover_ != 0;
    if (poseHover_ && s) {   // a gizmo taken: where things were
        poseDrag_ = poseHover_, dragFrom_ = at, dragCenter_ = s->head, dragAim0_ = normalize(s->tail - s->head);
        dragHips0_ = editPose_.hips, dragPitch0_ = editPose_.pitch, dragY0_ = 0;
        if (poseDrag_ == 4) dragFrom_ = s->tail;
        if (poseDrag_ == 5) dragY0_ = dot(at - s->head, bodyAxis(1));
        return true;
    }
    // a bone clicked: chosen (the nearest the ray passes, within its thickness)
    int best = -1;
    float bestT = 1e30f;
    for (const PoseBone& pb : poseBones_) {
        float t;
        if (rayToSegment(o, d, pb.head, pb.tail, t) < std::max(0.015f, pb.len * 0.16f) && t < bestT) bestT = t, best = pb.h;
    }
    if (best >= 0) return poseSel_ = best, true;
    return false;   // (empty space: the view turns)
}

} // namespace spatia

