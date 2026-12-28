#include "common/avatar_seal.hpp"
#include <algorithm>
#include <cstring>
#include <stdexcept>
extern "C" {
#include "monocypher.h"
}

namespace spatia::seal {

namespace {
const uint8_t MARK[8] = {'S', 'P', 'S', 'E', 'A', 'L', '1', '\n'};

void random(uint8_t* out, size_t n) {
    const std::vector<uint8_t> b = randomBytes(n);
    if (b.size() != n) throw std::runtime_error("no random numbers");   // (never a key that can be guessed)
    std::memcpy(out, b.data(), n);
}

// the key two boxes share for one way between them; false: no secret came of it (a bad public key)
bool shared(const Key& secret, const PublicKey& theirs, const PublicKey& from, const PublicKey& to, uint8_t out[32]) {
    uint8_t s[32], any = 0;
    crypto_x25519(s, secret.data(), theirs.data());
    for (uint8_t b : s) any |= b;
    static const char tag[] = "Spatia avatar key v1";
    crypto_blake2b_ctx c;
    crypto_blake2b_init(&c, 32);
    crypto_blake2b_update(&c, reinterpret_cast<const uint8_t*>(tag), sizeof tag);
    crypto_blake2b_update(&c, s, sizeof s);
    crypto_blake2b_update(&c, from.data(), from.size());
    crypto_blake2b_update(&c, to.data(), to.size());
    crypto_blake2b_final(&c, out);
    crypto_wipe(s, sizeof s);
    return any != 0;
}
} // namespace

void BoxKey::make() {
    random(secret.data(), secret.size());
    crypto_x25519_public_key(pub.data(), secret.data());
}
BoxKey::~BoxKey() { crypto_wipe(secret.data(), secret.size()); }

Key newKey() {
    Key k;
    random(k.data(), k.size());
    return k;
}

std::vector<uint8_t> close(const std::vector<uint8_t>& avatar, const Key& key, const PublicKey& owner) {
    std::vector<uint8_t> out(OVERHEAD + avatar.size());
    std::memcpy(out.data(), MARK, 8);
    random(out.data() + 8, 24);
    crypto_aead_lock(out.data() + OVERHEAD, out.data() + 32, key.data(), out.data() + 8, owner.data(), owner.size(), avatar.data(), avatar.size());
    return out;
}

bool isSealed(const std::vector<uint8_t>& b) { return b.size() > OVERHEAD && std::memcmp(b.data(), MARK, 8) == 0; }

bool open(const std::vector<uint8_t>& b, const Key& key, const PublicKey& owner, std::vector<uint8_t>& avatar) {
    avatar.clear();
    if (!isSealed(b)) return false;
    avatar.resize(b.size() - OVERHEAD);
    if (crypto_aead_unlock(avatar.data(), b.data() + 32, key.data(), b.data() + 8, owner.data(), owner.size(), b.data() + OVERHEAD, avatar.size()) == 0) return true;
    avatar.clear();
    return false;
}

std::vector<uint8_t> boxMessage(const std::string& serverId, const PublicKey& box) {
    static const std::string tag = "Spatia box v1";
    std::vector<uint8_t> m(tag.begin(), tag.end());
    m.push_back(0);
    m.insert(m.end(), serverId.begin(), serverId.end());
    m.push_back(0);
    m.insert(m.end(), box.begin(), box.end());
    return m;
}

std::vector<uint8_t> wrap(const Key& key, const std::string& hash, const BoxKey& from, const PublicKey& to) {
    uint8_t k[32];
    if (!shared(from.secret, to, from.pub, to, k)) return {};
    std::vector<uint8_t> out(WRAPPED);
    random(out.data(), 24);
    crypto_aead_lock(out.data() + 40, out.data() + 24, k, out.data(), reinterpret_cast<const uint8_t*>(hash.data()), hash.size(), key.data(), key.size());
    crypto_wipe(k, sizeof k);
    return out;
}

bool unwrap(const std::vector<uint8_t>& w, const std::string& hash, const PublicKey& from, const BoxKey& to, Key& key) {
    uint8_t k[32];
    if (w.size() != WRAPPED || !shared(to.secret, from, from, to.pub, k)) return false;
    const bool ok = crypto_aead_unlock(key.data(), w.data() + 24, k, w.data(), reinterpret_cast<const uint8_t*>(hash.data()), hash.size(), w.data() + 40, key.size()) == 0;
    crypto_wipe(k, sizeof k);
    return ok;
}

} // namespace spatia::seal
