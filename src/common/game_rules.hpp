#pragma once
// Game rules a world is made for (world.json "rules"): what its game needs on or off, how tall players may be, how many
// may come. They are only what the world asks: whoever hosts it is shown them, and takes them, corrects them or keeps
// their own. What the host had set before is kept aside, and comes back with the next world.
#include <nlohmann/json.hpp>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace spatia {

struct HostConfig;

struct GameRule {
    const char* key;       // in world.json
    const char* label;     // as the host reads it
    const char* about;
    bool number;
    double lo, hi;         // (a number's)
};
const std::vector<GameRule>& gameRules();

struct GameRules {
    std::map<std::string, double> set;   // (by key; on or off: 1 or 0; what the world doesn't say isn't here)
    std::string note;                    // what it is for, in the author's words
    bool empty() const { return set.empty() && note.empty(); }
    bool operator==(const GameRules&) const = default;
    nlohmann::json toJson() const;
};
// world.json's "rules"; errors: what is wrong in it (what is wrong is left out)
GameRules readGameRules(const nlohmann::json& rules, std::vector<std::string>& errors);
GameRules worldRules(const std::string& worldPath);   // (a .world's file; none: empty)
GameRules worldRules(const std::vector<uint8_t>& package);

double ruleValue(const HostConfig& c, const std::string& key);
// The world's rules as the host has confirmed them put in its settings; what a world before it had put there is taken
// back first (rules empty: only that). asked: the world's own, as it asks them (so the host isn't asked again)
void applyGameRules(HostConfig& c, const GameRules& confirmed, const GameRules& asked);

} // namespace spatia
