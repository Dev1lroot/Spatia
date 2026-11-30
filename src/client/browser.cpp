#include "client/browser.hpp"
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

Browser::Browser(int w, int h) : w_(w), h_(h) { thread_ = std::thread([this] { run(); }); }

Browser::~Browser() {
    quit_ = true;
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

bool Browser::available() { return !firefoxPath().empty(); }

void Browser::open(const std::string& url) {
    std::lock_guard<std::mutex> l(mu_);
    url_ = url;
    queue_.push_back({"WebDriver:Navigate", json{{"url", url}}.dump()});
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

void Browser::click(float u, float v) {
    std::lock_guard<std::mutex> l(mu_);
    queue_.push_back({"WebDriver:PerformActions",
                      pointerAt(pageX(u, fw_, w_), pageX(v, fh_, h_), ",{\"type\":\"pointerDown\",\"button\":0},{\"type\":\"pointerUp\",\"button\":0}")});
    askFocus_ = true;
    cv_.notify_all();
}

void Browser::scroll(float u, float v, float dy) {
    std::lock_guard<std::mutex> l(mu_);
    const json a = {{"actions",
                     {{{"type", "wheel"},
                       {"id", "wheel"},
                       {"actions", {{{"type", "scroll"}, {"x", pageX(u, fw_, w_)}, {"y", pageX(v, fh_, h_)}, {"deltaX", 0}, {"deltaY", int(dy)}}}}}}}};
    queue_.push_back({"WebDriver:PerformActions", a.dump()});
    cv_.notify_all();
}

void Browser::key(const std::string& k) {
    std::lock_guard<std::mutex> l(mu_);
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
#ifdef _WIN32
    {   // (no window of its own: it is headless, and no console)
        std::wstring cl = commandLine(args);
        STARTUPINFOW si{};
        si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cl.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
            return fail("Firefox wouldn't start");
        CloseHandle(pi.hThread);
        proc_ = pi.hProcess;
    }
    sock::startup();
#else
    std::vector<char*> argv;
    for (std::string& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    if (posix_spawn(&pid_, ff.c_str(), nullptr, nullptr, argv.data(), environ) != 0) return fail("Firefox wouldn't start");
#endif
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
                    if (!anySite && !at.empty() && at != "about:blank" && !knownSite(at)) {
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
#ifdef _WIN32
    if (proc_) {
        if (WaitForSingleObject(proc_, 1500) != WAIT_OBJECT_0) TerminateProcess(proc_, 1), WaitForSingleObject(proc_, 3000);
        CloseHandle(proc_);
        proc_ = nullptr;
    }
#else
    if (pid_ > 0) {
        kill(pid_, SIGTERM);
        for (int k = 0; k < 30 && waitpid(pid_, nullptr, WNOHANG) == 0; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (waitpid(pid_, nullptr, WNOHANG) == 0) kill(pid_, SIGKILL), waitpid(pid_, nullptr, 0);
    }
#endif
    fs::remove_all(profile_, ec);
}

} // namespace spatia
