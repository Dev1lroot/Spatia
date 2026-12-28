#include "client/avatar.hpp"
#include <map>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace spatia {

// ---------------------------------------------------------------- matrices
mat4 quatMat(const Quat& q) {
    mat4 r;
    const float x = q.x, y = q.y, z = q.z, w = q.w;
    r(0, 0) = 1 - 2 * (y * y + z * z), r(0, 1) = 2 * (x * y - z * w), r(0, 2) = 2 * (x * z + y * w);
    r(1, 0) = 2 * (x * y + z * w), r(1, 1) = 1 - 2 * (x * x + z * z), r(1, 2) = 2 * (y * z - x * w);
    r(2, 0) = 2 * (x * z - y * w), r(2, 1) = 2 * (y * z + x * w), r(2, 2) = 1 - 2 * (x * x + y * y);
    return r;
}

Quat yawQuat(float yaw) { return {0, std::sin(yaw / 2), 0, std::cos(yaw / 2)}; }

Quat quatFromMat(const mat4& in) {
    mat4 m = in;   // (its turn only: columns made unit)
    for (int c = 0; c < 3; ++c) {
        const float l = std::sqrt(m(0, c) * m(0, c) + m(1, c) * m(1, c) + m(2, c) * m(2, c));
        if (l > 1e-9f)
            for (int r = 0; r < 3; ++r) m(r, c) /= l;
    }
    Quat q;
    const float t = m(0, 0) + m(1, 1) + m(2, 2);
    if (t > 0) {
        const float s = std::sqrt(t + 1) * 2;
        q = {(m(2, 1) - m(1, 2)) / s, (m(0, 2) - m(2, 0)) / s, (m(1, 0) - m(0, 1)) / s, s / 4};
    } else if (m(0, 0) > m(1, 1) && m(0, 0) > m(2, 2)) {
        const float s = std::sqrt(1 + m(0, 0) - m(1, 1) - m(2, 2)) * 2;
        q = {s / 4, (m(0, 1) + m(1, 0)) / s, (m(0, 2) + m(2, 0)) / s, (m(2, 1) - m(1, 2)) / s};
    } else if (m(1, 1) > m(2, 2)) {
        const float s = std::sqrt(1 + m(1, 1) - m(0, 0) - m(2, 2)) * 2;
        q = {(m(0, 1) + m(1, 0)) / s, s / 4, (m(1, 2) + m(2, 1)) / s, (m(0, 2) - m(2, 0)) / s};
    } else {
        const float s = std::sqrt(1 + m(2, 2) - m(0, 0) - m(1, 1)) * 2;
        q = {(m(0, 2) + m(2, 0)) / s, (m(1, 2) + m(2, 1)) / s, s / 4, (m(1, 0) - m(0, 1)) / s};
    }
    return q;
}

mat4 transformMat(const Transform& t) { return mat4::translate({t.pos.x, t.pos.y, t.pos.z}) * quatMat(t.rot) * mat4::scale(t.scale); }

mat4 rigidInverse(const mat4& m) {
    mat4 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r(i, j) = m(j, i);
    for (int i = 0; i < 3; ++i) r(i, 3) = -(r(i, 0) * m(0, 3) + r(i, 1) * m(1, 3) + r(i, 2) * m(2, 3));
    return r;
}

mat4 inverseMat(const mat4& a) {   // (general: a bind may be scaled)
    const float* m = a.m;
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    mat4 r;
    if (std::fabs(det) < 1e-30f) return r;
    det = 1.0f / det;
    for (int i = 0; i < 16; ++i) r.m[i] = inv[i] * det;
    return r;
}

namespace {
vec3 pos(const mat4& m) { return {m(0, 3), m(1, 3), m(2, 3)}; }
mat4 linear(const mat4& m) {
    mat4 r = m;
    r(0, 3) = r(1, 3) = r(2, 3) = 0;
    return r;
}
mat4 placed(vec3 p, const mat4& lin) {
    mat4 r = lin;
    r(0, 3) = p.x, r(1, 3) = p.y, r(2, 3) = p.z;
    return r;
}
mat4 axisAngle(vec3 a, float ang) {
    a = normalize(a);
    const float c = std::cos(ang), s = std::sin(ang), t = 1 - c;
    mat4 r;
    r(0, 0) = t * a.x * a.x + c, r(0, 1) = t * a.x * a.y - s * a.z, r(0, 2) = t * a.x * a.z + s * a.y;
    r(1, 0) = t * a.x * a.y + s * a.z, r(1, 1) = t * a.y * a.y + c, r(1, 2) = t * a.y * a.z - s * a.x;
    r(2, 0) = t * a.x * a.z - s * a.y, r(2, 1) = t * a.y * a.z + s * a.x, r(2, 2) = t * a.z * a.z + c;
    return r;
}
// the least turn taking a to b
mat4 fromTo(vec3 a, vec3 b) {
    a = normalize(a), b = normalize(b);
    const float d = std::clamp(dot(a, b), -1.0f, 1.0f);
    vec3 ax = cross(a, b);
    if (length(ax) < 1e-6f) {
        if (d > 0) return mat4();
        ax = std::fabs(a.x) < 0.9f ? cross(a, {1, 0, 0}) : cross(a, {0, 1, 0});
    }
    return axisAngle(ax, std::acos(d));
}
// a frame from a direction and a second one (made square to it): columns d, u, d x u
mat4 basis(vec3 d, vec3 u) {
    d = normalize(d);
    u = normalize(u - d * dot(u, d));
    const vec3 w = cross(d, u);
    mat4 r;
    r(0, 0) = d.x, r(1, 0) = d.y, r(2, 0) = d.z;
    r(0, 1) = u.x, r(1, 1) = u.y, r(2, 1) = u.z;
    r(0, 2) = w.x, r(1, 2) = w.y, r(2, 2) = w.z;
    return r;
}
vec3 v(const V3& a) { return {a.x, a.y, a.z}; }
V3 V(const vec3& a) { return {a.x, a.y, a.z}; }

std::string squash(const std::string& s) {   // lower case, letters and digits only
    std::string o;
    for (char c : s)
        if (std::isalnum(static_cast<unsigned char>(c))) o += char(std::tolower(static_cast<unsigned char>(c)));
    return o;
}
} // namespace

// ---------------------------------------------------------------- humanoid names
static const char* const H_NAMES[H_FINGERS] = {"Hips", "Spine", "Chest", "UpperChest", "Neck", "Head", "LeftEye", "RightEye", "Jaw",
                                               "LeftShoulder", "LeftUpperArm", "LeftLowerArm", "LeftHand", "RightShoulder", "RightUpperArm",
                                               "RightLowerArm", "RightHand", "LeftUpperLeg", "LeftLowerLeg", "LeftFoot", "LeftToes",
                                               "RightUpperLeg", "RightLowerLeg", "RightFoot", "RightToes"};
