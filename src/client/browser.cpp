#include "client/browser.hpp"
#include "engine/identity.hpp"
#include "engine/image.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include "engine/sockets.hpp"
#include "common/net.hpp"
#ifdef _WIN32
#include <windows.h>
#include <process.h>
#undef near
#undef far
#else
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace spatia {

namespace {
std::vector<uint8_t> unbase64(const std::string& s) {
    static int8_t T[256];
    static bool made = false;
    if (!made) {
        std::fill(T, T + 256, int8_t(-1));
        const char* A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i) T[uint8_t(A[i])] = int8_t(i);
        made = true;
    }
    std::vector<uint8_t> out;
    out.reserve(s.size() * 3 / 4);
    uint32_t acc = 0;
    int bits = 0;
    for (unsigned char c : s) {
        if (T[c] < 0) continue;
        acc = acc << 6 | uint32_t(T[c]);
        if ((bits += 6) >= 8) bits -= 8, out.push_back(uint8_t(acc >> bits & 0xFF));
    }
    return out;
}

std::string firefoxPath() {
#ifdef _WIN32
    for (const char* env : {"ProgramFiles", "ProgramW6432", "ProgramFiles(x86)", "LOCALAPPDATA"}) {
        const char* d = std::getenv(env);
        if (!d || !*d) continue;
        const std::string p = std::string(d) + "\\Mozilla Firefox\\firefox.exe";
        std::error_code ec;
        if (fs::exists(p, ec)) return p;
    }
    return {};
#endif
    for (const char* p : {"/usr/bin/firefox", "/usr/local/bin/firefox", "/snap/bin/firefox", "/usr/bin/firefox-esr", "/opt/firefox/firefox"}) {
        std::error_code ec;
        if (fs::exists(p, ec)) return p;
    }
    return {};
}

int freePort() {
    sock::startup();
    const int s = int(socket(AF_INET, SOCK_STREAM, 0));
    sockaddr_in a{};
    a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK), a.sin_port = 0;
    socklen_t l = sizeof a;
    int port = 0;
    if (bind(s, (sockaddr*)&a, sizeof a) == 0 && getsockname(s, (sockaddr*)&a, &l) == 0) port = ntohs(a.sin_port);
    sock::closeSocket(s);
    return port;
}

#ifdef _WIN32
// a command line as Windows' programs split it (each argument quoted, its quotes and the backslashes before them escaped)
std::wstring commandLine(const std::vector<std::string>& args) {
    std::string line;
    for (const std::string& a : args) {
        if (!line.empty()) line += ' ';
        line += '"';
        size_t slashes = 0;
        for (char c : a) {
            if (c == '\\') ++slashes;
            else if (c == '"') line.append(slashes + 1, '\\'), slashes = 0;
            else slashes = 0;
            line += c;
        }
        line.append(slashes, '\\');
        line += '"';
    }
    std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, line.c_str(), -1, nullptr, 0)), L'\0');
    if (!w.empty()) MultiByteToWideChar(CP_UTF8, 0, line.c_str(), -1, w.data(), int(w.size()));
    return w;
}
#endif
} // namespace

// beside the game (or where SPATIA_RACCOON says)
static std::string raccoonPath() {
    std::error_code ec;
    if (const char* e = std::getenv("SPATIA_RACCOON"); e && *e) return fs::exists(e, ec) ? e : "";
#ifdef _WIN32
    wchar_t buf[2048];
    const DWORD n = GetModuleFileNameW(nullptr, buf, 2048);
    const fs::path p = fs::path(std::wstring(buf, n)).parent_path() / "spatia-raccoon.exe";
#else
    const fs::path p = fs::read_symlink("/proc/self/exe", ec).parent_path() / "spatia-raccoon";
#endif
    return fs::exists(p, ec) ? p.string() : "";
}

const char* browserName(BrowserKind k) { return k == BrowserKind::Raccoon ? "Raccoon" : "Firefox"; }

Browser::Browser(int w, int h, BrowserKind kind) : w_(w), h_(h), kind_(kind) { thread_ = std::thread([this] { run(); }); }

