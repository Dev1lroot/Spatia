#pragma once
// An avatar shown to players who don't get its model (docs/protocol.md, "Streamed avatars"). Its owner's game poses it
// and sends only what is to be seen, either
//   * pictures: the avatar as drawn from where that viewer's eyes are. No geometry leaves; or
//   * its moving surface: only the faces that player can see from where they are (and a little round the edges, for when
//     they or it move before the next ones come), and where each point of those is, many times a second. What is hidden
//     (the body under clothes, the mouth's inside, the far side) isn't sent, nor bones, weights, blend shapes, scripts
//     or names. A few times a minute and whenever what they see changes the faces are sent anew, every point under
//     another number in another order, so what came before can't simply be joined to what comes after.
// What is packed here is sealed for its viewers before it is sent (common/avatar_seal), and read here as anything another
// player sends: never trusted.
#include "common/model.hpp"
#include "engine/image.hpp"
#include "engine/math.hpp"
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace spatia::stream {

enum Kind : uint8_t { PICTURE = 1, LOOK = 2, PATCH = 3, FRAME = 4 };
Kind kindOf(const std::vector<uint8_t>& packet);   // (0: none of them)

// ---- pictures ----
struct Picture {
    double at = 0;             // when it was drawn (its owner's clock, seconds)
    vec3 middle, eye;          // the avatar's middle, and where it was seen from
    float half = 1;            // half the side of the square it fills, standing at the middle, facing the eye (metres)
    Image img;                 // n x n, bottom row first; alpha 0 where the avatar isn't
};
constexpr int MAX_PICTURE = 512;
std::vector<uint8_t> packPicture(Picture& p, int quality);   // (the colours beyond its edge are changed: they would bleed into it)
bool readPicture(const std::vector<uint8_t>& packet, Picture& p);

// ---- the moving surface ----
constexpr size_t LOOK_PIECE = 100 * 1024;
constexpr size_t MAX_LOOK = 32u << 20;
constexpr size_t MAX_POINTS = 200'000, MAX_TRIANGLES = 400'000;

// where the avatar stands: its points are sent from there, so that it goes on moving smoothly with its player's pose
struct Stand {
    vec3 pos;
    float yaw = 0;
};
mat4 standMat(const Stand& s);

// The owner's side: the avatar as worn now.
class Surface {
public:
    uint32_t id = 0;
    std::vector<uint8_t> look;    // its materials (colours, pictures made smaller): what each viewer gets once, in pieces
    size_t points() const { return src_.size(); }
    size_t triangles() const { return tris_.size(); }
    // parts, textures, hues: as DrawState's (null: all, its own, none)
    bool make(std::shared_ptr<const Model> m, uint32_t id, const std::vector<uint8_t>* parts, const std::vector<int>* textures, const std::vector<float>* hues,
              std::string& error);
    std::vector<uint8_t> piece(size_t offset) const;   // (LOOK_PIECE of the look from there: a packet)
    // where its points are, in the world
    std::vector<vec3> pose(const std::vector<mat4>& bones, const std::vector<float>& morphs, const mat4& root) const;
    // which triangles show from any of these eyes (1), by drawing it small from each
    std::vector<uint8_t> seen(const std::vector<vec3>& pts, const std::vector<vec3>& eyes) const;
    // what is seen from this eye, and from a little round it (`turn` radians, about the avatar)
    std::vector<uint8_t> seenRound(const std::vector<vec3>& pts, vec3 eye, float turn, bool sidesOnly = false) const;   // (sidesOnly: quicker)

    // one viewer: what they were given
    struct Viewer {
        uint32_t patch = 0;                  // (its number: random)
        std::vector<uint8_t> given;          // by triangle
        std::vector<uint32_t> order;         // their point k is our point order[k]
        std::vector<std::array<int32_t, 3>> was;   // where they have each, in steps
        float step = 0.0005f;
        uint32_t seq = 0;
    };
    // the faces `show` says, in a new order under new numbers: a packet. Its next frame is whole
    std::vector<uint8_t> patch(const std::vector<uint8_t>& show, Viewer& v, float step) const;
    // where the points of the viewer's faces are now: a packet (what moved since the last; whole: all anew)
    std::vector<uint8_t> frame(const std::vector<vec3>& pts, const Stand& stand, double at, Viewer& v, bool whole) const;

private:
    std::shared_ptr<const Model> m_;
    std::vector<std::pair<uint32_t, uint32_t>> src_;    // each point: a batch of the model's, a vertex of it
    struct Tri {
        uint32_t p[3];
        float uv[3][2];
        uint32_t material;
        bool turned;                                    // (its corners run the other way round than its normals say)
    };
    std::vector<Tri> tris_;
    std::vector<uint8_t> clear_;                        // by material: what is behind it may show
    std::vector<uint32_t> nextAt_, next_;               // by point: the triangles on it
};

// The viewer's side.
struct Skin {
    uint32_t lookId = 0, patchId = 0;
    std::vector<ModelMaterial> materials;
    std::vector<float> hues;                            // by material
    Model model;                                        // (the patch: its batches' vertices moved by each frame; its materials empty of pictures)
    std::vector<std::vector<uint32_t>> pointOf;         // by batch, by vertex: its point
    size_t points = 0;
    Stand stand;
    bool readLook(const std::vector<uint8_t>& bytes, uint32_t id);
    bool readPatch(const std::vector<uint8_t>& packet);
    // moved; Lost: a frame before it is missing (or its patch): ask for all anew
    enum Got { Broken, Lost, Moved };
    Got pose(const std::vector<uint8_t>& frame, double& at);

private:
    std::vector<std::array<int32_t, 3>> was_;
    uint32_t seq_ = 0;
    bool whole_ = false;                                // (a whole frame has come for this patch)
};
struct Piece {
    uint32_t id = 0, total = 0, offset = 0;
    std::vector<uint8_t> data;
};
bool readPiece(const std::vector<uint8_t>& packet, Piece& p);

} // namespace spatia::stream
