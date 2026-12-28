#pragma once
// What Spatia keeps on this machine (under $XDG_DATA_HOME/spatia, else ~/.local/share/spatia):
//   characters/<id>.character       a character: a zip of its manifest (character.json: its name and settings), its
//                                   signature's key (identity.key: an Ed25519 key, made when the character is, never
//                                   sent to any host), its avatar (an .avatar, as it is) and a seal (character.sig: the
//                                   key's signature over the rest, checked when one is imported)
//   characters/.open/<id>/          the same, opened to be played (the key, the avatar): made again from the file
//   avatars/ worlds/ props/         the player's libraries: .avatar, .world and .prop packages (common/library.hpp)
//   instances/<id>.json             instances the player made: a name, a port, a password, a world and its limits
//   peers.json                      what you set for each player you have met (by their signature's uuid), on every
//                                   host: their volume, muted, their avatar hidden, their shaders off, blocked
//   settings.json                   this player's settings
//   host.json, bans.json            what a host remembers: its policy and settings, whom it banned
// and in $XDG_CACHE_HOME/spatia/assets/<sha256>.forma: models met on hosts (avatars, props, levels), by their hash.
#include "common/game_rules.hpp"
#include "common/types.hpp"
#include <nlohmann/json_fwd.hpp>
#include <array>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace spatia {

std::string dataDir();
// the user's own folder for pictures or videos ("Pictures", "Videos": as the system names them), Spatia's in it,
// made if it isn't there
std::string userFolder(const std::string& kind);
std::string cacheDir();
bool ensureDir(const std::string& path);

struct Character {
    std::string id;           // its file's name (without .character)
    std::string name;
    std::string created;      // (a date: the newest first)
    float heightCm = 0;       // how tall its avatar is wanted (0: as made)
    std::string avatarName;   // the .avatar in it, by the name it was chosen by ("" the default avatar)
    std::string uuid;         // its signature's
    std::vector<uint8_t> avatarParams;   // its avatar's menu as last set (toggles, sliders, options, puppets), kept
    std::string file() const;         // characters/<id>.character
    std::string homeDir() const;   // what they have at home (Host::keepIn): apart from dir(), which is made again when the file changes
    std::string dir() const;          // where it is opened: characters/.open/<id>
    std::string avatarPath() const;   // its avatar, opened ("" if it has none: the default avatar)
    std::string keyPath() const;      // its key, opened
    bool hasAvatar() const;
};

namespace characters {
std::string folder();                                             // characters/: where they are (and import looks)
std::vector<Character> list();                                    // newest first (old characters' folders made into files)
std::optional<Character> create(const std::string& name, std::string& error);   // with a new signature
// a .character from elsewhere: its seal checked, then kept here (refused if this machine has that signature already)
std::optional<Character> importFile(const std::string& path, std::string& error);
bool exportTo(const Character& c, const std::string& path, std::string& error);
bool rename(Character& c, const std::string& name);
// its avatar: an .avatar (or any model, packed) put in it ("" = the default)
bool setAvatar(Character& c, const std::string& avatarPath, std::string& error);
bool remove(const Character& c);                                  // (its signature goes with it, for good)
bool setHeight(Character& c, float cm);                           // (0: as made)
bool setAvatarParams(Character& c, const std::vector<uint8_t>& params);
std::string cleanName(const std::string& name);                   // what a name may be: printable, 1..MAX_NAME
// what a .character holds, read and checked (its seal, its key against its manifest); the key's PEM and the avatar out
bool read(const std::vector<uint8_t>& bytes, Character& c, std::vector<uint8_t>& key, std::vector<uint8_t>& avatar, std::string& error);
} // namespace characters

// what this player set for another (by their uuid): it holds on every host
struct PeerPrefs {
    std::string name;          // as last seen
    float volume = 1;          // 0 .. 2
    bool muted = false;
    bool hideAvatar = false;   // shown as the default avatar
    bool shaders = true;       // their models' own shaders (where the host allows them at all)
    bool scripts = true;       // their avatar's own scripts
    bool showAvatar = false;   // they may see my avatar (where Settings::avatarProtection is 2)
    bool blocked = false;      // neither of you sees or hears the other (the host is told)
};

class PeerBook {
public:
    void load();
    void save() const;
    PeerPrefs& get(const std::string& uuid);   // (made if new)
    const PeerPrefs* find(const std::string& uuid) const;
    std::vector<std::string> blocked() const;   // (the uuids: told to every host on joining)
    const std::map<std::string, PeerPrefs>& all() const { return peers_; }
    bool dirty = false;

private:
    std::map<std::string, PeerPrefs> peers_;
};