Browser::~Browser() {
    quit_ = true;
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

bool Browser::available(BrowserKind k) { return !(k == BrowserKind::Raccoon ? raccoonPath() : firefoxPath()).empty(); }

void Browser::allow(const std::string& origin) {
    std::lock_guard<std::mutex> l(mu_);
    origin_ = origin;
}

bool Browser::allowed(const std::string& u) const {
    if (anySite || u.empty() || u == "about:blank" || knownSite(u)) return true;
    std::lock_guard<std::mutex> l(mu_);
    return !origin_.empty() && (u == origin_ || u.rfind(origin_ + "/", 0) == 0);
}

void Browser::open(const std::string& url) {
    std::lock_guard<std::mutex> l(mu_);
    url_ = url;
    if (kind_ == BrowserKind::Raccoon) queue_.push_back({"N", url});
    else queue_.push_back({"WebDriver:Navigate", json{{"url", url}}.dump()});
    cv_.notify_all();
}

bool Browser::takeFrame(std::vector<uint8_t>& rgba, int& w, int& h) {
    std::lock_guard<std::mutex> l(mu_);
    if (!fresh_) return false;
    rgba.swap(frame_);
    w = fw_, h = fh_;
    fresh_ = false;
    return true;
}

static std::string pointerAt(int x, int y, const char* tail) {
    return json{{"actions",
                 {{{"type", "pointer"},
                   {"id", "mouse"},
                   {"parameters", {{"pointerType", "mouse"}}},
                   {"actions", json::parse(std::string("[{\"type\":\"pointerMove\",\"x\":") + std::to_string(x) + ",\"y\":" + std::to_string(y) +
                                           ",\"origin\":\"viewport\"}" + tail + "]")}}}}}
        .dump();
}

// where (u, v) on the screen is on the page: the picture shown is the page's viewport (its size as the last frame
// came, not the window asked for: Firefox keeps some of that for itself), in its CSS pixels
static int pageX(float u, int frameW, int w) { return std::clamp(int(u * float(frameW > 0 ? frameW : w)), 0, std::max(0, (frameW > 0 ? frameW : w) - 1)); }

// numbers as Raccoon's program reads them
static std::string floats(std::initializer_list<float> v) {
    std::string s;
    for (float f : v) {
        char b[4];
        std::memcpy(b, &f, 4);
        s.append(b, 4);
    }
    return s;
}

void Browser::click(float u, float v) {
    std::lock_guard<std::mutex> l(mu_);
    cv_.notify_all();
    if (kind_ == BrowserKind::Raccoon) return void(queue_.push_back({"C", floats({float(pageX(u, fw_, w_)), float(pageX(v, fh_, h_))})}));
    queue_.push_back({"WebDriver:PerformActions",
                      pointerAt(pageX(u, fw_, w_), pageX(v, fh_, h_), ",{\"type\":\"pointerDown\",\"button\":0},{\"type\":\"pointerUp\",\"button\":0}")});
    askFocus_ = true;
    cv_.notify_all();
}

void Browser::scroll(float u, float v, float dy) {
    std::lock_guard<std::mutex> l(mu_);
    cv_.notify_all();
    if (kind_ == BrowserKind::Raccoon) return void(queue_.push_back({"W", floats({float(pageX(u, fw_, w_)), float(pageX(v, fh_, h_)), dy})}));
    const json a = {{"actions",
                     {{{"type", "wheel"},
                       {"id", "wheel"},
                       {"actions", {{{"type", "scroll"}, {"x", pageX(u, fw_, w_)}, {"y", pageX(v, fh_, h_)}, {"deltaX", 0}, {"deltaY", int(dy)}}}}}}}};
    queue_.push_back({"WebDriver:PerformActions", a.dump()});
    cv_.notify_all();
}

void Browser::key(const std::string& k) {
    std::lock_guard<std::mutex> l(mu_);
    cv_.notify_all();
    if (kind_ == BrowserKind::Raccoon) return void(queue_.push_back({"K", k}));
    const json a = {{"actions", {{{"type", "key"}, {"id", "keyboard"}, {"actions", {{{"type", "keyDown"}, {"value", k}}, {{"type", "keyUp"}, {"value", k}}}}}}}};
    queue_.push_back({"WebDriver:PerformActions", a.dump()});
    cv_.notify_all();
}

void Browser::type(const std::string& s) {
    // each character (UTF-8: a whole code point at a time) down and up
    for (size_t i = 0; i < s.size();) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        const size_t n = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : 4;
        key(s.substr(i, n));
        i += n;
    }
}

