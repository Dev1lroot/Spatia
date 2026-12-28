#pragma once
// Spatia Creator Companion: between Forma and Spatia. A model saved from Forma (or any model) made into an avatar, a
// prop or a world; a package already made opened, changed, checked and signed; and either one tried out in a 3D view
// before it is taken into the game:
//   avatars  walking, turning, the mouth (the microphone's lipsync, a demo, one viseme at a time), blinking, every
//            toggle, choice, slider, puppet, light and param of its avatar.json, its own scripts
//   props    dropped and thrown (the host's own falling: common/prop), its buttons pressed (its scripts run)
//   worlds   walked round from above, its entities pressed (its scripts run); its spawn and objects placed by
//            clicking in the view (world.json written for it)
// The package side is common/creator_project (tested with the rest); this is its window. "Play in Spatia" starts the
// game itself with it, as a character of the creator's own ("Creator Test"), so nobody's character is changed.
#include "client/avatar.hpp"
#include "client/file_dialog.hpp"
#include "client/lipsync.hpp"
#include "client/render.hpp"
#include "client/ui.hpp"
#include "client/world.hpp"
#include "common/creator_project.hpp"
#include "common/prop.hpp"
#include "common/world_scripts.hpp"
#include "engine/voice.hpp"
#include <functional>
#include <map>
#include <memory>
#include <string>

struct GLFWwindow;

namespace spatia {

class Creator {
public:
    explicit Creator(std::string assetsDir, std::string programDir) : assets_(std::move(assetsDir)), programDir_(std::move(programDir)) {}
    ~Creator();
    bool init();
    int run(const std::string& openFirst);

    // (the window's callbacks)
    std::string typed_;
    bool backspace_ = false, enter_ = false, tab_ = false, escape_ = false;
    float wheel_ = 0;

private:
    void frame();
    void packagePanel(Gui& g);
    void testPanel(Gui& g);
    void viewport(int x, int y, int w, int h);
    void orbit(int x, int y, int w, int h);

    // the project
    void newFrom(PackKind k);
    void openPackage();
    // a project just made, opened or changed: shown again and checked (keepView: the camera left where it is)
    void loaded(const std::string& what, bool keepView = false);
    void showModel(bool keepView = false);  // the 3D view's model made again from the project
    void recheck();
    void save(bool as);
    void watchModel();                      // Forma saved the model again: read again
    void editManifest();                    // the manifest in the system's text editor, read back when saved
    // a .forma in the package opened in Forma (where it is installed); each time Forma saves it, put back in
    void editInForma(const std::string& nameInPackage);
    void watchFormaEdits();
    struct FormaEdit { std::string temp; long long stamp = 0; };
    std::map<std::string, FormaEdit> formaEdits_;   // (by its name in the package)
    double lastListClick_ = -1;
    int lastListRow_ = -1;
    void playInSpatia();
    void ask(bool save, const std::string& title, const std::string& name, const std::vector<std::string>& kinds,
             std::function<void(const std::string&)> done);
    std::string signer() const;             // the .character signing ("" none)

    // (declared first, so gone last: the window and its OpenGL outlive everything drawn with them)
    struct GlfwGuard {
        GLFWwindow* w = nullptr;
        ~GlfwGuard();
    } glfw_;
    std::string assets_, programDir_;
    GLFWwindow* win_ = nullptr;
    Painter painter_;
    Gui gui_{painter_};
    Renderer renderer_;
    Window left_{"package", "Package", 440, 760}, right_{"test", "Try it out", 400, 760};
    bool mouseWas_ = false;
    double now_ = 0, last_ = 0;

    Project proj_;
    bool haveProject_ = false;
    PackReport report_;
    std::string status_;
    bool statusBad_ = false;
    FileDialog dialog_;
    std::function<void(const std::string&)> dialogDone_;
    std::string pathField_;                 // (no system dialog: a path typed)
    bool typingPath_ = false;
    bool pathSave_ = false;
    std::function<void(const std::string&)> pathDone_;
    int fileSel_ = -1;
    int signWith_ = 0;                      // 0 unsigned, 1.. the characters, then a file picked
    std::string signFile_;
    bool watch_ = true;
    long long modelStamp_ = 0;
    std::string manifestTemp_;
    long long manifestStamp_ = 0;
    double checkedAt_ = -1;

