#pragma once
// A .prop: a model to place in a world that knows what it is. A zip, as an .avatar is: prop.json ("model": the model
// in it; how it is drawn, as avatar.json: "scale", "rotate", "materials"), the model, its textures, and:
//   "physics": { "mass": kg, "friction": 0..1, "bounce": 0..1, "gravity": true }   it falls, is thrown, bounces, slides
//   "grab": false                     only its owner (or the host) moves it
//   "physics": { ..., "collision": true }   it lands on other props that collide, and players bump into it
//   "wand": true                      the phys wand: held, what its tip points at is given its holder's physics
//                                     (mass, gravity, collision), the host willing (Abilities::physWand)
//   "magnet": true                    the Magnet: held, what it points at comes to it
//   "mop": true                       the Mop: held, it takes away what its holder placed (the host: anyone's)
//   "pen": true                       a 3D pen: held, its tip (-Z end) draws lines in the air, its back (+Z) rubs them out
//   "camera": true                    a camera: held, it takes pictures and recordings through its lens (its -Z: the
//                                     view from its box's front, CAMERA_LENS_* below), for its holder
//   "scripts": [ "box.js" ]           scripts, run by the host as a world's are (Forma's entity scripting)
// A .forma model's entities (Forma's func_button, func_door, func_actor: their states, their scripts) move in it as
// they do in a world: buttons on it, lids, wheels. docs/packaging.md.
#include "common/archive.hpp"
#include "common/types.hpp"
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace spatia {

struct PropConfig {
    std::string name;
    float mass = 1, friction = 0.5f, bounce = 0.2f;
    bool gravity = false;   // (a model as it is, or a prop that doesn't say: stays where it is put)
    bool grab = true;
    bool camera = false;
    bool pen = false;
    bool wand = false;
    bool magnet = false;
    bool mop = false;
    bool collide = false;   // (physics "collision": others land on it, players bump into it)
    float scale = 1;
};

// a pen prop's ends in its own frame (along Z: the tip ahead, -Z; the eraser behind, +Z), metres
constexpr float PEN_TIP_Z = -0.075f, PEN_BACK_Z = 0.075f;

// a camera prop's lens: where it looks from in the prop's own frame (Y up, -Z ahead), and how wide (degrees, up and
// down); its viewfinder on its back (its middle, its size: metres)
constexpr float CAMERA_LENS_Y = 0.04f, CAMERA_LENS_Z = -0.065f, CAMERA_FOV = 60;
constexpr float CAMERA_SCREEN_Y = 0.04f, CAMERA_SCREEN_Z = 0.0255f, CAMERA_SCREEN_W = 0.096f, CAMERA_SCREEN_H = 0.054f;

struct Image;
// a picture made into a .prop: a thin board, width metres wide (its height as the picture is), the picture on both
// faces (each read the right way round), standing on its lower edge, its front +Z. The picture goes in again as a
// JPEG at most 1024 across (what else its file held, as where it was taken, left behind). Empty if it can't be
std::vector<uint8_t> photoProp(const Image& picture, float width);
// the game's own camera ("camera": true): a little body, a lens ahead (-Z), a button on top, a screen on its back
std::vector<uint8_t> cameraProp();
// the game's own 3D pen ("pen": true): a slim body along Z, a point ahead (-Z), an eraser behind (+Z)
std::vector<uint8_t> penProp();
// the game's own phys wand ("wand": true): a slim rod along Z, a glowing tip ahead (-Z)
std::vector<uint8_t> wandProp();
constexpr float WAND_TIP_Z = -0.16f;
// the game's own Magnet ("magnet": true): a horseshoe on a grip along Z, its poles ahead (-Z)
std::vector<uint8_t> magnetProp();
constexpr float MAGNET_TIP_Z = -0.13f, MAGNET_REACH = 15;

// the game's own Mop ("mop": true): a handle along Z, its head ahead (-Z)
std::vector<uint8_t> mopProp();
constexpr float MOP_TIP_Z = -0.32f, MOP_REACH = 6;

// a .prop's config, the .forma whose entities move (empty: none), and its scripts (name, code). False: not a .prop
bool readProp(const std::vector<uint8_t>& bytes, PropConfig& cfg, std::vector<uint8_t>& forma, std::vector<std::pair<std::string, std::string>>& scripts);
bool readPropConfig(const Files& files, PropConfig& cfg);

// a falling prop one step on (dt seconds): gravity, then onto the ground (groundAt(x, z, fromY): the ground's height
// there, -inf none), bouncing (cfg.bounce) and sliding (cfg.friction) on it, by its box (stats) as it is turned and
// scaled. True when it has come to rest (or fell out of the world). The host's, and the creator's viewport's.
bool stepPropFall(Transform& xf, V3& vel, const PropConfig& cfg, const ModelStats& stats, float dt,
                  const std::function<float(float x, float z, float fromY)>& groundAt);

} // namespace spatia