const char* humanoidName(int h) {
    static std::string names[H_COUNT];
    if (h < 0 || h >= H_COUNT) return "";
    if (h < H_FINGERS) return H_NAMES[h];
    if (names[h].empty()) {
        static const char* f[5] = {"Thumb", "Index", "Middle", "Ring", "Little"};
        static const char* s[3] = {"Proximal", "Intermediate", "Distal"};
        const int k = h - H_FINGERS;
        names[h] = std::string(k / 15 ? "Right" : "Left") + f[k % 15 / 3] + s[k % 3];
    }
    return names[h].c_str();
}

int humanoidOf(const std::string& nameIn) {
    std::string n = nameIn;
    for (const char* pre : {"mixamorig:", "mixamorig_", "Armature|", "armature_", "Bip01 ", "Bip001 ", "DEF-", "def_", "J_Bip_", "ValveBiped.Bip01_"})
        if (n.rfind(pre, 0) == 0) n = n.substr(std::strlen(pre));
    std::string s = squash(n);
    if (s.empty()) return -1;
    if (s == squash("Hips") || s == "pelvis" || s == "hip") return H_HIPS;
    // which side: .L / _L / Left... / L_ / ...Left
    int side = -1;
    const std::string low = [&] {
        std::string o;
        for (char c : n) o += char(std::tolower(static_cast<unsigned char>(c)));
        return o;
    }();
    auto ends = [&](const char* x) { return low.size() > std::strlen(x) && low.compare(low.size() - std::strlen(x), std::strlen(x), x) == 0; };
    if (ends(".l") || ends("_l") || ends(" l") || ends("-l") || low.rfind("l_", 0) == 0 || low.rfind("left", 0) == 0 || ends("left") || ends("_left")) side = 0;
    if (ends(".r") || ends("_r") || ends(" r") || ends("-r") || low.rfind("r_", 0) == 0 || low.rfind("right", 0) == 0 || ends("right") || ends("_right")) side = 1;
    std::string b = s;   // without the side
    for (const char* x : {"left", "right"}) {
        const size_t k = b.find(x);
        if (k != std::string::npos) b.erase(k, std::strlen(x));
    }
    if (side >= 0 && !b.empty() && (b.back() == 'l' || b.back() == 'r') && (ends(".l") || ends(".r") || ends("_l") || ends("_r") || ends(" l") || ends(" r") || ends("-l") || ends("-r")))
        b.pop_back();
    if (side >= 0 && b.size() > 1 && (b[0] == 'l' || b[0] == 'r') && (low.rfind("l_", 0) == 0 || low.rfind("r_", 0) == 0)) b.erase(0, 1);
    if (side < 0) {
        if (b == "spine") return H_SPINE;
        if (b == "chest" || b == "spine1") return H_CHEST;
        if (b == "upperchest" || b == "spine2") return H_UPPER_CHEST;
        if (b == "neck") return H_NECK;
        if (b == "head") return H_HEAD;
        if (b == "jaw") return H_JAW;
        return -1;
    }
    auto sided = [&](int l, int r) { return side == 0 ? l : r; };
    if (b == "eye") return sided(H_EYE_L, H_EYE_R);
    if (b == "shoulder" || b == "clavicle" || b == "collar") return sided(H_SHOULDER_L, H_SHOULDER_R);
    if (b == "upperarm" || b == "arm" || b == "uparm") return sided(H_UPPER_ARM_L, H_UPPER_ARM_R);
    if (b == "lowerarm" || b == "forearm" || b == "elbow") return sided(H_LOWER_ARM_L, H_LOWER_ARM_R);
    if (b == "hand" || b == "wrist") return sided(H_HAND_L, H_HAND_R);
    if (b == "upperleg" || b == "thigh" || b == "upleg") return sided(H_UPPER_LEG_L, H_UPPER_LEG_R);
    if (b == "lowerleg" || b == "leg" || b == "calf" || b == "shin" || b == "knee") return sided(H_LOWER_LEG_L, H_LOWER_LEG_R);
    if (b == "foot" || b == "ankle") return sided(H_FOOT_L, H_FOOT_R);
    if (b == "toes" || b == "toe" || b == "toebase") return sided(H_TOES_L, H_TOES_R);
    // fingers: thumb .. little, and which segment (1 2 3, mid, tip, proximal ...)
    static const char* fingers[5][3] = {{"thumb", "", ""}, {"index", "", ""}, {"middle", "", ""}, {"ring", "", ""}, {"little", "pinkie", "pinky"}};
    for (int f = 0; f < 5; ++f)
        for (const char* fn : fingers[f]) {
            if (!*fn) continue;
            const size_t k = b.find(fn);
            if (k == std::string::npos) continue;
            const std::string rest = b.substr(k + std::strlen(fn));
            int seg = 0;
            if (rest == "1" || rest.empty() || rest == "proximal" || rest == "01") seg = 0;
            else if (rest == "2" || rest == "mid" || rest == "intermediate" || rest == "02") seg = 1;
            else if (rest == "3" || rest == "tip" || rest == "distal" || rest == "03") seg = 2;
            else return -1;   // (its _end, a fourth ...)
            return fingerBone(side, f, seg);
        }
    return -1;
}