std::string Browser::status() const {
    std::lock_guard<std::mutex> l(mu_);
    return status_;
}

// one Marionette command, its answer (its "value", or the whole result) in result
bool Browser::send(const std::string& cmd, const std::string& params, std::string* result) {
    const int id = msgId_++;
    const std::string body = "[0," + std::to_string(id) + "," + json(cmd).dump() + "," + (params.empty() ? "{}" : params) + "]";
    const std::string frame = std::to_string(body.size()) + ":" + body;
    for (size_t at = 0; at < frame.size();) {
        const int n = int(::send(sock_, frame.data() + at, int(frame.size() - at), sock::NO_SIGPIPE));
        if (n <= 0) return false;
        at += size_t(n);
    }
    for (;;) {   // its answer (a length, a colon, the JSON)
        const size_t colon = inbox_.find(':');
        if (colon != std::string::npos) {
            const size_t len = std::strtoull(inbox_.c_str(), nullptr, 10);
            if (inbox_.size() >= colon + 1 + len) {
                const json m = json::parse(inbox_.begin() + long(colon + 1), inbox_.begin() + long(colon + 1 + len), nullptr, false);
                inbox_.erase(0, colon + 1 + len);
                if (!m.is_array() || m.size() < 4 || m[1] != id) continue;   // (another's, or a greeting)
                if (!m[2].is_null()) {
                    std::lock_guard<std::mutex> l(mu_);
                    status_ = m[2].is_object() && m[2].contains("message") ? m[2]["message"].get<std::string>() : "Firefox said no";
                    return false;
                }
                if (result) *result = m[3].is_object() && m[3].contains("value") ? m[3]["value"].dump() : m[3].dump();
                return true;
            }
        }
        char buf[65536];
        const int n = int(recv(sock_, buf, sizeof buf, 0));
        if (n <= 0) return false;
        inbox_.append(buf, size_t(n));
        if (inbox_.size() > (64u << 20)) return false;
    }
}

const std::vector<std::string>& knownSites() {
    static const std::vector<std::string> sites = {"youtube.com", "youtu.be", "youtube-nocookie.com", "google.com", "wikipedia.org", "wikimedia.org",
                                                   "wiktionary.org", "github.com", "twitch.tv", "vimeo.com", "soundcloud.com", "spotify.com",
                                                   "duckduckgo.com", "bing.com", "openstreetmap.org", "archive.org", "reddit.com", "imgur.com"};
    return sites;
}

bool knownSite(const std::string& url) {
    const size_t s = url.find("://");
    if (s == std::string::npos) return url == "about:blank";
    const std::string scheme = url.substr(0, s);
    if (scheme != "https" && scheme != "http") return false;
    std::string host = url.substr(s + 3);
    host = host.substr(0, host.find_first_of("/?#"));
    if (const size_t at = host.rfind('@'); at != std::string::npos) host = host.substr(at + 1);   // (user@host: the host)
    host = host.substr(0, host.find(':'));
    for (char& c : host) c = char(std::tolower(static_cast<unsigned char>(c)));
    while (!host.empty() && host.back() == '.') host.pop_back();
    for (const std::string& d : knownSites())
        if (host == d || (host.size() > d.size() && host.ends_with("." + d))) return true;
    // (Google's other countries: google.de, google.co.uk ...)
    return host.rfind("google.", 0) == 0 || host.find(".google.") != std::string::npos;
}

