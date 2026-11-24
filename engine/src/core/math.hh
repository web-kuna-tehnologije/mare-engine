// Math types for the C++ translation units.
//
// The unported C code uses the v3 framework's vecmath types; C++ code never includes v3.h,
// so these mirror the exact layouts (vec3 = {x,y,z}, mat44 = four vec4 rows) and the values
// cross the C ABI by value, both ways. The static_asserts below are the contract.
//
// Defined at global scope (not in a namespace) because the legacy C headers - render.h,
// camera.h - name them unqualified; mare::core aliases them for new code. A C++ TU must
// include this before any legacy header that uses vec3/mat44, and must not include v3.h.

#ifndef MARE_CORE_MATH_HH
#define MARE_CORE_MATH_HH

#ifdef MATH_H   // v3's ext-vecmath/api.h guard
#error "core/math.hh and v3's math cannot be mixed in one translation unit"
#endif

#include <cmath>

struct vec2 {
    float x = 0, y = 0;
    constexpr vec2() = default;
    constexpr vec2(float x_, float y_) : x(x_), y(y_) {}
};

struct vec3 {
    float x = 0, y = 0, z = 0;
    constexpr vec3() = default;
    constexpr vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}
};

struct vec4 {
    float x = 0, y = 0, z = 0, w = 0;
    constexpr vec4() = default;
    constexpr vec4(float x_, float y_, float z_, float w_) : x(x_), y(y_), z(z_), w(w_) {}
};

struct mat22 { vec2 x, y; };            // rows, like vecmath
struct mat33 { vec3 x, y, z; };
struct mat44 { vec4 x, y, z, w; };

static_assert(sizeof(vec2) == 2 * sizeof(float) && sizeof(vec3) == 3 * sizeof(float)
           && sizeof(vec4) == 4 * sizeof(float) && sizeof(mat44) == 16 * sizeof(float),
              "must stay layout-identical to v3's vecmath types (values cross the C ABI)");

