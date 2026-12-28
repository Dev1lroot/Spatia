#pragma once
// What a .world brings besides its level (world.json "screens" and "pens"): floating screens hung where the world
// wants them (a cinema's, a class's), and pens lying ready. The host puts them up for everyone, owned by no one.
#include "common/types.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace spatia {

struct WorldExtras {
    std::vector<Screen> screens;
    std::vector<Transform> pens;
    static constexpr size_t MAX_SCREENS = 8, MAX_PENS = 32;
};

// from a package's bytes; false: no package, or nothing of the kind in it. errors: what is wrong in it (what is
// wrong is left out): where, and what. An address is a site's (https://, http://): never the host's own computer
// (host://), which only its admin may show
bool readWorldExtras(const std::vector<uint8_t>& package, WorldExtras& out);
void readWorldExtrasJson(const std::string& worldJson, WorldExtras& out, std::vector<std::string>& errors);

} // namespace spatia