std::string normaliseUrl(const std::string& typed) {
    std::string t = typed;
    while (!t.empty() && t.front() == ' ') t.erase(t.begin());
    while (!t.empty() && t.back() == ' ') t.pop_back();
    if (t.empty()) return "";
    if (t.rfind("https://", 0) == 0 || t.rfind("http://", 0) == 0) return t;
    if (t.rfind("localhost", 0) == 0 && t.find(' ') == std::string::npos && (t.size() == 9 || t[9] == ':' || t[9] == '/')) return "http://" + t;
    if (t.find(' ') == std::string::npos && t.find('.') != std::string::npos) return "https://" + t;
    std::string q;   // words: a search
    for (unsigned char c : t) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.') q += char(c);
        else if (c == ' ') q += '+';
        else {
            char b[4];
            std::snprintf(b, sizeof b, "%%%02X", c);
            q += b;
        }
    }
    return "https://www.google.com/search?q=" + q;
}

std::string Browser::pageUrl() const {
    std::lock_guard<std::mutex> l(mu_);
    return pageUrl_;
}

void Browser::run() {
    if (kind_ == BrowserKind::Raccoon) runRaccoon();
    else runFirefox();
}

void Browser::runFirefox() {
    auto fail = [&](const std::string& why) {
        std::lock_guard<std::mutex> l(mu_);
        status_ = why;
    };
    const std::string ff = firefoxPath();
    if (ff.empty()) return fail("Firefox isn't installed");
    // its own profile: Marionette on a port of its own, sound and video allowed to play, no first-run pages
#ifdef _WIN32
    const long me = long(_getpid());
#else
    const long me = long(::getpid());
#endif
    profile_ = (fs::temp_directory_path() / ("spatia-firefox-" + std::to_string(me) + "-" + std::to_string(reinterpret_cast<uintptr_t>(this)))).string();
    std::error_code ec;
    fs::create_directories(profile_, ec);
    const int port = freePort();
    {
        std::ofstream u(profile_ + "/user.js");
        u << "user_pref(\"marionette.port\", " << port << ");\n"
          << "user_pref(\"media.autoplay.default\", 0);\n"
          << "user_pref(\"media.autoplay.blocking_policy\", 0);\n"
          << "user_pref(\"browser.shell.checkDefaultBrowser\", false);\n"
          << "user_pref(\"browser.startup.homepage_override.mstone\", \"ignore\");\n"
          << "user_pref(\"datareporting.policy.dataSubmissionEnabled\", false);\n"
          << "user_pref(\"toolkit.telemetry.reportingpolicy.firstRun\", false);\n"
          << "user_pref(\"browser.aboutwelcome.enabled\", false);\n"
          << "user_pref(\"app.update.enabled\", false);\n";
    }
    std::vector<std::string> args = {ff, "--headless", "--marionette", "--no-remote", "--new-instance", "--profile", profile_,
                                     "--width", std::to_string(w_), "--height", std::to_string(h_), "about:blank"};
    if (!launch(args, {})) return fail("Firefox wouldn't start"), void(fs::remove_all(profile_, ec));
    // its Marionette: tried for up to 20 s (a first start is slow)
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!quit_ && std::chrono::steady_clock::now() < until) {
        sock_ = int(socket(AF_INET, SOCK_STREAM, 0));
        sockaddr_in a{};
        a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK), a.sin_port = htons(uint16_t(port));
        if (connect(sock_, (sockaddr*)&a, sizeof a) == 0) break;
        sock::closeSocket(sock_), sock_ = -1;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    std::string res;
    if (sock_ < 0) fail("Firefox didn't answer");
    else if (!send("WebDriver:NewSession", "{}", &res)) fail("Firefox wouldn't take orders");
    else {
        send("WebDriver:SetWindowRect", json{{"width", w_}, {"height", h_}}.dump(), nullptr);
        {
            std::lock_guard<std::mutex> l(mu_);
            status_.clear();
        }
        auto lastShot = std::chrono::steady_clock::now() - std::chrono::seconds(1), lastUrl = lastShot, lastFocus = lastShot;
        while (!quit_) {
            std::pair<std::string, std::string> cmd;
            {
                std::unique_lock<std::mutex> l(mu_);
                cv_.wait_for(l, std::chrono::milliseconds(15), [&] { return quit_ || !queue_.empty(); });
                if (quit_) break;
                if (!queue_.empty()) cmd = queue_.front(), queue_.pop_front();
            }
            if (!cmd.first.empty()) {
                send(cmd.first, cmd.second, nullptr);
                std::lock_guard<std::mutex> l(mu_);
                if (cmd.first != "WebDriver:Navigate") status_.clear();
                if (askFocus_) lastFocus = std::chrono::steady_clock::now() - std::chrono::milliseconds(250), askFocus_ = false;
                continue;
            }
            // is a text field focused (an input, a textarea, an editable part; in a frame of its own site too)?
            if (std::chrono::steady_clock::now() - lastFocus > std::chrono::milliseconds(300)) {
                lastFocus = std::chrono::steady_clock::now();
                static const char* script =
                    "let e=document.activeElement;"
                    "try{while(e&&e.contentDocument&&e.contentDocument.activeElement)e=e.contentDocument.activeElement;}catch(x){}"
                    "if(!e)return false;if(e.isContentEditable)return true;"
                    "const t=(e.tagName||'').toLowerCase();if(e.readOnly||e.disabled)return false;"
                    "if(t==='textarea')return true;"
                    "if(t==='input')return !['button','checkbox','radio','submit','reset','file','image','range','color','hidden']"
                    ".includes((e.type||'text').toLowerCase());"
                    "return false;";
                std::string r;
                if (send("WebDriver:ExecuteScript", json{{"script", script}, {"args", json::array()}}.dump(), &r)) {
                    const json rj = json::parse(r, nullptr, false);
                    editing_ = (rj.is_boolean() && rj.get<bool>()) || (rj.is_object() && rj.contains("value") && rj["value"].is_boolean() && rj["value"].get<bool>());
                }
            }
            // where it is now (twice a second): off the known sites, and they aren't allowed, it is stopped
            if (std::chrono::steady_clock::now() - lastUrl > std::chrono::milliseconds(500)) {
                lastUrl = std::chrono::steady_clock::now();
                std::string u;
                if (send("WebDriver:GetCurrentURL", "{}", &u)) {
                    const json uj = json::parse(u, nullptr, false);
                    const std::string at = uj.is_string() ? uj.get<std::string>() : uj.is_object() && uj.contains("value") && uj["value"].is_string() ? uj["value"].get<std::string>() : "";
                    {
                        std::lock_guard<std::mutex> l(mu_);
                        pageUrl_ = at;
                    }
                    if (!allowed(at)) {
                        send("WebDriver:Navigate", json{{"url", "about:blank"}}.dump(), nullptr);
                        std::lock_guard<std::mutex> l(mu_);
                        status_ = "stopped: " + at + " is an unknown source (Settings > Browser lets them load)";
                    }
                }
            }
            // the page's picture again (at most 30 a second)
            if (std::chrono::steady_clock::now() - lastShot < std::chrono::milliseconds(33)) continue;
            lastShot = std::chrono::steady_clock::now();
            if (!send("WebDriver:TakeScreenshot", json{{"full", false}, {"hash", false}}.dump(), &res)) {
                if (sock_ < 0) break;
                continue;
            }
            const json v = json::parse(res, nullptr, false);
            if (!v.is_string()) continue;
            Image img;
            if (!decodePng(unbase64(v.get<std::string>()), img) || img.w <= 0) continue;
            std::lock_guard<std::mutex> l(mu_);
            frame_ = std::move(img.rgba), fw_ = img.w, fh_ = img.h, fresh_ = true;
        }
    }
