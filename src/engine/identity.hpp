#pragma once
// Player identity without a central login service.
//
// Every client owns an Ed25519 key pair (created on first run, private key
// never leaves the machine). To join, the server sends a fresh random nonce
// and its own server id; the client signs both together with its name and
// public key. The server verifies the signature and derives the player's UUID
// from the public key, so:
//   * the same nickname from a different key can't take over someone's player,
//   * a signature can't be replayed on another server (different server id) or
//     later on the same one (different nonce), and the private key is never sent.
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace spatia {

using PublicKey = std::array<uint8_t, 32>;
using Signature = std::array<uint8_t, 64>;

class Identity {
public:
    Identity();
    ~Identity();
    Identity(const Identity&) = delete;
    Identity& operator=(const Identity&) = delete;

    // Loads the key from `path`, or creates it (file mode 0600). false + error on failure.
    bool loadOrCreate(const std::string& path, std::string& error);
    bool generate();   // fresh in-memory key (tests)
    const PublicKey& publicKey() const { return pub_; }
    Signature sign(const std::vector<uint8_t>& message) const;

private:
    void* key_ = nullptr;   // EVP_PKEY*
    PublicKey pub_{};
};

bool verifySignature(const PublicKey& pub, const std::vector<uint8_t>& message, const Signature& sig);
std::vector<uint8_t> randomBytes(size_t n);
std::string uuidFromKey(const PublicKey& pub);   // stable per key, formatted like a UUID
std::string toHex(const uint8_t* data, size_t n);
void sha256(const uint8_t* data, size_t n, uint8_t out[32]);
std::string sha256Hex(const std::vector<uint8_t>& data);   // (an asset's name: the hash of its bytes)
// What proves a password without sending it: SHA-256 over a tag, the host's nonce and the password.
std::array<uint8_t, 32> passwordProof(const std::vector<uint8_t>& nonce, const std::string& password);

// The exact bytes a client signs to join a server.
std::vector<uint8_t> authMessage(const std::string& serverId, const std::vector<uint8_t>& nonce, const std::string& name,
                                 const PublicKey& pub);

} // namespace spatia
