// Skeleton math: rotations, poses and matrices. Row vector: point * matrix, translation in the last row.
#pragma once
#include "engine/physics/collision.h"
#include <algorithm>
#include <array>
#include <cmath>

struct Quat { float x = 0, y = 0, z = 0, w = 1; };

struct Bone {
    Quat r;
    Vec3 t, s;
};

using Matrix = std::array<float, 16>;

inline constexpr size_t kMaxBones = 256;  // of one model; the same number is in model_shader.h
using BoneMatrices = std::array<Matrix, kMaxBones>;

inline Quat operator*(Quat a, Quat b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

inline Quat inverse(Quat q) { return {-q.x, -q.y, -q.z, q.w}; }

inline Quat normal(Quat q) {
    const float n = 1 / std::sqrt(std::max(1e-12f, q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w));
    return {q.x * n, q.y * n, q.z * n, q.w * n};
}

inline Quat mix(Quat a, Quat b, float k) {
    const float s = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0 ? -k : k, j = 1 - k;
    return normal({a.x * j + b.x * s, a.y * j + b.y * s, a.z * j + b.z * s, a.w * j + b.w * s});
}

// Blend with a chosen side: d goes from a to b and may be more than half a turn; k is its fraction.
inline Quat partOfLap(Quat d, float k) {
    const float s = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    if (s < 1e-5f) return {};
    const float m = std::atan2(s, d.w) * k, f = std::sin(m) / s;
    return {d.x * f, d.y * f, d.z * f, std::cos(m)};
}

inline Bone mix(const Bone& a, const Bone& b, float k) {
    return {mix(a.r, b.r, k), a.t + (b.t - a.t) * k, a.s + (b.s - a.s) * k};
}

inline Matrix matrix(const Bone& o) {
    const Quat q = o.r;
    const float x = q.x, y = q.y, z = q.z, w = q.w;
    return {(1 - 2 * (y * y + z * z)) * o.s.x, 2 * (x * y + z * w) * o.s.x, 2 * (x * z - y * w) * o.s.x, 0,
        2 * (x * y - z * w) * o.s.y, (1 - 2 * (x * x + z * z)) * o.s.y, 2 * (y * z + x * w) * o.s.y, 0,
        2 * (x * z + y * w) * o.s.z, 2 * (y * z - x * w) * o.s.z, (1 - 2 * (x * x + y * y)) * o.s.z, 0, o.t.x, o.t.y, o.t.z, 1};
}

// Bone inside its parent, as Unreal composes them (FTransform): scales multiply axis by axis. Composing by matrix skews the piece
// when the scale is not equal on the three axes (the Evori creature, which stretches and flattens while flying).
inline Bone inside(const Bone& f, const Bone& p) {
    const Vec3 t{f.t.x * p.s.x, f.t.y * p.s.y, f.t.z * p.s.z};
    const Matrix m = matrix({p.r, p.t, {1, 1, 1}});
    return {p.r * f.r, {t.x * m[0] + t.y * m[4] + t.z * m[8] + p.t.x, t.x * m[1] + t.y * m[5] + t.z * m[9] + p.t.y,
        t.x * m[2] + t.y * m[6] + t.z * m[10] + p.t.z}, {f.s.x * p.s.x, f.s.y * p.s.y, f.s.z * p.s.z}};
}

inline Matrix operator*(const Matrix& a, const Matrix& b) {
    Matrix r{};
    for (int l = 0; l < 4; l++)
        for (int c = 0; c < 4; c++)
            for (int k = 0; k < 4; k++) r[l * 4 + c] += a[l * 4 + k] * b[k * 4 + c];
    return r;
}

inline Matrix rigidInverse(const Matrix& m) {
    // rotation plus translation, with per-axis scale
    Matrix r{m[0], m[4], m[8], 0, m[1], m[5], m[9], 0, m[2], m[6], m[10], 0, 0, 0, 0, 1};
    for (int l = 0; l < 3; l++) {
        const float q = m[l * 4] * m[l * 4] + m[l * 4 + 1] * m[l * 4 + 1] + m[l * 4 + 2] * m[l * 4 + 2];
        if (q > 1e-12f && std::fabs(q - 1) > 1e-4f)
            for (int c = 0; c < 3; c++) r[c * 4 + l] /= q;
    }
    for (int c = 0; c < 3; c++) r[12 + c] = -(m[12] * r[c] + m[13] * r[4 + c] + m[14] * r[8 + c]);
    return r;
}

// The same space seen in a mirror that stands on its forward and up axes: how the left hand is made.
inline Matrix mirrored(Matrix m) {
    for (size_t c = 4; c < 7; c++) m[c] = -m[c];
    return m;
}

inline bool isMirrored(const Matrix& m) {
    return m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8]) < 0;
}

inline Quat spinOf(const Matrix& of) {
    // rotation only, no scale and no mirror
    const Matrix m = isMirrored(of) ? mirrored(of) : of;
    float a[3][3];
    for (int l = 0; l < 3; l++) {
        const float n = 1 / std::max(1e-6f, std::sqrt(m[l * 4] * m[l * 4] + m[l * 4 + 1] * m[l * 4 + 1] + m[l * 4 + 2]
            * m[l * 4 + 2]));
        for (int c = 0; c < 3; c++) a[l][c] = m[l * 4 + c] * n;
    }
    const float t = a[0][0] + a[1][1] + a[2][2];
    if (t > 0) {
        const float s = std::sqrt(t + 1) * 2;
        return {(a[1][2] - a[2][1]) / s, (a[2][0] - a[0][2]) / s, (a[0][1] - a[1][0]) / s, s / 4};
    }
    const int i = a[0][0] > a[1][1] ? (a[0][0] > a[2][2] ? 0 : 2) : (a[1][1] > a[2][2] ? 1 : 2), j = (i + 1) % 3,
        k = (i + 2) % 3;
    const float s = std::sqrt(std::max(1e-9f, 1 + a[i][i] - a[j][j] - a[k][k])) * 2;
    float q[3];
    q[i] = s / 4;
    q[j] = (a[i][j] + a[j][i]) / s;
    q[k] = (a[i][k] + a[k][i]) / s;
    return normal({q[0], q[1], q[2], (a[j][k] - a[k][j]) / s});
}

inline Vec3 transformPoint(const Vec3& p, const Matrix& m) {
    return {p.x * m[0] + p.y * m[4] + p.z * m[8] + m[12], p.x * m[1] + p.y * m[5] + p.z * m[9] + m[13],
        p.x * m[2] + p.y * m[6] + p.z * m[10] + m[14]};
}