#ifdef _WIN32
    if (sock_ >= 0) send("Marionette:Quit", "{}", nullptr);   // (asked to go: Windows has no SIGTERM)
#endif
    if (sock_ >= 0) sock::closeSocket(sock_);
    finish(1500);
    fs::remove_all(profile_, ec);
}

// the program started, with no window or console of its own, and what env adds to our environment
bool Browser::launch(std::vector<std::string> args, const std::vector<std::pair<std::string, std::string>>& env) {
    sock::startup();
#ifdef _WIN32
    auto wide = [](const std::string& s) {
        std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0)), L'\0');
        if (!w.empty()) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), int(w.size())), w.pop_back();
        return w;
    };
    std::wstring block;   // (ours, less what env sets anew, then env's)
    if (wchar_t* ours = GetEnvironmentStringsW()) {
        for (const wchar_t* e = ours; *e; e += std::wcslen(e) + 1) {
            const std::wstring one = e;
            if (std::none_of(env.begin(), env.end(), [&](const auto& kv) { return one.rfind(wide(kv.first + "="), 0) == 0; })) block += one, block += L'\0';
        }
        FreeEnvironmentStringsW(ours);
    }
    for (const auto& [k, v] : env) block += wide(k + "=" + v), block += L'\0';
    block += L'\0';
    std::wstring cl = commandLine(args);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cl.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, block.data(), nullptr, &si, &pi)) return false;
    CloseHandle(pi.hThread);
    proc_ = pi.hProcess;
    return true;
