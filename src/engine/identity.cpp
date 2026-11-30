#include "engine/identity.hpp"
#include "engine/identity_mono.hpp"
#include <cstdio>
#include <filesystem>
#ifndef SPATIA_MONOCYPHER
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <sys/stat.h>
#endif

namespace fs = std::filesystem;

namespace spatia {

#ifdef SPATIA_MONOCYPHER
// ---- Monocypher (the Windows build): see identity_mono.cpp ----
Identity::Identity() = default;
Identity::~Identity() { delete static_cast<mono::Key*>(key_); }

bool Identity::generate() {
    auto* k = new mono::Key;
    if (!mono::generate(*k)) {
        delete k;
        return false;
    }
    delete static_cast<mono::Key*>(key_);
    key_ = k;
    std::copy(k->pub.begin(), k->pub.end(), pub_.begin());
    return true;
}

bool Identity::loadOrCreate(const std::string& path, std::string& error) {
    if (fs::exists(path)) {
        auto* k = new mono::Key;
        if (!mono::readPem(path, *k)) {
            delete k;
            error = "identity key " + path + " is unreadable";
            return false;
        }
        delete static_cast<mono::Key*>(key_);
        key_ = k;
        std::copy(k->pub.begin(), k->pub.end(), pub_.begin());
        return true;
    }
    if (!generate()) {
        error = "could not generate an Ed25519 key";
        return false;
    }
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    if (!mono::writePem(path, *static_cast<mono::Key*>(key_))) {
        error = "could not write " + path;
        return false;
    }
    return true;
}

Signature Identity::sign(const std::vector<uint8_t>& message) const {
    Signature sig{};
    if (key_) sig = mono::sign(*static_cast<const mono::Key*>(key_), message.data(), message.size());
    return sig;
}

bool verifySignature(const PublicKey& pub, const std::vector<uint8_t>& message, const Signature& sig) {
    return mono::verify(pub.data(), message.data(), message.size(), sig.data());
}

std::vector<uint8_t> randomBytes(size_t n) {
    std::vector<uint8_t> b(n);
    mono::randomBytes(b.data(), n);
    return b;
}

void sha256(const uint8_t* d, size_t n, uint8_t out[32]) { mono::sha256(d, n, out); }

#else
// ---- OpenSSL ----

Identity::Identity() = default;
Identity::~Identity() {
    if (key_) EVP_PKEY_free(static_cast<EVP_PKEY*>(key_));
}

static bool rawPublic(EVP_PKEY* k, PublicKey& out) {
    size_t len = out.size();
    return EVP_PKEY_get_raw_public_key(k, out.data(), &len) == 1 && len == out.size();
}

bool Identity::generate() {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
    EVP_PKEY* k = nullptr;
    bool ok = ctx && EVP_PKEY_keygen_init(ctx) == 1 && EVP_PKEY_keygen(ctx, &k) == 1;
    EVP_PKEY_CTX_free(ctx);
    if (!ok) return false;
    if (key_) EVP_PKEY_free(static_cast<EVP_PKEY*>(key_));
    key_ = k;
    return rawPublic(k, pub_);
}

bool Identity::loadOrCreate(const std::string& path, std::string& error) {
    if (FILE* f = std::fopen(path.c_str(), "rb")) {
        EVP_PKEY* k = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
        std::fclose(f);
        if (!k || EVP_PKEY_id(k) != EVP_PKEY_ED25519) {
            if (k) EVP_PKEY_free(k);
            error = "identity key " + path + " is unreadable";
            return false;
        }
        if (key_) EVP_PKEY_free(static_cast<EVP_PKEY*>(key_));   // (another player's, switching)
        key_ = k;
        return rawPublic(k, pub_);
    }
    if (!generate()) {
        error = "could not generate an Ed25519 key";
        return false;
    }
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    mode_t old = umask(077);   // private key: owner only
    FILE* f = std::fopen(path.c_str(), "wb");
    umask(old);
    if (!f || PEM_write_PrivateKey(f, static_cast<EVP_PKEY*>(key_), nullptr, nullptr, 0, nullptr, nullptr) != 1) {
        if (f) std::fclose(f);
        error = "could not write " + path;
        return false;
    }
    std::fclose(f);
    chmod(path.c_str(), 0600);
    return true;
}

Signature Identity::sign(const std::vector<uint8_t>& message) const {
    Signature sig{};
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    size_t len = sig.size();
    if (ctx && EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, static_cast<EVP_PKEY*>(key_)) == 1)
        EVP_DigestSign(ctx, sig.data(), &len, message.data(), message.size());
    EVP_MD_CTX_free(ctx);
    return sig;
}

bool verifySignature(const PublicKey& pub, const std::vector<uint8_t>& message, const Signature& sig) {
    EVP_PKEY* k = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, pub.data(), pub.size());
    if (!k) return false;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    bool ok = ctx && EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, k) == 1 &&
              EVP_DigestVerify(ctx, sig.data(), sig.size(), message.data(), message.size()) == 1;
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(k);
    return ok;
}

std::vector<uint8_t> randomBytes(size_t n) {
    std::vector<uint8_t> b(n);
    RAND_bytes(b.data(), int(n));
    return b;
}

void sha256(const uint8_t* d, size_t n, uint8_t out[32]) {
    unsigned len = 0;
    EVP_Digest(d, n, out, &len, EVP_sha256(), nullptr);
}
#endif

std::string toHex(const uint8_t* data, size_t n) {
    static const char* hex = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) s += hex[data[i] >> 4], s += hex[data[i] & 15];
    return s;
}

std::string uuidFromKey(const PublicKey& pub) {
    uint8_t h[32];
    sha256(pub.data(), pub.size(), h);
    h[6] = uint8_t((h[6] & 0x0F) | 0x50);   // version 5 style (name-based, SHA)
    h[8] = uint8_t((h[8] & 0x3F) | 0x80);   // RFC 4122 variant
    std::string x = toHex(h, 16);
    return x.substr(0, 8) + "-" + x.substr(8, 4) + "-" + x.substr(12, 4) + "-" + x.substr(16, 4) + "-" + x.substr(20, 12);
}

std::vector<uint8_t> authMessage(const std::string& serverId, const std::vector<uint8_t>& nonce, const std::string& name,
                                 const PublicKey& pub) {
    const std::string tag = "Spatia join v1";
    std::vector<uint8_t> m(tag.begin(), tag.end());
    auto add = [&m](const uint8_t* d, size_t n) {
        uint32_t len = uint32_t(n);
        m.insert(m.end(), reinterpret_cast<uint8_t*>(&len), reinterpret_cast<uint8_t*>(&len) + 4);
        m.insert(m.end(), d, d + n);
    };
    add(reinterpret_cast<const uint8_t*>(serverId.data()), serverId.size());
    add(nonce.data(), nonce.size());
    add(reinterpret_cast<const uint8_t*>(name.data()), name.size());
    add(pub.data(), pub.size());
    return m;
}

std::string sha256Hex(const std::vector<uint8_t>& data) {
    uint8_t h[32];
    sha256(data.data(), data.size(), h);
    return toHex(h, 32);
}

std::array<uint8_t, 32> passwordProof(const std::vector<uint8_t>& nonce, const std::string& password) {
    const std::string tag = "Spatia password v1";
    std::vector<uint8_t> m(tag.begin(), tag.end());
    m.insert(m.end(), nonce.begin(), nonce.end());
    m.insert(m.end(), password.begin(), password.end());
    std::array<uint8_t, 32> out{};
    sha256(m.data(), m.size(), out.data());
    return out;
}

} // namespace spatia
