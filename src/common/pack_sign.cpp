#include "common/pack_sign.hpp"
#include "common/model.hpp"
#include "common/store.hpp"
#include <nlohmann/json.hpp>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace spatia {

namespace {
bool unhex(const std::string& hex, uint8_t* out, size_t n) {
    if (hex.size() != n * 2) return false;
    for (size_t i = 0; i < n; ++i) {
        unsigned v = 0;
        if (std::sscanf(hex.c_str() + i * 2, "%2x", &v) != 1) return false;
        out[i] = uint8_t(v);
    }
    return true;
}
std::string nowUtc() {
    const std::time_t t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}
} // namespace

std::string PackSignature::text() const {
    switch (state) {
    case Valid: return "signed by " + signer + " (" + uuid + ", " + date + ")";
    case Broken: return "signature broken: " + why;
    default: return "not signed";
    }
}

std::vector<uint8_t> signedMessage(const Files& files, const std::string& signer, const std::string& date, const std::string& keyHex) {
    std::string m = "Spatia package signature 1\nsigner " + signer + "\ndate " + date + "\nkey " + keyHex + "\n";
    for (const auto& [name, bytes] : files)   // (a map: by name)
        if (name != SIGNATURE_FILE) m += name + "\n" + sha256Hex(bytes) + "\n";
    return {m.begin(), m.end()};
}

void signPackage(Files& files, const Identity& id, const std::string& signer) {
    unsign(files);
    const std::string date = nowUtc(), key = toHex(id.publicKey().data(), id.publicKey().size());
    const Signature sig = id.sign(signedMessage(files, signer, date, key));
    const json j = {{"format", "Spatia package signature"}, {"version", 1},        {"signer", signer},
                    {"uuid", uuidFromKey(id.publicKey())},  {"key", key},          {"date", date},
                    {"signature", toHex(sig.data(), sig.size())}};
    const std::string s = j.dump(2);
    files[SIGNATURE_FILE] = std::vector<uint8_t>(s.begin(), s.end());
}

void unsign(Files& files) { files.erase(SIGNATURE_FILE); }

PackSignature verifyPackage(const Files& files) {
    PackSignature r;
    auto it = files.find(SIGNATURE_FILE);
    if (it == files.end()) return r;
    r.state = PackSignature::Broken;
    const json j = json::parse(it->second.begin(), it->second.end(), nullptr, false);
    auto str = [&](const char* k) { return j.is_object() && j.contains(k) && j.at(k).is_string() ? j.at(k).get<std::string>() : std::string(); };
    if (!j.is_object() || str("format") != "Spatia package signature") return r.why = "signature.json isn't a Spatia package signature", r;
    r.signer = str("signer").substr(0, 64), r.uuid = str("uuid"), r.date = str("date").substr(0, 32), r.key = str("key");
    PublicKey pub{};
    Signature sig{};
    if (!unhex(r.key, pub.data(), pub.size()) || !unhex(str("signature"), sig.data(), sig.size())) return r.why = "its key or signature is unreadable", r;
    if (r.uuid != uuidFromKey(pub)) return r.why = "its uuid isn't its key's", r;
    if (!verifySignature(pub, signedMessage(files, r.signer, r.date, r.key), sig))
        return r.why = "the package was changed after " + (r.signer.empty() ? std::string("its maker") : r.signer) + " signed it", r;
    r.state = PackSignature::Valid;
    return r;
}

bool signWithCharacter(Files& files, const std::string& characterFile, std::string& error, PackSignature* out) {
    std::vector<uint8_t> bytes, pem, avatar;
    if (!readFileBytes(characterFile, bytes, 300u << 20)) return error = "can't read " + characterFile, false;
    Character c;
    if (!characters::read(bytes, c, pem, avatar, error)) return false;
    // the key read through a file of its own (as Identity reads one), gone again at once
    const std::string dir = cacheDir() + "/signing";
    ensureDir(dir);
    const std::string kp = dir + "/" + toHex(randomBytes(8).data(), 8) + ".key";
    std::error_code ec;
    bool ok = writeFileBytes(kp, pem);
    fs::permissions(kp, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
    Identity id;
    ok = ok && id.loadOrCreate(kp, error);
    fs::remove(kp, ec);
    if (!ok) return error.empty() ? (error = "can't read the character's key", false) : false;
    signPackage(files, id, c.name);
    if (out) *out = verifyPackage(files);
    return true;
}

} // namespace spatia