#else
    std::vector<std::string> vars;
    for (const auto& [k, v] : env) vars.push_back(k + "=" + v);
    std::vector<char*> argv, envp;
    for (std::string& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    for (char** e = environ; *e; ++e)
        if (std::none_of(env.begin(), env.end(), [&](const auto& kv) { return std::string(*e).rfind(kv.first + "=", 0) == 0; })) envp.push_back(*e);
    for (std::string& v : vars) envp.push_back(v.data());
    envp.push_back(nullptr);
    return posix_spawn(&pid_, args[0].c_str(), nullptr, nullptr, argv.data(), envp.data()) == 0;
#endif
}

void Browser::finish(int patience) {
#ifdef _WIN32
    if (!proc_) return;
    if (WaitForSingleObject(proc_, DWORD(patience)) != WAIT_OBJECT_0) TerminateProcess(proc_, 1), WaitForSingleObject(proc_, 3000);
    CloseHandle(proc_);
    proc_ = nullptr;
#else
    if (pid_ <= 0) return;
    kill(pid_, SIGTERM);
    bool gone = false;
    for (int k = 0; k < patience / 50 && !gone; ++k) {
        gone = waitpid(pid_, nullptr, WNOHANG) != 0;
        if (!gone) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (!gone) kill(pid_, SIGKILL), waitpid(pid_, nullptr, 0);
    pid_ = -1;
#endif
}

// Raccoon (tools/raccoon-screen/src/main.rs says what goes over the line)
void Browser::runRaccoon() {
    auto say = [&](const std::string& s) {
        std::lock_guard<std::mutex> l(mu_);
        status_ = s;
    };
    const std::string exe = raccoonPath();
    if (exe.empty()) return say("Raccoon isn't here: its program (spatia-raccoon) goes beside the game");
    sock::startup();
    const int ls = int(socket(AF_INET, SOCK_STREAM, 0));
    sockaddr_in a{};
    a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK), a.sin_port = 0;
    socklen_t al = sizeof a;
    if (ls < 0 || bind(ls, (sockaddr*)&a, sizeof a) != 0 || listen(ls, 4) != 0 || getsockname(ls, (sockaddr*)&a, &al) != 0) {
        if (ls >= 0) sock::closeSocket(ls);
        return say("Raccoon can't be reached");
    }
    std::string token;   // (whoever calls back must say it: no other program on this computer can be the page)
    for (uint8_t b : randomBytes(32)) token += "0123456789abcdef"[b >> 4], token += "0123456789abcdef"[b & 15];
    profile_ = (fs::temp_directory_path() / ("spatia-raccoon-" + token.substr(0, 16))).string();   // (and nothing of the player's own Raccoon's)
    std::error_code ec;
    fs::create_directories(profile_, ec);
    const bool started = launch({exe, std::to_string(ntohs(a.sin_port)), std::to_string(w_), std::to_string(h_)},
                                {{"SPATIA_SCREEN_TOKEN", token}, {"RACCOON_CONFIG_DIR", profile_}, {"RACCOON_CACHE_DIR", profile_}});
    if (!started) say("Raccoon wouldn't start");
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (started && sock_ < 0 && !quit_ && std::chrono::steady_clock::now() < until) {
        sock::Poll p{};
        p.fd = decltype(p.fd)(ls), p.events = POLLIN;
        if (sock::poll(&p, 1, 50) <= 0) continue;
        const int c = int(::accept(ls, nullptr, nullptr));
        if (c < 0) continue;
        std::string got;
        for (int k = 0; k < 40 && got.size() < token.size(); ++k) {   // (2 s to say it)
            sock::Poll q{};
            q.fd = decltype(q.fd)(c), q.events = POLLIN;
            if (sock::poll(&q, 1, 50) <= 0) continue;
            char b[64];
            const int n = int(::recv(c, b, int(token.size() - got.size()), 0));
            if (n <= 0) break;
            got.append(b, size_t(n));
        }
        if (got == token) sock_ = c;
        else sock::closeSocket(c);
    }
    sock::closeSocket(ls);
    if (started && sock_ < 0 && !quit_) say("Raccoon didn't answer");
    auto tell = [&](char what, const std::string& body) {
        std::string out(1, what);
        const uint32_t n = uint32_t(body.size());
        for (int k = 0; k < 4; ++k) out += char(n >> (8 * k) & 255);
        out += body;
        for (size_t at = 0; at < out.size();) {
            const int m = int(::send(sock_, out.data() + at, int(out.size() - at), sock::NO_SIGPIPE));
            if (m <= 0) return false;
            at += size_t(m);
        }
        return true;
    };
    std::vector<uint8_t> in;
    std::vector<char> buf(1 << 18);
    bool alive = sock_ >= 0;
    while (alive && !quit_) {
        std::deque<std::pair<std::string, std::string>> todo;
        {
            std::lock_guard<std::mutex> l(mu_);
            todo.swap(queue_);
        }
        for (const auto& [what, body] : todo) alive = alive && tell(what[0], body);
        sock::Poll p{};
        p.fd = decltype(p.fd)(sock_), p.events = POLLIN;
        if (!alive || sock::poll(&p, 1, 8) <= 0) continue;
        const int n = int(::recv(sock_, buf.data(), int(buf.size()), 0));
        if (n <= 0) break;
        in.insert(in.end(), buf.begin(), buf.begin() + n);
        size_t at = 0;
        while (in.size() - at >= 5) {
            const uint32_t len = uint32_t(in[at + 1]) | uint32_t(in[at + 2]) << 8 | uint32_t(in[at + 3]) << 16 | uint32_t(in[at + 4]) << 24;
            if (len > (80u << 20)) { alive = false; break; }
            if (in.size() - at - 5 < len) break;
            const char what = char(in[at]);
            const uint8_t* b = in.data() + at + 5;
            at += 5 + size_t(len);
            if (what == 'F' && len >= 8) {
                uint32_t fw, fh;
                std::memcpy(&fw, b, 4), std::memcpy(&fh, b + 4, 4);
                if (fw == 0 || fh == 0 || fw > 4096 || fh > 4096 || size_t(fw) * fh * 4 != len - 8) continue;
                std::lock_guard<std::mutex> l(mu_);
                frame_.assign(b + 8, b + len), fw_ = int(fw), fh_ = int(fh), fresh_ = true;
            } else if (what == 'U') {
                const std::string u(reinterpret_cast<const char*>(b), len);
                {
                    std::lock_guard<std::mutex> l(mu_);
                    pageUrl_ = u, status_.clear();
                }
                if (!allowed(u)) tell('N', "about:blank"), say("stopped: " + u + " is an unknown source (Settings > Browser lets them load)");
            } else if (what == 'E' && len == 1) editing_ = b[0] != 0;
            else if (what == 'S') say(std::string(reinterpret_cast<const char*>(b), len));
        }
        in.erase(in.begin(), in.begin() + long(at));
    }
    if (started && sock_ >= 0 && !quit_) say("Raccoon stopped");
    if (sock_ >= 0) sock::closeSocket(sock_), sock_ = -1;   // (it goes when the line does)
    finish(1500);
    fs::remove_all(profile_, ec);
}

} // namespace spatia
