#include "engine/identity_mono.hpp"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
extern "C" {
#include "monocypher-ed25519.h"
#include "monocypher.h"
}
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#endif

namespace spatia::mono {

// PKCS#8 for an Ed25519 key: SEQUENCE { INTEGER 0, SEQUENCE { OID 1.3.101.112 }, OCTET STRING { OCTET STRING seed } }
static const uint8_t PKCS8_PREFIX[16] = {0x30, 0x2e, 0x02, 0x01, 0x00, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x70, 0x04, 0x22, 0x04, 0x20};

void fromSeed(Key& k) {
    uint8_t seed[32];
    std::memcpy(seed, k.seed.data(), 32);   // (Monocypher wipes the seed it is given)
    crypto_ed25519_key_pair(k.secret.data(), k.pub.data(), seed);
}

bool generate(Key& k) {
    if (!randomBytes(k.seed.data(), k.seed.size())) return false;
    fromSeed(k);
    return true;
}

static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static std::string base64(const uint8_t* d, size_t n) {
    std::string out;
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t v = uint32_t(d[i]) << 16 | (i + 1 < n ? uint32_t(d[i + 1]) << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        out += B64[v >> 18 & 63], out += B64[v >> 12 & 63];
        out += i + 1 < n ? B64[v >> 6 & 63] : '=';
        out += i + 2 < n ? B64[v & 63] : '=';
    }
    return out;
}

static std::vector<uint8_t> unbase64(const std::string& s) {
    std::vector<uint8_t> out;
    uint32_t v = 0;
    int bits = 0;
    for (char c : s) {
        const char* p = std::strchr(B64, c);
        if (!p || !c) continue;   // (line breaks, padding)
        v = v << 6 | uint32_t(p - B64), bits += 6;
        if (bits >= 8) bits -= 8, out.push_back(uint8_t(v >> bits & 0xff));
    }
    return out;
}

bool readPem(const std::string& path, Key& k) {
    std::ifstream f(path);
    if (!f) return false;
    std::string line, body;
    bool in = false;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line == "-----BEGIN PRIVATE KEY-----") in = true;
        else if (line == "-----END PRIVATE KEY-----") break;
        else if (in) body += line;
    }
    const std::vector<uint8_t> der = unbase64(body);
    // the Ed25519 OID, then the seed inside OCTET STRING { OCTET STRING (32) }
    static const uint8_t oid[5] = {0x06, 0x03, 0x2b, 0x65, 0x70}, inner[4] = {0x04, 0x22, 0x04, 0x20};
    for (size_t i = 0; i + 5 <= der.size(); ++i) {
        if (std::memcmp(der.data() + i, oid, 5) != 0) continue;
        for (size_t j = i + 5; j + 4 + 32 <= der.size(); ++j)
            if (std::memcmp(der.data() + j, inner, 4) == 0) {
                std::memcpy(k.seed.data(), der.data() + j + 4, 32);
                fromSeed(k);
                return true;
            }
    }
    return false;
}

bool writePem(const std::string& path, const Key& k) {
    uint8_t der[48];
    std::memcpy(der, PKCS8_PREFIX, 16);
    std::memcpy(der + 16, k.seed.data(), 32);
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f << "-----BEGIN PRIVATE KEY-----\n" << base64(der, sizeof(der)) << "\n-----END PRIVATE KEY-----\n";
    return bool(f);
}

std::array<uint8_t, 64> sign(const Key& k, const uint8_t* msg, size_t n) {
    std::array<uint8_t, 64> sig{};
    crypto_ed25519_sign(sig.data(), k.secret.data(), msg, n);
    return sig;
}

bool verify(const uint8_t pub[32], const uint8_t* msg, size_t n, const uint8_t sig[64]) {
    return crypto_ed25519_check(sig, pub, msg, n) == 0;
}

bool randomBytes(uint8_t* out, size_t n) {
#ifdef _WIN32
    return BCryptGenRandom(nullptr, out, ULONG(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#else
    FILE* f = std::fopen("/dev/urandom", "rb");
    if (!f) return false;
    const bool ok = std::fread(out, 1, n, f) == n;
    std::fclose(f);
    return ok;
#endif
}

// SHA-256 (FIPS 180-4)
void sha256(const uint8_t* data, size_t n, uint8_t out[32]) {
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
        0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
        0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
        0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
        0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    auto rotr = [](uint32_t x, int r) { return (x >> r) | (x << (32 - r)); };
    std::vector<uint8_t> m(data, data + n);
    m.push_back(0x80);
    while (m.size() % 64 != 56) m.push_back(0);
    const uint64_t bits = uint64_t(n) * 8;
    for (int i = 7; i >= 0; --i) m.push_back(uint8_t(bits >> (i * 8)));
    for (size_t c = 0; c < m.size(); c += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = uint32_t(m[c + i * 4]) << 24 | uint32_t(m[c + i * 4 + 1]) << 16 | uint32_t(m[c + i * 4 + 2]) << 8 | m[c + i * 4 + 3];
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], cc = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25), ch = (e & f) ^ (~e & g);
            const uint32_t t1 = hh + S1 + ch + K[i] + w[i];
            const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22), maj = (a & b) ^ (a & cc) ^ (b & cc);
            const uint32_t t2 = S0 + maj;
            hh = g, g = f, f = e, e = d + t1, d = cc, cc = b, b = a, a = t1 + t2;
        }
        h[0] += a, h[1] += b, h[2] += cc, h[3] += d, h[4] += e, h[5] += f, h[6] += g, h[7] += hh;
    }
    for (int i = 0; i < 8; ++i)
        for (int j = 0; j < 4; ++j) out[i * 4 + j] = uint8_t(h[i] >> (24 - j * 8));
}

} // namespace spatia::mono
