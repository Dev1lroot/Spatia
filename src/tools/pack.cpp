// spatia-pack: makes .avatar and .world files, and checks them (docs/packaging.md).
//
//   spatia-pack avatar <folder with avatar.json | model file> [-o name.avatar]
//   spatia-pack prop <folder with prop.json | model file> [-o name.prop]
//   spatia-pack world <folder with world.json> [-o name.world]
//   spatia-pack sign <package> <file.character> [-o out]  signs it with that character's key (common/pack_sign.hpp)
//   (avatar / prop / world: --sign <file.character> signs what is made)
//   spatia-pack check <file.avatar | file.world> ...
//   spatia-pack list <file.avatar | file.world>          what is in it
//   spatia-pack info <a model or a package> [bone]       its parts, materials, shapes and bones (what avatar.json names)
//
// Nothing is written when there are errors (--force writes it anyway). The exit status: 0 fine, 1 errors, 2 misuse.
#include "common/pack_check.hpp"
#include "common/pack_sign.hpp"
#include "common/model.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

using namespace spatia;
namespace fs = std::filesystem;

static int usage() {
    std::fputs("spatia-pack avatar <folder | model> [-o out.avatar] [--force] [--sign file.character]\n"
               "spatia-pack prop <folder | model> [-o out.prop] [--force] [--sign file.character]\n"
               "spatia-pack world <folder> [-o out.world] [--force] [--sign file.character]\n"
               "spatia-pack sign <package> <file.character> [-o out]\n"
               "spatia-pack check <file.avatar | file.world> ...\n"
               "spatia-pack list <file.avatar | file.world>\n"
               "spatia-pack info <model | package> [bone]\n",
               stderr);
    return 2;
}

static void print(const PackReport& r) {
    for (const auto& e : r.errors) std::printf("\033[31merror:\033[0m %s\n", e.c_str());
    for (const auto& w : r.warnings) std::printf("\033[33mwarning:\033[0m %s\n", w.c_str());
    for (const auto& i : r.info) std::printf("  %s\n", i.c_str());
}

