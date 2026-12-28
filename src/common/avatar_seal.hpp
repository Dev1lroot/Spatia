#pragma once
// Protected avatars: a player's avatar sealed (encrypted) before it leaves their computer, so that the host only keeps
// and passes on what it can't read, and its owner says who gets the key (docs/protocol.md, "Protected avatars").
//   * the avatar's bytes: XChaCha20-Poly1305 under a key made anew each time it is offered, bound to its owner's
//     signature (sealed bytes offered by another player don't open as theirs)
//   * the key, to one player: wrapped with X25519 between the two players' box keys. Each makes one a session and signs
//     it with their character's key, so the host can't put its own in place of a player's
// What this can't do: whoever is shown the avatar has its geometry in their computer's memory while they see it.
#include "engine/identity.hpp"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace spatia::seal {

using Key = std::array<uint8_t, 32>;

constexpr size_t OVERHEAD = 8 + 24 + 16;   // the mark, the nonce, the MAC (then as many bytes as the avatar has)
constexpr size_t WRAPPED = 24 + 16 + 32;   // a key wrapped for one player

struct BoxKey {   // a session's key pair, to be sent keys with
    Key secret{};
    PublicKey pub{};
    void make();
    ~BoxKey();
};

Key newKey();
std::vector<uint8_t> close(const std::vector<uint8_t>& avatar, const Key& key, const PublicKey& owner);
bool open(const std::vector<uint8_t>& sealed, const Key& key, const PublicKey& owner, std::vector<uint8_t>& avatar);
bool isSealed(const std::vector<uint8_t>& bytes);   // (its mark: whether it opens, only its key tells)

// what a player signs for their box key (this host's id in it: one host's is not another's)
std::vector<uint8_t> boxMessage(const std::string& serverId, const PublicKey& box);
// the key to the sealed avatar named `hash`, from one box to another
std::vector<uint8_t> wrap(const Key& key, const std::string& hash, const BoxKey& from, const PublicKey& to);
bool unwrap(const std::vector<uint8_t>& wrapped, const std::string& hash, const PublicKey& from, const BoxKey& to, Key& key);

} // namespace spatia::seal