struct Settings {
    std::string lastCharacter;
    std::string joinHost = "127.0.0.1";
    uint16_t joinPort = DEFAULT_PORT;
    struct Played { std::string host, name; uint16_t port = DEFAULT_PORT; };
    std::vector<Played> played;   // others' games joined, the last first (the Join menu)
    void nowPlayed(const std::string& host, uint16_t port, const std::string& name);
    uint16_t hostPort = DEFAULT_PORT;
    std::string hostLevel;        // a .forma level ("" = the flat world)
    bool showCustomShaders = true;   // anyone's (each player's own switch is in PeerPrefs)
    bool avatarScripts = true;       // anyone's avatar scripts (each player's own switch is in PeerPrefs)
    float masterVolume = 1, voiceVolume = 1, micGain = 1;
    bool pushToTalk = false;      // (V held) else open mic
    bool micOn = true;
    std::string micDevice, speakerDevice;
    // the microphone's cleaning (engine/voice.hpp: Voice::Processing)
    bool echoCancel = true, denoise = true, autoGain = false, hearMyself = false;
    bool echoGuard = true, voiceOnly = true;   // (no headphones: nothing of the speakers sent; only a voice's band)
    float noiseDb = -30, gateDb = -45;
    float eq[5] = {0, 0, 0, 0, 0};
    bool vsync = true;
    float mouseSpeed = 1;
    // video (Settings > Video: a profile sets them all at once; each can be changed for what the computer can do)
    int fov = 70;                 // degrees (the desktop's view, top to bottom)
    bool fullscreen = false;      // (F11)
    int maxFps = 0;               // 0: as fast as it goes
    int brightness = 100;         // % (the picture's exposure)
    int gamma = 100;              // % (its mid-tones)
    int shadows = 2;              // 0 off, 1 low, 2 medium, 3 high (the sun's shadow map: 1024 .. 4096)
    int shadowDistance = 18;      // metres round you
    bool softShadows = true;
    int globalIllumination = 2;   // 0 off, 1 low, 2 medium, 3 high (Animus' traced light: closed places dark; 16 .. 64 rays a probe)
    int reflections = 2;          // 0 off, 1 low, 2 medium, 3 high (Animus' light probes, a side of 64 .. 256: reflections and the light around)
    int lighting = 1;             // 0 simple (the sun and the sky), 1 full (fill, rim, highlights)
    bool avatarLights = true;     // avatars' own lights (a cat's night vision)
    bool fog = true;
    int mirrorQuality = 2;        // 0 quarter, 1 half, 2 full resolution
    // post-processing (client/postfx, after Strata's), for strong graphics cards: anti-aliasing (0 off, 1 FXAA, 2 the
    // world drawn 1.5 times as big and filtered down, 3 twice, 4 twice and FXAA, 5 TAA, 6 DLAA, 7 .. 9 DLSS quality,
    // balanced, performance: NVIDIA's, RTX cards, the desktop; else TAA), sharpening after TAA and DLSS (0 .. 1),
    // ambient occlusion (corners and creases darkened, so much), bloom (what is brightest glows, so much)
    int renderScale = 100;        // % of the window's size the world is drawn at (DLSS has its own)
    int vrScale = 100;            // % of the size the headset asks for, each eye
    bool keepSmooth = true;       // (common/ease: drawn plainer by itself when the graphics card or its memory runs short)
    int foveation = 2;            // VR: the lenses' edges shaded coarsely: 0 off, 1 low, 2 medium, 3 high
    int vrMirror = 0;             // VR: what the computer's window shows: 0 nothing, 1 the left eye, 2 the right
    int antialias = 7;            // (DLSS quality: where it can't run, TAA takes its place)
    float sharpen = 0.2f;
    bool ambientOcclusion = false, bloom = false;
    float aoStrength = 0.8f, bloomStrength = 0.6f;
    float taaBlend = 0.1f;        // TAA: how much of each new frame goes in (0.03 steady and smooth .. 0.3 quick, less smoothed)
    float aoRadius = 0.45f;       // ambient occlusion: how far round each point it looks (metres)
    int cameraRes = 1;            // the camera prop's pictures and videos: 0 1280 x 720, 1 1920 x 1080, 2 2560 x 1440
    int textureQuality = 2;       // 0 a quarter, 1 half, 2 full size (models loaded after it changes)
    int anisotropy = 8;           // texture filtering at an angle: 1 (off) .. 16
    int profile(bool dlss = false) const;       // the profile these match (-1: custom)
    void setProfile(int p, bool dlss = false);  // 0 low, 1 medium, 2 high, 3 ultra (dlss: it runs here: all of them upscale with it)
    static constexpr int PROFILES = 4;
    // controls: each action's two keys (keys and mouse buttons: client/binds.hpp), and the rest
    std::map<std::string, std::array<int, 2>> binds;   // (by action's name; missing: its default)
    bool invertY = false;
    bool vrSmoothTurn = true;     // VR: the right stick turns smoothly, else by steps
    bool lasers = true;           // VR: in a world, each hand's laser always shown (else only while windows are open)
    // Settings > UI: the floating screens' title bars above or below them; windows' and screens' corners (pixels of a
    // window; a screen counts 320 to its metre)
    bool titleBarBelow = false;
    float cornerRadius = 10;
    bool keyboardDesktop = false; // the floating keyboard on the desktop too (VR always has it, when typing)
    int vrTurnDegrees = 30;       // (a step, or degrees a second x 3 when smooth)
    // VR: the view levelled (lying down, reclining): the tracked space turned and lifted so that the head, as it was
    // when levelled, is upright at standing height (16 numbers, column-major; empty: none)
    std::vector<float> horizon;
    // the local API (docs/api.md): off unless turned on; this computer only, or the local network too; its token
    bool apiOn = false, apiLan = false;
    uint16_t apiPort = 27790;
    std::string apiToken;
    // Spatia OSC (docs/osc.md): body trackers turning the avatar's bones; off unless turned on
    bool oscOn = false, oscLan = false;
    uint16_t oscPort = 9100;
    std::string editUnit = "cm";  // the editor's lengths: "mm", "cm" or "m"; and their step (metres; 0: any length)
    float editStep = 0.01f;
    int editSides = 6;            // (the editor's Polygon)
    bool penWalls = true;         // the Paint Brush paints the walls it touches (else: in the air only)
    std::string browser = "firefox";   // what draws the browser screens: "firefox" or "raccoon"
    bool hostStreams = false;     // browser screens may show what runs on the host's computer (host://)
    int avatarProtection = 1;     // my avatar: 0 sent as it is, 1 protected (all who are here see it), 2 protected, only those I chose see it; 3, 4: the rest
                                  // see it streamed: 3 as pictures, 4 its moving surface (client/avatar_streams)
    bool unknownSources = false;  // browser screens may open any site (else only well-known ones: client/browser.hpp)
    void load();
    void save() const;
};