// ---------------------------------------------------------------- binding
void Avatar::bind(std::shared_ptr<GpuModel> g) {
    gpu = std::move(g);
    const Model& m = gpu->model;
    config = m.avatar;
    std::fill(hb, hb + H_COUNT, -1);
    for (size_t i = 0; i < m.bones.size(); ++i) {
        int h = -1;
        if (auto it = m.avatar.humanoid.find(m.bones[i].name); it != m.avatar.humanoid.end()) {
            for (int k = 0; k < H_COUNT && h < 0; ++k)
                if (squash(humanoidName(k)) == squash(it->second)) h = k;
            if (h < 0) h = humanoidOf(it->second);
        } else h = humanoidOf(m.bones[i].name);
        if (h >= 0 && hb[h] < 0) hb[h] = int(i);
    }
    // a Forma avatar's own names
    if (hb[H_HEAD] < 0) hb[H_HEAD] = m.bone("head");
    if (hb[H_HAND_L] < 0) hb[H_HAND_L] = m.bone("hand.L");
    if (hb[H_HAND_R] < 0) hb[H_HAND_R] = m.bone("hand.R");
    head = hb[H_HEAD], hand[0] = hb[H_HAND_L], hand[1] = hb[H_HAND_R];
    const size_t n = std::min<size_t>(m.bones.size(), MAX_BONES);
    rest_.resize(n), restLocal_.resize(n);
    for (size_t i = 0; i < n; ++i) {
        std::copy(m.bones[i].rest, m.bones[i].rest + 16, rest_[i].m);
        const int p = m.bones[i].parent;
        restLocal_[i] = p >= 0 && size_t(p) < i ? inverseMat(rest_[size_t(p)]) * rest_[i] : rest_[i];
    }
    auto at = [&](int b) { return pos(rest_[size_t(b)]); };
    auto mid = [&](int b) { return V((v(m.bones[size_t(b)].head) + v(m.bones[size_t(b)].tail)) * 0.5f); };
    // the eyes: between the eye bones, else the head bone's middle
    if (hb[H_EYE_L] >= 0 && hb[H_EYE_R] >= 0) restEye = V((at(hb[H_EYE_L]) + at(hb[H_EYE_R])) * 0.5f);
    else if (head >= 0) restEye = mid(head);
    else restEye = {0, std::max(0.5f, m.max.y - 0.1f), 0};
    if (head >= 0) eyeLocal_ = V(inverseMat(rest_[size_t(head)]).transformPoint(v(restEye)));
    if (hb[H_HIPS] >= 0) hipsHeight = at(hb[H_HIPS]).y;
    if (hb[H_UPPER_ARM_L] >= 0 && hb[H_UPPER_ARM_R] >= 0) shoulderWidth = std::fabs(at(hb[H_UPPER_ARM_L]).x - at(hb[H_UPPER_ARM_R]).x);
    for (int s = 0; s < 2; ++s) {
        handFix_[s] = mat4();
        const int hbn = hand[s];
        if (hbn < 0) continue;
        const int middle = hb[fingerBone(s, 2, 0)];
        // the palm: half way to the middle finger's knuckle (else the bone's middle)
        const vec3 wrist = at(hbn);
        const vec3 palm = middle >= 0 ? (wrist + at(middle)) * 0.5f : v(mid(hbn));
        restHand[s] = V(palm);
        palmLocal_[s] = V(inverseMat(rest_[size_t(hbn)]).transformPoint(palm));
        // how the rest hand must turn to lie as a controller held at rest does: fingers ahead (-Z), the palm in
        // (facing +X for the left hand); a hand without fingers only its pointing
        vec3 f = middle >= 0 ? at(middle) - wrist : v(m.bones[size_t(hbn)].tail) - v(m.bones[size_t(hbn)].head);
        if (length(f) < 1e-5f) f = {0, 0, -1};
        if (middle >= 0) {
            const vec3 palmN = {0, -1, 0};   // (a T-pose's palms face down)
            handFix_[s] = basis({0, 0, -1}, {s == 0 ? 1.0f : -1.0f, 0, 0}) * rigidInverse(basis(f, palmN));
        } else {
            handFix_[s] = fromTo(f, {0, 0, -1});
        }
    }
    // body trackers (Spatia OSC) give each bone's turn from the T-pose (legs straight down, arms straight out to the
    // sides): how each bone turns from its rest to there (an A-pose's arms raised, a leg's slight bend straightened)
    tposeFix_.assign(n, mat4());
    {
        static const int next[H_FINGERS] = {H_SPINE, H_CHEST, H_UPPER_CHEST, H_NECK, H_HEAD, -1, -1, -1, -1,
                                            H_UPPER_ARM_L, H_LOWER_ARM_L, H_HAND_L, -1, H_UPPER_ARM_R, H_LOWER_ARM_R, H_HAND_R, -1,
                                            H_LOWER_LEG_L, H_FOOT_L, H_TOES_L, -1, H_LOWER_LEG_R, H_FOOT_R, H_TOES_R, -1};
        std::vector<int> hOf(n, -1);
        for (int h = 0; h < H_COUNT; ++h)
            if (hb[h] >= 0 && size_t(hb[h]) < n) hOf[size_t(hb[h])] = h;
        for (size_t b = 0; b < n; ++b) {
            const int par = m.bones[b].parent;
            tposeFix_[b] = par >= 0 && size_t(par) < b ? tposeFix_[size_t(par)] : mat4();
            const int h = hOf[b];
            vec3 to;
            if (h == H_UPPER_LEG_L || h == H_LOWER_LEG_L || h == H_UPPER_LEG_R || h == H_LOWER_LEG_R) to = {0, -1, 0};
            else if (h == H_UPPER_ARM_L || h == H_LOWER_ARM_L || h == H_HAND_L) to = {-1, 0, 0};
            else if (h == H_UPPER_ARM_R || h == H_LOWER_ARM_R || h == H_HAND_R) to = {1, 0, 0};
            else continue;
            const int c = next[h] >= 0 ? hb[next[h]] : -1;
            vec3 d = c >= 0 && size_t(c) < n && m.bones[size_t(c)].parent == int(b) ? at(c) - at(int(b))
                                                                                     : v(m.bones[b].tail) - v(m.bones[b].head);
            if (dot(d, d) < 1e-10f) continue;
            d = normalize(tposeFix_[b].transformPoint(d));
            tposeFix_[b] = fromTo(d, to) * tposeFix_[b];
        }
    }
    tip_.clear(), tipPrev_.clear(), physInit_ = false;
    script.reset();
    if (!m.avatar.scripts.empty()) {
        script = std::make_shared<AvatarScript>();
        std::string err;
        if (!script->load(gpu->model, err)) std::fprintf(stderr, "avatar script: %s\n", err.c_str());
    }
    morphW_.assign(m.morphs.size(), 0.0f);
    parts_.assign(m.parts.size(), 1);
}

mat4 Avatar::root(const Pose& p) const { return mat4::translate({p.root.x, p.root.y, p.root.z}) * mat4::rotateY(p.yaw); }

// ---------------------------------------------------------------- posing
const AvatarPose* Avatar::posture(uint8_t id) const {
    if (id == 0) return nullptr;
    if (id == PREVIEW_POSE) return &previewPose;
    if (id < 64) return id <= builtinPoses().size() ? &builtinPoses()[id - 1] : nullptr;
    const size_t k = size_t(id - 64);
    return gpu && k < gpu->model.avatar.poses.size() ? &gpu->model.avatar.poses[k] : nullptr;
}

std::vector<OscAvatarBone> Avatar::tposeBones() const {
    std::vector<OscAvatarBone> out;
    if (!gpu) return out;
    const Model& m = gpu->model;
    const size_t n = std::min(tposeFix_.size(), m.bones.size());
    std::vector<int> hOf(n, -1);
    for (int h = 0; h < H_COUNT; ++h)
        if (hb[h] >= 0 && size_t(hb[h]) < n) hOf[size_t(hb[h])] = h;
    std::vector<vec3> headT(n);
    out.reserve(n);
    for (size_t b = 0; b < n; ++b) {   // (parents come first: each head carried by its parent's turn into the T-pose)
        const int p = m.bones[b].parent;
        const vec3 h = v(m.bones[b].head);
        headT[b] = p >= 0 && size_t(p) < b ? headT[size_t(p)] + tposeFix_[size_t(p)].transformPoint(h - v(m.bones[size_t(p)].head)) : h;
        const vec3 t = headT[b] + tposeFix_[b].transformPoint(v(m.bones[b].tail) - h);
        out.push_back({m.bones[b].name, p >= 0 && size_t(p) < n ? m.bones[size_t(p)].name : "", hOf[b] >= 0 ? humanoidName(hOf[b]) : "",
                       V(headT[b]), V(t)});
    }
    return out;
}

