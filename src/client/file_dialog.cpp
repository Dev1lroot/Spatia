#include "client/file_dialog.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#endif

namespace spatia {

struct FileDialog::State {
    std::atomic<bool> done{false};
    std::string path;
};

namespace {
[[maybe_unused]] std::string q(const std::string& s) {   // (a word for the shell: in single quotes)
    std::string o = "'";
    for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return o + "'";
}
bool has(const char* prog) {
#ifdef _WIN32
    (void)prog;
    return false;
#else
    return std::system((std::string("command -v ") + prog + " >/dev/null 2>&1").c_str()) == 0;
#endif
}
int which() {   // 1 zenity, 2 kdialog, 3 Windows' own, 0 none
    static const int w = [] {
#ifdef _WIN32
        return std::getenv("SPATIA_NO_SYSTEM_DIALOG") ? 0 : 3;
#endif
        const char* d = std::getenv("DISPLAY");
        const char* wl = std::getenv("WAYLAND_DISPLAY");
        if ((!d || !*d) && (!wl || !*wl)) return 0;
        if (std::getenv("SPATIA_NO_SYSTEM_DIALOG")) return 0;
        return has("zenity") ? 1 : has("kdialog") ? 2 : 0;
    }();
    return w;
}
} // namespace

bool FileDialog::available() { return which() != 0; }

#ifdef _WIN32
namespace {
std::wstring wide(const std::string& u) {
    std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, u.c_str(), -1, nullptr, 0)), L'\0');
    if (!w.empty()) MultiByteToWideChar(CP_UTF8, 0, u.c_str(), -1, w.data(), int(w.size())), w.pop_back();
    return w;
}
std::string narrow(const wchar_t* w) {
    std::string u(size_t(WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr)), '\0');
    if (!u.empty()) WideCharToMultiByte(CP_UTF8, 0, w, -1, u.data(), int(u.size()), nullptr, nullptr), u.pop_back();
    return u;
}
} // namespace
#endif

bool FileDialog::start(bool save, const std::string& title, const std::string& dir, const std::string& name, const std::vector<std::string>& kinds) {
#ifdef _WIN32
    // Windows' Open / Save As dialog, on a thread of its own (it waits for the player; the game goes on)
    if (!which() || busy()) return false;
    st_ = std::make_shared<State>();
    std::thread([st = st_, save, title, dir, name, kinds] {
        std::string pattern;
        for (const std::string& k : kinds) pattern += (pattern.empty() ? "*" : ";*") + k;
        // the filter: "title\0pattern\0All files\0*.*\0\0"
        std::wstring filter = pattern.empty() ? std::wstring() : wide(title) + L'\0' + wide(pattern) + L'\0';
        filter += std::wstring(L"All files") + L'\0' + L"*.*" + L'\0' + L'\0';
        std::wstring file = wide(name), wdir = wide(dir), wtitle = wide(title), ext;
        for (wchar_t& c : wdir) c = c == L'/' ? L'\\' : c;
        file.resize(32768, L'\0');
        if (!kinds.empty() && kinds[0].size() > 1) ext = wide(kinds[0].substr(1));   // (".avatar": "avatar")
        OPENFILENAMEW o{};
        o.lStructSize = sizeof o;
        o.lpstrFilter = filter.c_str();
        o.lpstrFile = file.data(), o.nMaxFile = DWORD(file.size());
        o.lpstrInitialDir = wdir.c_str();
        o.lpstrTitle = wtitle.c_str();
        o.lpstrDefExt = ext.empty() ? nullptr : ext.c_str();
        o.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST);
        const BOOL ok = save ? GetSaveFileNameW(&o) : GetOpenFileNameW(&o);
        st->path = ok ? narrow(file.c_str()) : std::string();
        for (char& c : st->path) c = c == '\\' ? '/' : c;
        st->done = true;
    }).detach();
    return true;
#else
    const int w = which();
    if (!w || busy()) return false;
    std::string pattern;
    for (const std::string& k : kinds) pattern += (pattern.empty() ? "*" : " *") + k;
    std::string cmd;
    const std::string at = dir + "/" + name;
    if (w == 1) {
        cmd = "zenity --file-selection --title=" + q(title) + " --filename=" + q(at);
        if (save) cmd += " --save --confirm-overwrite";
        if (!pattern.empty()) cmd += " --file-filter=" + q(title + " | " + pattern);
    } else {
        cmd = "kdialog --title " + q(title) + (save ? " --getsavefilename " : " --getopenfilename ") + q(at);
        if (!pattern.empty()) cmd += " " + q(pattern);
    }
    cmd += " 2>/dev/null";
    st_ = std::make_shared<State>();
    std::thread([st = st_, cmd] {
        std::string out;
        if (FILE* p = popen(cmd.c_str(), "r")) {
            char buf[4096];
            while (std::fgets(buf, sizeof buf, p)) out += buf;
            if (pclose(p) != 0) out.clear();   // (cancelled)
        }
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
        st->path = out;
        st->done = true;
    }).detach();
    return true;
#endif
}

bool FileDialog::busy() const { return st_ && !st_->done; }

bool FileDialog::finished(std::string& path) {
    if (!st_ || !st_->done) return false;
    path = st_->path;
    st_.reset();
    return true;
}

} // namespace spatia