// models by hash
namespace assets {
std::string path(const std::string& hash);
bool has(const std::string& hash);
std::string put(const std::vector<uint8_t>& bytes);
void putAs(const std::string& hash, const std::vector<uint8_t>& bytes);   // (its hash known already)   // (its hash)
bool get(const std::string& hash, std::vector<uint8_t>& out);
bool validHash(const std::string& hash);              // 64 hex digits
} // namespace assets

// the host's own: its policy and what it was last started with, whom it banned
struct HostConfig {
    Policy policy;                // (the world's; its players' own parts come from their Abilities)
    // what players may do: whoever comes (defaults), and those the admin set by their signature (their name kept, to
    // show them)
    Abilities defaults;
    struct Known {
        std::string name;
        Abilities abilities;
    };
    std::map<std::string, Known> players;
    std::string password;
    uint16_t port = DEFAULT_PORT;
    bool portMayMove = false;     // the port taken: one of the 20 after it instead (the game's instances; not saved)
    std::string level;
    // the world's game rules (common/game_rules): as it asked them when they were last confirmed; and what they took the place of
    GameRules rulesSeen, ownRules;
    bool lan = true;              // announced on the LAN
    void load();
    void save() const;
    nlohmann::json toJson() const;
    void fromJson(const nlohmann::json& j);
    nlohmann::json abilitiesJson() const;
    // a player's, by signature: as the admin set them, else the defaults
    Abilities abilitiesOf(const std::string& uuid) const {
        auto it = players.find(uuid);
        return it == players.end() ? defaults : it->second.abilities;
    }
};

// an instance the player made: what it is started with (Play > Create Instance; Load Instance starts it again)
struct Instance {
    std::string id;           // its file's name
    std::string name;
    HostConfig cfg;           // (its port, password, world, limits; cfg.policy.serverName is its name)
    std::string lastPlayed;
};
namespace instances {
std::vector<Instance> list();                  // the last played first
bool save(Instance& in);                       // (an id given if it has none)
bool remove(const Instance& in);
} // namespace instances

struct Ban {
    std::string uuid, name, reason, when;
};
class BanList {
public:
    void load();
    void save() const;
    bool banned(const std::string& uuid) const;
    void add(const Ban& b);
    bool remove(const std::string& uuid);
    const std::vector<Ban>& all() const { return bans_; }
    std::string file;   // ("" = dataDir()/bans.json)

private:
    std::vector<Ban> bans_;
};

std::string nowText();   // "2026-11-28 14:05"

} // namespace spatia
