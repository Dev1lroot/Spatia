#pragma once
// The game: the window (Vulkan underneath, or OpenGL), the Dev1lroot Software intro, the characters, hosting or
// joining, and being in the world, on the desktop or in a headset.
//
//   intro -> the start: black, one window: who is playing (chosen, made, brought in from a .character)
//   -> home: that player's own world, on their computer (App::goHome): a room with a mirror, a closet (pressed: the
//     avatars) and a door (pressed: Host and Play: create an instance, load one, join someone, open the home to
//     others). What they put in it stays
//   in the world: Esc (desktop) or the left controller's lower button (VR) opens the menu: Avatar (change it, its
//     settings), Place (props, models, mirrors, browsers, photos, the camera), World (about it; the admin's settings,
//     another world, kick and ban), Settings, Chat, Quit. Q (VR: the right lower button) the quick panel: a ring,
//     Place, Toggle, Emote, Pose (the last three a spiral of options); it doesn't stop the game
//
// Desktop: WASD and the mouse, Space jumps, E picks up (and lets go of) the model looked at, Delete takes away your
// own (the host's: anyone's), T to chat, V to talk (push-to-talk), Esc the menu.
// VR: the left stick walks where you look, the right one turns, a grip picks up a model by the hand, the trigger
// clicks windows (pointed at by the controller's ray), the left lower button the menu.
#include "client/gpu_times.hpp"
#include "common/ease.hpp"
#include "client/avatar_streams.hpp"
#include "client/avatar.hpp"
#include "client/browser.hpp"
#include "client/file_dialog.hpp"
#include "client/level_renderer.hpp"
#include "client/lipsync.hpp"
#include "client/recorder.hpp"
#include "client/postfx.hpp"
#include "client/render.hpp"
#include "client/session.hpp"
#include "client/ui.hpp"
#include "client/world.hpp"
#include "common/store.hpp"
#include "common/library.hpp"
#include "common/api_server.hpp"
#include "common/osc.hpp"
#include "common/model_history.hpp"
#include <future>
#include "server/host.hpp"
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

struct GLFWwindow;

namespace spatia {

struct EditorState;   // (client/editor.cpp)
}
#include "core/Animus.h"
namespace animus {
class Mesh;   // (core/Mesh.h)
}
namespace spatia {

class VR;
class Voice;

struct Config {
    std::string assetsDir;
    bool vr = false, vrSim = false, opengl = false, intro = true;
    std::string character;      // a character's name to start as (else the list)
    std::string avatar;         // (with character) give it this avatar first: any model
    std::string join;           // host:port to join straight away
    bool host = false;          // host straight away (the saved host settings)
    bool single = false;        // a singleplayer game straight away
    std::string level;          // (with host / single) a .forma level
    std::string password;
    std::string screenshot;     // dev aid: a picture of the first frames in the world, then quit
};

class App {
public:
    App(const Config& cfg);
    ~App();
    int run();

    // ---- what the screens (screens.cpp) use ----
    Config cfg;
    Settings settings;
    PeerBook peerBook;
    HostConfig hostCfg;
    std::vector<Character> chars;
    std::optional<Character> me;
    std::unique_ptr<Host> host;           // (we host: singleplayer too)
    // the loading screen: while an instance is made (its host reading the world, on a thread of its own), while we
    // reach a host and sign in, while the world comes down, is read (a thread) and is built, and while the avatars of
    // those there come down (a while at most: "Go in now"). What is happening, and how far along where that is known
    struct Loading {
        bool on = false;
        std::string title, step;
        float progress = -1;               // 0 .. 1; < 0 not known (the bar sweeps)
        bool canSkip = false;              // (waiting for avatars: we may go in without them)
    };
    Loading loading;
    void updateLoading();
    void cancelLoading();
    std::unique_ptr<Host> startingHost_;  // (being started: `host` once it has)
    std::future<std::string> hostStarting_;   // (its error, "" none)
    HostConfig startingCfg_;
    bool startingSingle_ = false;
    std::string startingLevel_;
    struct PendingJoin {
        std::string addr, password;
        uint16_t port = 0;
        int frames = 0;
    };
    std::optional<PendingJoin> pendingJoin_, noteJoin_;   // (the second: reached, to be kept among those played once we are in)  // (the loading screen drawn first, then we reach the host)
    bool connectNow(const std::string& addr, uint16_t port, const std::string& password);
    struct LevelRead {
        std::string hash, error;
        std::vector<uint8_t> bytes;
        Model model;
        bool ok = false;
    };
    std::future<std::shared_ptr<LevelRead>> levelReading_;
    std::shared_ptr<LevelRead> levelRead_;    // (read: built once the loading screen has said so)
    int levelBuildFrames_ = 0;
    double worldReadyAt_ = -1;                // (when the world was built: avatars waited for a while after)
    bool goInNow_ = false;
    Session session;
    std::string status;                   // the menu's message line
    double now = 0;

