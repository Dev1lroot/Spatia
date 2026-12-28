#include "common/stream_relay.hpp"
#include "common/types.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace spatia {

void writeV3(Writer& w, const V3& v) { w.f32(v.x), w.f32(v.y), w.f32(v.z); }
V3 readV3(Reader& r) {
    V3 v;
    v.x = r.f32(), v.y = r.f32(), v.z = r.f32();
    return v;
}
void writeQuat(Writer& w, const Quat& q) { w.f32(q.x), w.f32(q.y), w.f32(q.z), w.f32(q.w); }
Quat readQuat(Reader& r) {
    Quat q;
    q.x = r.f32(), q.y = r.f32(), q.z = r.f32(), q.w = r.f32();
    const float l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(l > 1e-6f)) return Quat{};
    q.x /= l, q.y /= l, q.z /= l, q.w /= l;
    return q;
}
void writeTransform(Writer& w, const Transform& t) {
    writeV3(w, t.pos);
    writeQuat(w, t.rot);
    w.f32(t.scale);
}
Transform readTransform(Reader& r) {
    Transform t;
    t.pos = readV3(r);
    t.rot = readQuat(r);
    t.scale = std::clamp(r.f32(), 0.01f, 100.0f);
    return t;
}
void writePose(Writer& w, const Pose& p) {
    writeV3(w, p.root);
    w.f32(p.yaw);
    writeV3(w, p.headPos);
    writeQuat(w, p.headRot);
    for (int h = 0; h < 2; ++h) writeV3(w, p.handPos[h]), writeQuat(w, p.handRot[h]);
    w.u8(p.flags);
    w.fixed(p.visemes, 15);
    w.fixed(&p.fingers[0][0], 4);
    for (int h = 0; h < 2; ++h)   // (each tracked hand's fingers: only those)
        if (p.flags & (h ? POSE_FINGERS_R : POSE_FINGERS_L)) w.fixed(&p.digits[h][0][0], 20);
    w.u8(p.posture);
    if (p.flags & POSE_BODY) {   // (body trackers: the hips, then each bone, its turn as four signed 16-bit numbers)
        const size_t n = std::min(p.body.size(), Pose::MAX_BODY_BONES);
        w.u8(p.bodyHips);
        w.u8(uint8_t(n));
        for (size_t k = 0; k < n; ++k) {
            w.u16(p.body[k].first);
            const Quat& q = p.body[k].second;
            for (float c : {q.x, q.y, q.z, q.w}) w.u16(uint16_t(int16_t(std::lround(std::clamp(c, -1.0f, 1.0f) * 32767))));
        }
    }
}
Pose readPose(Reader& r) {
    Pose p;
    p.root = readV3(r);
    p.yaw = r.f32();
    p.headPos = readV3(r);
    p.headRot = readQuat(r);
    for (int h = 0; h < 2; ++h) p.handPos[h] = readV3(r), p.handRot[h] = readQuat(r);
    p.flags = r.u8();
    r.fixed(p.visemes, 15);
    r.fixed(&p.fingers[0][0], 4);
    for (int h = 0; h < 2; ++h)
        if (p.flags & (h ? POSE_FINGERS_R : POSE_FINGERS_L)) r.fixed(&p.digits[h][0][0], 20);
    p.posture = r.u8();
    if (p.flags & POSE_BODY) {
        p.bodyHips = r.u8();
        const size_t n = std::min<size_t>(r.u8(), Pose::MAX_BODY_BONES);
        for (size_t k = 0; k < n && r.ok; ++k) {
            const uint16_t bone = r.u16();
            float c[4];
            for (float& x : c) x = float(int16_t(r.u16())) / 32767.0f;
            const float l = std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2] + c[3] * c[3]);
            if (!(l > 0.5f)) continue;   // (not a turn: left out)
            p.body.push_back({bone, Quat{c[0] / l, c[1] / l, c[2] / l, c[3] / l}});
        }
    }
    return p;
}
void writeStats(Writer& w, const ModelStats& s) {
    w.u64(s.bytes);
    w.u32(s.triangles);
    w.u32(s.bones);
    w.u32(s.textures);
    writeV3(w, s.size);
    w.u8(s.customShaders);
}
ModelStats readStats(Reader& r) {
    ModelStats s;
    s.bytes = r.u64();
    s.triangles = r.u32();
    s.bones = r.u32();
    s.textures = r.u32();
    s.size = readV3(r);
    s.customShaders = r.u8() != 0;
    return s;
}

void Policy::write(Writer& w) const {
    w.str(serverName);
    w.u32(maxPlayers);
    w.u8(customAvatars);
    w.u64(maxAvatarBytes);
    w.u32(maxAvatarTriangles);
    w.u8(props);
    w.u64(maxPropBytes);
    w.u32(maxPropTriangles);
    writeV3(w, maxPropSize);
    w.u32(maxPropsPerPlayer);
    w.u8(screens);
    w.u32(maxScreensPerPlayer);
    w.u8(avatarScripts);
    w.u8(customShaders);
    w.u8(propScripts);
    w.f32(minAvatarCm);
    w.f32(maxAvatarCm);
    w.u8(mirrors);
    w.u8(browsers);
    w.u8(pens);
    w.u8(editor);
    w.u8(physWand);
    w.u8(interact);
    w.u8(protectedAvatars);
    w.u8(magnet);
}