V3 Avatar::posedEye(const std::vector<mat4>& bs) const {
    if (head < 0 || size_t(head) >= bs.size()) return restEye;
    const vec3 e = bs[size_t(head)].transformPoint(v(restEye));   // (a skin matrix: rest, in the model, to posed, in the world)
    return {e.x, e.y, e.z};
}

bool Avatar::fingertip(const std::vector<mat4>& bs, int side, vec3& tip, vec3& dir) const {
    int joint[3], n = 0;   // (those it has, from the knuckle out)
    for (int seg = 0; seg < 3; ++seg)
        if (const int b = hb[fingerBone(side, 1, seg)]; b >= 0 && size_t(b) < bs.size() && size_t(b) < rest_.size()) joint[n++] = b;
    if (n < 2) return false;
    auto at = [&](int b) { return bs[size_t(b)].transformPoint(rest_[size_t(b)].transformPoint({0, 0, 0})); };
    const vec3 a = at(joint[n - 2]), b = at(joint[n - 1]), ab = b - a;
    const float len = length(ab);
    if (!(len > 1e-4f) || !std::isfinite(len)) return false;
    dir = ab * (1 / len);
    tip = b + ab * (n == 3 ? 0.9f : 0.6f);   // (its last bone has no end of its own: about as long as the one before)
    return true;
}

