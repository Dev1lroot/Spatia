#pragma once
// A .prop: a model to place in a world that knows what it is. A zip, as an .avatar is: prop.json ("model": the model
// in it; how it is drawn, as avatar.json: "scale", "rotate", "materials"), the model, its textures, and:
//   "physics": { "mass": kg, "friction": 0..1, "bounce": 0..1, "gravity": true }   it falls, is thrown, bounces, slides
//   "grab": false                     only its owner (or the host) moves it
//   "scripts": [ "box.js" ]           scripts, run by the host as a world's are (Forma's entity scripting)
// A .forma model's entities (Forma's func_button, func_door, func_actor: their states, their scripts) move in it as
// they do in a world: buttons on it, lids, wheels. docs/packaging.md.
#include "common/archive.hpp"
#include "common/types.hpp"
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
    float scale = 1;
};

// a .prop's config, the .forma whose entities move (empty: none), and its scripts (name, code). False: not a .prop
bool readProp(const std::vector<uint8_t>& bytes, PropConfig& cfg, std::vector<uint8_t>& forma, std::vector<std::pair<std::string, std::string>>& scripts);
bool readPropConfig(const Files& files, PropConfig& cfg);

// a falling prop one step on (dt seconds): gravity, then onto the ground (groundAt(x, z, fromY): the ground's height
// there, -inf none), bouncing (cfg.bounce) and sliding (cfg.friction) on it, by its box (stats) as it is turned and
// scaled. True when it has come to rest (or fell out of the world). The host's, and the creator's viewport's.
bool stepPropFall(Transform& xf, V3& vel, const PropConfig& cfg, const ModelStats& stats, float dt,
                  const std::function<float(float x, float z, float fromY)>& groundAt);

} // namespace spatia