    enum class Page { Start, World };   // (the start: black, who is playing; then always in a world: home, or another)
    Page screen = Page::Start;
    Window& window(const std::string& id, const std::string& title, float w, float h);   // made the first time
    void openWindow(const std::string& id);
    void closeWindow(const std::string& id);
    void closeAll();
    bool isOpen(const std::string& id) const;
    void selectCharacter(const Character& c);   // who we play as
    void toStart(const std::string& characterId = "");   // the start screen, this one chosen ("": ours, the last)
    // home: each character's own world, on this computer alone (or opened to others: open), changed as they like: what
    // they put in it is there the next time (Host::keepIn). Which world it is: ours (assets/worlds/home.world), or one
    // they chose
    void goHome(bool open = false);
    bool atHome() const { return home_ && screen == Page::World; }
    bool homeOpen() const { return home_ && !singleplayer_; }
    std::string homeWorld() const;
    void setHomeWorld(const std::string& path);
    void pressEntity(int entity);               // (a world's part pressed: the host told, the window it opens opened)
    void loadMyAvatar();                        // me's avatar read again (and, in the world, offered to the host)
    bool changeWorld(const std::string& path);
    // the world's game rules (common/game_rules) shown to its host, to confirm or correct: then `then` with what they
    // chose. Straight on where it asks for none, or for what this host has already confirmed
    void askRules(const std::string& world, bool again, const std::string& from, std::function<void(const GameRules& chosen, const GameRules& asked)> then);
    struct RulesAsked {
        GameRules asked, chosen;
        std::string world, from;
        std::function<void(const GameRules&, const GameRules&)> then;
    } rulesAsked_;  // (the host's: the world everyone is in)
    void saveInstance();                        // what this instance is now (its limits, its world), kept
    std::string instanceId;                     // (the instance we host, as it is kept)
    std::string startPick;                      // (the start screen's: the character chosen, by id)
    // a file chosen: the system's dialog where there is one, else the game's own browser
    void chooseFile(const std::string& title, const std::string& dir, std::vector<std::string> kinds, std::function<void(const std::string&)> done);
    void chooseSave(const std::string& title, const std::string& dir, const std::string& name, std::vector<std::string> kinds,
                    std::function<void(const std::string&)> done);
    bool dialogOpen() const { return dialog_.busy(); }
    // previews (previews.cpp): a file's picture, its own or drawn once and kept (0 while it comes, or if it can't be);
    // world: seen from its spawn point. "" the default avatar
    GLuint preview(const std::string& path, bool world = false);
    std::string previewError(const std::string& path, bool world = false);
    bool startHost(const HostConfig& hc, bool singleplayer, const std::string& keepIn = "");   // (keepIn: our home, kept there)
    void disconnect();                          // (out of the world we are in, to nowhere yet)
    bool join(const std::string& host, uint16_t port, const std::string& password);
    void leave(const std::string& why = "");    // (home; from there, or with no one chosen, the start screen)
    void placeProp(const std::string& path, float scale);
    void placePropBytes(const std::vector<uint8_t>& bytes, float scale, const std::string& what);   // (a prop made here: a photo, the camera)
    // a photo to place (Place > Photo: its window, ours alone): the picture chosen, shown before it goes up for everyone
    std::string photoPath, photoError;
    Image photoImage;
    GLuint photoTex = 0;
    float photoWidth = 0.6f;
    void choosePhoto(const std::string& path);
    // the photo window's own picture browser: a window of the game (a headset shows it, as it can't the system's
    // dialog): folders, and each picture's thumbnail, made off the main thread as they are first shown
    std::string photoDir;
    GLuint thumbnail(const std::string& path);   // (0 while it is made, or if it isn't a picture)
    void dropThumbnails();
    // floating screens: a mirror or a browser, before you, just yours or for everyone
    void placeScreen(ScreenKind kind, bool forAll);
    void updateScreen(const Screen& sc);        // (moved, resized: told to the host if it is everyone's)
    void removeScreen(const Screen& sc);
    std::vector<Screen> levelMirrors() const;   // the level's own (func_mirror), as screens to reflect in; no windows
    std::vector<Screen> allScreens() const;     // everyone's and our own
    std::vector<Screen> localScreens;
    uint32_t addressFor = 0;                    // (the "address" window's screen)
    std::string addressText;
    void navigate(uint32_t screen, const std::string& typed) { goToUrl(screen, typed); }
    void applyPeerPrefs(const std::string& uuid);   // (after its prefs changed: blocks told to the host)
    void quit();
    void setFullscreen(bool on);
    void stress();
    // the local API (api.cpp): started and stopped as Settings > API says; its requests answered between frames
    ApiServer api_;
    std::string apiError;
    void updateApi();
    ApiResponse handleApi(const ApiRequest& r);
    // Spatia OSC (api.cpp): body trackers heard as Settings > OSC says; their bones put into the player's pose
    OscReceiver osc_;
    std::string oscError;
    BodyTracking body_;
    void updateOsc();
    void addBody(Pose& p) const;
    int lastKey_ = 0;                     // (the last key pressed: a binding being changed takes it)
    int bindAct = -1, bindSlot = 0;       // (the binding being changed, -1 none)
    bool bindMouseArmed = false;
    std::vector<std::string> formaFiles() const;   // .forma files where models are usually kept
    // the file browser window: picks a file of these kinds (".avatar", ".fbx" ...), then calls done with its path
    void pickFile(const std::string& title, std::vector<std::string> kinds, std::function<void(const std::string&)> done);
    struct Picker {
        std::string title, dir, selected, report;
        std::vector<std::string> kinds;
        std::function<void(const std::string&)> done;
        bool reportOk = true;
        std::string saveName;      // (saving: the file's name, the folder chosen)
    } picker;
    std::vector<std::string> chatLog;
    std::string chatLine;
    bool inVr() const;
    uint32_t pointedProp = 0;             // (the desktop's: the prop looked at)

private:
    struct PreviewRead {
        std::string error;
        Image picture;                 // (kept from before, or the package's own)
        std::shared_ptr<Model> model;  // (else: to be drawn)
        std::vector<uint8_t> bytes;
    };
    struct Preview {
        std::string path;
        bool world = false, wanted = false;
        std::future<PreviewRead> loading;
        GLuint tex = 0;
        double usedAt = 0;
        std::string error;
    };
    std::map<std::string, std::unique_ptr<Preview>> previews_;
    std::map<std::string, std::pair<std::string, double>> previewKeys_;
    Preview* previewEntry(const std::string& path, bool world);
    void updatePreviews();     // (each frame, before the windows: those asked for read, or drawn once)
    void drawPreview(Preview& p, const std::string& key, PreviewRead& got);
    void dropPreviews();
    FileDialog dialog_;
    std::function<void(const std::string&)> dialogDone_;
    bool initWindow();
    bool intro();
    void frame(double dt);
    void input(double dt);
    void updateWorld(double dt);
    void updateVoice();
    void drawScene(const View& v, bool firstPerson, bool mirrorPass = false, bool shadow = false);
    void castShadows(const View& v);   // the sun's shadow map for this frame (whatever the page shows)
    DrawState avatarState(const Avatar& a, const std::vector<mat4>* bones, const std::vector<float>* morphs) const;
    double paramsSavedAt_ = 0;
    void renderMirrors(const View& v, PostFx* fx = nullptr);
    GLuint browserTexture(const Screen& sc);          // each mirror in sight: the view reflected in it, into its picture
    struct Target {
        GLuint fbo = 0, tex = 0, depth = 0;
        int w = 0, h = 0;
        // (a mirror's: the part of the view it is of, its clip space back to the eye's view space, when last drawn)
        float rect[4] = {-1, -1, 1, 1};
        mat4 toView;
        double at = -1;
    };
    std::map<uint64_t, Target> mirrorRT_;       // by mirror and eye (id * 4 + eye: 0, 1 VR's eyes, 2 a camera's lens)
    int eye_ = 0;
    // the camera prop (prop.json "camera": true): held, its button (the desktop's click, VR's trigger of the hand that
    // holds it) takes a picture through its lens; held a second, a recording begins (pressed again: it stops). What it
    // sees is on its back, for whoever holds it alone (each player draws their own). A recording goes on while the
    // camera is there, let go or not: F9 (VR: the menu button and the left trigger) stops it as any recording
    int cameraW() const { return settings.cameraRes == 0 ? 1280 : settings.cameraRes == 1 ? 1920 : 2560; }   // (Settings > Video > Detail)
    int cameraH() const { return cameraW() * 9 / 16; }
    std::map<std::string, bool> cameraHashes_;
    bool isCamera(const std::string& hash);
    int cameraHand();                     // (the hand holding a camera: 1 the right (the desktop's), 0 the left; -1 none)
    Target camRT_;
    uint32_t camShown_ = 0;               // (the camera whose view camRT_ holds this frame, 0 none)
    uint32_t recCam_ = 0;                 // (the camera recording, 0: the window, or nothing)
    bool camShotWanted_ = false, camWas_ = false, camUsed_ = false, cameraPass_ = false;
    double camDownAt_ = -1;
    void cameraButton(bool down);
    void renderCamera();                  // (after the frame's views: its lens's view into camRT_)
    // 3D pens (prop.json "pen": true; client/pen.cpp). Held, the tip draws (the desktop's click, VR's trigger), the back
    // rubs out what it touches (the desktop's right button turns the pen round; VR: the trigger with the back on a
    // line); three quick clicks rub out all the pen drew. The lines are flat ribbons facing the eye. A palette, a
    // little window, floats with you while one is in hand (where you put it, by its title bar: VR, either hand's ray
    // and trigger; the desktop, aimed at and dragged); a colour chosen by touching it with the tip (VR) or by clicking
    // it
    std::map<std::string, bool> penHashes_;
    // the phys wand (prop.json "wand": true; client/wand.cpp): held, what it points at given the physics in its window
    bool isWand(const std::string& hash);
    // the Magnet (prop.json "magnet": true; client/magnet.cpp): held, what it points at comes to it
    struct PropTraits { bool grab = true, magnet = false, wand = false, mop = false; };
    const PropTraits& propTraits(const std::string& hash);
    int magnetHand();                     // (the hand holding one, -1 none)
    bool ownBeam(int hand);               // (a tool in it with a beam of its own)
    void magnetRay(int hand, vec3& o, vec3& d);
    uint32_t magnetTarget(vec3 o, vec3 d);
    void updateMagnet(double dt);
    void drawMagnet();
    void dropMagnet();
    // the Mop (prop.json "mop": true; client/mop.cpp): held, it takes away what we placed (the host: anyone's)
    int mopHand();
    void mopRay(int hand, vec3& o, vec3& d);
    void updateMop();
    void drawMop();
    struct MopAim {
        vec3 o, d;
        float t = 0;
        uint32_t prop = 0, screen = 0;
        bool ours = false;
        std::vector<uint32_t> lines;
    } mopAim_;
    std::string placing_, placedOf_;   // (the line "placing ...", and the model it waits for)
    bool mopWas_ = false, mopShot_ = false;
    double mopSentAt_ = 0;
    std::map<std::string, PropTraits> propTraits_;
    uint32_t magnetProp_ = 0, magnetAim_ = 0;   // (what it holds; what it would take)
    float magnetDist_ = 0, magnetKeep_ = 0, magnetPulled_ = 0;
    vec3 magnetAt_;
    mat4 magnetTurn_;
    double magnetSent_ = 0;
    bool magnetWas_ = false, magnetShot_ = false, magnetSpent_ = false;
    int wandHand();                       // (the hand holding one, -1 none)
    uint32_t wandTarget(vec3 o, vec3 d, float& t);
    void updateWand(double dt);
    void drawWand();
    void keepOutOfProps();                // (players kept out of the props that collide)
    std::map<std::string, bool> wandHashes_;
    uint32_t wandAim_ = 0;
    float wandAimT_ = 0;
    bool wandWas_ = false;
public:
    float wandMass_ = 5, wandFriction_ = 0.5f, wandBounce_ = 0.3f;
    bool wandGravity_ = true, wandCollide_ = true;
private:
    bool isPen(const std::string& hash);
    int penHand();                        // (the hand holding a pen: 1 the right (the desktop's), 0 the left; -1 none)
    void updatePen(double dt);
    void drawPens();                      // (the lines; ours as we draw them; the palette and the tip's colour)
    mat4 penPaletteXf();
    mat4 penPaletteFrame();               // (what it floats with: the eye, turned as we look round, lagging)
    mat4 penPaletteFacing(vec3 at);       // (a palette's frame at `at`, facing the eye)
    int penPaletteAt(vec3 local) const;   // (the swatch at a point on the palette, its own frame: -1 none)
    // where a ray meets the palette: 0 nowhere, 1 its title bar, 2 the rest; t (how far) and q (where, its own frame)
    int penPaletteHit(vec3 o, vec3 d, float& t, vec3& q);
    bool penPalPlaced_ = false;           // (moved: at penPalOffset_ in penPaletteFrame; else its own place)
    vec3 penPalOffset_;
    int penPalHeld_ = -1;                 // (by its bar: 0, 1 VR's hands, 2 the desktop's aim; -1 not)
    float penPalHeldT_ = 0;
    vec3 penPalHeldQ_;
    bool penPalTrigWas_[2] = {false, false};
    struct PenLine {                      // (a line's ribbon, made once for as many points as it had)
        size_t points = 0;
        std::vector<Renderer::StrokeVertex> verts;
        std::vector<uint32_t> tris;
    };
    std::map<uint32_t, PenLine> penLines_;
    // (what is drawn: 0 in the air, 1 on walls; everyone's lines, and ours as we draw them)
    struct PenMesh {
        std::vector<Renderer::StrokeVertex> verts;
        std::vector<uint32_t> tris;
        uint32_t rev = 0;
    };
    PenMesh penAll_[2], penLive_[2];
    struct PenLocal {                     // (a line of ours, shown till the host's copy has it all)
        uint32_t key = 0, color = 0;
        float width = 0;
        bool wall = false;
        std::vector<V3> pts, normals;
        double until = 0;                 // (0: still being drawn)
    };
    std::vector<PenLocal> penMine_;       // (the last: the one being drawn, while penLine_)
    bool editShot_ = false;               // (dev aid: the editor's pointer pressed)
    bool penShot_ = false;                // (dev aid: pressed)
    bool penLine_ = false, penOnWall_ = false;   // (a line under way; the one pressed for goes on walls alone)
    bool penAim_ = false;                 // (a wall is painted if pressed now: where, shown there)
    vec3 penAimAt_, penAimN_;
    int penPicked_ = -1;                  // (the palette's cell the tip is on: a switch switched once)
    void penBegin(uint32_t pen, bool wall, vec3 at, vec3 n);
    void penPoint(vec3 at, vec3 n);
    void penEnd();
    void penSend(bool all);
    uint32_t penColor_ = 0x1e88e5ffu;     // (rgba: red the top byte)
    float penWidth_ = 0.006f;
    uint32_t penKey_ = 0, penPen_ = 0;    // (the stroke being drawn: our number for it, and its pen)
    size_t penSentPts_ = 0;               // (of its points, those sent)
    double penSentAt_ = 0;
    bool penDrawWas_ = false, penEraseWas_ = false, penErasing_ = false, penFlipped_ = false, penPickWas_ = false;
    double penDownAt_ = 0, penEraseSentAt_ = 0;
    std::vector<double> penTaps_;
    uint64_t penMeshSession_ = ~0ull, penMeshLocal_ = ~0ull;
    float penPaletteYaw_ = 0;
    bool penPaletteSet_ = false;
    uint32_t nextLocalScreen_ = 0x80000000u, heldScreen_[2] = {0, 0};
    mat4 heldScreenOffset_[2];
    uint32_t pointedScreen_ = 0;
    // a screen's frame, as a window's: its title bar (moves it; its X takes it down), its edges and corners (size it),
    // its glass (moves a mirror; a browser's page takes the clicks). Pointers: 0, 1 VR's hands, 2 the desktop's aim
    static constexpr float SCREEN_BAR = 0.12f, SCREEN_EDGE = 0.05f;
    enum ScreenPart { SpNone, SpGlass, SpBar, SpClose, SpEdge, SpAddress, SpPin, SpLock, SpEye };
    // its frame as this player lays it out (Settings > UI): the bar above or below the glass. In its own frame (y up):
    // the bar's middle, the frame's top and bottom. The bar's buttons from the right: X, the eye (everyone sees it, or
    // only its owner), the lock (only its owner uses it), the pin (it doesn't move)
    struct ScreenFrame { float barY = 0, top = 0, bottom = 0; bool below = false; };
    ScreenFrame screenFrame(const Screen& sc) const;
    float screenRadius() const { return settings.cornerRadius / 320.0f; }   // (metres: a screen's bar counts 320 px to one)
    bool isOwner(const Screen& sc) const { return !sc.shared || sc.owner == session.myId; }
    bool canUse(const Screen& sc) const { return !sc.locked || canChange(sc); }   // (its page, its address)
    void setScreenPublic(const Screen& sc, bool pub);   // its eye: everyone's (the host keeps it), or only its owner's
    // what is held (a screen by its bar or by a hand, a VR window) pushed away or drawn near along the pointer: the
    // desktop's wheel, the holding controller's stick (forward: away), 30 cm .. 30 m
    void pushHeld(double dt);
    bool holdingWith(int hand) const;   // (VR: that hand holds something: its stick moves it, not you)
    // a browser's address bar being typed into (the desktop: in place; VR: the "address" window)
    uint32_t editUrl_ = 0;
    std::string urlText_;
    void goToUrl(uint32_t screen, const std::string& typed);
    std::set<uint32_t> blockedPages_;   // (browser screens on an unknown site: a notice shown instead)
    std::map<uint32_t, std::unique_ptr<Window>> notices_;
    struct ScreenAim { uint32_t id = 0; ScreenPart part = SpNone; int ex = 0, ey = 0; float t = 0, lx = 0, ly = 0; };
    ScreenAim screenAt(vec3 o, vec3 d, float reach) const;
    struct ScreenHold { uint32_t id = 0; ScreenPart part = SpNone; int ex = 0, ey = 0; mat4 offset; Screen start; float lx = 0, ly = 0; };
    ScreenHold screenHold_[3];
    ScreenAim screenAim_[3];
    // a pointer's ray this frame (its frame: what a moved screen keeps to); true when it took the press
    bool screenPointer(int slot, vec3 o, vec3 d, const mat4& frame, bool pressed, bool down);
    bool canChange(const Screen& sc) const { return !sc.shared || sc.owner == session.myId || host; }
    std::map<uint32_t, std::unique_ptr<Window>> screenBars_;   // (each one's title bar's picture)
    void drawScreenBars();
    int pointedEntity_ = -1;          // (the world's entity looked at, that can be pressed)
    // .props with entities: each placed one's moving parts, posed as the host's scripts say (kept till it is built)
    struct PropScene {
        std::unique_ptr<World> world;
        float scale = 1;
    };
    std::map<uint32_t, PropScene> propScenes_;
    std::map<uint32_t, std::map<int, EntityPose>> propPoseState_;
    int pointedPropEntity_ = -1;      // (the pointed prop's entity that can be pressed)
    World* propScene(uint32_t id, const std::string& hash, mat4* xf = nullptr);
    int propEntityAt(uint32_t id, vec3 o, vec3 d, float reach, float* at = nullptr);
    // what a ray would press: the nearest button (the world's, or a prop's: prop set) that nothing solid is before,
    // by the triangles drawn; how far (-1: none). The laser's colour, the trigger and E all ask this, so what shows
    // as pressable is what is pressed
    float usableAt(vec3 o, vec3 d, float reach, uint32_t& prop, int& entity);
    uint32_t laserProp_[2] = {0, 0};
    int laserEntity_[2] = {-1, -1};
    std::set<int> touchingEntities_;
    // browser screens: each one's Firefox, and its page's picture
    std::map<uint32_t, std::unique_ptr<Browser>> browsers_;
    BrowserKind browserKind() const { return settings.browser == "raccoon" ? BrowserKind::Raccoon : BrowserKind::Firefox; }
    // may this screen's page load here: a known site, any with unknown sources on, the host's stream if we host or let them
    bool pageAllowed(const std::string& url) const;
    std::map<uint32_t, GLuint> browserTex_;
    uint32_t browsing_ = 0;          // (the desktop's: the browser whose page the mouse and keys are on)
    View lastView_;                  // (the desktop's view: the mouse's ray through it)
    bool pageAt(const Screen& sc, vec3 o, vec3 d, float& u, float& v, float* along = nullptr) const;   // where a ray meets a screen's page
    void updateBrowsers();
public:
    std::string browserStatus(uint32_t screen) const;
private:
    // the floating keyboard: shown (VR; the desktop too when Settings says) while something takes typing: a window's
    // field, or a text field on a browser screen's page (the page last clicked). Hidden by its player, it stays away
    // till a field (or a page) is clicked again. Its keys go to that page, or (next frame) to the windows as typed keys
    void updateKeyboard();                 // (before the windows are built: opened, closed for what has the focus)
    void drawKeyboard(Gui& g);
    void keyboardKey(const std::string& utf8, const char* pageKey = nullptr);   // (pageKey: WebDriver's, for a special key)
    void placeKeyboard(Window& w);         // VR: before the eyes, low, turned up to them
    std::string kbFor_;                    // (what it shows for: "window/field", "page#<screen>"; "" nothing)
    uint32_t kbPage_ = 0;                  // (the browser screen whose page was clicked last)
    int pageClicks_ = 0, kbHiddenAt_ = -1;
    bool kbShift_ = false, kbCaps_ = false, kbOpened_ = false;
    std::string vkTyped_;
    bool vkBack_ = false, vkEnter_ = false, vkTab_ = false;
    void drawWindows2D(int w, int h);
    void drawWindows3D();
    void buildWindows();
    void holdWindow(Window& w, int sw, int sh);   // moved or sized while held (the desktop's mouse, a VR hand's ray)                  // screens.cpp: every open window's contents
    void pointer(double dt);              // the mouse or the controllers over the windows
    std::shared_ptr<GpuModel> modelFor(const std::string& hash);   // ("" the default avatar); null while it comes
    Pose localPose() const;
    float bodyHeight() const;            // (how tall we stand now, for walls: crouching, lying ...)
public:
    // how we hold ourselves (Pose::posture): 0 standing; the quick panel's poses; crouching toggled by C or a thumbstick's click
    uint8_t posture = 0;
    // the quick panel, "emotions": a ring (screens.cpp). quickTab -1 its four ways (Place, Toggle, Emote, Pose), 0 the
    // emotions, 1 the poses, 2 the toggles; those three a spiral into the view (common/quick_ring), quickSpin_ where it is turned to
    int quickTab = -1;
    float quickSpin_ = 0, quickSpinShown_ = 0;   // (shown: gliding to it)
    float quickStick_[2] = {0, 0};   // (VR: the right stick, while the ring is open: it points instead of turning)
    bool quickPress_ = false;        // (VR: the right trigger, the stick pointing, or its click: the ring's press)
    bool quickDown_ = false;         // (VR: that press still held: a long press is a hold)
    // a press on an option that has a hold (Place > Models: its menu): which, on which ring, since when; let go
    // sooner than QUICK_HOLD it is a click
    int quickHoldIdx_ = -1, quickHoldTab_ = -2;
    double quickHoldAt_ = 0;
    static constexpr double QUICK_HOLD = 0.5;
    // Place > Models: the models placed, the most used first (common/model_history: dataDir()/model_history.json);
    // the one held in the ring (its window: placed, or taken out of the history); the picker's folder
    ModelHistory modelHistory;
    std::string modelMenuPath, modelDir, modelError;
    void placeFromHistory(const std::string& path);   // placed, counted, kept
    void forgetModel(const std::string& path);
    // Place > Primitives: primitive i's .prop (common/primitives), made once into the cache (its preview drawn from it)
    std::string primitivePath(int i);
    // Place > Editor: switched on and off there (and only where the host allows it: Policy::editor); its window
    // ("editor", a tool's: open beside the game) floats with us while it is on
    bool editorOn = false;
    void setEditor(bool on);
    bool menusOpen() const;   // a window open that holds the game up (a tool's, as the editor's, doesn't)
    void updateEditor(double dt);   // (each frame in a world: its window with us, its tool's presses; off when the host says so)
    void drawEditor();              // (what it can edit, lit; what is selected; the tool's handles and lines)
    void drawEditLabels();        // (its lengths and what it snaps to, written in the room: their pictures, before the frame)
    // its tools (client/editor.cpp): Select, Scale, Draw, Rectangle, Push/Pull and the Eraser are modes (EditTool); Union, Split, Undo,
    // Redo and Save act at once
    enum class EditTool { None, Select, Scale, Draw, Rectangle, Circle, Polygon, PushPull, Erase };
    EditTool editTool() const;
    void setEditTool(EditTool t);
    size_t editSelected() const;
    bool editCanUndo() const, editCanRedo() const;
    void editUnion(), editSplit(), editUndo(), editRedo(), editSave();
    std::string editHint() const;   // (what the tool in hand does: under its buttons)
    std::shared_ptr<EditorState> ed_;
    // VR: the editor's tool is the right index finger, and a beam FINGER_BEAM long out of it: its end draws, so the hand
    // is never in the way. (Where the avatar has no such finger: the hand.) Kept in the hand's own frame, as last posed
    static constexpr float FINGER_BEAM = 0.10f;
    bool editorPoints() const;
    void editorFinger(vec3& tip, vec3& dir);
    vec3 fingerAt_, fingerDir_;
    bool fingerKnown_ = false;
    // (an edit: each prop replaced by its new shape, in its own frame, an empty one only taken away; a new shape put
    // up where xf says; the selected shapes in the first one's frame)
    void editReplace(const std::vector<std::pair<uint32_t, forma::Mesh>>& made, const std::string& what);
    void editPut(const forma::Mesh& mesh, const Transform& xf, const std::string& what);
    bool editShapesInFirst(std::vector<forma::Mesh>& out);
    float editorYaw_ = 0;
    bool editorFollowSet_ = false, editorPlaced_ = false;
    vec3 editorOffset_;
    // the avatar's own pictures (avatar.json "icon": its toggles', its poses'), made into textures as first shown (0: none)
    GLuint avatarIcon(const std::string& file);
    void setPosture(uint8_t p);
    void toggleCrouch() { setPosture(posture == 1 ? 0 : 1); }
    float postureMoves();   // (how fast we may walk as we are held: sitting and lying get up)
private:
    V3 posedEye_{0, 0, 0};               // (where our eyes were last frame, posed: the desktop's view of a tipped pose)
    bool posedEyeSet_ = false;
    mat4 playXf() const;                  // VR: the room in the world
    mat4 trackXf() const;                 // VR: the tracked space in the world (the room, and the view levelled)
public:
    // VR: the view levelled from the head as it is now (lying down, reclining: upright, at standing height), or put back
    void levelView();
    void resetView();
    double levelAt = 0;                   // (a levelling counted down to: it happens then, the head held as wanted)
private:
    mat4 horizon_;                        // (the levelling: tracked space -> levelled tracked space)
    Quat horizonQ_{0, 0, 0, 1};
    float standY_ = 0;            // (the head's height when standing: trackXf)
    bool standKnown_ = false;
    int centredWas_ = -1;
    double stillSince_ = 0;
    float eyeHeight() const;      // the avatar's eyes above its feet, standing
    void findHeight();
    float vrRayHit_[2] = {-1, -1};        // (how far each hand's ray reaches a window, -1 none)
    // each hand's laser: how far it reaches (-1: nothing it meets), and what it meets there
    enum class Laser { None, Ui, Usable, Person, Surface };
    float vrLaser_[2] = {-1, -1};
    Laser vrLaserAt_[2] = {Laser::None, Laser::None};
    float laserReach(vec3 o, vec3 d, Laser& what, int hand = -1);
    double stickHeld_[2] = {-1, -1};
    void drawPointers();
    void shoot(int fw, int fh);
    void grab(int hand, uint32_t only = 0);   // (only: that prop, wherever it is: a dev aid's)
    void release(int hand);