    // the 3D view
    float camYaw_ = 0.6f, camPitch_ = 0.25f, camDist_ = 3.5f;
    vec3 camAt_{0, 1, 0};
    bool orbiting_ = false;
    double orbitX_ = 0, orbitY_ = 0;
    std::shared_ptr<GpuModel> gpu_;
    std::string modelError_;
    Avatar avatar_;
    World world_;                           // a world's level, a prop's entities
    bool worldShown_ = false, propEntities_ = false;
    std::unique_ptr<WorldScripts> scripts_;
    // avatar: how it moves, its mouth
    int motion_ = 0;                        // standing, walking round, turning
    float walkAngle_ = 0;
    int mouth_ = 0;                         // shut, the microphone, a demo, one viseme
    int viseme_ = 10;                       // (aa)
    // poses: the one shown (Pose::posture), and the one being made (shown as Avatar::PREVIEW_POSE while it is)
    int poseShown_ = 0;
    bool posing_ = false;
    AvatarPose editPose_;
    int poseBone_ = 0;
    // the poser: the bones over the model (each a see-through tetrahedron, root to end), clicked to choose one; the
    // chosen one's gizmo dragged: three rings (turned about the body's x, y, z), a handle at its end (pointed where it
    // is dragged); the hips' arrow (their height) and ring (the body tipped)
    struct PoseBone { int h; vec3 head, tail; float len; };
    std::vector<PoseBone> poseBones_;
    int poseSel_ = -1;                      // (the humanoid chosen, -1 none)
    int poseDrag_ = 0, poseHover_ = 0;      // (0 none; 1 .. 3 a ring about x, y, z; 4 the end's handle; 5 the hips' arrow)
    View poseView_;
    int vpX_ = 0, vpW_ = 1, vpH_ = 1;
    float poseYaw_ = 0;
    vec3 dragCenter_, dragFrom_, dragAim0_;
    float dragHips0_ = 1, dragPitch0_ = 0, dragY0_ = 0;
    void drawPoser(const std::vector<mat4>& bones);
    bool poserMouse(double mx, double my, bool down, bool pressed);   // (true: it took the mouse, no orbiting)
    int poserHit(vec3 o, vec3 d, vec3* at = nullptr);                 // (which gizmo part a ray meets)
    vec3 bodyAxis(int k) const;                                       // (the body's x, y, z in the world)
    void setAim(int h, vec3 worldDir);
    void posesPanel(Gui& g);
    // the pictures on its tiles in the game's quick panel (avatar.json "icon"): a toggle's or a pose's, chosen from disk
    void iconsPanel(Gui& g);
    int iconFor_ = 0;
    // a world's places: its spawn and its objects, placed by clicking in the view (nothing typed into world.json)
    void worldPlaces(Gui& g);
    void worldRules(Gui& g);   // (its game rules: what its host is asked to confirm)
    void viewRay(double mx, double my, vec3& o, vec3& d) const;   // (the mouse's ray through the view, framebuffer pixels)
    bool groundUnder(double mx, double my, vec3& at) const;       // (what the mouse points at in the world, else the floor)
    void placeAt(const vec3& at);                                 // (what is being placed put at a point, Spatia's: Y up)
    int placing_ = 0;                       // 0 nothing; 1 the spawn; 2 the chosen object: the next click in the view puts it
    int objSel_ = -1;                       // (the world's object chosen, -1 none)
    void savePose(bool remove);
    std::unique_ptr<Voice> voice_;
    std::string voiceError_;
    Lipsync lipsync_;
    // prop: where it is, how it falls
    PropConfig propCfg_;
    Transform propXf_;
    V3 propVel_;
    bool falling_ = false;
};

} // namespace spatia
