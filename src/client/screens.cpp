// The windows' contents.
//   the characters: the circle's overlay (Left, Right, the name, Play, Edit; or New Character), making one (Import
//     Character | Create new Character: a nickname, then an avatar), editing one, the avatar browser
//   Play: Create Instance (name, port, password; then the world browser), Load Instance, Join Instance, Settings, Quit
//   in the world: the menu (Avatar, Place, World, Settings, Quit) and what it opens: changing the avatar and its
//     settings, placing props, models, mirrors and browsers, the world (about it; the admin's settings, another world,
//     people: mute, block, kick, ban), settings, chat
#include "client/app.hpp"
#include "client/binds.hpp"
#include "common/pack_check.hpp"
#include "common/primitives.hpp"
#include "common/quick_ring.hpp"
#include "engine/voice.hpp"
#include "engine/vr.hpp"
#ifdef SPATIA_VULKAN
#include "engine/vk/vkgl.hpp"
#endif
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>

namespace fs = std::filesystem;

namespace spatia {

namespace {
std::string fileName(const std::string& p) { return fs::path(p).filename().string(); }
std::string stemOf(const std::string& p) { return fs::path(p).stem().string(); }
std::string homeDir() { return std::getenv("HOME") ? std::getenv("HOME") : "."; }
constexpr Rgba DANGER{0.35f, 0.14f, 0.14f, 1}, FAINT{0.18f, 0.20f, 0.26f, 0.55f};

// what the avatar browser is choosing for: a new character, one being edited, or me in the world
enum class AvatarFor { New, Edit, World };
AvatarFor avatarFor = AvatarFor::New;
std::string avatarChar;              // (the character's id)
std::string avatarSel;               // the chosen: a library file, "" the default, CURRENT the character's own
std::string avatarSearch;
bool avatarConfirm = false;
const std::string CURRENT = "@current";

// the world browser: for a new instance, or (the admin's) another world for this one
enum class WorldFor { Create, Change };
WorldFor worldFor = WorldFor::Create;
std::string worldSel, worldSearch;
bool worldConfirm = false;

// a library listed again now and then (and at once when it changed)
struct Listing {
    std::vector<LibItem> items;
    std::string query;
    double at = -100;
};
std::map<int, Listing> listings;
const std::vector<LibItem>& listed(LibKind k, const std::string& assets, const std::string& query, double now) {
    Listing& l = listings[int(k)];
    if (now - l.at > 2 || l.query != query) l.items = library::list(k, assets, query), l.query = query, l.at = now;
    return l.items;
}
void relist() { listings.clear(); }
} // namespace

void App::buildWindows() {
    using Tile = Gui::Tile;
    int sw = 1280, sh = 760;
    glfwGetWindowSize(win_, &sw, &sh);
    updateKeyboard();
    if (screen == Page::World) drawScreenBars();
    auto draw = [&](const std::string& id, const std::string& title, float w, float h, const std::function<void(Gui&)>& body) {
        Window& win = window(id, title, w, h);
        if (!win.open) return;
        if (win.frameless) {   // (an overlay: the whole screen on the desktop, a wide panel in VR)
            win.x = 0, win.y = 0;
            const bool square = id == "emotions";   // (the quick ring: square in VR, not the overlays' wide panel)
            win.w = inVr() ? (square ? 900.0f : 1600.0f) : float(sw), win.h = inVr() ? 900.0f : float(sh);
        } else {
            // its size: as its player sized it, else as it asks; never bigger than the screen (it scrolls)
            const float maxW = inVr() ? 1800.0f : float(sw) - 20, maxH = inVr() ? 1400.0f : float(sh) - 20;
            win.w = std::clamp(win.userW > 0 ? win.userW : w, 240.0f, std::max(240.0f, maxW));
            win.h = std::clamp(win.userH > 0 ? win.userH : h, 140.0f, std::max(140.0f, maxH));
        }
        win.bind();
        gui_.begin(win, uiIn_[id]);
        drawing_ = &win;
        body(gui_);
        drawing_ = nullptr;
        if (gui_.closeClicked()) win.open = false;
        gui_.end();
        win.unbind(sw, sh);
        if (!win.frameless) holdWindow(win, sw, sh);
    };
    auto charById = [&](const std::string& id) -> Character* {
        if (me && me->id == id && avatarFor == AvatarFor::World) return &*me;
        for (Character& c : chars)
            if (c.id == id) return &c;
        return nullptr;
    };
    if (avatarChar.empty() && std::getenv("SPATIA_SHOT_MENUS")) avatarChar = settings.lastCharacter;   // (dev aid: a character's windows)
    auto openAvatars = [&](AvatarFor f, const std::string& charId) {
        avatarFor = f, avatarChar = charId, avatarConfirm = false, avatarSearch.clear();
        const Character* c = charById(charId);
        avatarSel = c && c->hasAvatar() ? CURRENT : "";
        relist();
        openWindow("avatars");
    };
    // a character's height: any avatar made as tall as its player likes, within what the host allows (100 to 200 cm unless
    // it says otherwise); kept with the character, and the host told, when let go
    auto heightRow = [&](Gui& g, Character& c, float made, const char* win) {
        const Policy pol = screen == Page::World ? session.policy : Policy{};
        static float dragging = -1;
        static std::string whose;
        const std::string key = win + c.id;
        const bool mine = dragging >= 0 && whose == key;
        float h = mine ? dragging : avatarHeightCm(pol, made, c.heightCm);
        auto keep = [&](float cm) {
            characters::setHeight(c, cm);
            if (me && me->id == c.id) me->heightCm = c.heightCm;
            for (Character& o : chars)
                if (o.id == c.id) o.heightCm = c.heightCm;
        };
        if (g.slider("Height", h, pol.minAvatarCm, pol.maxAvatarCm, "%.0f cm")) dragging = h, whose = key;
        if (dragging >= 0 && whose == key && !uiIn_[win].down) keep(std::round(dragging)), dragging = -1;
        char line[160];
        std::snprintf(line, sizeof line, "Made %.0f cm tall; any height from %.0f to %.0f cm.", made, pol.minAvatarCm, pol.maxAvatarCm);
        g.note(line, theme::dim);
        if (c.heightCm > 0 && g.button("As made")) keep(0);
    };
    auto note = [&](Gui& g) {
        if (!status.empty()) g.note(status, {1, 0.85f, 0.5f, 1});
        if (dialogOpen()) g.note("A file dialog is open.", theme::dim);
    };

    // ---- the loading screen: what is being waited for, and how far along ----
    {
        Window& lw = window("loading", "", 800, 600);
        lw.frameless = true, lw.closable = false, lw.resizable = false;
        if (loading.on && !lw.open) openWindow("loading");
        if (!loading.on && lw.open) closeWindow("loading");
    }
    draw("loading", "", 800, 600, [&](Gui& g) {
        const float W = window("loading", "", 0, 0).w, H = window("loading", "", 0, 0).h;
        g.backdrop({0.06f, 0.07f, 0.09f, 0.97f});
        const float cw = std::min(560.0f, W - 80);
        g.at(W / 2 - cw / 2, H / 2 - 90, cw);
        g.centered(loading.title);
        g.space(10);
        g.centered(loading.step, theme::dim);
        g.space(6);
        g.progress(loading.progress, 14);
        if (loading.progress >= 0) g.centered(std::to_string(int(loading.progress * 100 + 0.5f)) + "%", theme::dim);
        else g.space(18);
        g.space(18);
        g.at(W / 2 - 90, g.cursorY(), 180);
        if (loading.canSkip) {
            if (g.button("Go in now", true, theme::accent)) goInNow_ = true;
        } else if (g.button("Cancel")) {
            leave("cancelled");
        }
    });

    // ---- the main menu: what to do at the left, the characters' circle beside it (its front one is who does it) ----
    {
        Window& hw = window("home", "", 800, 600);
        hw.frameless = true, hw.closable = false, hw.resizable = false;
    }
    draw("home", "", 800, 600, [&](Gui& g) {
        const float W = window("home", "", 0, 0).w, H = window("home", "", 0, 0).h;
        const int idx = ringIndex(), n = int(chars.size());
        const bool plus = idx >= n;
        const float side = menuSide(W), mid = inVr() ? W / 2 : side + (W - side) / 2;   // (the circle's middle: drawCharacters')
        // ---- what to do ----
        const float pad = 24, bw = side - 2 * pad;
        g.plate(12, 12, side - 12, H - 24, {0.07f, 0.08f, 0.11f, 0.86f});
        g.at(pad + 4, 34, bw);
        g.heading("Spatia");
        g.label(plus ? "No one chosen" : "Playing as " + chars[size_t(idx)].name, theme::dim);
        g.space(12);
        auto item = [&](Icon icon, const char* label, bool enabled, Rgba face) {
            const bool hit = g.iconButton(icon, label, bw, 54, enabled, face);
            g.space(4);
            return hit;
        };
        const Rgba plain{0.18f, 0.20f, 0.26f, 0.95f};
        const char* go = nullptr;
        if (item(Icon::Plus, "Create a world", !plus, {0.16f, 0.36f, 0.62f, 1})) go = "create";
        if (item(Icon::Folder, "Load a world", !plus, plain)) go = "load";
        if (item(Icon::Link, "Join someone", !plus, plain)) go = "join";
        if (go) {   // (played as the one in front)
            const Character c = chars[size_t(idx)];
            if (!me || me->id != c.id) selectCharacter(c);
            status.clear();
            closeWindow("home"), openWindow(go);
        }
        if (item(Icon::Gear, "Settings", true, plain)) openWindow("settings");
        if (plus) g.note(n ? "Turn to a character to play as, or make another." : "Welcome! Make a character first: who you are to everyone you meet.", theme::dim);
        if (!status.empty()) g.note(status, {1, 0.85f, 0.5f, 1});
        g.at(pad + 4, H - 12 - pad - 48, bw);
        if (g.iconButton(Icon::Power, "Quit", bw, 48, true, DANGER)) quit();
        // ---- who ----
        const float arrow = std::min(230.0f, (W - side) / 2 - 90);
        if (n > 0) {
            g.at(mid - arrow - 70, H * 0.48f - 50, 70);
            if (g.iconButton(Icon::Left, "", 70, 100, true, FAINT)) spin(-1);
            g.at(mid + arrow, H * 0.48f - 50, 70);
            if (g.iconButton(Icon::Right, "", 70, 100, true, FAINT)) spin(1);
        }
        const float strip = H - 12 - 48, tools = strip - 58;
        if (plus) {
            g.at(mid - 130, H * 0.48f - 120, 260);
            if (g.iconButton(Icon::Plus, "New Character", 260, 240, true, FAINT)) closeWindow("home"), openWindow("newchar");
        } else {
            const Character& c = chars[size_t(idx)];
            g.at(mid - 220, std::max(24.0f, H * nameAt() - 52), 440);
            g.centered(c.name, theme::text, {0.05f, 0.06f, 0.09f, 0.7f});
            g.centered(c.avatarName.empty() ? "the default avatar" : stemOf(c.avatarName), {0.8f, 0.84f, 0.9f, 1}, {0.05f, 0.06f, 0.09f, 0.5f});
            const std::string id = c.id;
            g.at(mid - 154, tools, 150);
            if (g.iconButton(Icon::Person, "Avatar", 150, 44, true, plain)) closeWindow("home"), openAvatars(AvatarFor::Edit, id);
            g.at(mid + 4, tools, 150);
            if (g.iconButton(Icon::Pen, "Edit", 150, 44, true, plain)) avatarChar = id, closeWindow("home"), openWindow("editchar");
        }
        // everyone, by name, along the bottom (as many as fit, about the one in front): a click turns the circle to them
        const float cw = 150, gap = 8, room = 2 * std::min(mid - side, W - mid) - 24;
        const int fit = std::clamp(int((room + gap) / (cw + gap)), 1, n + 1);
        const int first = std::clamp(idx - fit / 2, 0, n + 1 - fit);
        for (int k = 0; k < fit; ++k) {
            const int i = first + k;
            g.at(mid - (float(fit) * (cw + gap) - gap) / 2 + float(k) * (cw + gap), strip, cw);
            if (g.iconButton(i == n ? Icon::Plus : Icon::Person, i == n ? "New" : chars[size_t(i)].name, cw, 40, true, i == idx ? theme::accent : plain) && i != idx) {
                int by = i - idx;   // (the short way round)
                if (by > (n + 1) / 2) by -= n + 1;
                if (by < -(n + 1) / 2) by += n + 1;
                spin(by);
            }
        }
        g.flow();
    });

    // ---- a new character: imported, or made ----
    static std::string newName;
    draw("newchar", "New Character", 520, 300, [&](Gui& g) {
        const int k = g.tiles({{Icon::Import, "Import"}, {Icon::Plus, "Create new"}, {Icon::Back, "Back"}});
        g.note("Import: a .character file someone kept (yours, from another computer). Create: a nickname, then an avatar.", theme::dim);
        if (k == 0) {
            chooseFile("Import a character", characters::folder(), {".character"}, [this](const std::string& path) {
                std::string err;
                if (auto c = characters::importFile(path, err)) {
                    status = c->name + " is here";
                    goHome(c->id);
                } else status = "can't import it: " + err;
            });
        }
        if (k == 1) newName.clear(), closeWindow("newchar"), openWindow("nickname");
        if (k == 2) goHome();
        note(g);
    });
    draw("nickname", "Create new Character", 480, 260, [&](Gui& g) {
        g.label("Nickname", theme::dim);
        const bool enter = uiIn_["nickname"].enter;
        g.field("name", newName, false, "what others see over you");
        const bool ok = !characters::cleanName(newName).empty();
        g.row(2);
        const bool back = g.button("Back");
        const bool next = g.button("Next", ok, theme::accent) || (enter && ok);
        g.endRow();
        if (back) closeWindow("nickname"), openWindow("newchar");
        if (next) {
            std::string err;
            if (auto c = characters::create(newName, err)) {
                chars = characters::list();
                closeWindow("nickname");
                openAvatars(AvatarFor::New, c->id);
            } else status = err;
        }
        note(g);
    });

    // ---- editing a character ----
    static std::string editName, editFor;
    static bool confirmDelete = false;
    draw("editchar", "Edit Character", 560, 560, [&](Gui& g) {
        Character* c = charById(avatarChar);
        if (!c) return goHome();
        if (editFor != c->id) editFor = c->id, editName = c->name, confirmDelete = false;
        g.label("Nickname", theme::dim);
        g.row(2);
        g.field("name", editName, false, "nickname");
        if (g.button("Rename", !characters::cleanName(editName).empty() && editName != c->name)) {
            characters::rename(*c, editName);
            status = "now called " + c->name;
        }
        g.endRow();
        g.note("Signature " + c->uuid, theme::dim);
        g.note("Avatar: " + (c->avatarName.empty() ? std::string("the default avatar") : c->avatarName), theme::dim);
        if (const Avatar* pa = previewAvatar(c->avatarPath()); pa && pa->gpu) heightRow(g, *c, pa->gpu->model.stats.size.y * 100, "editchar");
        const int k = g.tiles({{Icon::Person, "Avatar"}, {Icon::Export, "Export"}, {Icon::Trash, confirmDelete ? "Really?" : "Delete", false, true,
                                                                                  confirmDelete ? theme::bad : DANGER},
                               {Icon::Back, "Back"}},
                              120, 120);
        g.note("Never give your .character file to anyone: it holds your signature, so whoever has it can be you on every "
               "host. Export it only to keep it, or to play on your own other computer.",
               theme::bad);
        if (confirmDelete) g.note("Delete again to delete it for good: its signature can never be made again.", theme::bad);
        if (k == 0) closeWindow("editchar"), openAvatars(AvatarFor::Edit, c->id);
        if (k == 1) {
            const std::string id = c->id;
            chooseSave("Export the character", homeDir(), c->name + ".character", {".character"}, [this, id](const std::string& path) {
                for (const Character& ch : chars)
                    if (ch.id == id) {
                        std::string err, to = path;
                        if (fs::path(to).extension() != ".character") to += ".character";
                        status = characters::exportTo(ch, to, err) ? "kept in " + to : "can't export it: " + err;
                    }
            });
        }
        if (k == 2) {
            if (confirmDelete) {
                status = characters::remove(*c) ? c->name + " is gone" : "can't delete it";
                confirmDelete = false;
                goHome();
                return;
            }
            confirmDelete = true;
        }
        if (k == 3) goHome(c->id);
        note(g);
    });

    // ---- the avatar browser: a grid of previews; search, import; delete, export the chosen ----
    draw("avatars", "Choose an avatar", 860, 720, [&](Gui& g) {
        Character* c = avatarFor == AvatarFor::World ? (me ? &*me : nullptr) : charById(avatarChar);
        if (!c) return closeWindow("avatars");
        g.row(3);
        g.field("search", avatarSearch, false, "search");
        if (g.iconButton(Icon::Import, "Import", 0, 0, !dialogOpen())) {
            chooseFile("Import an avatar", homeDir(), library::importable(LibKind::Avatar), [this](const std::string& path) {
                std::string out, err;
                if (library::importFile(LibKind::Avatar, path, out, err)) avatarSel = out, status = stemOf(out) + " is in your avatars", relist();
                else status = "can't import it: " + err;
            });
        }
        g.label(c->name, theme::dim);
        g.endRow();
        // the cells: the default, the character's own (as it is in it), then the library
        struct Entry {
            std::string key, preview, label, sub;
            const LibItem* item = nullptr;
        };
        std::vector<Entry> cells;
        const std::vector<LibItem>& lib = listed(LibKind::Avatar, cfg.assetsDir, avatarSearch, now);
        if (avatarSearch.empty()) {
            cells.push_back({"", "", "Default", "built in"});
            if (c->hasAvatar()) cells.push_back({CURRENT, c->avatarPath(), stemOf(c->avatarName), "now"});
        }
        for (const LibItem& it : lib) cells.push_back({it.path, it.path, it.name, it.builtIn ? "the game's" : "yours", &it});
        int sel = -1;
        for (size_t i = 0; i < cells.size(); ++i)
            if (cells[i].key == avatarSel) sel = int(i);
        const int k = g.grid("cells", int(cells.size()), sel, 180, 230,
                             [&](int i) {
                                 const Entry& e = cells[size_t(i)];
                                 Cell cell{e.label, e.sub, Icon::Person};
                                 if (!previewError(e.preview).empty()) cell.sub = "can't be read", cell.dim = true;
                                 return cell;
                             },
                             [&](int i) { return preview(cells[size_t(i)].preview, i == sel); });
        if (k >= 0) avatarSel = cells[size_t(k)].key, avatarConfirm = false;
        g.separator();
        const Entry* chosen = sel >= 0 ? &cells[size_t(sel)] : nullptr;
        if (chosen && !previewError(chosen->preview).empty()) g.note(chosen->label + ": " + previewError(chosen->preview), theme::bad);
        g.row(4);
        const bool back = g.button("Back");
        const bool mine = chosen && chosen->item && !chosen->item->builtIn;
        if (g.iconButton(Icon::Trash, avatarConfirm ? "Really?" : "Delete", 0, 0, mine, avatarConfirm ? theme::bad : theme::button)) {
            if (avatarConfirm) {
                std::string err;
                status = library::remove(*chosen->item, err) ? chosen->label + " deleted" : "can't delete it: " + err;
                avatarSel = c->hasAvatar() ? CURRENT : "", avatarConfirm = false;
                relist();
            } else avatarConfirm = true;
        }
        if (g.iconButton(Icon::Export, "Export", 0, 0, chosen && !chosen->preview.empty() && !dialogOpen())) {
            const std::string from = chosen->preview;
            chooseSave("Export the avatar", homeDir(), chosen->label + ".avatar", {".avatar"}, [this, from](const std::string& path) {
                std::string err, to = path;
                if (fs::path(to).extension() != ".avatar") to += ".avatar";
                status = library::exportTo(LibItem{from, "", false}, to, err) ? "kept in " + to : "can't export it: " + err;
            });
        }
        const bool next = g.button(avatarFor == AvatarFor::World ? "Use it" : "Next", chosen && previewError(chosen->preview).empty(), theme::accent);
        g.endRow();
        note(g);
        if (back) {
            closeWindow("avatars");
            if (avatarFor == AvatarFor::World) openWindow("avatarmenu");
            else if (avatarFor == AvatarFor::Edit) openWindow("editchar");
            else goHome(c->id);
        }
        if (next && chosen) {
            std::string err;
            const bool ok = chosen->key == CURRENT || characters::setAvatar(*c, chosen->key, err);
            if (!ok) {
                status = "that avatar: " + err;
                return;
            }
            status = c->name + (chosen->key.empty() ? " wears the default avatar" : " wears " + chosen->label);
            closeWindow("avatars");
            if (avatarFor == AvatarFor::World) {
                for (Character& ch : chars)
                    if (ch.id == c->id) ch = *c;
                loadMyAvatar();
                openWindow("menu");
            } else goHome(c->id);
        }
    });

    // ---- an instance of our own ----
    static std::string instName, instPw;
    static double instPort = 0;
    static bool instLan = true;
    draw("create", "Create Instance", 500, 420, [&](Gui& g) {
        if (instName.empty() && me) instName = me->name + "'s instance";
        if (instPort == 0) instPort = hostCfg.port ? hostCfg.port : DEFAULT_PORT;
        g.row(2);
        g.label("Instance name", theme::dim);
        g.field("name", instName, false, "what others see");
        g.label("Instance port", theme::dim);
        g.number("port", instPort, 1, 65535);
        g.label("Instance password", theme::dim);
        g.field("pw", instPw, true, "(empty: none)");
        g.endRow();
        g.check("Show it on this network (LAN)", instLan);
        if (screen == Page::World) g.note("Starting it takes you out of the world you are in.", theme::dim);
        g.note("Its limits (avatars, props, scripts) are in the world's menu once you are in: World > World settings.", theme::dim);
        g.row(2);
        if (g.button("Back")) {
            if (screen == Page::World) closeWindow("create"), openWindow("world");   // (come from there: still in it)
            else goHome();
        }
        if (g.button("Next", !instName.empty(), theme::accent)) {
            worldFor = WorldFor::Create, worldSel.clear(), worldSearch.clear(), worldConfirm = false;
            if (const std::string lobby = cfg.assetsDir + "/worlds/lobby.world"; std::filesystem::exists(lobby)) worldSel = lobby;   // (the default world)
            relist();
            closeWindow("create"), openWindow("worlds");
        }
        g.endRow();
        note(g);
    });

    // ---- the world browser ----
    draw("worlds", "Choose a world", 860, 720, [&](Gui& g) {
        g.row(2);
        g.field("search", worldSearch, false, "search");
        if (g.iconButton(Icon::Import, "Import", 0, 0, !dialogOpen())) {
            chooseFile("Import a world", homeDir(), library::importable(LibKind::World), [this](const std::string& path) {
                std::string out, err;
                if (library::importFile(LibKind::World, path, out, err)) worldSel = out, status = stemOf(out) + " is in your worlds", relist();
                else status = "can't import it: " + err;
            });
        }
        g.endRow();
        struct Entry {
            std::string path, label, sub;
            const LibItem* item = nullptr;
        };
        std::vector<Entry> cells;
        if (worldSearch.empty()) cells.push_back({"", "The flat world", "a floor without end"});
        const std::vector<LibItem>& lib = listed(LibKind::World, cfg.assetsDir, worldSearch, now);
        for (const LibItem& it : lib) cells.push_back({it.path, it.name, it.builtIn ? "the game's" : "yours", &it});
        int sel = -1;
        for (size_t i = 0; i < cells.size(); ++i)
            if (cells[i].path == worldSel) sel = int(i);
        const int k = g.grid("cells", int(cells.size()), sel, 220, 210,
                             [&](int i) {
                                 const Entry& e = cells[size_t(i)];
                                 Cell cell{e.label, e.sub, Icon::Globe};
                                 if (!e.path.empty() && !previewError(e.path).empty()) cell.sub = "can't be read", cell.dim = true;
                                 return cell;
                             },
                             [&](int i) { return cells[size_t(i)].path.empty() ? 0u : preview(cells[size_t(i)].path, i == sel); });
        if (k >= 0) worldSel = cells[size_t(k)].path, worldConfirm = false;
        g.separator();
        const Entry* chosen = sel >= 0 ? &cells[size_t(sel)] : nullptr;
        g.row(3);
        const bool back = g.button("Back");
        const bool mine = chosen && chosen->item && !chosen->item->builtIn;
        if (g.iconButton(Icon::Trash, worldConfirm ? "Really?" : "Delete", 0, 0, mine, worldConfirm ? theme::bad : theme::button)) {
            if (worldConfirm) {
                std::string err;
                status = library::remove(*chosen->item, err) ? chosen->label + " deleted" : "can't delete it: " + err;
                worldSel.clear(), worldConfirm = false;
                relist();
            } else worldConfirm = true;
        }
        const bool go = g.button(worldFor == WorldFor::Create ? "Start Instance" : "Change the world", chosen != nullptr, theme::accent);
        g.endRow();
        note(g);
        if (back) {
            closeWindow("worlds");
            openWindow(worldFor == WorldFor::Create ? "create" : "world");
        }
        if (go && chosen) {
            if (worldFor == WorldFor::Change) {
                const std::string path = chosen->path;
                closeWindow("worlds");
                askRules(path, true, "worlds", [this, path](const GameRules& rules, const GameRules& asked) {
                    if (!changeWorld(path)) return openWindow("worlds");
                    if (host) {
                        host->setRules(rules, asked);
                        hostCfg = host->config();
                        if (!singleplayer_) hostCfg.save();
                        saveInstance();
                    }
                    closeAll();
                });
                return;
            }
            Instance in;
            in.name = instName;
            in.cfg = hostCfg;
            in.cfg.policy.serverName = instName;
            in.cfg.port = uint16_t(instPort);
            in.cfg.password = instPw;
            in.cfg.level = chosen->path;
            in.cfg.lan = instLan;
            in.lastPlayed = nowText();
            closeWindow("worlds");
            askRules(in.cfg.level, true, "worlds", [this, in](const GameRules& rules, const GameRules& asked) mutable {
                applyGameRules(in.cfg, rules, asked);
                instances::save(in);
                if (startHost(in.cfg, false)) instanceId = in.id;
            });
        }
    });

    static int pickedInst = -1;
    static bool instConfirm = false;
    draw("load", "Load Instance", 560, 520, [&](Gui& g) {
        const std::vector<Instance> all = instances::list();
        std::vector<std::string> rows;
        for (const Instance& in : all)
            rows.push_back(in.name + "   " + (in.cfg.level.empty() ? "the flat world" : stemOf(in.cfg.level)) + ", port " + std::to_string(in.cfg.port) +
                           (in.cfg.password.empty() ? "" : ", password"));
        const int k = g.list("all", rows, pickedInst, 8);
        if (k >= 0) pickedInst = k, instConfirm = false;
        const bool picked = pickedInst >= 0 && pickedInst < int(all.size());
        if (picked && !all[size_t(pickedInst)].lastPlayed.empty()) g.note("Last played " + all[size_t(pickedInst)].lastPlayed, theme::dim);
        g.row(3);
        if (g.button("Back")) goHome();
        if (g.button(instConfirm ? "Really?" : "Delete", picked, instConfirm ? theme::bad : theme::button)) {
            if (instConfirm) instances::remove(all[size_t(pickedInst)]), pickedInst = -1, instConfirm = false;
            else instConfirm = true;
        }
        if (g.button("Start Instance", picked, theme::accent)) {
            Instance in = all[size_t(pickedInst)];
            in.lastPlayed = nowText();
            const bool changed = !(worldRules(in.cfg.level) == in.cfg.rulesSeen);   // (else as it was confirmed)
            closeWindow("load");
            askRules(in.cfg.level, changed, "load", [this, in, changed](const GameRules& rules, const GameRules& asked) mutable {
                if (changed) applyGameRules(in.cfg, rules, asked);
                instances::save(in);
                if (startHost(in.cfg, false)) instanceId = in.id;
            });
        }
        g.endRow();
        note(g);
    });

    // ---- the world's game rules, before it starts: what it asks for, to confirm or correct ----
    draw("rules", "Game rules", 560, 620, [&](Gui& g) {
        RulesAsked& R = rulesAsked_;
        g.heading(R.world);
        if (!R.asked.note.empty()) g.note(R.asked.note);
        g.note("This world is made for these rules. Change what you like, then start.", theme::dim);
        g.separator();
        for (const GameRule& rule : gameRules()) {
            auto it = R.chosen.set.find(rule.key);
            if (it == R.chosen.set.end()) continue;
            const double asks = R.asked.set[rule.key];
            const std::string label = std::string(rule.label) + (*rule.about ? std::string(" (") + rule.about + ")" : "");
            if (rule.number) {
                g.row(2);
                g.label(label);
                g.number(std::string("rule/") + rule.key, it->second, rule.lo, rule.hi);
                g.endRow();
            } else if (bool on = it->second != 0; g.check(label, on)) it->second = on ? 1 : 0;
            if (it->second != asks) g.note(std::string("The world asks for ") + (rule.number ? std::to_string(int(asks)) : asks != 0 ? "on" : "off") + ".", {1, 0.85f, 0.5f, 1});
        }
        g.separator();
        g.note("They are for everyone who joins; you, the host, may always do anything. With the next world your own settings come back. Menu > Players changes them later.", theme::dim);
        if (!(host ? host->config() : hostCfg).players.empty()) g.note("Players you have set apart keep what you gave them.", theme::dim);
        g.row(3);
        if (g.button("Back")) {
            closeWindow("rules");
            return openWindow(R.from);
        }
        const bool mine = g.button("Keep my settings"), go = g.button("Use these rules", true, theme::accent);
        g.endRow();
        if (mine || go) {
            const auto then = std::move(R.then);
            const GameRules chosen = go ? R.chosen : GameRules{}, asked = R.asked;
            closeWindow("rules");
            if (then) then(chosen, asked);
        }
    });

    // ---- hosting: the port, the password, the level and the limits ----
    static double avMinCm = 0, avMaxCm = 0;
    static double maxPlayers = 0, avMb = 0, avTris = 0, prMb = 0;
    static bool hostInit = false;
    auto policyEditor = [&](Gui& g, Policy& p) {
        if (!hostInit) {
            maxPlayers = p.maxPlayers, avMb = double(p.maxAvatarBytes) / (1 << 20), avTris = p.maxAvatarTriangles;
            avMinCm = p.minAvatarCm, avMaxCm = p.maxAvatarCm;
            prMb = double(p.maxPropBytes) / (1 << 20);
            hostInit = true;
        }
        g.heading("Avatars");
        g.check("Players may bring their own avatars", p.customAvatars);
        if (p.customAvatars) g.check("Protected ones too (the host can't look inside; each player's game checks them)", p.protectedAvatars);
        g.row(2);
        g.label("Largest file (MB)", theme::dim);
        g.number("avmb", avMb, 0.1, 512, 1);
        g.label("Most triangles", theme::dim);
        g.number("avtris", avTris, 100, 10000000);
        g.label("Shortest (cm)", theme::dim);
        g.number("avmin", avMinCm, 10, 2000);
        g.label("Tallest (cm)", theme::dim);
        g.number("avmax", avMaxCm, 10, 2000);
        g.endRow();
        g.heading("Models players place");
        g.row(2);
        g.label("Largest file (MB)", theme::dim);
        g.number("prmb", prMb, 0.1, 512, 1);
        g.endRow();
        g.note("How many models each player may place, how big, and what they may use (mirrors, browsers, pens, the "
               "editor, the phys wand, the Magnet) is set for each player: Menu > Players.", theme::dim);
        g.heading("Everyone's");
        g.check("Models' own shaders run (Forma custom shaders)", p.customShaders);
        g.check("Avatars' own scripts run (sandboxed JavaScript)", p.avatarScripts);
        g.check("Props' scripts run (on the host: buttons, lids)", p.propScripts);
        g.check("Players may put up screens for everyone", p.screens);
        g.row(2);
        g.label("Most players", theme::dim);
        g.number("maxp", maxPlayers, 1, 256);
        g.endRow();
        p.maxPlayers = uint32_t(maxPlayers), p.maxAvatarBytes = uint64_t(avMb * (1 << 20)), p.maxAvatarTriangles = uint32_t(avTris);
        p.minAvatarCm = float(std::min(avMinCm, avMaxCm)), p.maxAvatarCm = float(std::max(avMinCm, avMaxCm));
        p.maxPropBytes = uint64_t(prMb * (1 << 20));
    };
    // ---- joining ----
    static LanScanner lan;
    static std::vector<LanGame> lanGames;
    static double joinPort = 0;
    static std::string joinPw;
    static LanGame joinTo;        // (one with a password, chosen: it is asked for)
    draw("join", "Join someone", 760, 640, [&](Gui& g) {
        lan.open();
        lan.poll(lanGames, now);
        auto go = [&](const std::string& host, uint16_t port) {
            settings.joinHost = host, settings.joinPort = port;
            settings.save();
            status.clear();
            join(host, port, joinPw);
        };
        if (!status.empty()) g.note(status, {1, 0.85f, 0.5f, 1});
        g.heading("On this network");
        if (lanGames.empty()) {
            static const char* dots[] = {"", ".", "..", "..."};
            g.note(std::string("Looking for games on your Wi-Fi or cable") + dots[int(now * 2) % 4], theme::dim);
        }
        for (const LanGame& l : lanGames) {
            const bool old = l.protocol != PROTOCOL_VERSION, full = l.most && l.players >= l.most;
            std::string what = (l.world.empty() ? "the flat world" : l.world) + "   " + std::to_string(l.players) + " of " + std::to_string(l.most) + " here   " + l.host;
            if (l.port != DEFAULT_PORT) what += ":" + std::to_string(l.port);
            if (l.password) what += "   (password)";
            if (full) what += "   (full)";
            if (old) what += "   (another version of Spatia)";
            const bool chosen = joinTo.port == l.port && joinTo.host == l.host;
            if (g.bigButton(l.motd.empty() ? "A game" : l.motd, what, !old && !full, chosen ? theme::accent : theme::button)) {
                if (l.password) joinTo = l, joinPw.clear();
                else joinPw.clear(), go(l.host, l.port);
            }
            if (chosen && l.password) {
                g.row(2);
                g.field("lanpw", joinPw, true, "its password");
                if (g.button("Join", !joinPw.empty(), theme::accent)) go(l.host, l.port);
                g.endRow();
            }
        }
        if (!settings.played.empty()) {
            g.heading("Played before");
            int gone = -1;
            for (size_t i = 0; i < settings.played.size(); ++i) {
                const Settings::Played p = settings.played[i];
                if (std::any_of(lanGames.begin(), lanGames.end(), [&](const LanGame& l) { return l.host == p.host && l.port == p.port; })) continue;   // (above)
                g.row(2);
                if (g.button(p.name.empty() ? p.host : p.name + "   " + p.host)) joinTo = {}, joinPw.clear(), go(p.host, p.port);
                if (g.button("Forget")) gone = int(i);
                g.endRow();
            }
            if (gone >= 0) settings.played.erase(settings.played.begin() + gone), settings.save();
        }
        g.heading("By address");
        if (joinPort == 0) joinPort = settings.joinPort;
        g.row(2);
        g.label("Address (a name or an IP)", theme::dim);
        g.field("addr", settings.joinHost, false, "host, or host:port");
        g.label("Port", theme::dim);
        g.number("port", joinPort, 1, 65535);
        g.label("Password", theme::dim);
        g.field("pw", joinPw, true, "(if it has one)");
        if (g.button("Back")) joinTo = {}, goHome();
        if (g.button("Join", !settings.joinHost.empty(), theme::accent)) {
            std::string host = settings.joinHost;
            std::erase(host, ' ');
            uint16_t port = uint16_t(joinPort);
            if (const size_t c = host.find(':'); c != std::string::npos && c == host.rfind(':')) {   // (host:port, as it was sent to them)
                const int n = std::atoi(host.c_str() + c + 1);
                if (n > 0 && n < 65536) port = uint16_t(n), joinPort = n;
                host.resize(c);
            }
            go(host, port);
        }
        g.endRow();
    });

    // ---- the file browser ----
    draw("picker", picker.title.empty() ? "Choose a file" : picker.title, 640, 600, [&](Gui& g) {
        namespace fs = std::filesystem;
        std::error_code ec;
        if (picker.dir.empty() || !fs::is_directory(picker.dir, ec)) picker.dir = std::getenv("HOME") ? std::getenv("HOME") : "/";
        const std::string home = std::getenv("HOME") ? std::getenv("HOME") : "/";
        // the places
        g.row(5);
        if (g.button("Home")) picker.dir = home;
        if (g.button("Desktop")) picker.dir = home + "/Desktop";
        if (g.button("Documents")) picker.dir = home + "/Documents";
        if (g.button("Downloads")) picker.dir = home + "/Downloads";
        if (g.button("Spatia's")) picker.dir = cfg.assetsDir;
        g.endRow();
        g.row(2);
        if (g.button("Up") && fs::path(picker.dir).has_parent_path()) picker.dir = fs::path(picker.dir).parent_path().string();
        std::string kinds;
        for (const std::string& k : picker.kinds) kinds += (kinds.empty() ? "" : " ") + k;
        g.label(kinds, theme::dim);
        g.endRow();
        g.note(picker.dir, theme::dim);
        // what is here: folders, then the files of the kinds wanted
        std::vector<std::string> dirs, files;
        for (const auto& e : fs::directory_iterator(picker.dir, fs::directory_options::skip_permission_denied, ec)) {
            const std::string n = e.path().filename().string();
            if (n.empty() || n[0] == '.') continue;
            if (e.is_directory(ec)) dirs.push_back(n);
            else {
                std::string ext = e.path().extension().string();
                for (char& c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
                if (std::find(picker.kinds.begin(), picker.kinds.end(), ext) != picker.kinds.end()) files.push_back(n);
            }
            if (dirs.size() + files.size() > 2000) break;
        }
        std::sort(dirs.begin(), dirs.end()), std::sort(files.begin(), files.end());
        std::vector<std::string> rows;
        for (const std::string& d : dirs) rows.push_back("> " + d + "/");
        int sel = -1;
        for (size_t i = 0; i < files.size(); ++i) {
            rows.push_back("  " + files[i]);
            if ((fs::path(picker.dir) / files[i]).string() == picker.selected) sel = int(dirs.size() + i);
        }
        const int k = g.list("entries", rows, sel, 8);
        if (k >= 0 && k < int(dirs.size())) picker.dir = (fs::path(picker.dir) / dirs[size_t(k)]).string(), picker.selected.clear(), picker.report.clear();
        else if (k >= int(dirs.size())) {
            picker.selected = (fs::path(picker.dir) / files[size_t(k) - dirs.size()]).string();
            picker.report.clear(), picker.reportOk = true;
            std::string ext = fs::path(picker.selected).extension().string();
            if (ext == ".avatar" || ext == ".world" || ext == ".prop") {   // (checked as spatia-pack checks it)
                std::vector<uint8_t> bytes;
                if (readFileBytes(picker.selected, bytes, 512u << 20)) {
                    const PackReport r = checkPackage(bytes);
                    picker.report = r.text(), picker.reportOk = r.ok();
                } else picker.report = "can't read it", picker.reportOk = false;
            }
        }
        if (!picker.selected.empty()) {
            g.label(fileName(picker.selected));
            if (!picker.report.empty()) g.note(picker.report, picker.reportOk ? theme::dim : theme::bad);
        }
        const bool saving = !picker.saveName.empty();
        if (saving) {   // (saving: a name, in the folder shown)
            if (!picker.selected.empty()) picker.saveName = fileName(picker.selected), picker.selected.clear();
            g.row(2);
            g.label("Save as", theme::dim);
            g.field("savename", picker.saveName, false, "its name");
            g.endRow();
        }
        g.row(2);
        if (saving ? g.button("Save here", !characters::cleanName(picker.saveName).empty())
                   : g.button("Use it", !picker.selected.empty() && picker.reportOk)) {
            auto done = picker.done;
            const std::string path = saving ? (fs::path(picker.dir) / picker.saveName).string() : picker.selected;
            closeWindow("picker");
            picker.saveName.clear();
            if (done) done(path);
        }
        if (g.button("Cancel")) closeWindow("picker");
        g.endRow();
    });

    // ---- settings: one page for each, opened from here ----
    draw("settings", "Settings", 520, 420, [&](Gui& g) {
        const int k = g.tiles({{Icon::Screen, "Video"}, {Icon::Link, "Controls"}, {Icon::Speaker, "Sound"}, {Icon::Person, "Avatars"},
                               {Icon::Browser, "Browser"}, {Icon::Sparkle, "API"}, {Icon::People, "OSC"}, {Icon::Mirror, "UI"},
                               {Icon::Back, "Done"}});
        if (k == 0) openWindow("video");
        if (k == 1) openWindow("controls");
        if (k == 2) openWindow("sound");
        if (k == 3) openWindow("modelset");
        if (k == 4) openWindow("browsing");
        if (k == 5) openWindow("api");
        if (k == 6) openWindow("osc");
        if (k == 7) openWindow("uiset");
        if (k == 8) settings.save(), closeWindow("settings");
    });
    // how windows and screens look: the screens' title bars above or below them, everyone's corners
    draw("uiset", "UI", 560, 420, [&](Gui& g) {
        g.heading("Screens' title bars");
        int below = settings.titleBarBelow ? 1 : 0;
        if (g.stepper("Title bar", {"Above the screen", "Below the screen"}, below)) settings.titleBarBelow = below == 1, settings.save();
        g.note("Where a mirror's or a browser's title bar (its address, X, eye, lock and pin) is, as you see them.", theme::dim);
        g.heading("Corners");
        if (g.slider("Corner radius", settings.cornerRadius, 0, 40, "%.0f px")) settings.save();
        g.note("How round the corners of windows and screens are (0: square).", theme::dim);
        if (g.button("Back to the defaults")) settings.titleBarBelow = false, settings.cornerRadius = 10, settings.save();
    });
    // the local API (docs/api.md): the player's own programs and devices switching their avatar
    draw("api", "API", 640, 640, [&](Gui& g) {
        g.note("Lets your own programs (a script, a stream deck, an ESP32 on your network) switch your avatar's emotions, "
               "toggles, choices, sliders, puppets and its own params, and chat. See docs/api.md.",
               theme::dim);
        if (g.check("Turn on the local API", settings.apiOn)) settings.save();
        int who = settings.apiLan ? 1 : 0;
        if (g.stepper("Who may call it", {"This computer only", "This computer and the local network"}, who)) settings.apiLan = who == 1, settings.save();
        if (settings.apiLan) g.note("Only private addresses (your home network) are answered, never the internet; still, anyone on your network "
                                    "with the token can use it.", theme::dim);
        double port = settings.apiPort;
        g.row(2);
        g.label("Port", theme::dim);
        if (g.number("port", port, 1024, 65535)) settings.apiPort = uint16_t(port), settings.save();
        g.endRow();
        if (settings.apiOn) {
            g.heading("Token");
            g.note("Every request needs it: Authorization: Bearer <token>, or ?token=<token>. Keep it as a password.", theme::dim);
            g.label(settings.apiToken.empty() ? "(made when it starts)" : settings.apiToken);
            g.row(2);
            if (g.button("Copy it", !settings.apiToken.empty())) glfwSetClipboardString(win_, settings.apiToken.c_str()), status = "the token is copied";
            if (g.button("A new token")) settings.apiToken.clear(), settings.save();   // (made again as it restarts: the old one stops working)
            g.endRow();
            if (api_.running()) {
                const std::string base = std::string("http://") + (settings.apiLan ? "<this computer's address>" : "127.0.0.1") + ":" +
                                         std::to_string(api_.port()) + "/api/v1";
                g.label("Running: " + base, theme::ok);
                g.note("Try: curl -H \"Authorization: Bearer <token>\" " + base + "/avatar", theme::dim);
                g.note("Or (an ESP32, a browser bookmark): " + base + "/emotion?name=Happy&on=toggle&token=<token>", theme::dim);
            } else if (!apiError.empty()) g.label("Can't start it: " + apiError, theme::bad);
        }
        if (g.bigButton("Done")) settings.save(), closeWindow("api");
    });
    // Spatia OSC (docs/osc.md): body trackers turning the avatar's bones
    draw("osc", "OSC", 600, 560, [&](Gui& g) {
        g.note("Body trackers (CustomBodyTracking, or any program that speaks Spatia OSC) turn your avatar's bones: hips, legs, "
               "feet, chest, head, arms, even a tail or the ears. Each bone they send follows its tracker; the rest move as "
               "usual. See docs/osc.md.",
               theme::dim);
        if (g.check("Hear body trackers (Spatia OSC)", settings.oscOn)) settings.save();
        int who = settings.oscLan ? 1 : 0;
        if (g.stepper("From", {"This computer only", "This computer and the local network"}, who)) settings.oscLan = who == 1, settings.save();
        if (settings.oscLan) g.note("Only private addresses (your home network) are heard, never the internet.", theme::dim);
        double port = settings.oscPort;
        g.row(2);
        g.label("UDP port", theme::dim);
        if (g.number("oscport", port, 1024, 65535)) settings.oscPort = uint16_t(port), settings.save();
        g.endRow();
        if (osc_.running()) {
            g.label("Listening on " + std::string(settings.oscLan ? "this computer's addresses" : "127.0.0.1") + ":" + std::to_string(osc_.port()), theme::ok);
            if (body_.bones.empty()) g.note("No tracker heard yet.", theme::dim);
            else {
                std::string names;
                for (const auto& [name, b] : body_.bones) names += (names.empty() ? "" : ", ") + name;
                g.note(std::to_string(body_.bones.size()) + " bone(s) tracked: " + names, theme::text);
            }
        } else if (!oscError.empty()) g.label("Can't listen: " + oscError, theme::bad);
        if (g.bigButton("Done")) settings.save(), closeWindow("osc");
    });
    // the browser screens: which sites they may open
    draw("browsing", "Browser", 560, 620, [&](Gui& g) {
        g.heading("Pages drawn by");
        g.row(2);
        for (BrowserKind k : {BrowserKind::Firefox, BrowserKind::Raccoon}) {
            const bool on = browserKind() == k;
            if (g.button(browserName(k), Browser::available(k) || on, on ? theme::accent : theme::button) && !on)
                settings.browser = k == BrowserKind::Raccoon ? "raccoon" : "firefox", settings.save();
        }
        g.endRow();
        if (!Browser::available(BrowserKind::Firefox)) g.note("Firefox isn't installed on this computer.", theme::dim);
        if (!Browser::available(BrowserKind::Raccoon)) g.note("Raccoon's program (spatia-raccoon) isn't beside the game.", theme::dim);
        g.note("Firefox shows any site as it is meant to be. Raccoon, our own browser, starts at once and takes less memory, but some "
               "sites and videos don't work in it yet. Open screens load again when you switch.", theme::dim);
        g.heading("What may load");
        g.note("Browser screens open only well-known sites (YouTube, Google, Wikipedia and a few more) unless you allow "
               "unknown sources. Someone else's screen may show any address: with unknown sources off, you see a notice instead.",
               theme::dim);
        if (g.check("Load unknown sources (any site)", settings.unknownSources)) settings.save();
        if (settings.unknownSources) g.note("Any page others put up will load on your computer.", theme::bad);
        if (g.check("Show the host's streams", settings.hostStreams)) settings.save();
        g.note("What the one hosting shows from their own computer (the Theater's screen, say). Off: a notice instead.", theme::dim);
        g.heading("Always allowed");
        std::string list;
        for (const std::string& d : knownSites()) list += (list.empty() ? "" : ", ") + d;
        g.note(list, theme::dim);
        if (g.bigButton("Done")) settings.save(), closeWindow("browsing");
    });
    // video: a profile (each sets the dearest at once), then a page each: the picture, shadows and light, detail
    static int videoPage = 0;
    if (const char* vp = std::getenv("SPATIA_SHOT_VIDEOPAGE")) videoPage = std::atoi(vp);   // (dev aid: Settings > Video's page)
    draw("video", "Video", 680, 820, [&](Gui& g) {
        const int now = settings.profile(PostFx::dlssHere());
        g.label(now < 0 ? "Profile (custom)" : "Profile", theme::dim);
        const int p = g.tiles({{Icon::Sparkle, "Low", now == 0}, {Icon::Sparkle, "Medium", now == 1}, {Icon::Sparkle, "High", now == 2},
                               {Icon::Sparkle, "Ultra", now == 3}},
                              130, 90);
        if (p >= 0) settings.setProfile(p, PostFx::dlssHere()), settings.save();
        g.note("Low suits a weak or old graphics card; Ultra a strong one. Each setting can then be changed on its own.", theme::dim);
        if (g.check("Keep it smooth (lower the graphics by itself when needed)", settings.keepSmooth)) settings.save();
        if (easeStep_ > 0) {
            const char* const by = drawn_.antialias == 10 ? "DLSS Ultra Performance" : drawn_.antialias == 9 ? "DLSS Performance" : drawn_.antialias == 8 ? "DLSS Balanced"
                                   : drawn_.antialias == 7 ? "DLSS Quality" : "";
            g.note("Lowered now, " + std::to_string(easeStep_) + " of " + std::to_string(EASE_STEPS) + (ease_.forMemory() ? ", as memory is short" : ", to keep up") +
                       (*by && PostFx::dlssHere() ? std::string(": ") + by : drawnRes_ < 1 ? ": resolution " + std::to_string(int(std::lround(drawnRes_ * 100))) + "%" : "") +
                       ". Your settings come back when there is time to spare.", theme::ok);
        }
        g.separator();
        {   // its pages: the picture, shadows and light, the effects (anti-aliasing, DLSS, TAA, AO, bloom), detail
            const int pg = g.tiles({{Icon::Screen, "Picture", videoPage == 0}, {Icon::Sparkle, "Lighting", videoPage == 1},
                                    {Icon::Shapes, "Effects", videoPage == 3}, {Icon::Gear, "Detail", videoPage == 2}, {Icon::Play, "Headset", videoPage == 4}},
                                   104, 76);
            static const int pages[] = {0, 1, 3, 2, 4};
            if (pg >= 0) videoPage = pages[pg];
        }
        g.separator();
        auto pick = [&](const std::string& label, const std::vector<std::string>& names, int& v, const std::string& about) {
            int x = std::clamp(v, 0, int(names.size()) - 1);
            if (g.stepper(label, names, x)) v = x, settings.save();
            if (!about.empty()) g.note(about, theme::dim);
        };
        auto percent = [&](const std::string& label, int& v, int lo, int hi, const std::string& about) {
            float f = float(v);
            char fmt[32];
            std::snprintf(fmt, sizeof fmt, "%%.0f%%%%");
            if (g.slider(label, f, float(lo), float(hi), fmt)) v = int(std::lround(f / 5) * 5);
            if (!about.empty()) g.note(about, theme::dim);
        };
        if (videoPage == 0) {
            float fov = float(settings.fov);
            if (g.slider("Field of view", fov, 40, 120, "%.0f deg")) settings.fov = int(std::lround(fov));
            g.note("How much of the world shows, top to bottom (the desktop's: a headset has its own)", theme::dim);
            percent("Resolution", settings.renderScale, 50, 150,
                    settings.antialias >= 7 && PostFx::dlssHere() ? "The world's, of the window's size. With DLSS on, its mode decides instead (Effects)"
                                                                  : "The world's, of the window's size: lower is faster and softer (menus stay sharp)");
            if (g.check("Fullscreen (F11)", settings.fullscreen)) settings.save();
            if (g.check("Vertical sync (no tearing, a little more delay)", settings.vsync)) gl::swapInterval(settings.vsync ? 1 : 0), settings.save();
            static const std::vector<int> caps = {0, 30, 60, 75, 90, 120, 144, 165, 240};
            int cap = int(std::find(caps.begin(), caps.end(), settings.maxFps) - caps.begin());
            if (cap >= int(caps.size())) cap = 0;
            pick("Max FPS", {"Unlimited", "30", "60", "75", "90", "120", "144", "165", "240"}, cap, "A cap on frames a second: saves power and heat");
            settings.maxFps = caps[size_t(cap)];
            percent("Brightness", settings.brightness, 25, 250, "The whole picture, darker or brighter");
            percent("Gamma", settings.gamma, 50, 200, "Its mid-tones, darker or lighter");
            if (g.check("Fog (haze far off)", settings.fog)) settings.save();
        } else if (videoPage == 1) {
            pick("Shadows", {"Off", "Low", "Medium", "High"}, settings.shadows, "The sun's shadows: off is the cheapest; high the sharpest (1024 .. 4096)");
            static const std::vector<int> dists = {8, 12, 14, 18, 24, 30, 40, 60};
            int d = int(std::find(dists.begin(), dists.end(), settings.shadowDistance) - dists.begin());
            if (d >= int(dists.size())) d = 3;
            pick("Shadow distance", {"8 m", "12 m", "14 m", "18 m", "24 m", "30 m", "40 m", "60 m"}, d,
                 "How far round you shadows are cast: further is blurrier at the same quality");
            settings.shadowDistance = dists[size_t(d)];
            if (g.check("Soft shadows (their edges blurred)", settings.softShadows)) settings.save();
            pick("Lighting", {"Simple", "Full"}, settings.lighting,
                 settings.lighting ? "The sun, the sky, a fill from the other side, a rim round the edges, highlights" : "The sun and the sky only: cheaper");
            if (g.check("Avatars' own lights (a cat's night vision)", settings.avatarLights)) settings.save();
            pick("Reflections", {"Off", "Low", "Medium", "High"}, settings.reflections,
                 "Shiny things and water reflect the world, and shade gets the light around it (light probes, one each 50 m "
                 "square near you): off is the cheapest, high the sharpest");
            pick("Global illumination", {"Off", "Low", "Medium", "High"}, settings.globalIllumination,
                 "Light traced as it goes and bounces: closed places dark, a room as light as what comes in. Uses the "
                 "reflections' sky (at least Low)");
        } else if (videoPage == 3) {   // (client/postfx: Strata's, for strong graphics cards)
            // anti-aliasing: its kind as tiles, then what that kind has to set
            const int aa = settings.antialias;
            const int fam = aa == 0 ? 0 : aa == 1 ? 1 : aa <= 4 ? 2 : aa == 5 ? 3 : aa == 6 ? 4 : 5;
            g.heading("Anti-aliasing");
            const int f = g.tiles({{Icon::None, "Off", fam == 0}, {Icon::Sparkle, "FXAA", fam == 1}, {Icon::Shapes, "SSAA", fam == 2},
                                   {Icon::Play, "TAA", fam == 3}, {Icon::Screen, "DLAA", fam == 4}, {Icon::Sparkle, "DLSS", fam == 5}},
                                  92, 74);
            if (f >= 0 && f != fam) {
                static const int first[] = {0, 1, 3, 5, 6, 7};
                settings.antialias = first[f], settings.save();
            }
            const std::string dlssWhy = PostFx::dlssWhy();
            const bool nvidia = settings.antialias >= 6;
            switch (fam) {
            case 0: g.note("Edges as they are drawn: steps where they cross pixels. The cheapest.", theme::dim); break;
            case 1: g.note("FXAA: edges found in the finished picture and smoothed along their way. Costs little; a little soft on fine text and "
                           "lines.", theme::dim); break;
            case 2: {
                int k = std::clamp(settings.antialias - 2, 0, 2);
                if (g.stepper("How much", {"1.5x (2.25 times the pixels)", "2x (4 times the pixels)", "2x, then FXAA"}, k)) settings.antialias = 2 + k, settings.save();
                g.note("The world drawn bigger than the screen, then filtered down: the cleanest edges, still and moving, and the dearest.", theme::dim);
                break;
            }
            case 3: g.note("TAA: the view nudged a fraction of a pixel each frame and the frames gathered: smooth, steady edges for little cost; "
                           "soft without sharpening.", theme::dim); break;
            case 4: g.note("DLAA: NVIDIA's (an RTX card) TAA by its AI, at full size: the best edges, and sharper than TAA.", theme::dim); break;
            default: {
                int k = std::clamp(settings.antialias - 7, 0, 2);
                if (g.stepper("Mode", {"Quality (67%)", "Balanced (58%)", "Performance (50%)"}, k)) settings.antialias = 7 + k, settings.save();
                g.note("DLSS: NVIDIA's (an RTX card): the world drawn smaller, then upscaled and smoothed by its AI: more frames, nearly as sharp.",
                       theme::dim);
            }
            }
            if (nvidia) {
                if (!dlssWhy.empty()) g.note("DLSS and DLAA can't run here (" + dlssWhy + "): TAA takes their place.", theme::bad);
                else g.note("NVIDIA DLSS is ready on this graphics card.", theme::ok);
            }
            if (settings.antialias >= 5) {
                g.slider("Sharpen", settings.sharpen, 0, 1, "%.2f");
                g.note("After TAA, DLAA and DLSS: gives back the detail their smoothing softens (0 off).", theme::dim);
            }
            if (settings.antialias == 5 || (nvidia && !dlssWhy.empty())) {
                float steady = 1 - (settings.taaBlend - 0.03f) / 0.27f;
                if (g.slider("TAA steadiness", steady, 0, 1, "%.2f")) settings.taaBlend = 0.03f + (1 - steady) * 0.27f;
                g.note("More: smoother, steadier edges, a faint trail behind what moves fast. Less: quicker to follow, less smoothed.", theme::dim);
            }
            g.separator();
            g.heading("Light");
            if (g.check("Ambient occlusion (corners and creases darker)", settings.ambientOcclusion)) settings.save();
            if (settings.ambientOcclusion) {
                g.slider("Its strength", settings.aoStrength, 0, 1.5f, "%.2f");
                g.slider("Its reach", settings.aoRadius, 0.15f, 1.5f, "%.2f m");
            }
            if (g.check("Bloom (the brightest things glow)", settings.bloom)) settings.save();
            if (settings.bloom) g.slider("Glow", settings.bloomStrength, 0, 2, "%.2f");
            g.separator();
            g.note("Each of these redraws the picture once more every frame: for strong graphics cards (Ultra turns them on). In VR they "
                   "work on each eye; the camera prop's pictures and videos get them too.", theme::dim);
        } else if (videoPage == 4) {
            percent("Resolution", settings.vrScale, 50, 150, "Of what the headset asks for: lower is faster and softer. It changes a moment after you let go");
            if (inVr()) {
                const VR::Eye& e = vr_->eyes[0];
                int w = e.width, h = e.height;
                std::string s = "Now " + std::to_string(w) + " x " + std::to_string(h) + " for each eye";
#ifdef SPATIA_VULKAN
                if (settings.antialias >= 7 && PostFx::dlssHere() && vkgl::dlssRenderSize(settings.antialias - 6, e.width, e.height, w, h))
                    s += ", drawn at " + std::to_string(w) + " x " + std::to_string(h) + " and upscaled by DLSS";
#endif
                g.note(s, theme::ok);
            }
            const bool dlss = PostFx::dlssHere();
            int k = !dlss || settings.antialias < 7 ? 0 : settings.antialias - 6;
            if (dlss) {
                pick("DLSS", {"Off", "Quality (67%)", "Balanced (58%)", "Performance (50%)"}, k,
                     "The world drawn smaller, then upscaled by NVIDIA's AI: much faster, nearly as sharp. (The same setting as in Effects)");
                if (k > 0) settings.antialias = 6 + k;
                else if (settings.antialias >= 7) settings.antialias = 5;   // (TAA)
            } else g.note("DLSS can't run here (" + PostFx::dlssWhy() + ")", theme::dim);
            pick("On the computer's screen", {"Nothing (fastest)", "The left eye", "The right eye"}, settings.vrMirror,
                 "What the game's window shows while you play in the headset. Screenshots and recordings work either way");
        } else {
            pick("Texture quality", {"Low (512 px)", "Medium (1024 px)", "Full"}, settings.textureQuality,
                 "The largest a model's picture is kept on the graphics card: lower saves its memory (models loaded after the change)");
            static const std::vector<int> an = {1, 2, 4, 8, 16};
            int a = int(std::find(an.begin(), an.end(), settings.anisotropy) - an.begin());
            if (a >= int(an.size())) a = 3;
            pick("Texture filtering", {"Mipmaps", "2x anisotropic", "4x anisotropic", "8x anisotropic", "16x anisotropic"}, a,
                 "Pictures seen at an angle, far off: sharper with more");
            settings.anisotropy = an[size_t(a)];
            pick("Mirror quality", {"Low (a quarter)", "Medium (half)", "Full"}, settings.mirrorQuality, "How sharp mirrors are: each mirror draws the world again");
            pick("Camera resolution", {"1280 x 720", "1920 x 1080", "2560 x 1440"}, settings.cameraRes,
                 "The camera prop's photos and videos (drawn with the same effects as your view)");
        }
        if (g.bigButton("Done")) settings.save(), closeWindow("video");
    });

    // controls: what each action is bound to (two keys each); click one, then press the key (or mouse button) for it
    draw("controls", "Controls", 640, 720, [&](Gui& g) {
        g.heading("Keys");
        g.note(bindAct >= 0 ? "Press the key (or mouse button) for it: Esc keeps what it was, Backspace leaves it empty."
                            : "Click a key to change it. Esc (the menu) and typing aren't rebound.",
               bindAct >= 0 ? Rgba{1, 0.85f, 0.5f, 1} : theme::dim);
        for (int i = 0; i < int(Act::Count); ++i) {
            const Act act = Act(i);
            const std::array<int, 2> b = binding(settings, act);
            g.row(3);
            g.label(actLabel(act));
            for (int s2 = 0; s2 < 2; ++s2) {
                const bool waiting = bindAct == i && bindSlot == s2;
                if (g.button(waiting ? "... press a key" : keyName(b[size_t(s2)]), true, waiting ? theme::accent : theme::button))
                    bindAct = i, bindSlot = s2, lastKey_ = 0, bindMouseArmed = false;
            }
            g.endRow();
        }
        if (g.button("Keys: back to their defaults")) settings.binds.clear(), settings.save(), bindAct = -1;
        g.separator();
        g.heading("Typing");
        if (g.check("The floating keyboard on the desktop too", settings.keyboardDesktop)) settings.save();
        g.note("In VR a keyboard floats before you whenever something takes typing: a menu's field, or a text box on a browser "
               "screen's page. Point at its keys and pull the trigger; hold its title bar to move and turn it, Hide (or its X) to "
               "put it away until the next field is clicked.",
               theme::dim);
        g.separator();
        g.heading("Mouse");
        g.slider("Mouse speed", settings.mouseSpeed, 0.2f, 3);
        if (g.check("Invert looking up and down", settings.invertY)) settings.save();
        g.heading("VR");
        if (g.check("Smooth turning (else by steps)", settings.vrSmoothTurn)) settings.save();
        float deg = float(settings.vrTurnDegrees);
        if (g.slider(settings.vrSmoothTurn ? "Turn speed" : "Turn step", deg, 10, 90, settings.vrSmoothTurn ? "%.0f x3 deg/s" : "%.0f deg"))
            settings.vrTurnDegrees = int(std::lround(deg));
        if (g.check("Laser pointers in the world (else only with menus open)", settings.lasers)) settings.save();
        g.note("Each hand's laser reaches what it points at: blue a window or a page, green what the trigger presses, pink a "
               "player, faint a wall or nothing.", theme::dim);
        g.heading("Horizon (lying down, reclining)");
        g.note("Lie or sit as you will play, look where ahead should be, and level the view: the world turns so that your head is "
               "upright and at standing height. Or hold the right thumbstick pressed for a second; the left one puts it back.",
               theme::dim);
        g.row(2);
        if (g.button(levelAt > 0 ? "Hold still ..." : "Level the view (in 3 s)", inVr() && levelAt == 0)) levelAt = now + 3;
        if (g.button("Put it back", !settings.horizon.empty())) resetView(), status = "the view is as the headset has it";
        g.endRow();
        if (!inVr()) g.note("(In VR only.)", theme::dim);
        g.note("VR: the left stick walks, the right one turns; left lower button the menu (a short press), right lower button "
               "the emotions, grip picks up, trigger clicks. Left lower button held: the left trigger takes a screenshot, held "
               "1.5 s records a video (again: stops).",
               theme::dim);
        if (g.bigButton("Done")) settings.save(), closeWindow("controls"), bindAct = -1;
    });
    // (a binding being changed: the next key or mouse button pressed)
    if (bindAct >= 0 && isOpen("controls")) {
        int code = 0;
        if (lastKey_ == GLFW_KEY_ESCAPE) bindAct = -1;
        else if (lastKey_ == GLFW_KEY_BACKSPACE) code = -1;
        else if (lastKey_ > 0) code = lastKey_;
        bool anyMouse = false;
        for (int mb = 0; mb < 8; ++mb)
            if (glfwGetMouseButton(win_, mb) == GLFW_PRESS) {
                anyMouse = true;
                if (bindMouseArmed && !code) code = MOUSE_BIND + mb;
            }
        if (!anyMouse) bindMouseArmed = true;   // (the click that chose it let go first)
        if (code && bindAct >= 0) {
            std::array<int, 2> b = binding(settings, Act(bindAct));
            b[size_t(bindSlot)] = code < 0 ? 0 : code;
            settings.binds[actName(Act(bindAct))] = b;
            settings.save();
            bindAct = -1;
        }
        lastKey_ = 0;
    } else if (!isOpen("controls")) bindAct = -1;
    draw("modelset", "Avatars and models", 520, 550, [&](Gui& g) {
        g.heading("Your avatar");
        int prot = settings.avatarProtection;
        if (g.stepper("Protection", {"Off", "Encrypted, for everyone here", "Encrypted, for those I choose", "The rest see pictures", "The rest see its surface"}, prot)) {
            settings.avatarProtection = prot, settings.save();
            if (screen == Page::World) offerMyAvatar();   // (sealed again, or not)
        }
        static const char* const SAYS[] = {
            "The host gets your avatar's file, and everyone here keeps a copy on their disk.",
            "Your avatar is encrypted before it leaves this computer: the host passes it on without the key, and nobody's game keeps "
            "it on disk. Whoever sees it still has it in memory, so someone with a hacked game could copy it.",
            "Encrypted, and the key goes only to the players you allow (Menu > Players). The others see the default avatar and never "
            "get your model.",
            "The players you allow (Menu > Players) get your avatar. For each of the others your computer draws it as they see it and "
            "sends the pictures: its model, rig and scripts never leave. It costs you frames and upload for each of them.",
            "The players you allow (Menu > Players) get your avatar. The others get only the faces they can see, as they move: no rig, blend shapes, scripts or "
            "hidden parts, but someone could still collect its shape by watching it from every side. It costs you upload for each of them."};
        g.note(SAYS[prot], prot == 0 ? theme::bad : theme::dim);
        g.separator();
        g.check("Run models' own shaders (where the host allows them)", settings.showCustomShaders);
        g.check("Run avatars' own scripts (where the host allows them)", settings.avatarScripts);
        g.note("Each player's can be turned off on its own: People.", theme::dim);
        if (g.bigButton("Done")) settings.save(), closeWindow("modelset");
    });
    // sound: the devices and volumes; the microphone, what it hears and what is sent; the equaliser over its spectrum
    static int soundPage = std::getenv("SPATIA_SHOT_SOUNDPAGE") ? std::atoi(std::getenv("SPATIA_SHOT_SOUNDPAGE")) : 0;   // (dev aid: a page shown)
    draw("sound", "Sound and voice", 640, 720, [&](Gui& g) {
        g.row(3);
        if (g.button(soundPage == 0 ? "> Devices" : "Devices", true, soundPage == 0 ? theme::hover : theme::button)) soundPage = 0;
        if (g.button(soundPage == 1 ? "> Microphone" : "Microphone", true, soundPage == 1 ? theme::hover : theme::button)) soundPage = 1;
        if (g.button(soundPage == 2 ? "> Equaliser" : "Equaliser", true, soundPage == 2 ? theme::hover : theme::button)) soundPage = 2;
        g.endRow();
        g.separator();
        if (!voice_ || !voice_->ready()) return g.note("No sound system found.", theme::bad);
        if (soundPage == 0) {
            static std::vector<std::string> ins, outs;
            static double listed = -10;
            if (now - listed > 3) ins = voice_->inputs(), outs = voice_->outputs(), listed = now;
            auto pickFrom = [&](const char* id, const std::vector<std::string>& names, std::string& chosen) {
                std::vector<std::string> rows;
                int sel = -1;
                for (size_t i = 0; i < names.size(); ++i) {
                    rows.push_back(names[i].empty() ? "The system's default" : names[i]);
                    if (names[i] == chosen) sel = int(i);
                }
                const int k = g.list(id, rows, sel, 4);
                if (k >= 0 && names[size_t(k)] != chosen) {
                    chosen = names[size_t(k)];
                    return true;
                }
                return false;
            };
            g.heading("Microphone");
            if (pickFrom("ins", ins, settings.micDevice)) voice_->setInput(true, settings.micDevice), settings.save();
            if (!voice_->inputError.empty()) g.note(voice_->inputError, theme::bad);
            g.meter("Hears", voice_->level());
            g.heading("Speakers");
            if (pickFrom("outs", outs, settings.speakerDevice)) voice_->setOutput(true, settings.speakerDevice), settings.save();
            if (!voice_->outputError.empty()) g.note(voice_->outputError, theme::bad);
            g.meter("Plays", voice_->outputLevel(), nullptr, theme::accent);
            g.slider("Volume", settings.masterVolume, 0, 1.5f);
            g.slider("Voices", settings.voiceVolume, 0, 2);
        } else if (soundPage == 1) {
            g.check("Microphone on", settings.micOn);
            g.check("Push to talk (hold V)", settings.pushToTalk);
            g.slider("Gain", settings.micGain, 0, 4);
            g.meter("Raw", voice_->level(), nullptr, theme::dim);
            g.meter("Sent", voice_->voiceLevel(), &settings.gateDb);
            g.label(voice_->gateOpen() ? "Your voice is going out" : "Quiet: nothing goes out", voice_->gateOpen() ? theme::ok : theme::dim);
            g.note("The white mark is the gate: drag it. Quieter than it (after cleaning) isn't sent, and your mouth stays shut.", theme::dim);
            g.check("Echo cancellation (the speakers taken out)", settings.echoCancel);
            g.check("Speaker echo protection (playing without headphones)", settings.echoGuard);
            if (settings.echoGuard) {
                g.note("Nothing of your speakers is sent: while they play, your microphone opens only for a voice clearly louder than "
                       "they reach it with, so nobody hears themselves back through you.",
                       theme::dim);
                char c[120];
                std::snprintf(c, sizeof c, "Your speakers reach the microphone at %.0f dB%s", voice_->echoCoupling(),
                              voice_->echoHeld() ? ": held back now" : "");
                g.label(c, voice_->echoHeld() ? Rgba{1, 0.85f, 0.5f, 1} : theme::dim);
            }
            g.check("Voice only (its band, and a stricter test that it is a voice)", settings.voiceOnly);
            g.check("Noise suppression", settings.denoise);
            if (settings.denoise) g.slider("How much", settings.noiseDb, -10, -50, "%.0f dB");
            g.check("Automatic gain", settings.autoGain);
            g.check("Hear myself (as the others do)", settings.hearMyself);
        } else {
            g.note("Your voice after cleaning, by pitch. Drag a point up or down to raise or lower that part.", theme::dim);
            g.equaliser("eq", voice_->spectrum(), 60, 12000, settings.eq, Voice::EQ_HZ, 5, 220);
            g.meter("Sent", voice_->voiceLevel(), nullptr);
            g.row(3);
            if (g.button("Flat")) std::fill(settings.eq, settings.eq + 5, 0.0f);
            if (g.button("Clearer")) {
                const float p[5] = {-4, -1, 0, 3, 2};
                std::copy(p, p + 5, settings.eq);
            }
            if (g.button("Warmer")) {
                const float p[5] = {3, 1, 0, -1, -3};
                std::copy(p, p + 5, settings.eq);
            }
            g.endRow();
        }
        g.separator();
        if (g.bigButton("Done")) settings.save(), closeWindow("sound");
    });

    if (screen != Page::World) return;

    // ---- in the world: the menu ----
    draw("menu", "Menu", 520, 400, [&](Gui& g) {
        g.heading(session.serverName.empty() ? "Spatia" : session.serverName);
        const int k = g.tiles({{Icon::Person, "Avatar"}, {Icon::People, "Players"}, {Icon::Globe, "World"}, {Icon::Gear, "Settings"},
                               {Icon::Chat, "Chat"}, {Icon::Power, "Quit", false, true, DANGER}});
        g.note(inVr() ? "Emotions, poses and toggles: the right controller's lower button." : "Emotions, poses and toggles: Q (P: poses). Chat: T.",
               theme::dim);
        if (k == 0) openWindow("avatarmenu");
        if (k == 1) openWindow("players");
        if (k == 2) openWindow("world");
        if (k == 3) openWindow("settings");
        if (k == 4) openWindow("chat");
        if (k == 5) leave("");
    });
    draw("avatarmenu", "Avatar", 520, 420, [&](Gui& g) {
        const int k = g.tiles({{Icon::Person, "Change"}, {Icon::Shapes, "Its menu"}, {Icon::Back, "Back"}}, 115, 120);
        g.note("Change: another avatar. Its menu: what it wears, its colours and shape.", theme::dim);
        if (me && myAvatar_.gpu) heightRow(g, *me, madeCm(madeModels_.count("me") ? "me" : ""), "avatarmenu");
        if (k == 0) closeWindow("avatarmenu"), openAvatars(AvatarFor::World, me ? me->id : "");
        if (k == 1) openWindow("avatar");
        if (k == 2) closeWindow("avatarmenu");
        note(g);
    });

    // ---- World: about it; the admin's ----
    draw("world", "World", 500, 640, [&](Gui& g) {
        const Policy& pol = session.policy;
        g.heading(session.serverName.empty() ? "This instance" : session.serverName);
        std::string wn = !world_.name.empty() ? world_.name : session.levelHash.empty() ? "the flat world" : "a world";
        if (host && !host->config().level.empty()) wn += "  (" + fileName(host->config().level) + ")";
        g.label("World: " + wn);
        g.label(std::to_string(session.peers.size() + 1) + (session.peers.empty() ? " here: you" : " here"), theme::dim);
        if (!session.peers.empty()) {
            std::string names = me ? me->name : "";
            for (const auto& [id, p] : session.peers) names += ", " + p.name;
            g.note(names, theme::dim);
        }
        g.label(host ? "You host it: you are its admin" : "Hosted by someone else", host ? theme::ok : theme::dim);
        char lim[260];
        std::snprintf(lim, sizeof lim, "Avatars: %s, up to %s and %u triangles, %.0f to %.0f cm. Props: %s. Own shaders %s, avatar scripts %s.",
                      pol.customAvatars ? "your own" : "the default only", humanBytes(pol.maxAvatarBytes).c_str(), pol.maxAvatarTriangles, pol.minAvatarCm,
                      pol.maxAvatarCm, pol.props ? "allowed" : "not allowed", pol.customShaders ? "on" : "off", pol.avatarScripts ? "on" : "off");
        g.note(lim, theme::dim);
        g.separator();
        std::vector<Tile> t = {{Icon::Screen, "Placed"}};
        if (host) t.push_back({Icon::Shield, "Settings"}), t.push_back({Icon::Globe, "Change"});
        t.push_back({Icon::Plus, "My own"}), t.push_back({Icon::Back, "Back"});
        const int k = g.tiles(t, 110, 120);
        g.note(host ? "Placed: your models, the mirrors and browsers up. Settings: the world's limits, password, bans. Change: another "
                      "world for everyone. What each player may do: Menu > Players."
                    : "Placed: your models, the mirrors and browsers up. My own: leave, and start an instance of yours. Players (in the menu): mute, block.",
               theme::dim);
        const std::string picked = k >= 0 ? t[size_t(k)].label : "";
        if (picked == "Placed") openWindow("screens");
        if (picked == "Settings") openWindow("admin");
        if (picked == "Change" && host) {
            worldFor = WorldFor::Change, worldSel = host->config().level, worldSearch.clear(), worldConfirm = false;
            relist();
            closeWindow("world"), openWindow("worlds");
        }
        if (picked == "My own") closeWindow("world"), openWindow("create");
        if (picked == "Back") closeWindow("world");
        note(g);
    });

    static uint32_t pickedPeer = 0;
    draw("players", "Players", host ? 1480 : 560, host ? 760 : 560, [&](Gui& g) {
        // ---- the host's: what each may do. You (unlimited, never taken from you), whoever comes next (the
        // defaults), then each one here; a change applies at once (what is over it is taken away) and is kept ----
        if (host) {
            static const char* heads[] = {"Player", "Interact", "Props", "How many", "Triangles", "L (mm)", "W (mm)", "H (mm)",
                                          "Mirrors", "Browsers", "Pens", "Editor", "Phys wand", "Magnet", "", ""};
            constexpr int COLS = 16;
            g.note("Interact off: they can only walk about (no placing, moving, pressing or drawing). Numbers: type, then Enter.", theme::dim);
            g.row(COLS);
            for (const char* h : heads) g.label(h, theme::dim);
            g.endRow();
            // one row: the checkboxes and numbers of a, changed in place (true: changed); kick and ban for a player
            auto row = [&](const std::string& key, const std::string& name, Abilities& a, bool locked, uint32_t peer) {
                bool changed = false;
                g.row(COLS);
                g.label(name, locked ? theme::accent : theme::text);
                auto box = [&](bool& v) {
                    bool shown = locked ? true : v;
                    if (g.check("", shown) && !locked) v = shown, changed = true;
                };
                auto num = [&](const char* id, double v, double lo, double hi, auto set) {
                    if (locked) return g.label("any", theme::dim);
                    if (g.number(key + id, v, lo, hi)) set(v), changed = true;
                };
                box(a.interact);
                box(a.props);
                num("/count", a.maxProps, 0, 1000, [&](double v) { a.maxProps = uint32_t(v); });
                num("/tris", a.maxPropTriangles, 12, 10000000, [&](double v) { a.maxPropTriangles = uint32_t(v); });
                num("/l", a.maxPropSize.z * 1000, 10, 1000000, [&](double v) { a.maxPropSize.z = float(v / 1000); });
                num("/w", a.maxPropSize.x * 1000, 10, 1000000, [&](double v) { a.maxPropSize.x = float(v / 1000); });
                num("/h", a.maxPropSize.y * 1000, 10, 1000000, [&](double v) { a.maxPropSize.y = float(v / 1000); });
                box(a.mirrors), box(a.browsers), box(a.pens), box(a.editor), box(a.physWand), box(a.magnet);
                if (peer) {
                    if (g.button("Kick")) host->kick(peer, "");
                    if (g.button("Ban", true, theme::bad)) host->ban(peer, "");
                } else g.label(""), g.label("");
                g.endRow();
                return changed;
            };
            auto keep = [&] {
                hostCfg.defaults = host->config().defaults, hostCfg.players = host->config().players;
                hostCfg.save();
                saveInstance();
            };
            Abilities mine = Abilities::unlimited();
            row("me", (me ? me->name : std::string("You")) + " (host)", mine, true, 0);
            Abilities d = host->config().defaults;
            if (row("defaults", "Whoever joins", d, false, 0)) host->setDefaultAbilities(d), keep();
            for (const Host::PeerInfo& pi : host->peers()) {
                if (pi.admin) continue;
                Abilities a = pi.abilities;
                if (row("p/" + pi.uuid, pi.name, a, false, pi.id)) host->setAbilities(pi.uuid, pi.name, a), keep();
            }
            g.separator();
        }
        g.heading("People here");
        g.note("What you set for someone holds wherever you meet them.", theme::dim);
        std::vector<uint32_t> ids;
        std::vector<std::string> rows;
        for (auto& [id, p] : session.peers) {
            const PeerPrefs* pp = peerBook.find(p.uuid);
            std::string r = p.name;
            if (pp && pp->muted) r += "  [muted]";
            if (pp && pp->hideAvatar) r += "  [avatar hidden]";
            if (now - p.heardAt < 0.3) r += "  (talking)";
            ids.push_back(id), rows.push_back(r);
        }
        int sel = -1;
        for (size_t i = 0; i < ids.size(); ++i)
            if (ids[i] == pickedPeer) sel = int(i);
        const int k = g.list("peers", rows, sel, 6);
        if (k >= 0) pickedPeer = ids[size_t(k)];
        auto it = session.peers.find(pickedPeer);
        if (it != session.peers.end()) {
            Session::Peer& p = it->second;
            PeerPrefs& pp = peerBook.get(p.uuid);
            g.heading(p.name);
            g.note("Signature " + p.uuid, theme::dim);
            if (!p.avatarHash.empty())
                g.label("Avatar: " + humanBytes(p.avatarStats.bytes) + ", " + (p.avatarSealed && session.avatarKey(p).empty() ? std::string("protected") : std::to_string(p.avatarStats.triangles) + " triangles") +
                            (p.avatarStats.customShaders ? ", own shaders" : ""),
                        theme::dim);
            if (const std::string why = session.avatarWhyNot(p); !why.empty()) g.note("Their avatar is " + why + ".", theme::dim);
            if (session.avatarProtected()) g.label(p.seesMine ? "They have your avatar" : p.seesStream ? "They see your avatar streamed" : "They see you as the default avatar", theme::dim);
            if (settings.avatarProtection >= 2 && g.check(settings.avatarProtection == 2 ? "They may see my avatar" : "They may have my avatar", pp.showAvatar)) {
                peerBook.save();
                if (pp.showAvatar) session.shareAvatar();
                else offerMyAvatar();   // (a new key, which they don't get)
            }
            if (g.slider("Volume", pp.volume, 0, 2)) peerBook.dirty = true;
            g.row(2);
            if (g.check("Muted", pp.muted)) peerBook.save();
            if (g.check("Hide their avatar", pp.hideAvatar)) peerBook.save();
            if (g.check("Their shaders", pp.shaders)) peerBook.save();
            g.endRow();
            if (g.check("Their avatar's scripts", pp.scripts)) peerBook.save();
            if (g.button(pp.blocked ? "Unblock" : "Block (you won't see or hear each other)", true, pp.blocked ? theme::button : Rgba{0.35f, 0.14f, 0.14f, 1})) {
                pp.blocked = !pp.blocked;
                applyPeerPrefs(p.uuid);
            }
        }
        // the blocked (they are not here to be picked)
        std::vector<std::string> blocked;
        std::vector<std::string> uuids;
        for (const auto& [uuid, pp] : peerBook.all())
            if (pp.blocked) blocked.push_back((pp.name.empty() ? uuid : pp.name) + "  (blocked)"), uuids.push_back(uuid);
        if (!blocked.empty()) {
            g.heading("Blocked");
            const int b = g.list("blocked", blocked, -1, 3);
            if (b >= 0) peerBook.get(uuids[size_t(b)]).blocked = false, applyPeerPrefs(uuids[size_t(b)]);
            g.note("Click one to unblock.", theme::dim);
        }
        if (peerBook.dirty && !uiIn_["players"].down) peerBook.save(), peerBook.dirty = false;
    });

    // ---- the host's admin tools ----
    static Policy editing;
    static bool editInit = false;
    static std::string newPw;
    draw("admin", "World settings", 580, 760, [&](Gui& g) {
        if (!host) {
            g.note("Only the host has these.", theme::bad);
            return;
        }
        if (!editInit) editing = host->policy(), editInit = true, hostInit = false, newPw = host->config().password;
        policyEditor(g, editing);
        g.row(2);
        if (g.button("Apply the limits")) {
            host->setPolicy(editing);
            hostCfg.policy = editing;
            hostCfg.save();
            saveInstance();
            status = "the new limits apply to everyone (what is over them is taken away)";
        }
        if (g.button("Undo changes")) editing = host->policy(), hostInit = false;
        g.endRow();
        g.row(2);
        g.field("pw", newPw, true, "password (empty: none)");
        if (g.button("Set password")) host->setPassword(newPw), hostCfg.password = newPw, hostCfg.save(), saveInstance(), status = newPw.empty() ? "no password now" : "password set";
        g.endRow();
        g.heading("Models placed");
        const auto props = host->props();
        std::vector<std::string> rows;
        for (const auto& pr : props) {
            std::string owner = pr.owner == session.myId ? me->name : session.peers.count(pr.owner) ? session.peers[pr.owner].name : "?";
            char b[160];
            std::snprintf(b, sizeof b, "#%u  %s  %s, %u tris, %.2f m tall", pr.id, owner.c_str(), humanBytes(pr.stats.bytes).c_str(), pr.stats.triangles,
                          pr.stats.size.y * pr.xf.scale);
            rows.push_back(b);
        }
        const int k = g.list("props", rows, -1, 4);
        if (k >= 0) host->removeProp(props[size_t(k)].id);
        g.row(2);
        if (g.button("Clear all models")) host->clearProps(0);
        g.endRow();
        g.heading("Banned");
        std::vector<std::string> bans;
        for (const Ban& b : host->bans().all()) bans.push_back(b.name + "  " + b.when + (b.reason.empty() ? "" : "  " + b.reason));
        const int b = g.list("bans", bans, -1, 3);
        if (b >= 0) host->unban(host->bans().all()[size_t(b)].uuid);
        g.note("Click one to unban. Kick and ban are in Menu > Players.", theme::dim);
    });
    if (!isOpen("admin")) editInit = false;

    // its menu: what it wears (toggles, choices), its face (puppets), its shape (sliders), its height
    static int avatarTab = 0;
    draw("avatar", "Avatar menu", 640, 720, [&](Gui& g) {
        Avatar& a = myAvatar_;
        if (!a.gpu) return g.note("No avatar.", theme::dim);
        AvatarConfig& cfg = a.config;
        const int k = g.tiles({{Icon::Sparkle, "Wear", avatarTab == 0}, {Icon::Face, "Face", avatarTab == 1}, {Icon::Shapes, "Shape", avatarTab == 2},
                               {Icon::Person, "Height", avatarTab == 3}},
                              130, 100);
        if (k >= 0) avatarTab = k;
        g.separator();
        if (avatarTab == 0) {   // what it wears: switches as tiles, then each choice
            std::vector<Tile> t;
            std::vector<size_t> which;
            for (size_t i = 0; i < cfg.toggles.size(); ++i)
                if (!cfg.toggles[i].expression && cfg.toggles[i].fx.bones.empty())
                    t.push_back({Icon::Sparkle, cfg.toggles[i].name, cfg.toggles[i].on}), which.push_back(i);
            if (!t.empty()) {
                const int c = g.tiles(t, 140, 110);
                if (c >= 0) a.setToggle(which[size_t(c)], !cfg.toggles[which[size_t(c)]].on);
            }
            for (size_t i = 0; i < cfg.choices.size(); ++i) {
                int v = cfg.choices[i].value;
                if (g.stepper(cfg.choices[i].name, cfg.choices[i].options, v)) a.setChoice(i, v);
            }
            bool hues = false;   // (its colours)
            for (AvatarSlider& sl : cfg.sliders)
                if (!sl.hue.empty()) g.slider(sl.name, sl.value, 0, 1), hues = true;
            if (t.empty() && cfg.choices.empty() && !hues) g.note("It has nothing to switch: an avatar.json beside the model gives it a menu (docs/avatars.md).", theme::dim);
        } else if (avatarTab == 1) {   // its face: the puppets (pads), then the emotions
            for (size_t i = 0; i < cfg.puppets.size(); ++i) {
                AvatarPuppet& pu = cfg.puppets[i];
                g.heading(pu.name);
                float x = pu.x, y = pu.y;
                if (g.pad("pad" + std::to_string(i), x, y, pu.labels, 200)) a.setPuppet(i, x, y);
                if ((pu.x != 0 || pu.y != 0) && g.button("Back to the middle")) a.setPuppet(i, 0, 0);
            }
            if (g.bigButton("Emotions", "Faces to switch on and off (Q, or the right controller's lower button)")) quickTab = 0, closeAll(), openWindow("emotions");
        } else if (avatarTab == 2) {
            bool any = false;
            for (AvatarSlider& sl : cfg.sliders)
                if (sl.hue.empty()) g.slider(sl.name, sl.value, 0, 1), any = true;
            if (!any) g.note("No shape sliders.", theme::dim);
        } else {
            if (me) heightRow(g, *me, madeCm(madeModels_.count("me") ? "me" : ""), "avatar");
            const Model& m = a.gpu->model;
            g.note(std::to_string(m.stats.triangles) + " triangles, " + std::to_string(m.bones.size()) + " bones, " + std::to_string(m.morphs.size()) +
                       " shapes" + (a.humanoidBody() ? ", a full body" : ""),
                   theme::dim);
            int visemes = 0;
            for (int v = 1; v < VISEME_COUNT; ++v) visemes += cfg.visemes[v] >= 0;
            g.note(visemes ? "Lipsync: " + std::to_string(visemes) + " of 14 visemes" + (cfg.blink >= 0 ? ", blinks" : "") : "No visemes: its mouth won't move",
                   visemes ? theme::ok : theme::dim);
        }
    });

    // the quick panel (Q; VR: the right controller's lower button; P opens it on its poses): a ring over the view.
    // Its four ways: Place (left), Toggle (right), Emote (up), Pose (down); Emote, Toggle and Pose open a ring of their
    // options, eight to a turn, more a spiral that follows the pointer round (common/quick_ring). The mouse from the
    // ring's middle points (on the desktop it is laid over the whole screen), or the right thumbstick in VR (its
    // trigger or a click of the stick picks); the circle in the middle shows which way is pointed. A press in the
    // middle goes back. It doesn't hold the game up: on the desktop the keys walk on while it is open (App::input),
    // and a choice leaves it open for the next
    {
        Window& qw = window("emotions", "", 900, 900);
        qw.frameless = true, qw.closable = false, qw.resizable = false;
        if (!qw.open) quickPress_ = false;
        if (!qw.placed) qw.vrScale = 0.75f;
    }
    draw("emotions", "", 900, 900, [&](Gui& g) {
        Window& qw = window("emotions", "", 0, 0);
        const float W = qw.w, H = qw.h, cx = W / 2, cy = H / 2;
        const float S = std::clamp(std::min(W, H) / 900.0f, 0.55f, 1.4f);
        const float rIn = 150 * S, rOut = 330 * S, stickR = 62 * S;
        const UiInput& in = uiIn_["emotions"];
        Avatar& a = myAvatar_;

        // what points: the right stick (VR), else the mouse or a ray on the panel
        float px = 0, py = 0, mag = 0;   // (its way, x right and y up, and how far: 1 at the ring)
        if (std::hypot(quickStick_[0], quickStick_[1]) > 0.5f) {
            mag = std::min(1.0f, std::hypot(quickStick_[0], quickStick_[1]));
            px = quickStick_[0] / mag, py = quickStick_[1] / mag;
            mag = std::max(mag, 0.8f);
        } else if (in.over) {
            const float dx = in.x - cx, dy = cy - in.y, r = std::hypot(dx, dy);
            if (r > 0.5f) px = dx / r, py = dy / r, mag = r / rIn;
        }
        const bool pointing = mag > 0.55f;
        const bool press = (in.pressed && in.over) || quickPress_;
        quickPress_ = false;

        // the spiral seen in perspective: a point r from the middle at an angle (clockwise from up), z further from the
        // eye than the ring pointed at (which shows as it is, so the pointer's way is its option's); deeper points
        // shrink towards the vanishing point, a little above the middle, as down a tunnel looked a little up into
        const float vanX = 0, vanY = -70 * S;
        auto proj = [&](float r, float ang, float z, float& x, float& y) {
            const float k = 1 / std::max(0.2f, 1 + z);
            x = cx + vanX + (r * std::sin(ang) - vanX) * k, y = cy + vanY + (-r * std::cos(ang) - vanY) * k;
        };
        auto polar = [&](float r, float ang, float& x, float& y) { proj(r, ang, 0, x, y); };
        auto wedgeAt = [&](float a0, float a1, float r0, float r1, float z, Rgba c) {   // (a piece of a ring, z deep)
            const int n = std::max(2, int((a1 - a0) / 0.05f));
            for (int k = 0; k < n; ++k) {
                const float t0 = a0 + (a1 - a0) * float(k) / float(n), t1 = a0 + (a1 - a0) * float(k + 1) / float(n);
                float ix0, iy0, ox0, oy0, ix1, iy1, ox1, oy1;
                proj(r0, t0, z, ix0, iy0), proj(r1, t0, z, ox0, oy0), proj(r0, t1, z, ix1, iy1), proj(r1, t1, z, ox1, oy1);
                painter_.triangle(ix0, iy0, ox0, oy0, ox1, oy1, c);
                painter_.triangle(ix0, iy0, ox1, oy1, ix1, iy1, c);
            }
        };
        auto wedge = [&](float a0, float a1, float r0, float r1, Rgba c) { wedgeAt(a0, a1, r0, r1, 0, c); };
        auto segment = [&](float x0, float y0, float x1, float y1, float w, Rgba c) {   // (a line, w thick)
            const float dx = x1 - x0, dy = y1 - y0, l = std::max(1e-3f, std::hypot(dx, dy)), nx = -dy / l * w / 2, ny = dx / l * w / 2;
            painter_.triangle(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, c);
            painter_.triangle(x0 + nx, y0 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, c);
        };
        auto disk = [&](float x, float y, float r, Rgba c) {
            const int n = std::max(16, int(r / 2));
            for (int k = 0; k < n; ++k) {
                const float t0 = ring::TAU * float(k) / float(n), t1 = ring::TAU * float(k + 1) / float(n);
                painter_.triangle(x, y, x + r * std::sin(t0), y - r * std::cos(t0), x + r * std::sin(t1), y - r * std::cos(t1), c);
            }
        };
        auto textAt = [&](float x, float y, const std::string& s, Rgba c) {   // (centred on x, its top at y)
            painter_.text(x - painter_.font().width(s) / 2, y, s, c);
        };
        auto fade = [](Rgba c, float k) { return c.a *= k, c; };
        const Rgba face{0.10f, 0.12f, 0.16f, 0.82f}, lit{0.22f, 0.26f, 0.34f, 0.94f};

        // an option on the ring: a piece of it at its place, its picture (or icon) in the middle of the piece
        struct Option {
            Icon icon = Icon::None;
            GLuint tex = 0;
            std::string label;
            bool on = false;
        };
        auto option = [&](const Option& o, float mid, float half, float r0, float r1, bool chosen, float k, float z = 0) {
            if (k <= 0.01f) return;
            if (chosen) r0 += 4 * S, r1 += 14 * S;   // (the one pointed at: out a little, lit)
            const float fog = std::clamp(1 - z * 0.6f, 0.55f, 1.0f);   // (deeper: darker, as into the dark)
            Rgba base = chosen ? lit : face;
            base.r *= fog, base.g *= fog, base.b *= fog;
            wedgeAt(mid - half, mid + half, r0, r1, z, fade(base, k));
            if (o.on) wedgeAt(mid - half, mid + half, r1 - 6 * S, r1, z, fade(theme::accent, k));   // (switched on: its outer edge lit)
            if (chosen) wedgeAt(mid - half, mid + half, r0, r0 + 3 * S, z, fade(theme::text, k * 0.6f));
            float x, y;
            const float sc = 1 / std::max(0.2f, 1 + z);
            const float rm = (r0 + r1) / 2, sz = std::min(70 * S, (r1 - r0) * 0.5f) * sc;
            proj(rm, mid, z, x, y);
            if (o.tex && k > 0.6f) painter_.image(x - sz / 2, y - sz / 2, sz, sz, o.tex, true, 8 * S * sc);
            else g.icon(o.icon == Icon::None ? Icon::Sparkle : o.icon, x - sz / 2, y - sz / 2, sz, fade(o.on ? theme::text : theme::dim, k * fog));
        };

        disk(cx, cy, rOut + 26 * S, {0.02f, 0.03f, 0.05f, 0.35f});   // (a shade behind it all, so it reads over any world)
        std::string title, chosenLabel, hint;
        if (quickTab < 0 || quickTab == 3) {   // ---- its four ways, or Place's ----
            const bool placing = quickTab == 3;
            static const Option quickWays[4] = {{Icon::Face, 0, "Emote"}, {Icon::Switch, 0, "Toggle"}, {Icon::Stand, 0, "Pose"}, {Icon::Box, 0, "Place"}};
            const Option placeWays[4] = {{Icon::Gear, 0, "Tools"}, {Icon::Box, 0, "Models"}, {Icon::Pen, 0, "Editor", editorOn}, {Icon::Shapes, 0, "Primitives"}};
            const Option* ways = placing ? placeWays : quickWays;
            const int pointed = pointing ? int(std::lround(ring::slotOf(px, py) / 2)) % 4 : -1;   // (up, right, down, left)
            for (int i = 0; i < 4; ++i) {
                const float mid = float(i) * ring::TAU / 4;
                option(ways[i], mid, ring::TAU / 8 - 0.04f, rIn, rOut - 30 * S, i == pointed, 1);
                float x, y;
                polar(rOut - 8 * S + (i == pointed ? 14 * S : 0), mid, x, y);
                textAt(x, y - painter_.font().height() / 2, ways[i].label, i == pointed ? theme::text : theme::dim);
            }
            title = placing ? "Place" : "Quick";
            if (pointed >= 0) chosenLabel = pointed == 2 && placing ? (editorOn ? "Editor: on (click: off)" : "Editor: off (click: on)") : ways[pointed].label;
            if (press) {
                quickSpin_ = quickSpinShown_ = 0;
                if (placing) {   // Tools, Models, the editor (on or off: the ring stays), Primitives; the middle: back
                    if (pointed == 0) quickTab = 4;
                    else if (pointed == 1) quickTab = 5;
                    else if (pointed == 2) setEditor(!editorOn);
                    else if (pointed == 3) quickTab = 6;
                    else quickTab = -1;
                } else if (pointed == 3) quickTab = 3;
                else if (pointed >= 0) quickTab = pointed == 0 ? 0 : pointed == 1 ? 2 : 1;
                else closeWindow("emotions");   // (the middle: closed)
            }
            hint = inVr() ? (placing ? "Right stick: point. Trigger or a stick click: choose. A click at rest: back."
                                     : "Right stick: point. Trigger or a stick click: choose. A click at rest closes.")
                          : placing ? "Point with the mouse, click to choose; the middle goes back. Q or Esc closes."
                                    : "Point with the mouse, click to choose; the middle closes. Q or Esc closes.";
        } else {   // ---- a ring (a spiral) of options: the emotions, the poses or the toggles ----
            std::vector<Option> opts;
            std::vector<std::function<void()>> acts, holds;   // (holds: what a long press does, where it does anything)
            const Policy& pol = session.policy;
            if (quickTab == 4) {   // ---- Place > Tools: put up before us, the ring closed ----
                title = "Tools";
                auto tool = [&](Option o, bool allowed, const std::string& no, std::function<void()> f) {
                    opts.push_back(o);
                    acts.push_back([this, allowed, no, f] {
                        if (!allowed) status = no;
                        else f(), closeWindow("emotions");
                    });
                };
                tool({Icon::Mirror, 0, "Mirror"}, pol.mirrors, "This instance doesn't allow mirrors.", [this] { placeScreen(ScreenKind::Mirror, false); });
                tool({Icon::Browser, 0, "Browser"}, pol.browsers, "This instance doesn't allow browsers.", [this] { placeScreen(ScreenKind::Browser, false); });
                tool({Icon::Pen, 0, "Paint Brush"}, pol.props && pol.pens, "This instance doesn't allow pens.", [this] { placePropBytes(penProp(), 1, "a pen"); });
                tool({Icon::Camera, 0, "Camera"}, pol.props, "This instance doesn't allow placing models.", [this] { placePropBytes(cameraProp(), 1, "a camera"); });
                tool({Icon::Sparkle, 0, "Phys Wand"}, pol.props && pol.physWand, "The host doesn't let you use the phys wand.",
                     [this] { placePropBytes(wandProp(), 1, "the phys wand"); });
                tool({Icon::Magnet, 0, "Magnet"}, pol.props && pol.magnet, "The host doesn't let you use the Magnet.",
                     [this] { placePropBytes(magnetProp(), 1, "a magnet"); });
            } else if (quickTab == 5) {   // ---- Place > Models: + (another, from a file), then those placed, the most used first ----
                title = "Models";
                opts.push_back({Icon::Plus, 0, "Add a model..."});
                acts.push_back([this] {
                    modelError.clear();
                    closeWindow("emotions"), openWindow("models");
                });
                holds.push_back(nullptr);
                for (const ModelUse& u : modelHistory.ordered()) {
                    opts.push_back({Icon::Box, preview(u.path), fs::path(u.path).stem().string()});
                    const std::string path = u.path;
                    acts.push_back([this, path, ok = pol.props] {
                        if (!ok) status = "This instance doesn't allow placing models.";
                        else placeFromHistory(path), closeWindow("emotions");
                    });
                    holds.push_back([this, path] { modelMenuPath = path, openWindow("modelitem"); });
                }
            } else if (quickTab == 6) {   // ---- Place > Primitives: Forma's, each a prop of its own (common/primitives) ----
                title = "Primitives";
                static std::vector<std::string> made = std::vector<std::string>(size_t(primitiveCount()));   // (their files: made once)
                for (int i = 0; i < primitiveCount(); ++i) {
                    if (made[size_t(i)].empty()) made[size_t(i)] = primitivePath(i);
                    const std::string path = made[size_t(i)];
                    opts.push_back({Icon::Shapes, path.empty() ? 0u : preview(path), primitiveLabel(i)});
                    acts.push_back([this, path, ok = pol.props] {
                        if (!ok) status = "This instance doesn't allow placing models.";
                        else if (path.empty()) status = "can't make that primitive here (the cache folder can't be written)";
                        else placeProp(path, 1), closeWindow("emotions");
                    });
                }
            } else if (quickTab == 1) {   // stand, the built-in poses, the avatar's own (avatar.json "poses")
                title = "Pose";
                auto pose = [&](Option o, uint8_t id) {
                    o.on = posture == id;
                    opts.push_back(o), acts.push_back([this, id] { setPosture(id == posture ? 0 : id); });   // (the one held, again: stand up)
                };
                pose({poseIcon(0), 0, "Stand up"}, 0);
                for (size_t i = 0; i < builtinPoses().size(); ++i) pose({poseIcon(int(i + 1)), 0, builtinPoses()[i].name}, uint8_t(i + 1));
                if (a.gpu)
                    for (size_t i = 0; i < a.gpu->model.avatar.poses.size() && i < 64; ++i) {
                        const AvatarPose& ap = a.gpu->model.avatar.poses[i];
                        pose({Icon::Sparkle, avatarIcon(ap.icon), ap.name}, uint8_t(64 + i));
                    }
            } else {   // the emotions (faces), or the rest of its toggles
                const bool faces = quickTab == 0;
                title = faces ? "Emote" : "Toggle";
                if (a.gpu) {
                    std::vector<size_t> which;
                    for (size_t i = 0; i < a.config.toggles.size(); ++i)
                        if (a.config.toggles[i].expression == faces) which.push_back(i);
                    if (faces && !which.empty()) {   // (first: every face off, the eyes and mouth back)
                        opts.push_back({Icon::FaceCalm, 0, "All off"});
                        acts.push_back([this, which] {
                            for (size_t i : which) myAvatar_.setToggle(i, false);
                            for (size_t i = 0; i < myAvatar_.config.puppets.size(); ++i)
                                if (myAvatar_.config.puppets[i].name == "Eyes" || myAvatar_.config.puppets[i].name == "Mouth") myAvatar_.setPuppet(i, 0, 0);
                        });
                    }
                    int key = 0;
                    for (size_t i : which) {
                        const AvatarToggle& tg = a.config.toggles[i];
                        const std::string k = faces && key < 9 && !inVr() ? std::to_string(++key) + "  " : "";
                        opts.push_back({faces ? emotionIcon(tg.name) : Icon::Switch, avatarIcon(tg.icon), k + tg.name, tg.on});
                        acts.push_back([this, i] { myAvatar_.setToggle(i, !myAvatar_.config.toggles[i].on); });
                    }
                }
            }
            const int n = int(opts.size());
            if (n > ring::PER_TURN && in.wheel != 0 && !inVr()) quickSpin_ = std::clamp(quickSpin_ - in.wheel * ring::PER_TURN, 0.0f, float(n - 1));
            if (pointing) quickSpin_ = ring::follow(quickSpin_, ring::slotOf(px, py), n);
            quickSpin_ = std::clamp(quickSpin_, 0.0f, float(std::max(0, n - 1)));
            const int pointed = pointing ? ring::at(quickSpin_, n) : -1;
            const float step = ring::TAU / float(ring::PER_TURN), half = step / 2 - 0.03f;
            {   // the spiral shown goes on to where it is turned smoothly: going round, down it (and the wheel's turn) glides
                static double last = now;
                const float k = 1 - std::exp(-float(std::clamp(now - last, 0.0, 0.1)) * 14);
                last = now;
                quickSpinShown_ += (quickSpin_ - quickSpinShown_) * k;
                if (std::fabs(quickSpin_ - quickSpinShown_) < 1e-3f) quickSpinShown_ = quickSpin_;
            }
            const bool deep = n > ring::PER_TURN;
            const float spin = deep ? quickSpinShown_ : 0;
            if (deep) {   // the spiral's thread, from the nearest shown down to the last: the way it goes into the view
                const float t0 = std::max(-5.0f, -spin), t1 = std::min(20.0f, float(n - 1) - spin);
                float lx = 0, ly = 0;
                for (int j = 0; j <= 96; ++j) {
                    const float t = t0 + (t1 - t0) * float(j) / 96;
                    float x, y;
                    proj(rOut + 10 * S, (spin + t) * step, ring::depth(t), x, y);
                    const float a = 0.5f * std::max(0.0f, std::min(1.0f, 1 - std::fabs(t) / 20)) * (t < -2.5f ? std::max(0.0f, 1 + (t + 2.5f) / 2.5f) : 1);
                    if (j > 0) segment(lx, ly, x, y, 3 * S * ring::scaleAt(t), {theme::accent.r, theme::accent.g, theme::accent.b, a});
                    lx = x, ly = y;
                }
            }
            // the options, the deepest first: what is nearer is laid over what is further off
            std::vector<int> order;
            for (int i = 0; i < n; ++i)
                if (ring::shown(i, spin, n) > 0.01f) order.push_back(i);
            std::sort(order.begin(), order.end(), [&](int x, int y) { return x > y; });
            for (int i : order) {
                const float t = deep ? float(i) - spin : 0;
                const float k = ring::shown(i, spin, n);
                option(opts[size_t(i)], float(i % ring::PER_TURN) * step, half, rIn, rOut, i == pointed, k, ring::depth(t));
            }
            if (n == 0)
                textAt(cx, cy + rIn + 20 * S,
                       quickTab == 0 ? "This avatar has no emotions (\"expression\": true toggles)."
                                     : "This avatar has nothing to switch (toggles in its avatar.json).",
                       theme::dim);
            holds.resize(acts.size());
            if (pointed >= 0) chosenLabel = opts[size_t(pointed)].label;
            // a click does what it says; on one with a hold (a model: its menu), it waits to be let go: held
            // QUICK_HOLD, the hold instead
            const bool down = in.down || quickDown_;
            if (press) {
                if (pointed >= 0 && holds[size_t(pointed)]) quickHoldIdx_ = pointed, quickHoldTab_ = quickTab, quickHoldAt_ = now;
                else if (pointed >= 0) acts[size_t(pointed)]();
                else if (!pointing) quickTab = quickTab >= 4 ? 3 : -1, quickSpin_ = quickSpinShown_ = 0;   // (the middle: back to the ways before)
            }
            if (quickHoldIdx_ >= 0) {
                const size_t i = size_t(quickHoldIdx_);
                if (quickHoldTab_ != quickTab || i >= holds.size() || !holds[i]) quickHoldIdx_ = -1;
                else if (now - quickHoldAt_ >= QUICK_HOLD) {
                    const auto f = holds[i];
                    quickHoldIdx_ = -1, f();
                } else if (!down) {
                    const auto f = acts[i];
                    quickHoldIdx_ = -1, f();
                } else {   // (held: its outer edge fills, round, till it opens)
                    const float k = float((now - quickHoldAt_) / QUICK_HOLD);
                    const float mid = float(i % ring::PER_TURN) * step, t = deep ? float(i) - spin : 0;
                    wedgeAt(mid - half, mid - half + 2 * half * k, rOut + 18 * S, rOut + 26 * S, ring::depth(t), theme::accent);
                    chosenLabel = opts[i].label + "  (hold: its menu)";
                }
            }
            if (n > ring::PER_TURN) title += "  " + std::to_string(std::clamp(int(std::lround(quickSpin_)), 0, n - 1) + 1) + " / " + std::to_string(n);
            if (quickTab == 5) hint = inVr() ? "Trigger: place it. Hold the trigger on one: its menu. A click at rest: back."
                                             : "Click: place it. Hold the click on one: its menu (take it out of the list). The middle goes back.";
            else hint = inVr() ? "Turn the right stick round for more. Trigger or a stick click: choose. A click at rest: back."
                          : n > ring::PER_TURN ? "Go round with the mouse for more (the wheel: a turn). Click to choose; the middle goes back."
                                               : "Click to choose; the middle goes back. Q or Esc closes.";
        }

        // the middle: a thumbstick's circle, its knob the way pointed
        disk(cx, cy, stickR, {0.05f, 0.06f, 0.09f, 0.9f});
        wedge(0, ring::TAU, stickR - 3 * S, stickR, pointing ? theme::accent : theme::line);
        const float knob = 18 * S, reach = (stickR - knob - 4 * S) * std::min(1.0f, mag);
        disk(cx + px * reach, cy - py * reach, knob, pointing ? theme::accent : theme::dim);
        textAt(cx, cy - stickR - 12 * S - painter_.font().height(), title, theme::dim);
        if (!chosenLabel.empty()) textAt(cx, cy + stickR + 10 * S, chosenLabel, theme::text);
        else if (!pointing) textAt(cx, cy + stickR + 10 * S, quickTab < 0 ? "Close" : "Back", theme::dim);
        {   // (what to do, under the ring: on a shade of its own, so it reads over grass and sky)
            const float tw = painter_.font().width(hint) + 24, th = painter_.font().height() + 10, ty = cy + rOut + 34 * S;
            painter_.roundRect(cx - tw / 2, ty - 5, tw, th, {0.02f, 0.03f, 0.05f, 0.6f}, th / 2);
            textAt(cx, ty, hint, theme::text);
        }
    });

    // ---- Place > Models > +: a model from a file, in the game's own browser (as the photo's: a headset shows it), its
    // folders and the models Spatia reads, each its preview. Chosen: brought into the player's props (a package checked,
    // any other model packed: library::importFile), placed, and kept in the ring's list ----
    draw("models", "Add a model", 760, 860, [&](Gui& g) {
        static std::string listedDir;
        static double listedAt = -1;
        static std::vector<std::pair<std::string, bool>> entries;   // (path, a folder)
        const std::string home = std::getenv("HOME") ? std::getenv("HOME") : std::getenv("USERPROFILE") ? std::getenv("USERPROFILE") : ".";
        if (modelDir.empty()) modelDir = home;
        const std::vector<std::string> exts = library::importable(LibKind::Prop);
        g.note("A prop (.prop) or any model Spatia reads (" + [&] {
            std::string s;
            for (size_t i = 1; i < exts.size(); ++i) s += (i > 1 ? ", " : "") + exts[i];
            return s;
        }() + "). It goes into your props, up before you, and into Place > Models.", theme::dim);
        std::vector<std::pair<std::string, std::string>> places = {{"Props", library::folder(LibKind::Prop)}, {"Desktop", home + "/Desktop"},
                                                                   {"Downloads", home + "/Downloads"}, {"Documents", home + "/Documents"}, {"Home", home}};
        std::erase_if(places, [](const auto& p) {
            std::error_code ec;
            return !fs::is_directory(p.second, ec);
        });
        g.row(int(places.size()) + 1);
        for (const auto& [name, dir] : places)
            if (g.iconButton(Icon::Folder, name, 0, 0, true, modelDir == dir ? theme::hover : theme::button)) modelDir = dir;
        const fs::path up = fs::path(modelDir).parent_path();
        if (g.iconButton(Icon::Back, "Up", 0, 0, !up.empty() && up != fs::path(modelDir))) modelDir = up.string();
        g.endRow();
        g.label(modelDir, theme::dim);
        if (!modelError.empty()) g.note(modelError, theme::bad);
        if (listedDir != modelDir || now - listedAt > 3) {
            listedDir = modelDir, listedAt = now;
            std::vector<std::pair<std::string, bool>> dirs, models;
            std::error_code ec;
            for (fs::directory_iterator it(modelDir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
                const std::string name = it->path().filename().string();
                if (name.empty() || name[0] == '.') continue;
                std::error_code e2;
                if (it->is_directory(e2)) dirs.push_back({it->path().string(), true});
                else {
                    std::string ext = it->path().extension().string();
                    for (char& c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
                    if (std::find(exts.begin(), exts.end(), ext) != exts.end()) models.push_back({it->path().string(), false});
                }
                if (dirs.size() + models.size() >= 600) break;
            }
            auto byName = [](const auto& a, const auto& b) { return a.first < b.first; };
            std::sort(dirs.begin(), dirs.end(), byName), std::sort(models.begin(), models.end(), byName);
            entries = dirs;
            entries.insert(entries.end(), models.begin(), models.end());
        }
        if (entries.empty()) g.note("No models or folders here.", theme::dim);
        const int k = g.grid("modelfiles", int(entries.size()), -1, 150, 170,
                             [&](int i) {
                                 const auto& [path, dir] = entries[size_t(i)];
                                 Cell c{fs::path(path).filename().string(), dir ? "folder" : "", dir ? Icon::Folder : Icon::Box};
                                 if (!dir && !previewError(path).empty()) c.sub = "can't be read", c.dim = true;
                                 return c;
                             },
                             [&](int i) { return entries[size_t(i)].second ? 0u : preview(entries[size_t(i)].first); });
        if (k >= 0) {
            const std::string path = entries[size_t(k)].first;
            if (entries[size_t(k)].second) modelDir = path;
            else if (!session.policy.props) modelError = "This instance doesn't allow placing models.";
            else {
                // (one already in the player's props: as it is; any other brought in first)
                std::string out = path, err;
                std::error_code ec;
                const bool inLibrary = fs::equivalent(fs::path(path).parent_path(), library::folder(LibKind::Prop), ec);
                if (inLibrary || library::importFile(LibKind::Prop, path, out, err)) {
                    relist();
                    placeFromHistory(out);
                    closeWindow("models");
                } else modelError = fs::path(path).filename().string() + ": " + err;
            }
        }
        g.separator();
        if (g.iconButton(Icon::Back, "Close")) closeWindow("models");
    });

    // ---- Place > Models, one held: its menu (placed, or taken out of the list: the file stays in your props) ----
    draw("modelitem", "Model", 420, 520, [&](Gui& g) {
        const std::string& path = modelMenuPath;
        g.heading(fs::path(path).stem().string());
        for (const ModelUse& u : modelHistory.ordered())
            if (u.path == path) g.note("Placed " + std::to_string(u.uses) + (u.uses == 1 ? " time" : " times"), theme::dim);
        if (const GLuint t = preview(path, true)) g.picture(t, 1, 220);
        if (!previewError(path).empty()) g.note(previewError(path), theme::bad);
        if (g.iconButton(Icon::Box, "Place it", 0, 0, session.policy.props && !path.empty(), theme::accent))
            placeFromHistory(path), closeWindow("modelitem");
        if (g.iconButton(Icon::Trash, "Take it out of the list", 0, 0, modelHistory.has(path)))
            forgetModel(path), closeWindow("modelitem"), status = fs::path(path).stem().string() + ": taken out of the list (still in your props)";
        if (g.iconButton(Icon::Back, "Close")) closeWindow("modelitem");
    });

    // ---- the phys wand's (open while one is in hand: client/wand.cpp): what it gives what it points at ----
    draw("wand", "Phys Wand", 320, 430, [&](Gui& g) {
        g.slider("Mass", wandMass_, 0.1f, 200, "%.1f kg");
        g.check("Gravity (it falls, and can be thrown)", wandGravity_);
        g.check("Collision (fixed: others land on it, players bump into it)", wandCollide_);
        g.slider("Friction", wandFriction_, 0, 1, "%.2f");
        g.slider("Bounce", wandBounce_, 0, 1, "%.2f");
        g.note(inVr() ? "Point the wand at a model and pull the trigger." : "Look at a model and click. (Alt frees the mouse for this window.)", theme::dim);
        if (!session.policy.physWand) g.note("The host doesn't let you use the phys wand.", theme::bad);
        note(g);
    });

    // ---- the editor (Place > Editor, on till switched off there or closed here): its tools. Select, Scale, Draw and
    // Push/Pull are modes, held till chosen again; the rest act at once (client/editor.cpp) ----
    draw("editor", "Editor", 320, 560, [&](Gui& g) {
        const EditTool t = editTool();
        const size_t n = editSelected();
        auto mode = [&](Icon icon, const char* label, EditTool m, bool enabled = true) {
            if (g.iconButton(icon, label, 0, 0, enabled, t == m ? theme::accent : theme::button)) setEditTool(m);
        };
        g.row(2);
        mode(Icon::Pen, "Select", EditTool::Select);
        mode(Icon::Shapes, "Scale", EditTool::Scale, n >= 1 || t == EditTool::Scale);
        g.endRow();
        g.row(2);
        if (g.iconButton(Icon::Plus, "Union", 0, 0, n >= 2)) editUnion();
        if (g.iconButton(Icon::Sparkle, "Split", 0, 0, n == 2)) editSplit();
        g.endRow();
        g.row(2);
        mode(Icon::Pen, "Draw", EditTool::Draw);
        mode(Icon::Screen, "Rectangle", EditTool::Rectangle);
        g.endRow();
        g.row(2);
        mode(Icon::Circle, "Circle", EditTool::Circle);
        mode(Icon::Polygon, "Polygon", EditTool::Polygon);
        g.endRow();
        if (t == EditTool::Polygon) {
            g.row(3);
            if (g.button("Fewer", settings.editSides > 3)) --settings.editSides, settings.save();
            g.label(std::to_string(settings.editSides) + " sides");
            if (g.button("More", settings.editSides < 24)) ++settings.editSides, settings.save();
            g.endRow();
        }
        g.row(2);
        mode(Icon::Box, "Push/Pull", EditTool::PushPull);
        mode(Icon::Trash, "Eraser", EditTool::Erase);
        g.endRow();
        g.row(2);
        if (g.iconButton(Icon::Left, "Undo", 0, 0, editCanUndo())) editUndo();
        if (g.iconButton(Icon::Right, "Redo", 0, 0, editCanRedo())) editRedo();
        g.endRow();
        if (g.iconButton(Icon::Export, "Save", 0, 0, true)) editSave();
        // the lengths shown while drawing and pushing, and the step they keep to
        g.row(3);
        for (const char* u : {"mm", "cm", "m"})
            if (g.button(u, true, settings.editUnit == u ? theme::accent : theme::button)) settings.editUnit = u, settings.save();
        g.endRow();
        static const float STEPS[] = {0, 0.001f, 0.002f, 0.005f, 0.01f, 0.02f, 0.05f, 0.1f, 0.25f, 0.5f, 1};
        constexpr int COUNT = int(std::size(STEPS));
        int at = 0;
        for (int i = 0; i < COUNT; ++i)
            if (std::fabs(STEPS[i] - settings.editStep) < std::fabs(STEPS[at] - settings.editStep)) at = i;
        const float shown = STEPS[at] * (settings.editUnit == "mm" ? 1000.0f : settings.editUnit == "m" ? 1.0f : 100.0f);
        char step[48];
        std::snprintf(step, sizeof step, "Step %g %s", double(shown), settings.editUnit.c_str());
        g.row(3);
        if (g.button("-", at > 0)) settings.editStep = STEPS[at - 1], settings.save();
        if (g.button(at ? step : "No step")) settings.editStep = at ? 0 : 0.01f, settings.save();   // (its own button: off, on)
        if (g.button("+", at + 1 < COUNT)) settings.editStep = STEPS[at + 1], settings.save();
        g.endRow();
        g.note(n ? std::to_string(n) + " selected" : "Nothing selected", n ? theme::text : theme::dim);
        g.note(editHint(), theme::dim);
        if (!inVr()) g.note("Hold Alt to use this window with the mouse.", theme::dim);
        note(g);
    });

    // ---- a photo: the picture chosen here, from the game's own picture browser (this window is ours alone, and a
    // headset shows it, as it can't the system's dialog), then put up for everyone ----
    draw("photo", "Photo", 760, 860, [&](Gui& g) {
        const Policy& pol = session.policy;
        static std::string listedDir;
        static double listedAt = -1;
        static std::vector<std::pair<std::string, bool>> entries;   // (path, a folder)
        const std::string home = std::getenv("HOME") ? std::getenv("HOME") : std::getenv("USERPROFILE") ? std::getenv("USERPROFILE") : ".";
        const std::string pictures = fs::path(userFolder("Pictures")).parent_path().string();
        if (photoDir.empty()) photoDir = pictures;
        g.note("Only you see this window. The photo goes up for everyone when you place it.", theme::dim);
        if (photoTex && photoImage.w > 0) {   // the one chosen: how it looks, how big, and up it goes
            g.label(fs::path(photoPath).filename().string() + "  (" + std::to_string(photoImage.w) + " x " + std::to_string(photoImage.h) + ")");
            g.picture(photoTex, float(photoImage.w) / float(photoImage.h), 260);
            const float aspect = float(photoImage.h) / float(photoImage.w);
            // as wide as fits this host's limits (its box: width, height)
            const float most = std::max(0.1f, std::min(pol.maxPropSize.x, pol.maxPropSize.y / std::max(0.01f, aspect)));
            photoWidth = std::clamp(photoWidth, 0.1f, most);
            g.slider("Width", photoWidth, 0.1f, most, "%.2f m");
            g.note("It goes up again as a JPEG, at most 1024 pixels across: nothing else of the file (where it was taken) goes with it.", theme::dim);
            if (!pol.props) g.note("This instance doesn't allow placing models.", theme::bad);
            g.row(2);
            if (g.iconButton(Icon::Back, "Another picture")) {
                photoPath.clear(), photoImage = Image();
                if (photoTex) glDeleteTextures(1, &photoTex), photoTex = 0;
            }
            if (g.iconButton(Icon::Photo, "Place it for everyone", 0, 0, pol.props, theme::accent)) {
                placePropBytes(photoProp(photoImage, photoWidth), 1, "the photo");
                closeWindow("photo");
            }
            g.endRow();
            return;
        }
        // the places pictures usually are
        std::vector<std::pair<std::string, std::string>> places = {{"Pictures", pictures}, {"Desktop", home + "/Desktop"},
                                                                   {"Downloads", home + "/Downloads"}, {"Home", home}};
        std::erase_if(places, [](const auto& p) {
            std::error_code ec;
            return !fs::is_directory(p.second, ec);
        });
        g.row(int(places.size()) + 1);
        for (const auto& [name, dir] : places)
            if (g.iconButton(Icon::Folder, name, 0, 0, true, photoDir == dir ? theme::hover : theme::button)) photoDir = dir;
        const fs::path up = fs::path(photoDir).parent_path();
        if (g.iconButton(Icon::Back, "Up", 0, 0, !up.empty() && up != fs::path(photoDir))) photoDir = up.string();
        g.endRow();
        g.label(photoDir, theme::dim);
        if (!photoError.empty()) g.note(fs::path(photoPath).filename().string() + ": " + photoError, theme::bad);
        // what is in it: its folders, then its pictures (listed again now and then: one saved there meanwhile shows)
        if (listedDir != photoDir || now - listedAt > 3) {
            if (listedDir != photoDir) dropThumbnails();
            listedDir = photoDir, listedAt = now;
            std::vector<std::pair<std::string, bool>> dirs, pics;
            std::error_code ec;
            for (fs::directory_iterator it(photoDir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
                const std::string name = it->path().filename().string();
                if (name.empty() || name[0] == '.') continue;
                std::error_code e2;
                if (it->is_directory(e2)) dirs.push_back({it->path().string(), true});
                else {
                    std::string ext = it->path().extension().string();
                    for (char& c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
                    if (ext == ".png" || ext == ".jpg" || ext == ".jpeg") pics.push_back({it->path().string(), false});
                }
                if (dirs.size() + pics.size() >= 600) break;
            }
            auto byName = [](const auto& a, const auto& b) { return a.first < b.first; };
            std::sort(dirs.begin(), dirs.end(), byName), std::sort(pics.begin(), pics.end(), byName);
            entries = dirs;
            entries.insert(entries.end(), pics.begin(), pics.end());
        }
        int pictureCount = 0;
        for (const auto& e : entries) pictureCount += !e.second;
        if (entries.empty()) g.note("No pictures (PNG, JPEG) or folders here.", theme::dim);
        else if (!pictureCount) g.note("No pictures here: open a folder.", theme::dim);
        const int k = g.grid("photos", int(entries.size()), -1, 150, 170,
                             [&](int i) {
                                 const auto& [path, dir] = entries[size_t(i)];
                                 return Cell{fs::path(path).filename().string(), dir ? "folder" : "", dir ? Icon::Folder : Icon::Photo};
                             },
                             [&](int i) { return entries[size_t(i)].second ? 0u : thumbnail(entries[size_t(i)].first); });
        if (k >= 0) {
            if (entries[size_t(k)].second) photoDir = entries[size_t(k)].first;
            else choosePhoto(entries[size_t(k)].first);
        }
        g.separator();
        if (g.iconButton(Icon::Back, "Close")) closeWindow("photo");
    });

    static uint32_t pickedScreen = 0;
    static std::string urlEdit;
    draw("screens", "Placed", 480, 640, [&](Gui& g) {
        // your models (taken away from here too: in VR there is no Delete key)
        std::vector<uint32_t> ids;
        std::vector<std::string> mineRows;
        for (const auto& [id, pr] : session.props)
            if (pr.owner == session.myId) {
                ids.push_back(id);
                mineRows.push_back("#" + std::to_string(id) + "  " + humanBytes(pr.stats.bytes) + ", " + std::to_string(pr.stats.triangles) + " triangles");
            }
        g.heading("Your models");
        if (mineRows.empty()) g.note("None placed.", theme::dim);
        else {
            const int r = g.list("mine", mineRows, -1, 3);
            if (r >= 0) session.removeProp(ids[size_t(r)]);
            g.note("Click one to take it away. In the world: E picks up, Delete takes away (VR: grip).", theme::dim);
        }
        g.heading("Mirrors and browsers");
        g.note("Each goes up just for you; its title bar's eye shows it to everyone.", theme::dim);
        g.row(2);
        if (g.button("Mirror")) placeScreen(ScreenKind::Mirror, false);
        if (g.button("Browser")) placeScreen(ScreenKind::Browser, false);
        g.endRow();
        const std::vector<Screen> all = allScreens();
        std::vector<std::string> rows;
        int sel = -1;
        for (size_t i = 0; i < all.size(); ++i) {
            const Screen& sc = all[i];
            const std::string who = !sc.shared || sc.owner == session.myId ? "yours" : session.peers.count(sc.owner) ? session.peers[sc.owner].name + "'s" : "someone's";
            rows.push_back(std::string(sc.kind == ScreenKind::Mirror ? "Mirror" : "Browser") + "  (" + who + (sc.shared ? ", everyone sees it" : ", only you see it") +
                           (sc.locked ? ", locked" : "") + (sc.pinned ? ", pinned" : "") + ")");
            if (sc.id == pickedScreen) sel = int(i);
        }
        const int k = g.list("list", rows, sel, 5);
        if (k >= 0) pickedScreen = all[size_t(k)].id, urlEdit = all[size_t(k)].url;
        if (sel < 0 && k < 0) return g.note("Point at one and press E to move it (VR: grip), Delete to take it down.", theme::dim);
        Screen sc = all[size_t(k >= 0 ? k : sel)];
        const bool mine = !sc.shared || sc.owner == session.myId || host;
        if (!mine) return g.note("Someone else's: only they (or the host) can change it.", theme::dim);
        bool changed = false;
        if (sc.pinned) g.note("Pinned: unpin it (its title bar, or below) to size it.", theme::dim);
        else {
            changed = g.slider("Width", sc.w, 0.3f, 4, "%.2f m");
            changed = g.slider("Height", sc.h, 0.3f, 4, "%.2f m") || changed;
        }
        if (sc.kind == ScreenKind::Browser) {
            if (const std::string st = browserStatus(sc.id); !st.empty()) g.note(std::string(browserName(browserKind())) + ": " + st, theme::dim);
            g.row(2);
            g.field("url", urlEdit, false, "https://...");
            if (g.button("Go")) goToUrl(sc.id, urlEdit);
            g.endRow();
            if (sc.shared && host) g.note("localhost:8080 shows everyone what runs on this computer at that port (OBS, a video server).", theme::dim);
            // another open browser's page, put on this one
            std::vector<std::string> pages, labels;
            for (const auto& [id, b] : browsers_)
                if (const std::string u = b->pageUrl(); id != sc.id && !isStreamUrl(u) && (u.rfind("https://", 0) == 0 || u.rfind("http://", 0) == 0) &&
                                                        u.rfind("http://127.0.0.1", 0) != 0 && u != sc.url)
                    pages.push_back(u), labels.push_back("Show here: " + u);
            if (!pages.empty()) {
                const int n = g.list("pages", labels, -1, 2);
                if (n >= 0) goToUrl(sc.id, pages[size_t(n)]), urlEdit = pages[size_t(n)];
            }
        }
        if (changed) updateScreen(sc);
        g.row(2);
        if (g.button(sc.pinned ? "Unpin" : "Pin")) sc.pinned = !sc.pinned, updateScreen(sc);
        if (g.button(sc.locked ? "Unlock" : "Lock")) sc.locked = !sc.locked, updateScreen(sc);
        g.endRow();
        g.row(2);
        if (isOwner(sc) && g.button(sc.shared ? "Hide it from everyone" : "Show it to everyone")) setScreenPublic(sc, !sc.shared);
        if (g.button("Take it down", true, {0.35f, 0.14f, 0.14f, 1})) removeScreen(sc), pickedScreen = 0;
        g.endRow();
    });

    // a browser's address, typed (VR: a controller pointed at its bar), or a well-known site picked
    draw("address", "Address", 620, 440, [&](Gui& g) {
        const bool enter = uiIn_["address"].enter;
        g.field("url", addressText, false, "an address, or words to search for");
        std::vector<Tile> t;
        const std::vector<std::pair<std::string, std::string>> sites = {{"YouTube", "https://www.youtube.com/"}, {"Google", "https://www.google.com/"},
                                                                       {"Wikipedia", "https://www.wikipedia.org/"}, {"Twitch", "https://www.twitch.tv/"},
                                                                       {"SoundCloud", "https://soundcloud.com/"}, {"Maps", "https://www.openstreetmap.org/"}};
        for (const auto& [n, u] : sites) t.push_back({Icon::Browser, n});
        const int k = g.tiles(t, 120, 100);
        if (k >= 0) addressText = sites[size_t(k)].second;
        g.row(2);
        if (g.button("Cancel")) closeWindow("address");
        if (g.button("Go", !addressText.empty(), theme::accent) || (enter && !addressText.empty())) navigate(addressFor, addressText), closeWindow("address");
        g.endRow();
        if (!settings.unknownSources) g.note("Only well-known sites load (Settings > Browser).", theme::dim);
    });

    {   // the floating keyboard (its keys sized to it; turned and moved as any window)
        Window& kw = window("keyboard", "Keyboard", 900, 440);
        kw.resizable = false, kw.vrScale = 0.75f;
        if (kw.open && !kw.placed && !inVr()) {   // (the desktop: at the bottom; the window typed into lifted over it)
            kw.x = std::max(0.0f, (float(sw) - 900) / 2), kw.y = std::max(0.0f, float(sh) - 460), kw.placed = true;
            const std::string& f = gui_.focusKey();
            for (auto& w : windows_)
                if (!f.empty() && w->id == f.substr(0, f.find('/')) && w->y + w->h > kw.y) w->y = std::max(0.0f, kw.y - w->h - 6);
        }
    }
    draw("keyboard", "Keyboard", 900, 440, [&](Gui& g) { drawKeyboard(g); });

    draw("chat", "Chat", 520, 380, [&](Gui& g) {
        const size_t from = chatLog.size() > 10 ? chatLog.size() - 10 : 0;
        for (size_t i = from; i < chatLog.size(); ++i) g.label(chatLog[i], chatLog[i].rfind("! ", 0) == 0 ? theme::bad : chatLog[i].rfind("* ", 0) == 0 ? theme::dim : theme::text);
        const bool sent = uiIn_["chat"].enter;
        g.field("line", chatLine, false, "say something (Enter)");
        if (sent && !chatLine.empty()) session.chat(chatLine), chatLine.clear(), closeWindow("chat");
    });
}

} // namespace spatia

namespace spatia {
void App::pickFile(const std::string& title, std::vector<std::string> kinds, std::function<void(const std::string&)> done) {
    picker.title = title;
    picker.kinds = std::move(kinds);
    picker.done = std::move(done);
    picker.selected.clear(), picker.report.clear(), picker.reportOk = true;
    picker.saveName.clear();
    for (auto& w : windows_)
        if (w->id == "picker") w->title = title;
    openWindow("picker");
}
} // namespace spatia

namespace spatia {
void App::holdWindow(Window& win, int sw, int sh) {
    const int edges = gui_.resizing(win.id);
    const bool moving = gui_.dragging(win.id);
    if (!edges && !moving) return;
    const UiInput& in = uiIn_[win.id];
    const bool start = in.pressed;
    dragging_ = win.id;
    if (!inVr()) {
        double mx, my;
        glfwGetCursorPos(win_, &mx, &my);
        if (start) winHold_ = WinHold{}, winHold_.mx = mx, winHold_.my = my, winHold_.x = win.x, winHold_.y = win.y, winHold_.w = win.w, winHold_.h = win.h;
        const float dx = float(mx - winHold_.mx), dy = float(my - winHold_.my);
        if (moving) {
            win.x = std::clamp(winHold_.x + dx, 40.0f - win.w, float(sw) - 40);
            win.y = std::clamp(winHold_.y + dy, 0.0f, float(sh) - 30);
            return;
        }
        float x0 = winHold_.x, y0 = winHold_.y, x1 = winHold_.x + winHold_.w, y1 = winHold_.y + winHold_.h;
        if (edges & Gui::Left) x0 = std::min(x0 + dx, x1 - 240);
        if (edges & Gui::Right) x1 = std::max(x1 + dx, x0 + 240);
        if (edges & Gui::Top) y0 = std::clamp(y0 + dy, 0.0f, y1 - 140);
        if (edges & Gui::Bottom) y1 = std::max(y1 + dy, y0 + 140);
        win.x = x0, win.y = y0, win.userW = x1 - x0, win.userH = y1 - y0;
        return;
    }
    // VR: the hand that pressed; its ray against the panel as it was when pressed
    if (start) vrUiHand_ = vrUiHand_ < 0 ? 0 : vrUiHand_;
    const int h = std::clamp(vrUiHand_, 0, 1);
    const vec3 o = vrRayO_[h], d = vrRayD_[h];
    if (start) {
        if (moving) setWindowXf(win, windowXf(win)), win.pile = 0, win.back = win.backV = 0;   // (taken out of its pile: the others come forward)
        winHold_ = {};
        winHold_.w = win.w, winHold_.h = win.h;
        std::copy(win.vrPos, win.vrPos + 3, winHold_.vrPos);
        std::copy(win.vrRot, win.vrRot + 4, winHold_.vrRot);
        winHold_.offset = rigidInverse(handXf(h)) * windowXf(win);
    }
    if (moving) {   // held as a prop is: where it was to the hand, turned on every axis as the hand turns
        setWindowXf(win, handXf(h) * winHold_.offset);
        return;
    }
    // (sized: against the panel as it was when pressed)
    const mat4 m0 = mat4::translate({winHold_.vrPos[0], winHold_.vrPos[1], winHold_.vrPos[2]}) *
                    quatMat({winHold_.vrRot[0], winHold_.vrRot[1], winHold_.vrRot[2], winHold_.vrRot[3]});
    const mat4 inv = rigidInverse(m0);
    const vec3 lo = inv.transformPoint(o), ld = inv.transformPoint(o + d) - lo;
    if (std::fabs(ld.z) < 1e-5f) return;
    const float t = -lo.z / ld.z;
    if (t < 0) return;
    const vec3 at = lo + ld * t;
    if (start) winHold_.t = t, winHold_.lx = at.x, winHold_.ly = at.y;
    const float PX = 900.0f / std::max(0.05f, win.vrScale);   // (pixels to a metre)
    const vec3 org = m0.transformPoint({0, 0, 0}), right = m0.transformPoint({1, 0, 0}) - org, up = m0.transformPoint({0, 1, 0}) - org;
    const float dx = (at.x - winHold_.lx) * PX, dy = (at.y - winHold_.ly) * PX;   // (pixels; dy up)
    float nw = winHold_.w, nh = winHold_.h, cx = 0, cy = 0;
    if (edges & Gui::Right) nw = std::max(240.0f, winHold_.w + dx), cx = (nw - winHold_.w) / 2;
    if (edges & Gui::Left) nw = std::max(240.0f, winHold_.w - dx), cx = -(nw - winHold_.w) / 2;
    if (edges & Gui::Top) nh = std::max(140.0f, winHold_.h + dy), cy = (nh - winHold_.h) / 2;
    if (edges & Gui::Bottom) nh = std::max(140.0f, winHold_.h - dy), cy = -(nh - winHold_.h) / 2;
    win.userW = nw, win.userH = nh;
    const vec3 c = vec3(winHold_.vrPos[0], winHold_.vrPos[1], winHold_.vrPos[2]) + right * (cx / PX) + up * (cy / PX);
    win.vrPos[0] = c.x, win.vrPos[1] = c.y, win.vrPos[2] = c.z;
}
} // namespace spatia

namespace spatia {

void App::updateKeyboard() {
    // what takes typing now: a window's field (not the keyboard's own), else the clicked page's text field
    std::string target;
    const std::string& f = gui_.focusKey();
    if (!f.empty() && f.rfind("keyboard/", 0) != 0 && isOpen(f.substr(0, f.find('/')))) target = f;   // (its window still open)
    else if (kbPage_ && screen == Page::World) {
        auto it = browsers_.find(kbPage_);
        if (it == browsers_.end()) kbPage_ = 0;
        else if (it->second->editing() && (inVr() || browsing_ == kbPage_)) target = "page#" + std::to_string(kbPage_);
    }
    const int clicks = gui_.focusPresses() + pageClicks_;
    const bool shown = isOpen("keyboard");
    if (kbOpened_ && !shown && target == kbFor_ && !target.empty()) kbHiddenAt_ = clicks;   // (put away by its player)
    const bool want = !target.empty() && (inVr() || settings.keyboardDesktop) && kbHiddenAt_ != clicks;
    if (want && !shown) openWindow("keyboard");
    if (!want && shown && kbOpened_) closeWindow("keyboard");
    if (target.empty()) kbShift_ = false;
    kbOpened_ = want;
    kbFor_ = target;
}

void App::keyboardKey(const std::string& utf8, const char* pageKey) {
    if (kbFor_.rfind("page#", 0) == 0) {   // a page's field: straight to its Firefox
        auto it = browsers_.find(kbPage_);
        if (it == browsers_.end()) return;
        if (pageKey) it->second->key(pageKey);
        else it->second->type(utf8);
        return;
    }
    // a window's field: as typed keys, next frame (as a keyboard on the desk types)
    if (!pageKey) vkTyped_ += utf8;
    else if (std::string(pageKey) == "\uE003") vkBack_ = true;
    else if (std::string(pageKey) == "\uE007") vkEnter_ = true;
    else if (std::string(pageKey) == "\uE004") vkTab_ = true;
}

void App::placeKeyboard(Window& w) {
    // before the eyes (the way the head looks, level), half a metre on and 40 cm down, its face turned up to them
    const Pose p = localPose();
    const vec3 head{p.headPos.x, p.headPos.y, p.headPos.z};
    vec3 fwd = quatMat(p.headRot).transformPoint({0, 0, -1});
    fwd = length(vec3(fwd.x, 0, fwd.z)) > 1e-3f ? normalize(vec3(fwd.x, 0, fwd.z)) : vec3(0, 0, -1);
    const vec3 at = head + fwd * 0.55f + vec3(0, -0.4f, 0);
    const vec3 n = normalize(head - at), right = normalize(cross(vec3(0, 1, 0), n)), up = cross(n, right);
    mat4 m;
    m(0, 0) = right.x, m(1, 0) = right.y, m(2, 0) = right.z;
    m(0, 1) = up.x, m(1, 1) = up.y, m(2, 1) = up.z;
    m(0, 2) = n.x, m(1, 2) = n.y, m(2, 2) = n.z;
    m(0, 3) = at.x, m(1, 3) = at.y, m(2, 3) = at.z;
    setWindowXf(w, m);
    w.placed = true;
}

void App::drawKeyboard(Gui& g) {
    // what it types into
    std::string what;
    if (kbFor_.rfind("page#", 0) == 0) {
        what = "the page";
        for (const Screen& sc : allScreens())
            if (sc.id == kbPage_) {
                auto it = browsers_.find(sc.id);
                const std::string u = it != browsers_.end() && !it->second->pageUrl().empty() ? it->second->pageUrl() : sc.url;
                if (!u.empty()) what += ": " + u;
            }
    } else if (!kbFor_.empty()) {
        const std::string wid = kbFor_.substr(0, kbFor_.find('/'));
        what = "a field";
        for (auto& w : windows_)
            if (w->id == wid && !w->title.empty()) what = w->title;
    }
    g.note(what.empty() ? "Nothing takes typing: click a field." : "Typing into " + what, theme::dim);
    // the keys: five rows of 15 units, as a desk's keyboard is laid out
    struct K {
        const char* low;    // what it types (else a special key's name)
        const char* high;   // with Shift
        float units;
        int special = 0;    // 1 Backspace, 2 Tab, 3 Caps, 4 Enter, 5 Shift, 6 Space, 7 Left, 8 Right, 9 Hide, 10 .com
    };
    static const std::vector<std::vector<K>> rows = {
        {{"`", "~", 1}, {"1", "!", 1}, {"2", "@", 1}, {"3", "#", 1}, {"4", "$", 1}, {"5", "%", 1}, {"6", "^", 1}, {"7", "&", 1},
         {"8", "*", 1}, {"9", "(", 1}, {"0", ")", 1}, {"-", "_", 1}, {"=", "+", 1}, {"Backspace", "Backspace", 2, 1}},
        {{"Tab", "Tab", 1.5f, 2}, {"q", "Q", 1}, {"w", "W", 1}, {"e", "E", 1}, {"r", "R", 1}, {"t", "T", 1}, {"y", "Y", 1}, {"u", "U", 1},
         {"i", "I", 1}, {"o", "O", 1}, {"p", "P", 1}, {"[", "{", 1}, {"]", "}", 1}, {"\\", "|", 1.5f}},
        {{"Caps", "Caps", 1.75f, 3}, {"a", "A", 1}, {"s", "S", 1}, {"d", "D", 1}, {"f", "F", 1}, {"g", "G", 1}, {"h", "H", 1}, {"j", "J", 1},
         {"k", "K", 1}, {"l", "L", 1}, {";", ":", 1}, {"'", "\"", 1}, {"Enter", "Enter", 2.25f, 4}},
        {{"Shift", "Shift", 2.25f, 5}, {"z", "Z", 1}, {"x", "X", 1}, {"c", "C", 1}, {"v", "V", 1}, {"b", "B", 1}, {"n", "N", 1}, {"m", "M", 1},
         {",", "<", 1}, {".", ">", 1}, {"/", "?", 1}, {"Shift", "Shift", 2.75f, 5}},
        {{"Hide", "Hide", 2, 9}, {"@", "@", 1}, {"Space", "Space", 7, 6}, {"<", "<", 1, 7}, {">", ">", 1, 8}, {".com", ".com", 2, 10}, {"Enter", "Enter", 1, 4}},
    };
    const float top = g.cursorY() - (g.titleH() + 10) + 4;   // (below the note: keyCap counts from under the title bar)
    const float gap = 6, W = g.width(), unit = (W - 14 * gap) / 15, keyH = 62;
    const bool page = kbFor_.rfind("page#", 0) == 0;
    for (size_t r = 0; r < rows.size(); ++r) {
        float x = 0;
        const float y = top + float(r) * (keyH + gap);
        for (size_t k = 0; k < rows[r].size(); ++k) {
            const K& key = rows[r][k];
            const float w = unit * key.units + gap * (key.units - 1);
            const bool letter = !key.special && std::strlen(key.low) == 1 && std::isalpha(static_cast<unsigned char>(key.low[0]));
            const bool upper = letter ? (kbShift_ != kbCaps_) : kbShift_;
            std::string label = key.special ? key.low : upper ? key.high : key.low;
            if (key.special == 7) label = "<-";
            if (key.special == 8) label = "->";
            const bool lit = (key.special == 5 && kbShift_) || (key.special == 3 && kbCaps_);
            const std::string id = "k" + std::to_string(r) + "_" + std::to_string(k);
            if (g.keyCap(id, x, y, w, keyH, label, lit, key.special == 1 || key.special == 7 || key.special == 8)) {
                switch (key.special) {
                case 0: keyboardKey(upper ? key.high : key.low), kbShift_ = false; break;
                case 1: keyboardKey("", "\uE003"); break;
                case 2: keyboardKey("", "\uE004"); break;
                case 3: kbCaps_ = !kbCaps_; break;
                case 4: keyboardKey("", "\uE007"); break;
                case 5: kbShift_ = !kbShift_; break;
                case 6: keyboardKey(" "); break;
                case 7: if (page) keyboardKey("", "\uE012"); break;
                case 8: if (page) keyboardKey("", "\uE014"); break;
                case 9: closeWindow("keyboard"); break;
                case 10: keyboardKey(".com"); break;
                }
            }
            x += w + gap;
        }
    }
    g.space(float(rows.size()) * (keyH + gap));
}

} // namespace spatia
