#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace spatia {

struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;
    uint8_t* px(int x, int y) { return &rgba[(size_t(y) * w + x) * 4]; }
    const uint8_t* px(int x, int y) const { return &rgba[(size_t(y) * w + x) * 4]; }
};

bool decodePng(const std::vector<uint8_t>& data, Image& out);
bool loadPng(const std::string& path, Image& out);
std::vector<uint8_t> readFile(const std::string& path);
bool savePng(const std::string& path, const Image& img);
bool encodePng(const Image& img, std::vector<uint8_t>& out);
// a JPEG of it (quality 1 .. 100; the alpha left out)
bool encodeJpg(const Image& img, int quality, std::vector<uint8_t>& out);

// Normalises any Minecraft-format skin to a square RGBA image: legacy 64x32
// (and HD 2:1) skins get their left arm/leg mirrored from the right side.
// Returns false if the image isn't a valid skin.
bool normalizeSkin(Image& img);
// Classic (4px arms) vs slim / "Alex" (3px arms) detection.
bool detectSlim(const Image& img);

} // namespace spatia
