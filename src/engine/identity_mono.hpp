#pragma once
// Ed25519 identities without OpenSSL (the Windows build): Monocypher for the keys and signatures, a small SHA-256
// for the UUIDs, the system's random generator. The key file is the same PKCS#8 PEM OpenSSL writes, so one
// identity.pem works on every build, and the same key signs (and gets the same UUID) everywhere.
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace spatia::mono {

struct Key {
    std::array<uint8_t, 32> seed{};     // what the file keeps
    std::array<uint8_t, 64> secret{};   // Monocypher's expanded secret key
    std::array<uint8_t, 32> pub{};
};

void fromSeed(Key& k);                 // fills secret and pub from seed
bool generate(Key& k);
bool readPem(const std::string& path, Key& k);    // a PKCS#8 Ed25519 private key (as OpenSSL writes it)
bool writePem(const std::string& path, const Key& k);
std::array<uint8_t, 64> sign(const Key& k, const uint8_t* msg, size_t n);
bool verify(const uint8_t pub[32], const uint8_t* msg, size_t n, const uint8_t sig[64]);
void sha256(const uint8_t* data, size_t n, uint8_t out[32]);
bool randomBytes(uint8_t* out, size_t n);

} // namespace spatia::mono
