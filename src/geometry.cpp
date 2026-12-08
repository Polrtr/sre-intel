#include "sre/geometry.hpp"

#include <algorithm>
#include <cmath>

namespace sre {

Mat4 Mat4::identity() noexcept {
    Mat4 out{};
    for (int i = 0; i < 4; ++i) out.m[i][i] = 1.0f;
    return out;
}

Mat4 Mat4::translation(float x, float y, float z) noexcept {
    Mat4 out = identity();
    out.m[0][3] = x; out.m[1][3] = y; out.m[2][3] = z;
    return out;
}

Mat4 Mat4::scale(float x, float y, float z) noexcept {
    Mat4 out{};
    out.m[0][0] = x; out.m[1][1] = y; out.m[2][2] = z; out.m[3][3] = 1.0f;
    return out;
}

Vec4 Mat4::transform(const Vec4& v) const noexcept {
    const float a[4]{v.x, v.y, v.z, v.w};
    float r[4]{};
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col)
            r[row] += m[row][col] * a[col];
    return {r[0], r[1], r[2], r[3]};
}

Mat4 operator*(const Mat4& a, const Mat4& b) noexcept {
    Mat4 out{};
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            for (int k = 0; k < 4; ++k)
                out.m[r][c] += a.m[r][k] * b.m[k][c];
    return out;
}

namespace {
float plane_distance(const Vec4& v, int plane) noexcept {
    switch (plane) {
    case 0: return v.x + v.w; // left
    case 1: return v.w - v.x; // right
    case 2: return v.y + v.w; // bottom
    case 3: return v.w - v.y; // top
    case 4: return v.z;       // near
    default: return v.w - v.z; // far
    }
}
Vec4 interpolate(const Vec4& a, const Vec4& b, float t) noexcept {
    return {a.x + (b.x-a.x)*t, a.y + (b.y-a.y)*t,
            a.z + (b.z-a.z)*t, a.w + (b.w-a.w)*t};
}
} // namespace

std::vector<ClippedTriangle> clip_triangle(const ClippedTriangle& triangle) {
    std::vector<Vec4> polygon(triangle.begin(), triangle.end());
    std::vector<Vec4> output;
    output.reserve(9);

    for (int plane = 0; plane < 6 && !polygon.empty(); ++plane) {
        output.clear();
        Vec4 previous = polygon.back();
        float previous_distance = plane_distance(previous, plane);
        bool previous_inside = previous_distance >= 0.0f;

        for (const Vec4& current : polygon) {
            const float current_distance = plane_distance(current, plane);
            const bool current_inside = current_distance >= 0.0f;
            if (current_inside != previous_inside) {
                const float denominator = previous_distance - current_distance;
                if (std::abs(denominator) > 1.0e-20f) {
                    const float t = previous_distance / denominator;
                    output.push_back(interpolate(previous, current, t));
                }
            }
            if (current_inside) output.push_back(current);
            previous = current;
            previous_distance = current_distance;
            previous_inside = current_inside;
        }
        polygon.swap(output);
    }

    std::vector<ClippedTriangle> result;
    if (polygon.size() < 3) return result;
    result.reserve(polygon.size() - 2);
    for (std::size_t i = 1; i + 1 < polygon.size(); ++i)
        result.push_back({polygon[0], polygon[i], polygon[i + 1]});
    return result;
}

} // namespace sre
