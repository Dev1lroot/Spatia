#pragma once
// An avatar's own scripts (avatar.json "scripts": JavaScript, run by QuickJS): what bone properties can't say, such as
// a tail that wags while its player talks, ears that twitch now and then, a face that changes with a toggle.
//
// Each avatar's scripts run on every player's machine (everyone sees the same), in a runtime of their own with the
// language alone: no files, no network, no system; 8 MB, and 2 ms a frame at most. A script that throws, or runs too
// long, three times is stopped. The host can forbid avatar scripts (Policy), and each player can, for anyone.
//
//   function update() {                         // each frame
//     avatar.turn("Tail", 0, 0, 1, Math.sin(avatar.time * 6) * 20 * avatar.speaking);   // a bone, about its own axis, degrees
//     avatar.shape("MOUTH Smile", avatar.toggle("Happy") ? 1 : 0);                            // a blend shape, 0..1
//   }
//   avatar.time, avatar.dt (seconds), avatar.speaking (0..1), avatar.speed (m/s), avatar.vr (bool),
//   avatar.toggle(name), avatar.slider(name), avatar.choice(name) (the option's name): the avatar's menu as its player
//   has set it; avatar.param(name): one of its own values (avatar.json "params", set by the local API: docs/api.md)
#include "common/model.hpp"
#include "engine/math.hpp"
#include <map>
#include <memory>
#include <string>
#include <vector>

struct JSRuntime;
struct JSContext;

namespace spatia {

class AvatarScript {
public:
    ~AvatarScript();
    bool load(const Model& m, std::string& error);   // its scripts (none: false, nothing to run)
    struct Inputs {
        double time = 0;
        float dt = 0, speaking = 0, speed = 0;
        bool vr = false;
        const AvatarConfig* config = nullptr;
    };
    void update(const Inputs& in);   // runs update(); what it asked for is below till the next call
    bool running() const { return ctx_ != nullptr && !stopped_; }
    std::string lastError;

    std::map<int, mat4> turns;                 // bone -> a turn in its own frame
    std::vector<std::pair<int, float>> shapes; // morph, weight
    // (for the API's functions)
    const Model* model_ = nullptr;
    Inputs in_;

private:
    JSRuntime* rt_ = nullptr;
    JSContext* ctx_ = nullptr;
    int strikes_ = 0;
    bool stopped_ = false;
public:
    long long deadline_ = 0;   // (steady clock, ns)
};

} // namespace spatia