std::vector<mat4> Avatar::bones(const Pose& p, float dt) const {
    std::vector<mat4> out;
    if (!gpu) return out;
    const Model& m = gpu->model;
    const size_t n = rest_.size();
    out.resize(n);
    std::vector<mat4> world(n);
    const mat4 rootXf = root(p);
    const bool full = humanoidBody();
    bool tracked[2] = {(p.flags & POSE_LEFT_TRACKED) != 0, (p.flags & POSE_RIGHT_TRACKED) != 0};
    mat4 headTurn = quatMat(p.headRot);
    // body trackers (Spatia OSC): those bones turned as tracked; the limbs they move no longer reached by IK
    std::vector<int> bodyAt(n, -1);
    const bool body = (p.flags & POSE_BODY) && !p.body.empty();
    if (body)
        for (size_t k = 0; k < p.body.size(); ++k)
            if (p.body[k].first < n) bodyAt[p.body[k].first] = int(k);
    auto bodyHas = [&](std::initializer_list<int> hs) {
        for (int h : hs)
            if (hb[h] >= 0 && size_t(hb[h]) < n && bodyAt[size_t(hb[h])] >= 0) return true;
        return false;
    };
    const bool bodyLegs = body && bodyHas({H_HIPS, H_UPPER_LEG_L, H_LOWER_LEG_L, H_FOOT_L, H_UPPER_LEG_R, H_LOWER_LEG_R, H_FOOT_R});
    if (body && bodyHas({H_UPPER_ARM_L, H_LOWER_ARM_L})) tracked[0] = false;
    if (body && bodyHas({H_UPPER_ARM_R, H_LOWER_ARM_R})) tracked[1] = false;
    // a posture: the hips where it holds them, the body tipped about them, its limbs aimed (in the body's frame)
    const AvatarPose* post = full && hb[H_HIPS] >= 0 && !bodyLegs ? posture(p.posture) : nullptr;
    std::map<int, vec3> aimOf;   // (by humanoid: the way it points, in the world)
    mat4 tip;                    // (the body tipped: about its side, forward)
    if (post) {
        const mat4 yawM = mat4::rotateY(p.yaw);
        for (const auto& [name, d] : post->aims)
            if (const int h = humanoidOf(name); h >= 0 && hb[h] >= 0) aimOf[h] = normalize(yawM.transformPoint({d.x, d.y, -d.z}));
        tip = yawM * mat4::rotateX(-post->pitch * 3.14159265f / 180) * mat4::rotateY(-p.yaw);
        if (!(p.flags & POSE_VR)) {   // (the desktop: its arms aimed, they reach for nothing; its head turned with the body)
            if (aimOf.count(H_UPPER_ARM_L) || aimOf.count(H_LOWER_ARM_L)) tracked[0] = false;
            if (aimOf.count(H_UPPER_ARM_R) || aimOf.count(H_LOWER_ARM_R)) tracked[1] = false;
            headTurn = tip * headTurn;
        }
    }
    // the hips: down (and along) as far as the head is from where it stands at rest (crouching, leaning)
    vec3 hipsShift;
    if (full && head >= 0 && hb[H_HIPS] >= 0) {
        const vec3 eyeRest = rootXf.transformPoint(v(restEye));
        hipsShift = v(p.headPos) - eyeRest;
        hipsShift.y = std::min(hipsShift.y, 0.03f);
        hipsShift.y = std::max(hipsShift.y, -hipsHeight * 0.75f);
        const float hl = std::sqrt(hipsShift.x * hipsShift.x + hipsShift.z * hipsShift.z);
        if (hl > 0.35f) hipsShift.x *= 0.35f / hl, hipsShift.z *= 0.35f / hl;
    }
    // walking: how fast and which way the body goes (from where it was), its steps' phase on, how much it walks
    if (dt > 0) {
        if (!walkInit_) walkPrev_ = p.root, walkInit_ = true;
        vec3 vel((p.root.x - walkPrev_.x) / dt, 0, (p.root.z - walkPrev_.z) / dt);
        if (length(vel) > 15) vel = {};   // (a jump across the world: no step)
        walkPrev_ = p.root;
        walkVel_ = walkVel_ + (vel - walkVel_) * std::min(1.0f, dt * 10);
        const float sp = length(walkVel_);
        walkAmt_ += (std::clamp((sp - 0.08f) / 0.5f, 0.0f, 1.0f) - walkAmt_) * std::min(1.0f, dt * 8);
        const float stride = std::max(0.1f, hipsHeight * (0.7f + 0.12f * std::min(sp, 6.0f)));
        walkPhase_ = std::fmod(walkPhase_ + dt * sp / stride * 3.14159265f, 6.2831853f);
    }
    if (post) hipsShift = vec3(0, -(1 - post->hips) * hipsHeight, 0);   // (as the pose holds them, not as the head leads)
    // (the body trackers' hips height: on the desktop, where no headset says how low the body is)
    if (body && p.bodyHips != 255 && !(p.flags & POSE_VR)) hipsShift = vec3(0, -(1 - p.bodyHips / 200.0f) * hipsHeight, 0);
    const float walk = full && (!post || post->feet) && !bodyLegs ? walkAmt_ : 0;
    const float spNow = length(walkVel_), strideNow = hipsHeight * (0.7f + 0.12f * std::min(spNow, 6.0f));
    const vec3 walkDir = spNow > 0.05f ? walkVel_ * (1 / spNow) : vec3();
    if (walk > 0.01f) {   // (the hips: a little lower while walking, bobbing twice a stride)
        hipsShift.y -= walk * hipsHeight * (0.04f + 0.03f * (0.5f + 0.5f * std::cos(2 * walkPhase_)));
    }
    // each hand's target: its palm where the controller is, turned as it is
    mat4 handTarget[2];
    vec3 wristTarget[2];
    for (int s = 0; s < 2; ++s) {
        if (hand[s] < 0 || !tracked[s]) continue;
        const mat4 lin = quatMat(p.handRot[s]) * handFix_[s] * linear(rest_[size_t(hand[s])]);
        const vec3 palmOff = lin.transformPoint(v(palmLocal_[s]));
        wristTarget[s] = v(p.handPos[s]) - palmOff;
        if (walk > 0.01f && !(p.flags & POSE_VR)) {   // (no controllers: the arms swing against the legs)
            const vec3 bodyFwd = mat4::rotateY(p.yaw).transformPoint({0, 0, -1});
            wristTarget[s] = wristTarget[s] + bodyFwd * (-std::sin(walkPhase_ + (s ? 0.0f : 3.14159265f)) * 0.35f * strideNow * walk);
        }
        handTarget[s] = placed(wristTarget[s], lin);
    }
    // two-bone IK: from a, bones l1 and l2 long, reaching t, the joint bending towards pole; returns the joint
    auto ik = [](vec3 a, float l1, float l2, vec3 t, vec3 pole) {
        vec3 d = t - a;
        float dl = length(d);
        if (dl < 1e-5f) d = {0, -1, 0}, dl = 1e-5f;
        const vec3 dir = d * (1 / dl);
        dl = std::clamp(dl, std::fabs(l1 - l2) + 1e-4f, l1 + l2 - 1e-4f);
        const float c = std::clamp((l1 * l1 + dl * dl - l2 * l2) / (2 * l1 * dl), -1.0f, 1.0f);
        vec3 perp = pole - dir * dot(pole, dir);
        if (length(perp) < 1e-5f) perp = std::fabs(dir.y) < 0.9f ? cross(dir, {0, 1, 0}) : cross(dir, {1, 0, 0});
        perp = normalize(perp);
        return a + dir * (l1 * c) + perp * (l1 * std::sqrt(1 - c * c));
    };
    const vec3 fwd = mat4::rotateY(p.yaw).transformPoint({0, 0, -1}), side = mat4::rotateY(p.yaw).transformPoint({1, 0, 0});
    vec3 elbow[2], knee[2], footAt[2];
    bool legIk = full && hb[H_UPPER_LEG_L] >= 0 && hb[H_LOWER_LEG_L] >= 0 && hb[H_FOOT_L] >= 0 && hb[H_UPPER_LEG_R] >= 0 &&
                 hb[H_LOWER_LEG_R] >= 0 && hb[H_FOOT_R] >= 0 && (length(hipsShift) > 1e-4f || walk > 0.01f) && (!post || post->feet) &&
                 !bodyLegs;
    for (int s = 0; s < 2; ++s) {
        const int f = hb[s ? H_FOOT_R : H_FOOT_L];
        if (f < 0) continue;
        footAt[s] = rootXf.transformPoint(pos(rest_[size_t(f)]));
        if (walk > 0.01f) {   // a step: along the way it goes, lifted while it swings forward (the legs half a step apart)
            const float ph = walkPhase_ + (s ? 3.14159265f : 0.0f);
            footAt[s] = footAt[s] + walkDir * (std::sin(ph) * 0.5f * strideNow * walk) +
                        vec3(0, std::max(0.0f, std::cos(ph)) * 0.15f * hipsHeight * walk, 0);
        }
    }
    // a finger's curl: trigger for the index, grip for the rest (and the thumb a little)
    auto curl = [&](int s, int finger) {
        const float trig = p.fingers[s][0] / 255.0f, grip = p.fingers[s][1] / 255.0f;
        return finger == 1 ? trig : finger == 0 ? grip * 0.45f : grip;
    };
    // the menu's bone turns (toggles, options, puppets), each in its bone's own frame
    std::map<int, mat4> turns;
    {
        std::map<int, vec3> deg;
        effects([&](const AvatarEffect& fx, float w) {
            for (const auto& [bn, r] : fx.bones) deg[bn] = deg[bn] + vec3(r.x, r.y, r.z) * w;
        });
        for (const auto& [bn, d] : deg) {
            const float k = 3.14159265f / 180;
            turns[bn] = mat4::rotateZ(d.z * k) * mat4::rotateY(d.y * k) * mat4::rotateX(d.x * k);
        }
    }
    std::vector<int> hOf(n, -1);
    for (int h = 0; h < H_COUNT; ++h)
        if (hb[h] >= 0 && size_t(hb[h]) < n) hOf[size_t(hb[h])] = h;
    if (!physInit_ || tip_.size() != n) tip_.assign(n, vec3()), tipPrev_.assign(n, vec3());
    // its scripts, once a frame (dt > 0): what they turn and shape
    const bool scripted = script && scriptsAllowed && script->running();
    if (scripted && dt > 0) {
        const float moved = std::sqrt((p.root.x - lastRoot_.x) * (p.root.x - lastRoot_.x) + (p.root.z - lastRoot_.z) * (p.root.z - lastRoot_.z));
        speed_ += (std::min(moved / dt, 20.0f) - speed_) * std::min(1.0f, dt * 6);
        lastRoot_ = p.root;
        scriptTime_ += dt;
        float speaking = 0;
        for (int k = 1; k < VISEME_COUNT; ++k) speaking = std::max(speaking, p.visemes[k] / 255.0f);
        AvatarScript::Inputs in;
        in.time = scriptTime_, in.dt = dt, in.speaking = speaking, in.speed = speed_, in.vr = (p.flags & POSE_VR) != 0, in.config = &config;
        script->update(in);
    }
    for (size_t b = 0; b < n; ++b) {
        const int par = m.bones[b].parent;
        world[b] = par >= 0 && size_t(par) < b ? world[size_t(par)] * restLocal_[b] : rootXf * rest_[b];
        const int h = hOf[b];
        if (h == H_HIPS && full) {
            world[b] = mat4::translate(hipsShift) * world[b];
            if (post && post->pitch != 0) {   // (tipped about the hips)
                const vec3 hp = pos(world[b]);
                world[b] = mat4::translate(hp) * tip * mat4::translate(-hp) * world[b];
            }
        }
        if (post && h >= 0)
            if (auto it = aimOf.find(h); it != aimOf.end()) {   // aimed: the way to its next bone (else its tail) turned to its aim
                static const int next[H_FINGERS] = {H_SPINE, H_CHEST, H_UPPER_CHEST, H_NECK, H_HEAD, -1, -1, -1, -1,
                                                    H_UPPER_ARM_L, H_LOWER_ARM_L, H_HAND_L, -1, H_UPPER_ARM_R, H_LOWER_ARM_R, H_HAND_R, -1,
                                                    H_LOWER_LEG_L, H_FOOT_L, H_TOES_L, -1, H_LOWER_LEG_R, H_FOOT_R, H_TOES_R, -1};
                int c = h < H_FINGERS ? next[h] : -1;
                if (c == H_UPPER_CHEST && hb[c] < 0) c = H_NECK;
                const vec3 a = pos(world[b]);
                vec3 cur;
                if (c >= 0 && hb[c] >= 0 && size_t(hb[c]) < n && m.bones[size_t(hb[c])].parent == int(b))
                    cur = (world[b] * restLocal_[size_t(hb[c])]).transformPoint({0, 0, 0}) - a;
                else cur = (world[b] * inverseMat(rest_[b])).transformPoint(v(m.bones[b].tail)) - a;
                if (dot(cur, cur) > 1e-10f) world[b] = placed(a, fromTo(normalize(cur), it->second) * linear(world[b]));
            }
        if (int(b) == head) {   // turned as the headset is; a head alone (no body) also where it is
            mat4 lin = headTurn * linear(rest_[b]);
            vec3 at = pos(world[b]);
            if (!full || hb[H_NECK] < 0) at = v(p.headPos) - lin.transformPoint(v(eyeLocal_));
            world[b] = placed(at, lin);
        }
        for (int s = 0; s < 2; ++s) {
            if (hand[s] < 0 || !tracked[s]) continue;
            const int up = hb[s ? H_UPPER_ARM_R : H_UPPER_ARM_L], lo = hb[s ? H_LOWER_ARM_R : H_LOWER_ARM_L];
            if (full && int(b) == up && lo >= 0) {   // the arm, reaching the controller
                const vec3 a = pos(world[b]);
                const float l1 = length(pos(rest_[size_t(lo)]) - pos(rest_[b])), l2 = length(pos(rest_[size_t(hand[s])]) - pos(rest_[size_t(lo)]));
                const vec3 pole = vec3(0, -1, 0) + fwd * -0.3f + side * (s == 0 ? -0.6f : 0.6f);
                elbow[s] = ik(a, l1, l2, wristTarget[s], pole);
                const vec3 cur = (world[b] * restLocal_[size_t(lo)]).transformPoint({0, 0, 0}) - a;
                world[b] = placed(a, fromTo(cur, elbow[s] - a) * linear(world[b]));
            }
            if (full && int(b) == lo && up >= 0) {
                const vec3 a = pos(world[b]);
                const vec3 cur = (world[b] * restLocal_[size_t(hand[s])]).transformPoint({0, 0, 0}) - a;
                world[b] = placed(a, fromTo(cur, wristTarget[s] - a) * linear(world[b]));
            }
            if (int(b) == hand[s]) world[b] = full ? placed(pos(world[b]), linear(handTarget[s])) : handTarget[s];
        }
        if (legIk)
            for (int s = 0; s < 2; ++s) {
                const int up = hb[s ? H_UPPER_LEG_R : H_UPPER_LEG_L], lo = hb[s ? H_LOWER_LEG_R : H_LOWER_LEG_L], ft = hb[s ? H_FOOT_R : H_FOOT_L];
                if (int(b) == up) {
                    const vec3 a = pos(world[b]);
                    const float l1 = length(pos(rest_[size_t(lo)]) - pos(rest_[b])), l2 = length(pos(rest_[size_t(ft)]) - pos(rest_[size_t(lo)]));
                    knee[s] = ik(a, l1, l2, footAt[s], fwd + vec3(0, 0.2f, 0));
                    const vec3 cur = (world[b] * restLocal_[size_t(lo)]).transformPoint({0, 0, 0}) - a;
                    world[b] = placed(a, fromTo(cur, knee[s] - a) * linear(world[b]));
                }
                if (int(b) == lo) {
                    const vec3 a = pos(world[b]);
                    const vec3 cur = (world[b] * restLocal_[size_t(ft)]).transformPoint({0, 0, 0}) - a;
                    world[b] = placed(a, fromTo(cur, footAt[s] - a) * linear(world[b]));
                }
                if (int(b) == ft) world[b] = placed(pos(world[b]), mat4::rotateY(p.yaw) * linear(rest_[b]));   // (flat on the ground)
            }
        if (h >= H_FINGERS) {   // curled towards the palm: each joint as tracked, else by the trigger and the grip
            const int k = h - H_FINGERS, s = k / 15, finger = k % 15 / 3, seg = k % 3;
            const bool tracked = (p.flags & (s ? POSE_FINGERS_R : POSE_FINGERS_L)) != 0;
            static const float bendMax[2][3] = {{0.75f, 0.9f, 1.0f}, {1.45f, 1.65f, 1.25f}};   // (the thumb's joints; the others')
            const float ang = tracked ? p.digits[s][finger][seg] / 255.0f * bendMax[finger == 0 ? 0 : 1][seg]
                                      : curl(s, finger) * (finger == 0 ? 0.6f : seg == 0 ? 1.2f : seg == 1 ? 1.4f : 0.9f);
            const float spread = tracked && seg == 0 ? (float(p.digits[s][finger][3]) - 128) / 127 * 0.35f * (s == 0 ? 1.0f : -1.0f) : 0.0f;
            if ((ang > 0.01f || std::fabs(spread) > 0.01f) && hand[s] >= 0) {
                const mat4& hw = world[size_t(hand[s])];
                // the hand's own axes now: its fingers' way and its palm's
                const mat4 rot = linear(hw) * inverseMat(linear(rest_[size_t(hand[s])])) * inverseMat(handFix_[s]);
                const vec3 fdir = rot.transformPoint({0, 0, -1}), palm = rot.transformPoint({s == 0 ? 1.0f : -1.0f, 0, 0});
                vec3 axis = cross(fdir, palm);   // (a finger: about the knuckles' line, towards the palm)
                if (finger == 0) {
                    // the thumb: about its own bone's way, across the palm towards the little finger (it stands out
                    // sideways, so the fingers' line would bend it up or down)
                    const vec3 rd = v(m.bones[b].tail) - v(m.bones[b].head);
                    if (dot(rd, rd) > 1e-10f) {
                        const vec3 bd = normalize(linear(world[b] * inverseMat(rest_[b])).transformPoint(rd));
                        const vec3 out = bd - fdir * dot(bd, fdir);   // (its side of the hand)
                        const vec3 to = dot(out, out) > 1e-6f ? normalize(palm - normalize(out) * 0.7f) : palm;
                        const vec3 a = cross(bd, to);
                        if (dot(a, a) > 1e-6f) axis = a;
                    }
                }
                world[b] = placed(pos(world[b]), axisAngle(normalize(axis), ang) * axisAngle(palm, spread) * linear(world[b]));
            }
        }
        if (bodyAt[b] >= 0) {   // tracked: turned from the T-pose as the tracker says, in the body's frame (turned by its yaw)
            const mat4 lin = linear(rootXf) * quatMat(p.body[size_t(bodyAt[b])].second) * tposeFix_[b] * linear(rest_[b]);
            world[b] = placed(pos(world[b]), lin);
        }
        if (auto it = turns.find(int(b)); it != turns.end()) world[b] = world[b] * it->second;   // (the menu's: an ear bent)
        if (scripted)   // (a script's turn, in the bone's own frame)
            if (auto it = script->turns.find(int(b)); it != script->turns.end()) world[b] = world[b] * it->second;
        // a passive bone: its tip swings after where its parent takes it, back towards its rest, under gravity
        const BonePhysics& ph = m.bones[b].physics;
        if (ph.on && bodyAt[b] < 0) {
            const vec3 o = pos(world[b]);
            vec3 restTip = (world[b] * inverseMat(rest_[b])).transformPoint(v(m.bones[b].tail));
            float len = length(v(m.bones[b].tail) - v(m.bones[b].head));
            if (len < 1e-4f) restTip = world[b].transformPoint({0, 0.1f, 0}), len = 0.1f;
            vec3& t = tip_[b];
            vec3& tp = tipPrev_[b];
            if (!physInit_) t = tp = restTip;
            if (dt > 0) {
                const float step = std::min(dt, 0.05f);
                const vec3 vel = (t - tp) * (1 - ph.damping);
                tp = t;
                t = t + vel + (restTip - t) * (ph.stiffness * 0.6f) + vec3(0, -9.8f * ph.gravity * step * step, 0);
            }
            vec3 d = t - o;
            if (length(d) < 1e-6f) d = restTip - o;
            t = o + normalize(d) * len;   // (its length kept)
            world[b] = placed(o, fromTo(restTip - o, t - o) * linear(world[b]));
        }
        out[b] = world[b] * inverseMat(rest_[b]);
    }
    physInit_ = true;
    return out;
}

