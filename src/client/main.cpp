// spatia: the game.
//   --vr                 in a headset (OpenXR: SteamVR, Monado ...); --vr-sim: VR's drawing without one
//   --opengl             OpenGL instead of Vulkan
//   --no-intro           straight to the characters
//   --character NAME     as this character (made if there is none of that name)
//   --avatar FILE        (with --character) give it this avatar: .forma, .fbx, .obj, .gltf, .glb or a package
//   --single [--level F] a singleplayer game (the flat world, or the level F.forma)
//   --host [--level F] [--password PW]   host (with the saved host settings)
//   --join HOST[:PORT] [--password PW]   join
//   --assets DIR         where the assets are (default: beside the program, else the source tree's)
//   --screenshot F.png   (dev aid) a picture of the world after a moment, then quit
#include "client/app.hpp"
#include "common/net.hpp"
#include <cstdio>
#include <filesystem>
#include <string>

#ifdef __linux__
#include <unistd.h>
#endif

using namespace spatia;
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
    Config cfg;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--vr") cfg.vr = true;
        else if (a == "--vr-sim") cfg.vr = cfg.vrSim = true;
        else if (a == "--opengl") cfg.opengl = true;
        else if (a == "--no-intro") cfg.intro = false;
        else if (a == "--character") cfg.character = next();
        else if (a == "--avatar") cfg.avatar = next();
        else if (a == "--single") cfg.single = true;
        else if (a == "--host") cfg.host = true;
        else if (a == "--join") cfg.join = next();
        else if (a == "--level") cfg.level = next();
        else if (a == "--password") cfg.password = next();
        else if (a == "--assets") cfg.assetsDir = next();
        else if (a == "--screenshot") cfg.screenshot = next(), cfg.intro = false;
        else {
            std::puts("spatia [--vr | --vr-sim] [--opengl] [--no-intro] [--character NAME] [--single | --host | --join HOST[:PORT]]\n"
                      "       [--level FILE.forma] [--password PW] [--assets DIR]");
            return a == "-h" || a == "--help" ? 0 : 1;
        }
    }
    if (cfg.assetsDir.empty()) {
        const std::string beside = exeDir(argv[0]) + "/assets";
        std::error_code ec;
        cfg.assetsDir = fs::exists(beside + "/fonts", ec) ? beside : SPATIA_SOURCE_ASSETS;
    }
    App app(cfg);
    return app.run();
}