bool Policy::read(Reader& r) {
    Policy p;
    p.serverName = r.str(64);
    p.maxPlayers = r.u32();
    p.customAvatars = r.u8() != 0;
    p.maxAvatarBytes = r.u64();
    p.maxAvatarTriangles = r.u32();
    p.props = r.u8() != 0;
    p.maxPropBytes = r.u64();
    p.maxPropTriangles = r.u32();
    p.maxPropSize = readV3(r);
    p.maxPropsPerPlayer = r.u32();
    p.screens = r.u8() != 0;
    p.maxScreensPerPlayer = r.u32();
    p.avatarScripts = r.u8() != 0;
    p.customShaders = r.u8() != 0;
    p.propScripts = r.u8() != 0;
    p.minAvatarCm = std::clamp(r.f32(), 10.0f, 2000.0f);
    p.maxAvatarCm = std::clamp(r.f32(), p.minAvatarCm, 2000.0f);
    p.mirrors = r.u8() != 0;
    p.browsers = r.u8() != 0;
    p.pens = r.u8() != 0;
    p.editor = r.u8() != 0;
    p.physWand = r.u8() != 0;
    p.interact = r.u8() != 0;
    p.protectedAvatars = r.u8() != 0;
    p.magnet = r.u8() != 0;
    if (!r.ok) return false;
    *this = p;
    return true;
}

std::string humanBytes(uint64_t n) {
    char b[32];
    if (n < 1024) std::snprintf(b, sizeof b, "%llu B", (unsigned long long)n);
    else if (n < 1024 * 1024) std::snprintf(b, sizeof b, "%.1f KB", double(n) / 1024);
    else std::snprintf(b, sizeof b, "%.1f MB", double(n) / (1024 * 1024));
    return b;
}

static std::string over(const char* what, const std::string& has, const std::string& most) {
    return std::string(what) + " " + has + " is over the host's limit of " + most;
}

std::string checkAvatar(const Policy& p, const ModelStats& s) {
    if (!p.customAvatars) return "this host allows only the default avatar";
    if (s.bytes > p.maxAvatarBytes) return over("the avatar's file of", humanBytes(s.bytes), humanBytes(p.maxAvatarBytes));
    if (s.triangles > p.maxAvatarTriangles)
        return over("the avatar's", std::to_string(s.triangles) + " triangles", std::to_string(p.maxAvatarTriangles));
    return "";
}

Abilities Abilities::unlimited() {
    Abilities a;
    a.maxProps = 1000, a.maxPropTriangles = 10000000, a.maxPropSize = {1000, 1000, 1000};
    a.mirrors = a.browsers = a.pens = a.editor = a.physWand = a.magnet = true;
    return a;
}

void Abilities::applyTo(Policy& p) const {
    // (interact apart: off, they keep what they have up, and the host turns down whatever they would do with it)
    p.interact = interact;
    p.props = props;
    p.maxPropsPerPlayer = maxProps, p.maxPropTriangles = maxPropTriangles, p.maxPropSize = maxPropSize;
    p.mirrors = mirrors, p.browsers = browsers, p.pens = pens;
    p.editor = editor, p.physWand = physWand, p.magnet = magnet;
}

std::string checkProp(const Policy& p, const ModelStats& s, float scale) {
    if (!p.props) return "this host does not allow placing models";
    if (s.bytes > p.maxPropBytes) return over("the model's file of", humanBytes(s.bytes), humanBytes(p.maxPropBytes));
    if (s.triangles > p.maxPropTriangles)
        return over("the model's", std::to_string(s.triangles) + " triangles", std::to_string(p.maxPropTriangles));
    const float w = s.size.x * scale, h = s.size.y * scale, d = s.size.z * scale;
    if (w > p.maxPropSize.x + 1e-4f || h > p.maxPropSize.y + 1e-4f || d > p.maxPropSize.z + 1e-4f) {
        char b[160];
        std::snprintf(b, sizeof b, "the model, %.2f x %.2f x %.2f m as placed, is bigger than the host's %.2f x %.2f x %.2f m", w, d, h,
                      p.maxPropSize.x, p.maxPropSize.z, p.maxPropSize.y);
        return b;
    }
    return "";
}

void writeScreen(Writer& w, const Screen& s) {
    w.u8(uint8_t(s.kind));
    writeTransform(w, s.xf);
    w.f32(s.w), w.f32(s.h);
    w.str(s.url);
    w.u8(uint8_t((s.pinned ? 1 : 0) | (s.locked ? 2 : 0)));
}

bool readScreen(Reader& r, Screen& s) {
    const uint8_t k = r.u8();
    s.kind = k == 2 ? ScreenKind::Browser : ScreenKind::Mirror;
    s.xf = readTransform(r);
    s.xf.scale = 1;
    s.w = std::clamp(r.f32(), 0.1f, 8.0f), s.h = std::clamp(r.f32(), 0.1f, 8.0f);
    s.url = r.str(2048);
    const uint8_t flags = r.u8();
    s.pinned = flags & 1, s.locked = flags & 2;
    if (s.kind == ScreenKind::Browser && !s.url.empty() && s.url.rfind("https://", 0) != 0 && s.url.rfind("http://", 0) != 0 && !isStreamUrl(s.url)) s.url.clear();
    return r.ok && (k == 1 || k == 2);
}

} // namespace spatia

namespace spatia {
float avatarHeightCm(const Policy& p, float madeCm, float wantedCm) {
    const float lo = std::clamp(p.minAvatarCm, 10.0f, 2000.0f), hi = std::clamp(p.maxAvatarCm, lo, 2000.0f);
    const float h = wantedCm > 0 ? wantedCm : madeCm > 0 ? madeCm : 170.0f;
    return std::clamp(h, lo, hi);
}
} // namespace spatia