// ---------------------------------------------------------------- the face and the menu
const std::vector<float>& Avatar::morphs(const Pose& p, double now) const {
    std::fill(morphW_.begin(), morphW_.end(), 0.0f);
    if (!gpu) return morphW_;
    auto add = [&](int mi, float w) {
        if (mi >= 0 && size_t(mi) < morphW_.size()) morphW_[size_t(mi)] = std::clamp(morphW_[size_t(mi)] + w, 0.0f, 1.0f);
    };
    for (const auto& [mi, w] : config.shapes) add(mi, w);   // (as it rests: its own weights, before the menu's)
    for (const AvatarSlider& s : config.sliders) add(s.morph, s.value);
    for (const AvatarToggle& t : config.toggles)
        if (t.on)
            for (const auto& [mi, w] : t.shapes) add(mi, w);
    effects([&](const AvatarEffect& fx, float k) {
        for (const auto& [mi, w] : fx.shapes) add(mi, w * k);
    });
    for (int vi = 1; vi < VISEME_COUNT; ++vi) add(config.visemes[vi], p.visemes[vi] / 255.0f);
    if (script && scriptsAllowed && script->running())
        for (const auto& [mi, w] : script->shapes) add(mi, w);
    // blinking: now and then, quickly
    const double dt = std::clamp(now - lastNow_, 0.0, 0.1);
    lastNow_ = now;
    if (now > blinkAt_) blink_ = 1, blinkAt_ = now + 2.5 + std::fmod(now * 7919.0, 3.5);
    blink_ = std::max(0.0f, blink_ - float(dt) * 7);
    add(config.blink, blink_ > 0.5f ? (1 - blink_) * 2 : blink_ * 2);
    return morphW_;
}

