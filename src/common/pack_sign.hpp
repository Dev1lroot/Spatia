#pragma once
// Signed packages: an .avatar, .prop or .world says who made it, with the key of one of its maker's characters (the
// same Ed25519 key a character joins hosts with: store.hpp). The signature is a file in the zip, signature.json:
//   { "format": "Spatia package signature", "version": 1, "signer": "Davy", "uuid": "...", "key": "<64 hex>",
//     "date": "2026-11-30T12:00:00Z", "signature": "<128 hex>" }
// signed over signedMessage(): its signer, date and key, then every other file's name and SHA-256, by name. So a file
// changed, added or taken out after signing, or another name or key put on it, breaks it. Signing proves who made
// this exact package (the same uuid as their character's, everywhere), not that it is safe: every package is still
// checked (pack_check) and the host still decides.
#include "common/archive.hpp"
#include "engine/identity.hpp"
#include <string>
#include <vector>

namespace spatia {

inline constexpr const char* SIGNATURE_FILE = "signature.json";

struct PackSignature {
    enum State { None, Valid, Broken } state = None;
    std::string signer, uuid, date, key;   // (as the signature says them; trust them only when Valid)
    std::string why;                       // Broken: what is wrong
    std::string text() const;              // "signed by X (uuid)", "not signed", "signature broken: ..."
};

// the bytes signed: what the signature names, and every file but the signature by name with its SHA-256
std::vector<uint8_t> signedMessage(const Files& files, const std::string& signer, const std::string& date, const std::string& keyHex);
// signs (any signature there replaced) as `signer`
void signPackage(Files& files, const Identity& id, const std::string& signer);
PackSignature verifyPackage(const Files& files);
void unsign(Files& files);
// signs with a .character file's key (its seal checked first); out: who signed
bool signWithCharacter(Files& files, const std::string& characterFile, std::string& error, PackSignature* out = nullptr);

} // namespace spatia
