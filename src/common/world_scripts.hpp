#pragma once
// A world's scripts: Forma's entity scripting, run in the game as Forma's Game Mode runs it (Forma/src/io/EntityScript.h
// for what a script sees: self, on("use" | "touch" | "trigger" | "start" | "tick"), tween, play, fire, find, after ...).
// The same prelude (Forma's animator, in JavaScript) runs here on QuickJS; the entities are split into moving parts by
// Forma's own kernel (core/Animation.h). World scripts (world.json "scripts") run beside them:
//
//   on("start", fn), on("tick", fn(dt))      the world's own events
//   find(name)                               entities by name, from anywhere ("hall/door" in a component named hall)
//   after, every, cancel, log, game.time     as an entity's
//   entity.on(event, fn)                     hear an entity's events ("use", "touch", "trigger", or any sent)
//
// The host runs them (WorldScripts: one world for everyone) and tells the players each entity's pose (between which
// two of its states, how far); the players pose their copy (WorldEntities) and draw it. Physics bodies (Forma's
// "physics" entities) stay as placed for now.
#include "core/Animation.h"
#include "core/Document.h"
#include <map>
#include <set>
#include <string>
#include <vector>

struct JSRuntime;
struct JSContext;

namespace spatia {

struct EntityPose {
    int16_t a = -1, b = -1;
    float t = 0;
    bool operator==(const EntityPose&) const = default;
};

// a world's entities, split into moving parts (the same on the host and on every player's, from the same bytes)
struct WorldEntities {
    forma::ModelState state;
    std::vector<forma::AnimEntity> entities;
    std::vector<char> linked;   // another entity targets it (then only "trigger" moves it, as in Hammer)
    bool load(const std::vector<uint8_t>& forma, std::string& error, bool materials = false);   // (materials: whole, to draw it)
    bool usable(int i) const;
    // poses entity i (and what rides on it); returns true if a part's mesh changed shape (not only moved)
    bool pose(int i, const EntityPose& p, std::vector<int>* moved = nullptr);
};

class WorldScripts {
public:
    ~WorldScripts();
    // the level's .forma, and the world's own scripts (name, source). false: no entities and no scripts (nothing to run)
    bool load(const std::vector<uint8_t>& forma, const std::vector<std::pair<std::string, std::string>>& worldScripts, std::string& error);
    void update(double dt);
    void use(int entity);
    void touch(int entity, bool on);   // (each player in, out: "touch" fires when the first comes in)
    int count() const { return int(world_.entities.size()); }
    const std::vector<EntityPose>& poses() const { return poses_; }
    std::set<int> takeChanged();       // (posed since last asked)
    std::vector<std::string> errors;   // what scripts got wrong (at most 50)
    WorldEntities& world() { return world_; }
    // (the native side, for the prelude)
    void setPose(int i, int a, int b, double t);
    void addError(const std::string& e);
    long long deadline_ = 0;

private:
    bool call(const char* fn, int entity, const char* event);
    WorldEntities world_;
    std::vector<EntityPose> poses_;
    std::set<int> changed_;
    std::vector<int> touching_;
    JSRuntime* rt_ = nullptr;
    JSContext* ctx_ = nullptr;
};

// the default script of an entity class without one of its own (Forma's first preset of it)
const char* defaultEntityScript(const std::string& classname);
// a script's syntax checked as Forma's would be run (an entity's body, or a world script); false and why
bool checkEntityScript(const std::string& code, bool worldScript, std::string& error);

} // namespace spatia
