// spatia-server: a host with no player of its own (a machine left running for others). Its console is the admin's:
//   players                   who is here (id, name, signature, avatar)
//   kick <id> [why]           ban <id> [why]           unban <uuid>         bans
//   props                     remove <prop id>         clear [player id]
//   say <text>                password [new]           policy               set <key> <value>
//   save                      quit
// Its settings are host.json in the data folder (common/store.hpp), as the game's own host saves them; the command
// line overrides them.
#include "common/store.hpp"
#include "server/host.hpp"
#include <filesystem>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <sstream>
#include <thread>

using namespace spatia;

static std::atomic<bool> quitting{false};

static void usage() {
    std::puts("spatia-server [--port N] [--password PW] [--level file.scena] [--name NAME] [--max-players N] [--no-lan]");
}

static const char* onOff(bool b) { return b ? "on" : "off"; }

static void printAbilities(const char* who, const Abilities& a) {
    std::printf("%s: interact %s, props %s, %u each, %u triangles, %.2f x %.2f x %.2f m; mirrors %s, browsers %s, pens %s, editor %s, wand %s, magnet %s\n",
                who, onOff(a.interact), onOff(a.props), a.maxProps, a.maxPropTriangles, a.maxPropSize.z, a.maxPropSize.x, a.maxPropSize.y,
                onOff(a.mirrors), onOff(a.browsers), onOff(a.pens), onOff(a.editor), onOff(a.physWand), onOff(a.magnet));
}

static void printPolicy(const Policy& p, const Abilities& defaults) {
    std::printf("name %s, players %u\n", p.serverName.c_str(), p.maxPlayers);
    std::printf("avatars %s, at most %s, %u triangles\n", p.customAvatars ? "own" : "default only", humanBytes(p.maxAvatarBytes).c_str(),
                p.maxAvatarTriangles);
    std::printf("protected avatars %s\n", onOff(p.protectedAvatars));
    std::printf("props' files at most %s\n", humanBytes(p.maxPropBytes).c_str());
    std::printf("custom shaders %s\n", onOff(p.customShaders));
    printAbilities("whoever joins", defaults);
    std::puts("(set keys: name players avatars protected avatar-mb shaders prop-mb; and for whoever joins, or one player with\n"
              " allow <id> <key> <value>: interact props prop-tris prop-size LxWxH prop-count mirrors browsers pens editor wand magnet)");
}

// a key of the world's (1), of what a player may do (2), or none (0)
static int setKey(Policy& p, Abilities& a, const std::string& k, const std::string& v) {
    try {
        auto on = [&] { return v == "on" || v == "1" || v == "yes" || v == "true"; };
        if (k == "name") p.serverName = v.substr(0, 64);
        else if (k == "players") p.maxPlayers = uint32_t(std::stoul(v));
        else if (k == "avatars") p.customAvatars = on();
        else if (k == "protected") p.protectedAvatars = on();
        else if (k == "avatar-mb") p.maxAvatarBytes = uint64_t(std::stod(v) * 1024 * 1024);
        else if (k == "avatar-tris") p.maxAvatarTriangles = uint32_t(std::stoul(v));
        else if (k == "prop-mb") p.maxPropBytes = uint64_t(std::stod(v) * 1024 * 1024);
        else if (k == "shaders") p.customShaders = on();
        else if (k == "interact") return a.interact = on(), 2;
        else if (k == "props") return a.props = on(), 2;
        else if (k == "prop-tris") return a.maxPropTriangles = uint32_t(std::stoul(v)), 2;
        else if (k == "prop-count") return a.maxProps = uint32_t(std::min<unsigned long>(std::stoul(v), 1000)), 2;
        else if (k == "mirrors") return a.mirrors = on(), 2;
        else if (k == "browsers") return a.browsers = on(), 2;
        else if (k == "pens") return a.pens = on(), 2;
        else if (k == "editor") return a.editor = on(), 2;
        else if (k == "wand") return a.physWand = on(), 2;
        else if (k == "magnet") return a.magnet = on(), 2;
        else if (k == "prop-size") {   // L x W x H: length (depth, z), width (x), height (y)
            float l, w, h;
            if (std::sscanf(v.c_str(), "%fx%fx%f", &l, &w, &h) != 3 || !(l > 0 && w > 0 && h > 0)) return 0;
            a.maxPropSize = {w, h, l};
            return 2;
        } else return 0;
        return 1;
    } catch (...) {
        return 0;
    }
}

