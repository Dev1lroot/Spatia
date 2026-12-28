#include "engine/image.hpp"
#include <cstring>
#include <fstream>
#ifdef SPATIA_STB_IMAGE   // (Spatia: always stb_image)
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG   // (Forma keeps textures as PNG or JPEG)
#include "stb_image.h"
#include "stb_image_write.h"
#else
#include <png.h>
#endif

namespace spatia {

std::vector<uint8_t> readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), {});
}

bool decodePng(const std::vector<uint8_t>& data, Image& out) {
    if (data.size() < 8) return false;
#ifdef SPATIA_STB_IMAGE
    int w = 0, h = 0, n = 0;
    uint8_t* px = stbi_load_from_memory(data.data(), int(data.size()), &w, &h, &n, 4);
    if (!px) return false;
    if (w > 4096 || h > 4096) {
        stbi_image_free(px);
        return false;
    }
    out.w = w, out.h = h;
    out.rgba.assign(px, px + size_t(w) * size_t(h) * 4);
    stbi_image_free(px);
    return true;
#else
    png_image img;
    std::memset(&img, 0, sizeof(img));
    img.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&img, data.data(), data.size())) return false;
    img.format = PNG_FORMAT_RGBA;
    if (img.width > 4096 || img.height > 4096) {
        png_image_free(&img);
        return false;
    }
    out.w = int(img.width);
    out.h = int(img.height);
    out.rgba.resize(PNG_IMAGE_SIZE(img));
    if (!png_image_finish_read(&img, nullptr, out.rgba.data(), 0, nullptr)) {
        png_image_free(&img);
        return false;
    }
    return true;
#endif
}

bool loadPng(const std::string& path, Image& out) { return decodePng(readFile(path), out); }

// Copy one rectangle (in 64-unit skin coordinates, scaled by s) with optional horizontal flip.
static void blit(Image& img, int s, int sx, int sy, int dx, int dy, int w, int h, bool flip) {
    for (int y = 0; y < h * s; ++y)
        for (int x = 0; x < w * s; ++x) {
            int srcX = sx * s + (flip ? (w * s - 1 - x) : x);
            std::memcpy(img.px(dx * s + x, dy * s + y), img.px(srcX, sy * s + y), 4);
        }
}

// Mirror a 4x12x4 limb from the legacy right-side texture to the left-side slot.
static void mirrorLimb(Image& img, int s, int su, int sv, int du, int dv) {
    const int w = 4, h = 12, d = 4;
    blit(img, s, su + d, sv, du + d, dv, w, d, true);                    // top
    blit(img, s, su + d + w, sv, du + d + w, dv, w, d, true);            // bottom
    blit(img, s, su + d + w, sv + d, du, dv + d, d, h, true);            // src left  -> dst right
    blit(img, s, su + d, sv + d, du + d, dv + d, w, h, true);            // front
    blit(img, s, su, sv + d, du + d + w, dv + d, d, h, true);            // src right -> dst left
    blit(img, s, su + 2 * d + w, sv + d, du + 2 * d + w, dv + d, w, h, true); // back
}

bool normalizeSkin(Image& img) {
    if (img.w < 64 || img.w % 64 != 0) return false;
    const int s = img.w / 64;
    if (img.h == img.w) return true;
    if (img.h * 2 != img.w) return false;
    // Legacy 64x32: extend to 64x64, overlay layers (except the hat) stay transparent.
    Image n;
    n.w = n.h = img.w;
    n.rgba.assign(size_t(n.w) * n.h * 4, 0);
    std::memcpy(n.rgba.data(), img.rgba.data(), img.rgba.size());
    mirrorLimb(n, s, 0, 16, 16, 48);    // right leg -> left leg
    mirrorLimb(n, s, 40, 16, 32, 48);   // right arm -> left arm
    img = std::move(n);
    return true;
}

bool detectSlim(const Image& img) {
    if (img.w != img.h) return false;
    const int s = img.w / 64;
    // A slim right arm is 3px wide, so the last 1px column of its back face
    // (x = 54..55 at y = 20..31) is unused / transparent.
    return img.px(54 * s, 20 * s)[3] == 0 && img.px(55 * s, 31 * s)[3] == 0;
}

bool encodePng(const Image& img, std::vector<uint8_t>& out) {
    out.clear();
#ifdef SPATIA_STB_IMAGE
    auto put = [](void* ctx, void* data, int size) {
        auto* o = static_cast<std::vector<uint8_t>*>(ctx);
        o->insert(o->end(), static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + size);
    };
    return stbi_write_png_to_func(put, &out, img.w, img.h, 4, img.rgba.data(), img.w * 4) != 0 && !out.empty();
#else
    (void)img;
    return false;
#endif
}

bool encodeJpg(const Image& img, int quality, std::vector<uint8_t>& out) {
    out.clear();
#ifdef SPATIA_STB_IMAGE
    auto put = [](void* ctx, void* data, int size) {
        auto* o = static_cast<std::vector<uint8_t>*>(ctx);
        o->insert(o->end(), static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + size);
    };
    return stbi_write_jpg_to_func(put, &out, img.w, img.h, 4, img.rgba.data(), quality) != 0 && !out.empty();
#else
    (void)img, (void)quality;
    return false;
#endif
}

bool savePng(const std::string& path, const Image& img) {
#ifdef SPATIA_STB_IMAGE
    return stbi_write_png(path.c_str(), img.w, img.h, 4, img.rgba.data(), img.w * 4) != 0;
#else
    png_image p{};
    p.version = PNG_IMAGE_VERSION;
    p.width = png_uint_32(img.w);
    p.height = png_uint_32(img.h);
    p.format = PNG_FORMAT_RGBA;
    return png_image_write_to_file(&p, path.c_str(), 0, img.rgba.data(), img.w * 4, nullptr) != 0;
#endif
}

} // namespace spatia
