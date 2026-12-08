#pragma once

#include <array>
#include <vector>

namespace sre {

struct Vec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

struct Vec4 {
    float x = 0.0f, y = 0.0f, z = 0.0f, w = 1.0f;
};

struct Mat4 {
    // Row-major matrix, multiplied by column vectors.
    float m[4][4]{};

    static Mat4 identity() noexcept;
    static Mat4 translation(float x, float y, float z) noexcept;
    static Mat4 scale(float x, float y, float z) noexcept;
    Vec4 transform(const Vec4& v) const noexcept;
};

Mat4 operator*(const Mat4& a, const Mat4& b) noexcept;

// Clip-space convention: -w <= x,y <= w and 0 <= z <= w.
// This is the Direct3D/Vulkan depth range. API adapters must normalize
// their source convention before calling this function.
using ClippedTriangle = std::array<Vec4, 3>;
std::vector<ClippedTriangle> clip_triangle(const ClippedTriangle& triangle);

} // namespace sre
