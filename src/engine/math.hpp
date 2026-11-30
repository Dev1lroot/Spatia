#pragma once
#include <cmath>

namespace spatia {

struct vec2 { float x = 0, y = 0; };

struct vec3 {
    float x = 0, y = 0, z = 0;
    vec3() = default;
    constexpr vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}
    vec3 operator+(vec3 o) const { return {x + o.x, y + o.y, z + o.z}; }
    vec3 operator-(vec3 o) const { return {x - o.x, y - o.y, z - o.z}; }
    vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    vec3 operator-() const { return {-x, -y, -z}; }
    vec3& operator+=(vec3 o) { x += o.x, y += o.y, z += o.z; return *this; }
};
inline float dot(vec3 a, vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline vec3 cross(vec3 a, vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float length(vec3 a) { return std::sqrt(dot(a, a)); }
inline vec3 normalize(vec3 a) { float l = length(a); return l > 0 ? a * (1.0f / l) : a; }

struct dvec3 {
    double x = 0, y = 0, z = 0;
    dvec3 operator+(dvec3 o) const { return {x + o.x, y + o.y, z + o.z}; }
    dvec3 operator-(dvec3 o) const { return {x - o.x, y - o.y, z - o.z}; }
    dvec3 operator*(double s) const { return {x * s, y * s, z * s}; }
};

// Column-major 4x4 matrix (OpenGL layout).
struct mat4 {
    float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float& operator()(int row, int col) { return m[col * 4 + row]; }
    float operator()(int row, int col) const { return m[col * 4 + row]; }
    mat4 operator*(const mat4& b) const {
        mat4 r;
        for (int c = 0; c < 4; ++c)
            for (int rr = 0; rr < 4; ++rr) {
                float s = 0;
                for (int k = 0; k < 4; ++k) s += (*this)(rr, k) * b(k, c);
                r(rr, c) = s;
            }
        return r;
    }
    vec3 transformPoint(vec3 p) const {
        return {m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12], m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
                m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]};
    }
    static mat4 translate(vec3 t) { mat4 r; r.m[12] = t.x, r.m[13] = t.y, r.m[14] = t.z; return r; }
    static mat4 scale(float s) { mat4 r; r.m[0] = r.m[5] = r.m[10] = s; return r; }
    static mat4 scale(vec3 s) { mat4 r; r.m[0] = s.x, r.m[5] = s.y, r.m[10] = s.z; return r; }   // (each axis its own)
    static mat4 rotateX(float a) { mat4 r; float c = std::cos(a), s = std::sin(a); r(1, 1) = c, r(1, 2) = -s, r(2, 1) = s, r(2, 2) = c; return r; }
    static mat4 rotateY(float a) { mat4 r; float c = std::cos(a), s = std::sin(a); r(0, 0) = c, r(0, 2) = s, r(2, 0) = -s, r(2, 2) = c; return r; }
    static mat4 rotateZ(float a) { mat4 r; float c = std::cos(a), s = std::sin(a); r(0, 0) = c, r(0, 1) = -s, r(1, 0) = s, r(1, 1) = c; return r; }
    static mat4 perspective(float fovy, float aspect, float n, float f) {
        mat4 r;
        float t = 1.0f / std::tan(fovy / 2);
        r.m[0] = t / aspect, r.m[5] = t, r.m[10] = (f + n) / (n - f), r.m[11] = -1;
        r.m[14] = 2 * f * n / (n - f), r.m[15] = 0;
        return r;
    }
    static mat4 ortho(float l, float r_, float b, float t, float n, float f) {
        mat4 r;
        r.m[0] = 2 / (r_ - l), r.m[5] = 2 / (t - b), r.m[10] = -2 / (f - n);
        r.m[12] = -(r_ + l) / (r_ - l), r.m[13] = -(t + b) / (t - b), r.m[14] = -(f + n) / (f - n);
        return r;
    }
    static mat4 lookDir(vec3 eye, vec3 fwd, vec3 up) {
        vec3 f = normalize(fwd), s = normalize(cross(f, up)), u = cross(s, f);
        mat4 r;
        r(0, 0) = s.x, r(0, 1) = s.y, r(0, 2) = s.z;
        r(1, 0) = u.x, r(1, 1) = u.y, r(1, 2) = u.z;
        r(2, 0) = -f.x, r(2, 1) = -f.y, r(2, 2) = -f.z;
        r(0, 3) = -dot(s, eye), r(1, 3) = -dot(u, eye), r(2, 3) = dot(f, eye);
        return r;
    }
};

// A cycled world seen as a globe: a camera-relative point moved round a sphere under the camera, by how far off it is.
// uGlobe.x: the curve, 1 / the sphere's radius (0: flat); uGlobe.y: the camera's height above the sea. All the land
// further than half way round goes to the far side, where it never shows.
// SPATIA_GLOBE_GLSL: render/shaders/common/globe.glsl (#include "common/globe.glsl" in a shader)

// View frustum from a view-projection matrix, for chunk culling.
struct Frustum {
    float p[6][4];
    void from(const mat4& vp) {
        for (int i = 0; i < 3; ++i)
            for (int s = 0; s < 2; ++s) {
                float* pl = p[i * 2 + s];
                float sign = s ? -1.f : 1.f;
                for (int c = 0; c < 4; ++c) pl[c] = vp(3, c) + sign * vp(i, c);
                float l = std::sqrt(pl[0] * pl[0] + pl[1] * pl[1] + pl[2] * pl[2]);
                for (int c = 0; c < 4; ++c) pl[c] /= l;
            }
    }
    bool sphere(vec3 c, float r) const {
        for (auto& pl : p)
            if (pl[0] * c.x + pl[1] * c.y + pl[2] * c.z + pl[3] < -r) return false;
        return true;
    }
};

} // namespace spatia
