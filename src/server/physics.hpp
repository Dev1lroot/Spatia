#pragma once
// The host's physics: one world for everyone, run on the host (so two props thrown by two players meet the same way
// for all, and a held club hits a ball where the host has both). Animus' physics engine (../Animus: the one Forma's
// Game Mode runs on, on Jolt Physics: Jorrit Rouwe and contributors, MIT licence), stepped 60 times a second on a
// pool of its own threads; this says what Spatia's props, players and level parts are to it.
//
// What is in it:
//   the level         its solid triangles, as they are (a mesh); the flat world: a floor at y = 0
//   its moving parts  doors, lifts (Forma's entities), each moved where the world's scripts put it: what rides on
//                     a lift is carried, what a door meets is pushed
//   props             with gravity: they fall, roll, bounce, are knocked (a hull of their points, or a sphere or a
//                     box where that is what they are); without, but colliding: fixed (their triangles as they are);
//                     neither: not in it at all. Held: moved by the hand (kinematic), so they push what they meet
//   players           each a capsule where their body is, and their hands (VR): they push what they walk or reach
//                     into, never the other way round
//   water             the level's func_water: props float in it or sink, by their mass against their volume
// Players' own walking is theirs (client/app: walls and the props that collide), not this.
#include "common/model.hpp"
#include "common/types.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace spatia {

class Physics {
public:
    explicit Physics(int threads = -1);   // (-1: as many as suit the machine, at most 4)
    ~Physics();
    Physics(const Physics&) = delete;
    Physics& operator=(const Physics&) = delete;

    // the level: its solid triangles (9 floats each, Spatia's axes); none: the flat world's floor at y = 0. Its
    // water. Everything else stays (props, players)
    void setLevel(const std::vector<float>& tris, const std::vector<ModelWater>& water);
    // its moving parts: each by its number, its triangles in its own frame, and where it is (column-major 4 x 4)
    void addPart(int part, const std::vector<float>& tris, const float m[16]);
    void movePart(int part, const float m[16], double now);
    void clearParts();

    // a model's shape, by its hash (its solid triangles; built once, kept while the host runs)
    bool hasShape(const std::string& hash) const;
    void addShape(const std::string& hash, const Model& m);

    // a prop as it is now. In the world if it has gravity or collides (else taken out); held: moved by the hand
    struct PropBody {
        Transform xf;
        float mass = 1, friction = 0.5f, bounce = 0.2f;
        bool gravity = false, collide = false;
        uint32_t holder = 0;
    };
    void setProp(uint32_t id, const std::string& hash, const PropBody& b, V3 vel = {}, V3 spin = {});
    void removeProp(uint32_t id);
    // a held one, where the hand has it now: it goes there over the time the hand took (so what it meets is hit as
    // hard as it was swung)
    void holdAt(uint32_t id, const Transform& xf, double now);
    // let go by a player: their body and hands pass through it for a moment (a throw isn't stopped by the hand)
    void thrownBy(uint32_t id, uint32_t peer, double now);

    // a player's body (a capsule from their feet to the top of their head) and hands, where their pose has them
    void setPlayer(uint32_t peer, const Pose& pose, double now);
    void removePlayer(uint32_t peer);

    // dt since the last call: as many fixed steps (1/60 s) as it holds, at most 6 (a host that falls behind slows
    // the world down rather than leaping)
    void step(double dt, double now);
    static constexpr double STEP = 1.0 / 60;

    // what moved since asked: each prop's place, speed and spin, and whether it has come to rest
    struct Moved {
        uint32_t id = 0;
        Transform xf;
        V3 vel, spin;
        bool resting = false;
    };
    void takeMoved(std::vector<Moved>& out);
    bool inWorld(uint32_t prop) const;
    size_t bodies() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

} // namespace spatia
