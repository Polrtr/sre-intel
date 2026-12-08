#include "sre/framebuffer.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <stdexcept>

namespace sre {
namespace {

float edge_function(const Vec2& a, const Vec2& b, const Vec2& p) {
    return (p.x - a.x) * (b.y - a.y) -
           (p.y - a.y) * (b.x - a.x);
}

} // namespace

Framebuffer::Framebuffer(int width, int height)
    : width_(width), height_(height) {
    if (width <= 0 || height <= 0) {
        throw std::invalid_argument("Framebuffer dimensions must be positive");
    }

    const auto count = static_cast<std::size_t>(width) *
                       static_cast<std::size_t>(height);
    pixels_.resize(count);
}

void Framebuffer::clear(Color color) {
    std::fill(pixels_.begin(), pixels_.end(), color);
}

void Framebuffer::put_pixel(int x, int y, Color color) {
    if (x < 0 || y < 0 || x >= width_ || y >= height_) {
        return;
    }

    const auto index = static_cast<std::size_t>(y) *
                       static_cast<std::size_t>(width_) +
                       static_cast<std::size_t>(x);
    pixels_[index] = color;
}

void Framebuffer::fill_triangle(Vec2 a, Vec2 b, Vec2 c, Color color) {
    const float area = edge_function(a, b, c);
    if (std::abs(area) < std::numeric_limits<float>::epsilon()) {
        return;
    }

    const int min_x = std::max(0, static_cast<int>(
        std::floor(std::min({a.x, b.x, c.x}))));
    const int min_y = std::max(0, static_cast<int>(
        std::floor(std::min({a.y, b.y, c.y}))));
    const int max_x = std::min(width_ - 1, static_cast<int>(
        std::ceil(std::max({a.x, b.x, c.x}))));
    const int max_y = std::min(height_ - 1, static_cast<int>(
        std::ceil(std::max({a.y, b.y, c.y}))));

    const bool positive_area = area > 0.0f;

    for (int y = min_y; y <= max_y; ++y) {
        for (int x = min_x; x <= max_x; ++x) {
            const Vec2 p{static_cast<float>(x) + 0.5f,
                         static_cast<float>(y) + 0.5f};

            const float w0 = edge_function(b, c, p);
            const float w1 = edge_function(c, a, p);
            const float w2 = edge_function(a, b, p);

            const bool inside = positive_area
                ? (w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f)
                : (w0 <= 0.0f && w1 <= 0.0f && w2 <= 0.0f);

            if (inside) {
                put_pixel(x, y, color);
            }
        }
    }
}

bool Framebuffer::write_ppm(const std::string& path) const {
    std::ofstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }

    file << "P6\n" << width_ << ' ' << height_ << "\n255\n";
    for (const Color& pixel : pixels_) {
        file.put(static_cast<char>(pixel.r));
        file.put(static_cast<char>(pixel.g));
        file.put(static_cast<char>(pixel.b));
    }

    return file.good();
}

} // namespace sre