void Avatar::effects(const std::function<void(const AvatarEffect&, float)>& f) const {
    for (const AvatarToggle& t : config.toggles)
        if (t.on && !t.fx.empty()) f(t.fx, 1);
    for (const AvatarChoice& c : config.choices)
        if (c.value >= 0 && size_t(c.value) < c.fx.size()) f(c.fx[size_t(c.value)], 1);
    for (const AvatarPuppet& p : config.puppets) {   // (leaning a way: that way's effect, fully by 0.7 of the way)
        const float w[4] = {std::clamp(p.x / 0.7f, 0.0f, 1.0f), std::clamp(-p.x / 0.7f, 0.0f, 1.0f), std::clamp(p.y / 0.7f, 0.0f, 1.0f),
                            std::clamp(-p.y / 0.7f, 0.0f, 1.0f)};
        for (int d = 0; d < 4; ++d)
            if (w[d] > 0.001f) f(p.fx[d], w[d]);
    }
}

const std::vector<uint8_t>& Avatar::parts() const {
    if (!gpu) return parts_;
    std::fill(parts_.begin(), parts_.end(), 1);
    std::vector<uint8_t> ruled(parts_.size(), 0), on(parts_.size(), 0), hidden(parts_.size(), 0);
    for (const AvatarToggle& t : config.toggles)
        for (int k : t.parts)
            if (size_t(k) < parts_.size()) ruled[size_t(k)] = 1, on[size_t(k)] = on[size_t(k)] || t.on;
    for (const AvatarChoice& c : config.choices)   // (a part one of its options shows: shown only while that one is chosen)
        for (size_t o = 0; o < c.fx.size(); ++o)
            for (int k : c.fx[o].parts)
                if (size_t(k) < parts_.size()) ruled[size_t(k)] = 1, on[size_t(k)] = on[size_t(k)] || int(o) == c.value;
    effects([&](const AvatarEffect& fx, float w) {
        if (w < 0.5f) return;
        for (int k : fx.hide)
            if (size_t(k) < hidden.size()) hidden[size_t(k)] = 1;
        for (int k : fx.parts)
            if (size_t(k) < on.size()) on[size_t(k)] = 1;
    });
    for (size_t i = 0; i < parts_.size(); ++i) {
        if (ruled[i]) parts_[i] = on[i];
        if (hidden[i]) parts_[i] = 0;
    }
    return parts_;
}

const std::vector<int>& Avatar::textures() const {
    textures_.assign(gpu ? gpu->model.materials.size() : 0, -1);
    effects([&](const AvatarEffect& fx, float w) {
        if (w < 0.5f) return;
        for (const auto& [mat, t] : fx.textures)
            if (size_t(mat) < textures_.size()) textures_[size_t(mat)] = t;
    });
    return textures_;
}

const std::vector<float>& Avatar::hues() const {
    hues_.assign(gpu ? gpu->model.materials.size() : 0, 0.0f);
    for (const AvatarSlider& s : config.sliders)
        for (int mat : s.hue)
            if (size_t(mat) < hues_.size()) hues_[size_t(mat)] += s.value;
    return hues_;
}

std::vector<ModelLight> Avatar::lights(const std::vector<mat4>& bones) const {
    std::vector<ModelLight> out;
    if (!gpu) return out;
    std::vector<uint8_t> on(config.lights.size(), 0);
    for (size_t i = 0; i < config.lights.size(); ++i) on[i] = config.lights[i].on;
    effects([&](const AvatarEffect& fx, float w) {
        if (w >= 0.5f)
            for (int l : fx.lights)
                if (size_t(l) < on.size()) on[size_t(l)] = 1;
    });
    const Model& m = gpu->model;
    for (size_t i = 0; i < config.lights.size(); ++i) {
        const AvatarLight& l = config.lights[i];
        if (!on[i] || l.bone < 0 || size_t(l.bone) >= bones.size()) continue;
        // where it is at rest (the bone's origin and the offset), moved as the bone is; it points ahead (-Z) as the bone turns
        const float* r = m.bones[size_t(l.bone)].rest;
        const vec3 rest(r[12] + l.offset.x, r[13] + l.offset.y, r[14] + l.offset.z);
        const mat4& b = bones[size_t(l.bone)];
        const vec3 at = b.transformPoint(rest), ahead = b.transformPoint(rest + vec3(0, 0, -1)) - at;
        ModelLight ml;
        ml.kind = l.cone > 0 ? ModelLight::Spot : ModelLight::Point;
        ml.pos = {at.x, at.y, at.z};
        ml.target = {at.x + ahead.x, at.y + ahead.y, at.z + ahead.z};
        std::copy(l.color, l.color + 3, ml.color);
        ml.intensity = l.intensity, ml.range = l.range, ml.cone = l.cone;
        out.push_back(ml);
    }
    return out;
}

