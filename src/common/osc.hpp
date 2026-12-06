#pragma once
// Spatia OSC (docs/osc.md): body trackers on the player's own computer or home network (CustomBodyTracking's
// client, SlimeVR-like setups, a script) turning their avatar's bones. Open Sound Control 1.0 over UDP, the way
// VRChat takes trackers, but by bone: any bone of the avatar (a tail, the ears, the feet), not eight trackers.
//
//   /spatia/body/bone   ,sffff   bone name (the avatar's own, or humanoid: Hips, LeftUpperLeg ...), then its turn
//                                from the T-pose (x y z w), in the body's frame: x right, y up, z back (it faces -z)
//   /spatia/body/bone/<name> ,ffff   (the same, the name in the address)
//   /spatia/body/hips   ,f       how high the hips are, of their height standing (1 standing, 0.5 sitting on a
//                                chair ...): used on the desktop, where no headset says how low the body is
//   /spatia/body/clear           every bone back to the game's own posing
//   /spatia/avatar/query         the sender asks which avatar is worn: answered (at most once a second) to the address
//                                and port it came from with oscAvatarReply, so it can bind its trackers to that
//                                avatar's own bones
//
// A bone not heard of for a second goes back to the game's posing. Off unless the player turns it on (Settings > OSC);
// it listens on this computer only (127.0.0.1), or on the local network and then hears only private addresses.
#include "common/types.hpp"
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace spatia {

struct OscArg {
    char type = 0;      // 'f' 'i' 's' 'T' 'F'
    float f = 0;
    int32_t i = 0;
    std::string s;
    float number() const { return type == 'i' ? float(i) : type == 'T' ? 1.0f : f; }
};
struct OscMessage {
    std::string address;
    std::vector<OscArg> args;
    uint32_t fromIp = 0;     // who sent it, network byte order (OscReceiver::poll's; 0: not heard)
    uint16_t fromPort = 0;
};

// one packet (a message, or a bundle of them, nested at most 8 deep) into its messages; false: not OSC as wanted
bool parseOsc(const uint8_t* data, size_t n, std::vector<OscMessage>& out);
// (made by the tests, and by whoever sends: an address and floats / one string first)
std::vector<uint8_t> oscMessage(const std::string& address, const std::string& firstString, const std::vector<float>& floats);

// The answer to /spatia/avatar/query, one bundle:
//   /spatia/avatar ,sifff               the avatar's name, its bones (n), its eyes at rest (x y z)
//   /spatia/avatar/bone ,sssffffff      n times: its name, its parent's ("": a root), its humanoid name ("": none),
//                                       its head and tail (x y z each) in the T-pose the body trackers turn it from
// in the model's frame (x right, y up, z back, metres). At most MAX_REPLY_BONES bones, names cut to 48 bytes: the
// bundle stays within one UDP datagram.
struct OscAvatarBone {
    std::string name, parent, humanoid;
    V3 head, tail;
};
constexpr size_t MAX_REPLY_BONES = 256;
std::vector<uint8_t> oscAvatarReply(const std::string& avatar, V3 eyes, const std::vector<OscAvatarBone>& bones);

// what the body trackers say now: each bone's turn by its name, and the hips' height
struct BodyTracking {
    struct Bone {
        Quat rot;
        double at = 0;  // when it was heard
    };
    std::map<std::string, Bone> bones;
    float hips = -1;    // (-1: not said)
    double hipsAt = 0;
    static constexpr double STALE = 1.0;   // seconds unheard before a bone goes back to the game's posing
    // a message heard at now: true if it was one of ours
    bool apply(const OscMessage& m, double now);
    void dropStale(double now);
    bool empty() const { return bones.empty() && hips < 0; }
};

class OscReceiver {
public:
    ~OscReceiver();
    // lan: on every address of this computer (private senders only), else 127.0.0.1 alone; port 0: any free one
    bool start(uint16_t port, bool lan, std::string& error);
    void stop();
    bool running() const { return fd_ >= 0; }
    uint16_t port() const { return port_; }
    // every message waiting (call each frame); at most a few hundred packets a frame
    std::vector<OscMessage> poll();
    // a packet back to a sender (ip and port as poll gives them); false if it can't go
    bool send(uint32_t ip, uint16_t port, const std::vector<uint8_t>& packet);
    uint64_t packets() const { return packets_; }

private:
    int fd_ = -1;
    uint16_t port_ = 0;
    bool lan_ = false;
    uint64_t packets_ = 0;
};

} // namespace spatia
