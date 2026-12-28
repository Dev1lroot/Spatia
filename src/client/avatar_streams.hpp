#pragma once
// Streamed avatars in the game (common/avatar_stream): ours made for those who don't get it, others' shown. What takes
// time and needs no graphics card (skinning, packing, sealing; opening, reading) is done by a thread of its own.
#include "client/avatar.hpp"
#include "client/render.hpp"
#include "client/session.hpp"
#include "common/avatar_stream.hpp"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <set>
#include <thread>

namespace spatia {

class AvatarStreams {
public:
    static constexpr double RATE = 1.0 / 30, FAR_RATE = 1.0 / 10;   // (each viewer's pictures; those far off, fewer)
    static constexpr float FAR_OFF = 8;
    static constexpr int MAX_VIEWERS = 16;    // (pictures: the nearest ones)
    static constexpr int ATLAS = 2048;
    // a viewer's faces: checked this often against what they see now, given anew at the latest after so long; how far
    // round the avatar they may be by then (radians: the least, and seconds of how fast they go round it now): sent too
    static constexpr double CHECK = 0.12, PATCH_LIFE = 4;
    static constexpr float ROUND = 0.12f, ROUND_AHEAD = 0.5f, ROUND_MOST = 0.7f;
    AvatarStreams();
    ~AvatarStreams();
    void attach(Session& s);

    // ours: how it is now (after the frame's shadows are drawn); mode: Settings::avatarProtection
    struct Mine {
        int mode = 0;
        const Avatar* avatar = nullptr;
        std::shared_ptr<const Model> model;          // (as shown, its vertices kept: the surface's)
        const std::vector<mat4>* bones = nullptr;
        DrawState state;
        mat4 root;
        stream::Stand stand;                         // (where it stands: its pose's root)
        int screenHeight = 1080;                     // (viewers' screens taken to be as ours)
    };
    void send(Session& s, Renderer& r, const Mine& me, double now, float time);
    // others': what came put on the graphics card; then drawn where it is (false: nothing recent of theirs)
    void update(Session& s, Renderer& r, double now);
    bool has(uint32_t peer, double now) const;
    // stand: where its player's pose has it now (its surface goes on moving with that between its frames)
    bool draw(uint32_t peer, Renderer& r, double now, const stream::Stand& stand) const;
    void clear();

    // what it costs, for the log (SPATIA_STREAM_LOG)
    struct Cost {
        double drawMs = 0, readMs = 0, bytes = 0;
        int ticks = 0, packets = 0, skipped = 0;
        std::atomic<int> threadUs{0}, patches{0};    // (the thread's work)
        void reset() { drawMs = readMs = bytes = 0, ticks = packets = skipped = 0, threadUs = 0, patches = 0; }
    } cost;

private:
    struct Theirs {
        GLuint tex = 0;
        stream::Picture shown;                       // (its picture on the card)
        bool picture = false;
        std::shared_ptr<GpuModel> look, gpu;         // (its materials' textures; its faces now)
        std::vector<float> hues;
        stream::Stand stand;
        std::unique_ptr<Model> next;                 // (faces come, their first frame not yet)
        double heardAt = -10, askedAt = -10;
    };
    std::map<uint32_t, Theirs> theirs_;
    // what the reading thread knows of each player's surface
    struct Reading {
        uint32_t id = 0;
        std::vector<uint8_t> bytes;                  // (its look, coming)
        std::unique_ptr<stream::Skin> skin;
    };
    struct In {
        uint32_t from;
        seal::Key key;
        PublicKey owner;
        Policy policy;
        std::vector<uint8_t> sealed;
    };
    struct Out {                                     // what was read: a picture; or of a surface: its look once, its faces now and then, their vertices
        uint32_t from = 0;
        bool ask = false;
        std::unique_ptr<stream::Picture> picture;
        std::unique_ptr<Model> look, patch;
        std::vector<float> hues;
        stream::Stand stand;
        std::vector<std::vector<ModelVertex>> verts;
    };
    struct Ready {
        std::vector<uint32_t> to;
        std::vector<uint8_t> sealed;
        bool whole = false;
    };
    std::thread sender_, reader_;
    std::mutex m_;
    std::condition_variable cv_;
    bool quit_ = false;
    std::deque<std::function<std::vector<Ready>()>> jobs_;
    std::deque<Ready> ready_;
    std::deque<In> in_;
    std::deque<Out> out_;
    std::map<uint32_t, Reading> reading_;            // (the reading thread's; cleared under m_ by forget_)
    std::set<uint32_t> forget_;
    bool forgetAll_ = false;
    void job(std::function<std::vector<Ready>()> f);

    // ours
    std::shared_ptr<stream::Surface> surface_;
    std::shared_ptr<const Model> surfaceOf_;
    std::vector<uint8_t> wornParts_;
    std::vector<int> wornTextures_;
    std::vector<float> wornHues_;
    std::string surfaceFor_;                         // (the avatar as offered: another offer, another surface)
    struct To {                                      // a viewer of it: the thread's own
        stream::Surface::Viewer v;
        size_t looked = 0;                           // (pieces of the look sent)
        double patchAt = -10, checkedAt = -10, wholeAt = -10, wayAt = -10, askedAt = -10;
        vec3 way;                                    // (which way they are, as the avatar stands)
        float turning = 0;                           // (how fast that turns, radians a second)
    };
    using Tos = std::map<uint32_t, To>;
    std::shared_ptr<Tos> tos_;
    std::map<uint32_t, double> frameAt_;
    std::map<uint32_t, std::pair<vec3, double>> eyeWas_;
    std::map<uint32_t, vec3> eyeVel_;
    std::set<uint32_t> asks_;
    double sentAt_ = -10;
    std::map<uint32_t, double> pictureAt_;
    GLuint fbo_ = 0, tex_ = 0, depth_ = 0;
    struct Cell { uint32_t to; int x, y, n; stream::Picture p; };
    std::vector<Cell> drawn_;                        // (in the atlas, to be read the frame after)
    int drawnH_ = 0;
    void sendPictures(Session& s, Renderer& r, const Mine& me, const std::vector<uint32_t>& to, double now, float time);
    void sendSurface(Session& s, const Mine& me, const std::vector<uint32_t>& to, double now);
};

} // namespace spatia