std::vector<uint8_t> Avatar::params() const {
    std::vector<uint8_t> b(8, 0);
    for (size_t i = 0; i < config.toggles.size() && i < 64; ++i)
        if (config.toggles[i].on) b[i / 8] |= uint8_t(1u << (i % 8));
    b.push_back(uint8_t(std::min<size_t>(config.sliders.size(), 64)));
    for (size_t i = 0; i < config.sliders.size() && i < 64; ++i) b.push_back(uint8_t(std::clamp(config.sliders[i].value, 0.0f, 1.0f) * 255));
    // (after them, read only by those who know them: the options chosen, the puppets' leaning)
    b.push_back(uint8_t(std::min<size_t>(config.choices.size(), 32)));
    for (size_t i = 0; i < config.choices.size() && i < 32; ++i) b.push_back(uint8_t(std::clamp(config.choices[i].value, 0, 255)));
    b.push_back(uint8_t(std::min<size_t>(config.puppets.size(), 16)));
    for (size_t i = 0; i < config.puppets.size() && i < 16; ++i)
        b.push_back(uint8_t(std::lround(std::clamp(config.puppets[i].x, -1.0f, 1.0f) * 127 + 128))),
            b.push_back(uint8_t(std::lround(std::clamp(config.puppets[i].y, -1.0f, 1.0f) * 127 + 128)));
    b.push_back(uint8_t(std::min<size_t>(config.params.size(), 32)));   // (its own values, last)
    for (size_t i = 0; i < config.params.size() && i < 32; ++i) b.push_back(uint8_t(std::lround(std::clamp(config.params[i].value, 0.0f, 1.0f) * 255)));
    return b;
}

void Avatar::setParams(const std::vector<uint8_t>& b) {
    // (another number of sliders: another avatar's menu, as the default's saved before it was changed; then as it is made)
    if (b.size() < 9 || b[8] != std::min<size_t>(config.sliders.size(), 64)) return;
    for (size_t i = 0; i < config.toggles.size() && i < 64; ++i) config.toggles[i].on = (b[i / 8] >> (i % 8)) & 1;
    const size_t ns = std::min<size_t>(b[8], b.size() - 9);
    for (size_t i = 0; i < config.sliders.size() && i < ns; ++i) config.sliders[i].value = b[9 + i] / 255.0f;
    size_t at = 9 + ns;
    if (at >= b.size()) return;
    const size_t nc = std::min<size_t>(b[at], b.size() - at - 1);
    for (size_t i = 0; i < nc; ++i)
        if (i < config.choices.size()) config.choices[i].value = std::min<int>(b[at + 1 + i], int(config.choices[i].options.size()) - 1);
    at += 1 + nc;
    if (at >= b.size()) return;
    const size_t np = std::min<size_t>(b[at], (b.size() - at - 1) / 2);
    for (size_t i = 0; i < np && i < config.puppets.size(); ++i)
        config.puppets[i].x = (float(b[at + 1 + i * 2]) - 128) / 127, config.puppets[i].y = (float(b[at + 2 + i * 2]) - 128) / 127;
    at += 1 + np * 2;
    if (at >= b.size()) return;
    const size_t nq = std::min<size_t>(b[at], b.size() - at - 1);
    for (size_t i = 0; i < nq && i < config.params.size(); ++i) config.params[i].value = b[at + 1 + i] / 255.0f;
}

void Avatar::setChoice(size_t i, int option) {
    if (i < config.choices.size()) config.choices[i].value = std::clamp(option, 0, int(config.choices[i].options.size()) - 1);
}
void Avatar::setPuppet(size_t i, float x, float y) {
    if (i < config.puppets.size()) config.puppets[i].x = std::clamp(x, -1.0f, 1.0f), config.puppets[i].y = std::clamp(y, -1.0f, 1.0f);
}

void Avatar::setToggle(size_t i, bool on) {
    if (i >= config.toggles.size()) return;
    AvatarToggle& t = config.toggles[i];
    if (on && !t.group.empty())
        for (AvatarToggle& o : config.toggles)
            if (&o != &t && o.group == t.group) o.on = false;
    t.on = on;
}

// ---------------------------------------------------------------- the desktop
Pose desktopPose(const Avatar& a, V3 feet, float yaw, float pitch, bool rightOut, uint8_t posture) {
    Pose p;
    p.root = feet;
    p.yaw = yaw;
    p.posture = posture;
    const AvatarPose* pose = a.posture(posture);
    const float eyeK = pose ? pose->eye : 1, hipsK = pose ? pose->hips : 1;
    const mat4 body = mat4::translate({feet.x, feet.y, feet.z}) * mat4::rotateY(yaw);
    const vec3 eye = body.transformPoint({a.restEye.x, a.restEye.y * eyeK, a.restEye.z});
    p.headPos = {eye.x, eye.y, eye.z};
    p.headRot = quatFromMat(mat4::rotateY(yaw) * mat4::rotateX(pitch * (a.humanoidBody() ? 0.7f : 1.0f)));
    for (int h = 0; h < 2; ++h) {
        vec3 at;
        if (a.humanoidBody()) {   // relaxed: before the hips, a little out, fingers ahead and down
            at = body.transformPoint({(h == 0 ? -1.0f : 1.0f) * a.shoulderWidth * 0.55f, a.hipsHeight * (hipsK + 0.05f), -0.18f});
            p.handRot[h] = quatFromMat(mat4::rotateY(yaw) * mat4::rotateX(-1.1f) * mat4::rotateZ(h == 0 ? -0.3f : 0.3f));
        } else {
            at = body.transformPoint({a.restHand[h].x, a.restHand[h].y, a.restHand[h].z});
            p.handRot[h] = yawQuat(yaw);
        }
        p.handPos[h] = {at.x, at.y, at.z};
    }
    if (rightOut) {   // held out before the eyes, where the view looks
        const mat4 look = mat4::rotateY(yaw) * mat4::rotateX(pitch);
        const vec3 at = eye + look.transformPoint({0.18f, -0.18f, -0.45f});
        p.handPos[1] = {at.x, at.y, at.z};
        p.handRot[1] = quatFromMat(look);
        p.fingers[1][1] = 200;
    }
    p.flags = POSE_LEFT_TRACKED | POSE_RIGHT_TRACKED;
    return p;
}

} // namespace spatia
