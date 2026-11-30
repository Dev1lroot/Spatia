// spatia-creator: Spatia Creator Companion (creator.hpp): models from Forma made into avatars, props and worlds, packages
// opened, changed, signed and tried out.
//   spatia-creator [FILE]        a model to make into a package, or a package to open
//   --assets DIR                 where Spatia's assets are (default: beside the program, else the source tree's)
#include "creator/creator.hpp"
#include <cstdio>
#include <filesystem>
#include <string>

#ifdef __linux__
#include <unistd.h>
#endif

namespace fs = std::filesystem;

static std::string exeDir(const char* argv0) {
#ifdef __linux__
    char buf[4096];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) return fs::path(std::string(buf, size_t(n))).parent_path().string();
#endif
    return fs::absolute(argv0).parent_path().string();
}

int main(int argc, char** argv) {
    std::string assets, file;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--assets" && i + 1 < argc) assets = argv[++i];
        else if (a == "-h" || a == "--help") return std::puts("spatia-creator [FILE] [--assets DIR]"), 0;
        else file = a;
    }
    const std::string dir = exeDir(argv[0]);
    if (assets.empty()) {
        std::error_code ec;
        assets = fs::exists(dir + "/assets/fonts", ec) ? dir + "/assets" : SPATIA_SOURCE_ASSETS;
    }
    if (!file.empty()) file = fs::absolute(file).string();
    spatia::Creator app(assets, dir);
    if (!app.init()) return 1;
    return app.run(file);
}