int main(int argc, char** argv) {
    HostConfig cfg;
    cfg.load();
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--port") cfg.port = uint16_t(std::atoi(next().c_str()));
        else if (a == "--password") cfg.password = next();
        else if (a == "--level") cfg.level = next();
        else if (a == "--name") cfg.policy.serverName = next();
        else if (a == "--max-players") cfg.policy.maxPlayers = uint32_t(std::atoi(next().c_str()));
        else if (a == "--no-lan") cfg.lan = false;
        else return usage(), a == "-h" || a == "--help" ? 0 : 1;
    }
    std::signal(SIGINT, [](int) { quitting = true; });
    std::signal(SIGTERM, [](int) { quitting = true; });
    Host host;
    {   // (the assets: beside the program, else the source tree's)
        std::error_code ec;
        const std::string beside = (std::filesystem::absolute(argv[0], ec).parent_path() / "assets").string();
        host.assetsDir = std::filesystem::exists(beside + "/avatars", ec) ? beside : SPATIA_SOURCE_ASSETS;
    }
    host.log = [](const std::string& s) { std::printf("[%s] %s\n", nowText().c_str(), s.c_str()), std::fflush(stdout); };
    std::string err;
    if (!host.start(cfg, err)) {
        std::fprintf(stderr, "can't host: %s\n", err.c_str());
        return 1;
    }
    auto worldAsks = [&](bool always) {   // (what the world's game needs: shown, and taken when its admin says so)
        const GameRules asked = worldRules(host.config().level);
        if (asked.set.empty()) return void(always && std::puts("this world asks for no game rules"));
        if (!always && asked == host.config().rulesSeen) return;
        std::puts("this world asks for these game rules (\"rules take\" sets them, \"rules skip\" keeps yours):");
        if (!asked.note.empty()) std::printf("  %s\n", asked.note.c_str());
        for (const GameRule& r : gameRules())
            if (auto it = asked.set.find(r.key); it != asked.set.end())
                std::printf("  %s: %s\n", r.label, r.number ? std::to_string(int(it->second)).c_str() : onOff(it->second != 0));
        std::fflush(stdout);
    };
    worldAsks(false);
    std::mutex mu;
    std::vector<std::string> commands;
    std::thread console([&] {
        std::string line;
        while (!quitting && std::getline(std::cin, line)) {
            std::lock_guard<std::mutex> l(mu);
            commands.push_back(line);
        }
    });
    console.detach();
    const auto t0 = std::chrono::steady_clock::now();
    while (!quitting) {
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        host.tick(now);
        std::vector<std::string> todo;
        {
            std::lock_guard<std::mutex> l(mu);
            todo.swap(commands);
        }
        for (const std::string& line : todo) {
            std::istringstream in(line);
            std::string cmd, rest;
            in >> cmd;
            std::getline(in >> std::ws, rest);
            Policy pol = host.policy();
            if (cmd == "players") {
                for (const auto& p : host.peers())
                    std::printf("%u  %-20s %s  %s  avatar %s, %d props\n", p.id, p.name.c_str(), p.uuid.c_str(), p.address.c_str(),
                                p.avatarHash.empty() ? "default" : (humanBytes(p.avatar.bytes) + ", " + (p.sealed ? "protected" : std::to_string(p.avatar.triangles) + " tris")).c_str(),
                                p.props),
                        printAbilities("  may", p.abilities);
            } else if (cmd == "allow") {   // allow <id> <key> <value>: what one player may do
                std::istringstream rs(rest);
                uint32_t id = 0;
                std::string k, v;
                rs >> id >> k >> v;
                bool found = false;
                for (const auto& p : host.peers()) {
                    if (p.id != id || p.admin) continue;
                    Abilities a = p.abilities;
                    Policy ignored;
                    if (setKey(ignored, a, k, v) == 2) host.setAbilities(p.uuid, p.name, a), printAbilities(p.name.c_str(), a);
                    else std::puts("allow <id> <key> <value>: see policy");
                    found = true;
                }
                if (!found) std::printf("no player %u (the host's own can't be limited)\n", id);
            } else if (cmd == "kick" || cmd == "ban") {
                std::istringstream rs(rest);
                uint32_t id = 0;
                std::string why;
                rs >> id;
                std::getline(rs >> std::ws, why);
                const bool ok = cmd == "kick" ? host.kick(id, why) : host.ban(id, why);
                if (!ok) std::printf("no player %u\n", id);
            } else if (cmd == "unban") {
                std::puts(host.unban(rest) ? "unbanned" : "not banned");
            } else if (cmd == "bans") {
                for (const Ban& b : host.bans().all()) std::printf("%s  %s  %s  %s\n", b.uuid.c_str(), b.name.c_str(), b.when.c_str(), b.reason.c_str());
            } else if (cmd == "props") {
                for (const auto& p : host.props())
                    std::printf("%u  owner %u  %s  %u tris  %.2f x %.2f x %.2f m\n", p.id, p.owner, humanBytes(p.stats.bytes).c_str(),
                                p.stats.triangles, p.stats.size.x * p.xf.scale, p.stats.size.z * p.xf.scale, p.stats.size.y * p.xf.scale);
            } else if (cmd == "remove") {
                std::puts(host.removeProp(uint32_t(std::atoi(rest.c_str()))) ? "removed" : "no such prop");
            } else if (cmd == "clear") {
                host.clearProps(uint32_t(std::atoi(rest.c_str())));
            } else if (cmd == "screens") {
                for (const Screen& sc : host.screens())
                    std::printf("%u  owner %u  %s  %.1f x %.1f m  %s\n", sc.id, sc.owner, sc.kind == ScreenKind::Browser ? "browser" : "mirror", sc.w, sc.h, sc.url.c_str());
            } else if (cmd == "show") {   // show <screen> <address>: localhost:8080 is this computer's, for everyone there
                std::istringstream rs(rest);
                uint32_t id = 0;
                std::string url;
                rs >> id >> url;
                const std::string stream = localToStreamUrl(url);
                if (!stream.empty()) url = stream;
                else if (url.find("://") == std::string::npos && !url.empty()) url = "https://" + url;
                if (url.empty() || !host.setScreenUrl(id, url)) std::puts("show <screen> <address>: a browser screen's number (see screens), and what it shows");
                else std::printf("screen %u shows %s%s\n", id, url.c_str(), stream.empty() ? "" : " (this computer's: every player may reach that port while it does)");
            } else if (cmd == "say") {
                host.say(rest);
            } else if (cmd == "password") {
                host.setPassword(rest);
                std::puts(rest.empty() ? "no password now" : "password set");
            } else if (cmd == "policy") {
                printPolicy(pol, host.config().defaults);
            } else if (cmd == "set") {
                std::istringstream rs(rest);
                std::string k, v;
                rs >> k >> v;
                Abilities d = host.config().defaults;
                const int which = setKey(pol, d, k, v);
                if (which == 1) host.setPolicy(pol);
                if (which == 2) host.setDefaultAbilities(d);
                if (which) printPolicy(host.policy(), host.config().defaults);
                else std::puts("set <key> <value>: see policy");
            } else if (cmd == "rules") {
                const GameRules asked = worldRules(host.config().level);
                if (rest == "take" || rest == "skip") host.setRules(rest == "take" ? asked : GameRules{}, asked), printPolicy(host.policy(), host.config().defaults);
                else worldAsks(true);
            } else if (cmd == "save") {
                HostConfig c = host.config();
                c.save();
                std::puts("saved host.json");
            } else if (cmd == "quit" || cmd == "stop") {
                quitting = true;
            } else if (!cmd.empty()) {
                std::puts("players | allow | kick | ban | unban | bans | props | remove | clear | screens | show | say | password | policy | set | rules | save | quit");
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    host.stop();
    return 0;
}
