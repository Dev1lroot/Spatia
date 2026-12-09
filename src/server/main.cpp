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

static void printPolicy(const Policy& p) {
    std::printf("name %s, players %u\n", p.serverName.c_str(), p.maxPlayers);
    std::printf("avatars %s, at most %s, %u triangles\n", p.customAvatars ? "own" : "default only", humanBytes(p.maxAvatarBytes).c_str(),
                p.maxAvatarTriangles);
    std::printf("props %s, at most %s, %u triangles, %.2f x %.2f x %.2f m, %u each\n", p.props ? "on" : "off",
                humanBytes(p.maxPropBytes).c_str(), p.maxPropTriangles, p.maxPropSize.x, p.maxPropSize.z, p.maxPropSize.y,
                p.maxPropsPerPlayer);
    std::printf("custom shaders %s\n", p.customShaders ? "on" : "off");
    std::printf("mirrors %s, browsers %s, pens %s\n", p.mirrors ? "on" : "off", p.browsers ? "on" : "off", p.pens ? "on" : "off");
    std::puts("(set keys: name players avatars avatar-mb avatar-tris props prop-mb prop-tris prop-size LxWxH prop-count shaders mirrors browsers pens)");
}

static bool setKey(Policy& p, const std::string& k, const std::string& v) {
    try {
        auto on = [&] { return v == "on" || v == "1" || v == "yes" || v == "true"; };
        if (k == "name") p.serverName = v.substr(0, 64);
        else if (k == "players") p.maxPlayers = uint32_t(std::stoul(v));
        else if (k == "avatars") p.customAvatars = on();
        else if (k == "avatar-mb") p.maxAvatarBytes = uint64_t(std::stod(v) * 1024 * 1024);
        else if (k == "avatar-tris") p.maxAvatarTriangles = uint32_t(std::stoul(v));
        else if (k == "props") p.props = on();
        else if (k == "prop-mb") p.maxPropBytes = uint64_t(std::stod(v) * 1024 * 1024);
        else if (k == "prop-tris") p.maxPropTriangles = uint32_t(std::stoul(v));
        else if (k == "prop-count") p.maxPropsPerPlayer = uint32_t(std::stoul(v));
        else if (k == "shaders") p.customShaders = on();
        else if (k == "mirrors") p.mirrors = on();
        else if (k == "browsers") p.browsers = on();
        else if (k == "pens") p.pens = on();
        else if (k == "prop-size") {   // L x W x H: length (depth, z), width (x), height (y)
            float l, w, h;
            if (std::sscanf(v.c_str(), "%fx%fx%f", &l, &w, &h) != 3) return false;
            p.maxPropSize = {w, h, l};
        } else return false;
        return true;
    } catch (...) {
        return false;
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
    host.log = [](const std::string& s) { std::printf("[%s] %s\n", nowText().c_str(), s.c_str()), std::fflush(stdout); };
    std::string err;
    if (!host.start(cfg, err)) {
        std::fprintf(stderr, "can't host: %s\n", err.c_str());
        return 1;
    }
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
                                p.avatarHash.empty() ? "default" : (humanBytes(p.avatar.bytes) + ", " + std::to_string(p.avatar.triangles) + " tris").c_str(),
                                p.props);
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
            } else if (cmd == "say") {
                host.say(rest);
            } else if (cmd == "password") {
                host.setPassword(rest);
                std::puts(rest.empty() ? "no password now" : "password set");
            } else if (cmd == "policy") {
                printPolicy(pol);
            } else if (cmd == "set") {
                std::istringstream rs(rest);
                std::string k, v;
                rs >> k >> v;
                if (setKey(pol, k, v)) host.setPolicy(pol), printPolicy(pol);
                else std::puts("set <key> <value>: see policy");
            } else if (cmd == "save") {
                HostConfig c = host.config();
                c.save();
                std::puts("saved host.json");
            } else if (cmd == "quit" || cmd == "stop") {
                quitting = true;
            } else if (!cmd.empty()) {
                std::puts("players | kick | ban | unban | bans | props | remove | clear | say | password | policy | set | save | quit");
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    host.stop();
    return 0;
}
