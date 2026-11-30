#include "engine/threads.hpp"
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

#ifdef __linux__
#include <cxxabi.h>
#include <execinfo.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <exception>
#endif

namespace spatia {

#ifdef __linux__
namespace {
char crashPath[1024] = "";
void crashWrite(int fd, const char* s) {
    if (s) (void)!write(fd, s, std::strlen(s)), (void)!write(2, s, std::strlen(s));
}
void crashStack(int fd) {
    void* frames[64];
    const int n = backtrace(frames, 64);
    backtrace_symbols_fd(frames, n, fd);
    backtrace_symbols_fd(frames, n, 2);
}
int crashOpen() { return crashPath[0] ? open(crashPath, O_WRONLY | O_CREAT | O_APPEND, 0644) : 2; }
void onCrash(int sig) {
    signal(sig, SIG_DFL);
    const int fd = crashOpen();
    char name[32] = "?", line[128];
    pthread_getname_np(pthread_self(), name, sizeof name);
    const std::time_t now = std::time(nullptr);
    std::snprintf(line, sizeof line, "\n==== crash at %ld: signal %d (%s) in thread %s\n", long(now), sig, strsignal(sig), name);
    crashWrite(fd, line);
    crashStack(fd);
    if (fd != 2) close(fd);
    raise(sig);
}
}   // namespace

void crashNote(const char* what) {
    const int fd = crashOpen();
    crashWrite(fd, "\n==== "), crashWrite(fd, what), crashWrite(fd, "\n");
    if (fd != 2) close(fd);
}

void installCrashLog(const std::string& path) {
    std::snprintf(crashPath, sizeof crashPath, "%s", path.c_str());
    void* warm[2];
    backtrace(warm, 2);   // (loads what it needs now, not in the handler)
    for (int sig : {SIGABRT, SIGSEGV, SIGFPE, SIGBUS, SIGILL}) signal(sig, onCrash);
    std::set_terminate([] {
        std::string why = "uncaught exception";
        if (const std::exception_ptr e = std::current_exception()) {
            try {
                std::rethrow_exception(e);
            } catch (const std::exception& x) {
                why += std::string(": ") + x.what();
            } catch (...) {
            }
        } else {
            why = "std::terminate with no exception (a thread left running?)";
        }
        crashNote(why.c_str());
        std::abort();
    });
}
#else
void crashNote(const char*) {}
void installCrashLog(const std::string&) {}
#endif

void nameThisThread(const std::string& name) {
    const std::string n = name.substr(0, 15);
#ifdef _WIN32
    // (SetThreadDescription: Windows 10 1607 on; looked up, so older systems and older MinGW headers do without)
    using SetDesc = HRESULT(WINAPI*)(HANDLE, PCWSTR);
    static const auto set = reinterpret_cast<SetDesc>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription")));
    if (!set) return;
    const std::wstring w(n.begin(), n.end());
    set(GetCurrentThread(), w.c_str());
#elif defined(__APPLE__)
    pthread_setname_np(n.c_str());
#else
    pthread_setname_np(pthread_self(), n.c_str());
#endif
}

}   // namespace spatia