constexpr vec3 operator+(vec3 a, vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
constexpr vec3 operator-(vec3 a, vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
constexpr vec3 operator*(vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
constexpr vec3 operator*(float s, vec3 a) { return a * s; }

// the handful of helpers the C code takes from v3's api.h, same names and meaning
constexpr vec3  lerp3(vec3 a, vec3 b, float t) { return a + (b - a) * t; }
constexpr float dot3(vec3 a, vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
constexpr vec3  cross3(vec3 a, vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float    len3(vec3 a) { return std::sqrt(dot3(a, a)); }
inline vec3     norm3(vec3 a) { float l = len3(a); return l > 0 ? a * (1.f / l) : vec3{}; }

// 0.23.8 (todo 429): the vector and matrix helpers the game took from v3's vecmath, with the
// same names and the same row-vector convention (a matrix holds four row vec4s, a point is a
// row vector, and `a_mul_b` is "a then b"). These are the last thing the framework was keeping
// the game for; the layouts above already matched it exactly.
constexpr vec3 scale3(vec3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
constexpr vec3 add3(vec3 a, vec3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
constexpr vec3 sub3(vec3 a, vec3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }

constexpr mat44 mat44_identity() {
    return { vec4{1,0,0,0}, vec4{0,1,0,0}, vec4{0,0,1,0}, vec4{0,0,0,1} };
}
constexpr mat44 mat44_transpose(mat44 m) {
    return { vec4{m.x.x, m.y.x, m.z.x, m.w.x}, vec4{m.x.y, m.y.y, m.z.y, m.w.y},
             vec4{m.x.z, m.y.z, m.z.z, m.w.z}, vec4{m.x.w, m.y.w, m.z.w, m.w.w} };
}
constexpr vec4 mat44_mul_vec4(mat44 a, vec4 b) {
    return { a.x.x * b.x + a.x.y * b.y + a.x.z * b.z + a.x.w * b.w,
             a.y.x * b.x + a.y.y * b.y + a.y.z * b.z + a.y.w * b.w,
             a.z.x * b.x + a.z.y * b.y + a.z.z * b.z + a.z.w * b.w,
             a.w.x * b.x + a.w.y * b.y + a.w.z * b.z + a.w.w * b.w };
}
inline mat44 mat44_mul_mat44(mat44 a, mat44 b) {
    const float *A = &a.x.x, *B = &b.x.x;
    mat44 o{}; float *O = &o.x.x;
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) {
        float v = 0.f;
        for (int k = 0; k < 4; ++k) v += A[r * 4 + k] * B[k * 4 + c];
        O[r * 4 + c] = v;
    }
    return o;
}
// right-handed off-centre orthographic, zero-to-one depth - v3's exact matrix (shadow maps)
constexpr mat44 mat44_ortho_off_center_rh(float l, float r, float b, float t, float zn, float zf) {
    return { vec4{ 2.0f / (r - l), 0, 0, 0 }, vec4{ 0, 2.0f / (t - b), 0, 0 },
             vec4{ 0, 0, 1.0f / (zn - zf), 0 },
             vec4{ (l + r) / (l - r), (t + b) / (b - t), zn / (zn - zf), 1.0f } };
}
// right-handed look-at and perspective, v3's exact matrices (its lookat44 / perspective44)
inline mat44 mat44_look_at_rh(vec3 eye, vec3 at, vec3 up) {
    vec3 z = norm3(sub3(eye, at));
    vec3 x = norm3(cross3(up, z));
    vec3 y = cross3(z, x);
    return { vec4{ x.x, y.x, z.x, 0.f }, vec4{ x.y, y.y, z.y, 0.f }, vec4{ x.z, y.z, z.z, 0.f },
             vec4{ -dot3(x, eye), -dot3(y, eye), -dot3(z, eye), 1.f } };
}
inline mat44 mat44_perspective_fov_rh(float fovy, float aspect, float zn, float zf) {
    float ys = 1.0f / std::tan(fovy * 0.5f), xs = ys / aspect;
    return { vec4{ xs, 0, 0, 0 }, vec4{ 0, ys, 0, 0 },
             vec4{ 0, 0, zf / (zn - zf), -1.f }, vec4{ 0, 0, zn * zf / (zn - zf), 0 } };
}
inline mat44 lookat44(vec3 eye, vec3 at, vec3 up) { return mat44_look_at_rh(eye, at, up); }
inline mat44 perspective44(float fovy_radians, float aspect, float zn, float zf) { return mat44_perspective_fov_rh(fovy_radians, aspect, zn, zf); }
inline mat44 ortho44(float l, float r, float b, float t, float zn, float zf) { return mat44_ortho_off_center_rh(l, r, b, t, zn, zf); }

inline float mat44_determinant(mat44 m) {
    const float *M = &m.x.x;
    auto minor3 = [&](int r0, int r1, int r2, int c0, int c1, int c2) {
        return M[r0*4+c0] * (M[r1*4+c1] * M[r2*4+c2] - M[r1*4+c2] * M[r2*4+c1])
             - M[r0*4+c1] * (M[r1*4+c0] * M[r2*4+c2] - M[r1*4+c2] * M[r2*4+c0])
             + M[r0*4+c2] * (M[r1*4+c0] * M[r2*4+c1] - M[r1*4+c1] * M[r2*4+c0]);
    };
    return M[0] * minor3(1,2,3, 1,2,3) - M[1] * minor3(1,2,3, 0,2,3)
         + M[2] * minor3(1,2,3, 0,1,3) - M[3] * minor3(1,2,3, 0,1,2);
}
// out = m^-1 (adjugate / determinant); returns 0 for a singular matrix, as v3's did
inline int mat44_inverse(mat44 *out, float *out_det, mat44 m) {
    float d = mat44_determinant(m);
    if (out_det) *out_det = d;
    if (d == 0.0f || !out) return d != 0.0f;
    const float *M = &m.x.x;
    mat44 r{}; float *O = &r.x.x;
    auto cof = [&](int row, int col) {                     // cofactor of (row, col)
        int r0 = (row + 1) & 3, r1 = (row + 2) & 3, r2 = (row + 3) & 3;
        int c0 = (col + 1) & 3, c1 = (col + 2) & 3, c2 = (col + 3) & 3;
        float v = M[r0*4+c0] * (M[r1*4+c1] * M[r2*4+c2] - M[r1*4+c2] * M[r2*4+c1])
                - M[r0*4+c1] * (M[r1*4+c0] * M[r2*4+c2] - M[r1*4+c2] * M[r2*4+c0])
                + M[r0*4+c2] * (M[r1*4+c0] * M[r2*4+c1] - M[r1*4+c1] * M[r2*4+c0]);
        return ((row + col) & 1) ? -v : v;                 // the cyclic pick already reorders; sign by parity
    };
    for (int row = 0; row < 4; ++row) for (int col = 0; col < 4; ++col)
        O[col * 4 + row] = cof(row, col) / d;              // adjugate: transpose of the cofactors
    *out = r;
    return 1;
}

namespace mare::core {
using ::vec2; using ::vec3; using ::vec4;
using ::mat22; using ::mat33; using ::mat44;
} // namespace mare::core

#endif
