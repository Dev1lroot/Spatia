#pragma once
// The models a player has placed (the quick ring's Place > Models): each one's package by its path, how often it was
// placed and when last, the most used first. Kept beside the player's settings (dataDir()/model_history.json); one
// taken out of it (held in the ring: Delete) stays in the library, only forgotten here.
#include <cstdint>
#include <string>
#include <vector>

namespace spatia {

struct ModelUse {
    std::string path;     // the package placed (a .prop in the library, or the game's)
    uint32_t uses = 0;
    double lastUsed = 0;  // (seconds since the epoch)
};

class ModelHistory {
public:
    static constexpr size_t MAX = 200;   // (more: the least used, then the oldest, forgotten)

    void use(const std::string& path, double when);   // placed once more (new: added)
    bool remove(const std::string& path);              // forgotten (false: it wasn't there)
    bool has(const std::string& path) const;
    // the most used first; of as many uses, the latest first
    std::vector<ModelUse> ordered() const;
    size_t size() const { return uses_.size(); }

    std::string toJson() const;
    bool fromJson(const std::string& text);   // (what can't be read is skipped; false: not a history at all)
    bool load(const std::string& file);
    bool save(const std::string& file) const;

private:
    std::vector<ModelUse> uses_;
};

} // namespace spatia