int main(int argc, char** argv) {
    if (argc < 3) return usage();
    const std::string cmd = argv[1];
    if (cmd == "check") {
        int bad = 0;
        for (int i = 2; i < argc; ++i) {
            std::vector<uint8_t> bytes;
            std::printf("%s\n", argv[i]);
            if (!readFileBytes(argv[i], bytes, 512u << 20)) {
                std::printf("\033[31merror:\033[0m can't read it\n");
                ++bad;
                continue;
            }
            const PackReport r = checkPackage(bytes);
            print(r);
            std::printf("%s\n", r.ok() ? "ok" : "NOT OK");
            bad += !r.ok();
        }
        return bad ? 1 : 0;
    }
    if (cmd == "sign") {   // a package signed with a character's key (written over it, or to -o)
        if (argc < 4) return usage();
        std::string out = argv[2];
        for (int i = 4; i < argc; ++i) {
            if (!std::strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
            else return usage();
        }
        std::vector<uint8_t> bytes;
        Files f;
        std::string err;
        if (!readFileBytes(argv[2], bytes, 512u << 20) || !readZip(bytes, f, err)) return std::printf("can't read it: %s\n", err.c_str()), 1;
        PackSignature s;
        if (!signWithCharacter(f, argv[3], err, &s)) return std::printf("\033[31merror:\033[0m %s\n", err.c_str()), 1;
        if (!writeFileBytes(out, writeZip(f))) return std::printf("can't write %s\n", out.c_str()), 1;
        std::printf("%s: %s\n", out.c_str(), s.text().c_str());
        return 0;
    }
    if (cmd == "list") {
        std::vector<uint8_t> bytes;
        Files f;
        std::string err;
        if (!readFileBytes(argv[2], bytes, 512u << 20) || !readZip(bytes, f, err)) return std::printf("can't read it: %s\n", err.c_str()), 1;
        for (const auto& [n, d] : f) std::printf("%10zu  %s\n", d.size(), n.c_str());
        return 0;
    }
    if (cmd == "info") {   // what avatar.json can name: its parts, materials, shapes, bones (one bone's rest frame)
        Model m;
        std::string err;
        if (!loadModelFile(argv[2], m, err)) return std::printf("can't read it: %s\n", err.c_str()), 1;
        auto line = [](const char* what, const std::vector<std::string>& names) {
            std::printf("%s (%zu):", what, names.size());
            for (const std::string& n : names) std::printf(" [%s]", n.c_str());
            std::printf("\n");
        };
        std::vector<std::string> mats, bones;
        for (const auto& mt : m.materials) mats.push_back(mt.name);
        for (const auto& b : m.bones) bones.push_back(b.name);
        line("parts", m.parts), line("materials", mats), line("shapes", m.morphs), line("bones", bones);
        std::printf("box: %.3f %.3f %.3f .. %.3f %.3f %.3f m; %u triangles\n", m.min.x, m.min.y, m.min.z, m.max.x, m.max.y, m.max.z, m.stats.triangles);
        for (size_t k = 0; k < m.parts.size(); ++k) {   // (each part's box: where it is, -Z ahead)
            V3 lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f};
            for (const ModelBatch& b : m.batches)
                if (b.part == int(k))
                    for (const ModelVertex& v : b.verts)
                        lo = {std::min(lo.x, v.pos[0]), std::min(lo.y, v.pos[1]), std::min(lo.z, v.pos[2])},
                        hi = {std::max(hi.x, v.pos[0]), std::max(hi.y, v.pos[1]), std::max(hi.z, v.pos[2])};
            if (lo.x <= hi.x) std::printf("  part %-14s %.3f %.3f %.3f .. %.3f %.3f %.3f\n", m.parts[k].c_str(), lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
        }
        if (argc > 3)
            for (const auto& b : m.bones)
                if (b.name == argv[3]) {
                    std::printf("%s at %.4f %.4f %.4f, rest:", b.name.c_str(), b.rest[12], b.rest[13], b.rest[14]);
                    for (float f : b.rest) std::printf(" %.4f", f);
                    std::printf("\n");
                }
        return 0;
    }
    if (cmd != "avatar" && cmd != "world" && cmd != "prop") return usage();
    std::string src = argv[2], out, signer;
    bool force = false;
    for (int i = 3; i < argc; ++i) {
        if (!std::strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
        else if (!std::strcmp(argv[i], "--sign") && i + 1 < argc) signer = argv[++i];
        else if (!std::strcmp(argv[i], "--force")) force = true;
        else return usage();
    }
    while (src.size() > 1 && src.back() == '/') src.pop_back();
    if (out.empty()) out = (fs::is_directory(src) ? fs::path(src).filename().string() : fs::path(src).stem().string()) + "." + cmd;
    std::vector<uint8_t> bytes;
    const PackReport r = cmd == "avatar" ? buildAvatar(src, bytes) : cmd == "prop" ? buildProp(src, bytes) : buildWorld(src, bytes);
    print(r);
    if (!r.ok() && !force) {
        std::printf("NOT written: %zu error(s) (--force writes it anyway)\n", r.errors.size());
        return 1;
    }
    if (!signer.empty()) {   // (signed last: over exactly what is written)
        Files f;
        std::string err;
        PackSignature s;
        if (!readZip(bytes, f, err) || !signWithCharacter(f, signer, err, &s)) return std::printf("\033[31merror:\033[0m can't sign it: %s\n", err.c_str()), 1;
        bytes = writeZip(f);
        std::printf("  %s\n", s.text().c_str());
    }
    if (!writeFileBytes(out, bytes)) return std::printf("can't write %s\n", out.c_str()), 1;
    std::printf("wrote %s (%s)%s\n", out.c_str(), humanBytes(bytes.size()).c_str(), r.ok() ? "" : " with errors");
    return r.ok() ? 0 : 1;
}