    GLFWwindow* win_ = nullptr;
    std::unique_ptr<VR> vr_;
    std::unique_ptr<Voice> voice_;
    Painter painter_;
    Gui gui_{painter_};
    Renderer renderer_;
    LevelRenderer levelRenderer_;   // (the level as Forma draws it: Animus' renderer on our Vulkan device)
    void waterView(PostFx& fx, vec3 eye);   // (before fx.begin: the eye in a func_water's volume or not)
    double windowAt_ = -10, vrScaleAt_ = -10;   // (VR: when the computer's window was last drawn; the resolution's slider last moved)
    int vrScaleSeen_ = 100;
    // the graphics eased where the card can't keep up: the settings as they are drawn, the world's size besides
    void easeGraphics(double dt);
    EaseControl ease_;
    GpuFrame gpuFrame_;
    Settings drawn_;
    float drawnRes_ = 1;
    int easeStep_ = 0;
    bool easeSaid_ = false;
    double easeCpuAt_ = 0, cpuMs_ = 0, easeMemoryAt_ = 0;
    PostFx post_[3];   // (Settings > Video > Effects: AO, bloom, anti-aliasing; the world drawn through it. One a view:
                       // the desktop's, or each VR eye's, TAA's history its own)
    World world_;
    std::string worldHash_ = "-";
    std::vector<std::unique_ptr<Window>> windows_;
    std::set<std::string> pendingOpen_;
    // VR: a window opened from another takes its place (Window::pile)
    struct Opener {
        std::string id;
        float x = 0, y = 0;   // (where it was pressed: metres from its middle)
    };
    std::map<std::string, Opener> pendingFrom_;   // (of those not drawn yet)
    Window* drawing_ = nullptr;                   // the window whose contents are being drawn, and so pressed
    int piles_ = 0, orders_ = 0;
    std::optional<Opener> openerOf(const std::string& id) const;
    void seat(Window& w, const Opener& from);
    int behind(const Window& w) const;            // how many of its pile are open before it
    void settleWindows(float dt);                 // the piles' and the opening windows' motion
    std::vector<std::string> shotOpen_;
    std::map<std::string, UiInput> uiIn_;
    std::map<std::string, std::shared_ptr<GpuModel>> models_;
    std::map<std::string, std::string> modelErrors_;
    std::unique_ptr<AvatarStreams> streams_;   // avatars shown without their model (client/avatar_streams)
    std::shared_ptr<const Model> streamModel_;   // (mine as shown, its geometry kept, for its surface's stream)
    std::weak_ptr<GpuModel> streamModelOf_;
    double streamLogAt_ = 0;
    void streamMyAvatar(int screenHeight);
    void forgetSealedModels(bool all);   // others' protected avatars no longer worn by anyone here (or all)
    double sealedCheckedAt_ = 0;
public:
    void offerMyAvatar();                // (as Settings > Avatar protection says)
private:
    Avatar defaultAvatar_, myAvatar_;
    // avatars' heights: each model kept as made, and a copy scaled to each height it is shown at (shared by all who
    // are shown at that height)
    // models read behind the game (their pictures decoded too), so that nobody's coming in or placing something stops
    // the picture: by hash ("me": ours). A small one is read at once
    struct ModelRead {
        Model model;
        std::string error;
        std::shared_ptr<PicturesAhead> pictures;
    };
    std::map<std::string, std::future<ModelRead>> reading_;
    std::vector<std::future<ModelRead>> unwanted_;   // (no longer asked for: let finish)
    static ModelRead readModel(const std::vector<uint8_t>& bytes);
    enum class Read { No, Coming, Here };
    Read readBehind(const std::string& key, const std::function<bool(std::vector<uint8_t>&)>& bytes, ModelRead& out);   // (bytes: called on the thread)
    void dropReading(const std::string& key);
    // a copy at a height, made behind the game too
    std::map<std::string, std::future<Model>> scaling_;
    std::vector<std::future<Model>> unscaled_;       // (no longer asked for: let finish)
    void dropScaling(const std::function<bool(const std::string&)>& which);
    bool mineShown() const { return !myReading_ && myShownKey_ == (madeModels_.count("me") ? "me" : ""); }
    std::string myShownKey_ = "?";                   // (which of madeModels_ my avatar is a copy of now)
    // while a player's avatar comes they stand here as the robot, in a light that turns about them (client/aura.cpp)
    struct Aura {
        double since = 0, doneAt = -1;               // (doneAt: theirs is here; the light goes up and out)
        float progress = 0;
    };
    std::map<uint32_t, Aura> auras_;                 // (by their id; 0: mine, seen in mirrors)
    void setAura(uint32_t id, bool coming, float progress);
    void drawAura(uint32_t id, const V3& feet, float tall);
    std::map<uint32_t, std::string> shownKeys_;      // (each player's, by their id)
    void takeMyAvatar();
    void wearMine(ModelRead* got);
    bool myReading_ = false;                         // (mine is being read: what I wore is shown till then)
    std::string myAvatarOf_;                         // (whose, by id)
    double uploadedAt_ = -1;                         // (one model a frame to the graphics card)
    std::map<std::string, std::shared_ptr<PicturesAhead>> madePictures_;   // (madeModels_' until they are on the graphics card)
    std::map<std::string, std::shared_ptr<const Model>> madeModels_;                     // by hash ("" the default, "me" mine)
    std::map<std::string, std::shared_ptr<GpuModel>> scaledModels_;
    std::shared_ptr<GpuModel> avatarAt(const std::string& key, float cm);   // (nullptr: not here yet)
    float madeCm(const std::string& key) const;
    float myShownCm_ = 0, heightSent_ = -1;
    void sizeMyAvatar();                       // mine at the height it is to be shown (the host's word, or the limits')
    std::map<uint32_t, Avatar> avatars_;  // by player
    std::map<uint32_t, std::vector<mat4>> peerBones_;   // (posed once a frame: their passive bones swing once)
    std::vector<mat4> myBones_;
    std::vector<uint8_t> paramsSent_;
    Lipsync lipsync_;
    bool quit_ = false, captured_ = false;
    // the local body: feet, view, falling
    V3 feet_{0, 0, 2};
    float yaw_ = 0, pitch_ = 0, vy_ = 0;
    bool onGround_ = true;
    bool swimming_ = false;   // in water deeper than the chest: floating, Jump held swims up (swimUp_)
    bool swimUp_ = false;
    bool swimDown_ = false;   // (Crouch held in water: down)
    float swimDy_ = 0;        // (moving while looking up or down in water: that much up or down, this frame)
    double poseSent_ = 0, propSent_ = 0;
    // what is held: by hand (0 left, 1 right) the prop and where it is in the hand
    uint32_t held_[2] = {0, 0};
    mat4 heldOffset_[2];
    bool gripWas_[2] = {false, false}, triggerWas_[2] = {false, false}, menuWas_ = false;
    // screenshots and recordings: the keys (desktop), and in VR the menu button held with the left trigger: each
    // press a picture, held 1.5 s a recording, pressed again the recording stopped. The menu opens on a short press
    // of its button alone (let go: menuTap_), never from holding it
    Recorder rec_;
    bool shotWanted_ = false, recWanted_ = false;
    double shotFlash_ = -1;
    double menuDownAt_ = -1, comboTrigAt_ = 0;
    bool menuUsed_ = false, menuTap_ = false, comboTrigWas_ = false, comboTrigUsed_ = false;
    bool trigBlocked_[2] = {false, false};   // (a trigger taken by the buttons above: no click till let go)
    void captureButtons();
    void toggleRecording();
    void capture(int fw, int fh);             // (the window's picture, before the 2D windows: as wanted)
    float turnWas_ = 0;
    // input this frame
    std::string typed_;
    bool backspace_ = false, enter_ = false, escape_ = false, tab_ = false;
    float wheel_ = 0;
    double mouseX_ = 0, mouseY_ = 0;
    bool mouseWas_ = false;
    std::string dragging_;
    // a window held (moved, or sized by its edges) since the press: where things were then
    struct WinHold {
        double mx = 0, my = 0;
        float x = 0, y = 0, w = 0, h = 0, vrPos[3] = {0, 0, 0}, vrRot[4] = {0, 0, 0, 1}, t = 0, lx = 0, ly = 0;
        int hand = -1;
        mat4 offset;   // (VR, moved: the hand's frame -> the window's, kept as it was taken)
    } winHold_;
    static mat4 windowXf(const Window& w);   // VR: where a window hangs, turned (its middle; unscaled)
    static void setWindowXf(Window& w, const mat4& m);
    mat4 handXf(int hand) const;             // VR: a hand's frame now
    vec3 vrRayO_[2], vrRayD_[2];   // (each hand's ray this frame)
    int vrUiHand_ = -1;            // (the hand holding a window)
    int shots_ = 0;
    struct Thumb {
        std::future<Image> loading;
        GLuint tex = 0;
        bool done = false;
    };
    std::map<std::string, Thumb> thumbs_;
    std::map<std::string, GLuint> iconTex_;
    const GpuModel* iconsOf_ = nullptr;   // (the model they are of: another, and they are made again)
    // whether the windows open let the game go on (only the quick panel: the desktop's keys walk on)
    bool quickOnly() const;
    bool home_ = false, startingHome_ = false;
    std::string homeDir_, startingKeep_, homeScreens_;   // (where home's things are; our own screens in it as last kept)
    bool homeScreensRead_ = false;
    double homeKeptAt_ = 0;
    void keepLocalScreens();
    void bringLocalScreens();
    void addLocalScreen(Screen s);
    bool singleplayer_ = false, openMenuOnJoin_ = false, mirrorOnJoin_ = false, browserShot_ = false, pressed_ = false, picked_ = false;
    friend struct Callbacks;
};

} // namespace spatia
