#include "sre/framebuffer.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <stdexcept>

namespace sre {
namespace {

std::size_t checked_pixel_count(int width, int height,
                                std::size_t memory_limit_bytes) {
    if (width <= 0 || height <= 0) {
        throw std::invalid_argument("Framebuffer dimensions must be positive");
    }

    const auto w = static_cast<std::size_t>(width);
    const auto h = static_cast<std::size_t>(height);
    if (w > std::numeric_limits<std::size_t>::max() / h) {
        throw std::length_error("Framebuffer dimensions overflow addressable memory");
    }

    const std::size_t pixel_count = w * h;
    constexpr std::size_t bytes_per_pixel = sizeof(Color) + sizeof(float);
    if (pixel_count >
        std::numeric_limits<std::size_t>::max() / bytes_per_pixel) {
        throw std::length_error("Framebuffer byte size overflows addressable memory");
    }
    const std::size_t required_bytes = pixel_count * bytes_per_pixel;
    if (required_bytes > memory_limit_bytes) {
        throw std::length_error(
            "Framebuffer allocation exceeds the supplied SRE-INTEL memory budget");
    }
    return pixel_count;
}

double edge_function(const Vertex& a,
                     const Vertex& b,
                     double px,
                     double py) noexcept {
    return (px - static_cast<double>(a.x)) *
               (static_cast<double>(b.y) - static_cast<double>(a.y)) -
           (py - static_cast<double>(a.y)) *
               (static_cast<double>(b.x) - static_cast<double>(a.x));
}

bool finite_vertex(const Vertex& vertex) noexcept {
    return std::isfinite(vertex.x) && std::isfinite(vertex.y) &&
           std::isfinite(vertex.depth);
}

} // namespace

Framebuffer::Framebuffer(int width, int height,
                         std::size_t memory_limit_bytes)
    : width_(width),
      height_(height),
      pixels_(checked_pixel_count(width, height, memory_limit_bytes)),
      depth_buffer_(pixels_.size(),
                    std::numeric_limits<float>::infinity()) {}

std::size_t Framebuffer::index_of(int x, int y) const noexcept {
    return static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) +
           static_cast<std::size_t>(x);
}

void Framebuffer::clear(Color color) noexcept {
    std::fill(pixels_.begin(), pixels_.end(), color);
    std::fill(depth_buffer_.begin(), depth_buffer_.end(),
              std::numeric_limits<float>::infinity());
}

void Framebuffer::put_pixel(int x, int y, Color color) noexcept {
    if (x < 0 || y < 0 || x >= width_ || y >= height_) {
        return;
    }
    pixels_[index_of(x, y)] = color;
}

std::size_t Framebuffer::draw_triangle(const Vertex& a,
                                       const Vertex& b,
                                       const Vertex& c,
                                       Color color) noexcept {
    if (!finite_vertex(a) || !finite_vertex(b) || !finite_vertex(c)) {
        return 0;
    }

    const double area = edge_function(a, b, c.x, c.y);
    if (!std::isfinite(area) || std::abs(area) <= 1.0e-12) {
        return 0;
    }

    const double min_vertex_x = std::min({static_cast<double>(a.x),
                                          static_cast<double>(b.x),
                                          static_cast<double>(c.x)});
    const double min_vertex_y = std::min({static_cast<double>(a.y),
                                          static_cast<double>(b.y),
                                          static_cast<double>(c.y)});
    const double max_vertex_x = std::max({static_cast<double>(a.x),
                                          static_cast<double>(b.x),
                                          static_cast<double>(c.x)});
    const double max_vertex_y = std::max({static_cast<double>(a.y),
                                          static_cast<double>(b.y),
                                          static_cast<double>(c.y)});

    // Pixel centers are at n + 0.5. Clamp in floating point before conversion
    // so very large, but finite, coordinates cannot overflow an int cast.
    const double min_x_f = std::max(0.0, std::ceil(min_vertex_x - 0.5));
    const double min_y_f = std::max(0.0, std::ceil(min_vertex_y - 0.5));
    const double max_x_f = std::min(static_cast<double>(width_ - 1),
                                    std::floor(max_vertex_x - 0.5));
    const double max_y_f = std::min(static_cast<double>(height_ - 1),
                                    std::floor(max_vertex_y - 0.5));

    if (min_x_f > max_x_f || min_y_f > max_y_f) {
        return 0;
    }

    const int min_x = static_cast<int>(min_x_f);
    const int min_y = static_cast<int>(min_y_f);
    const int max_x = static_cast<int>(max_x_f);
    const int max_y = static_cast<int>(max_y_f);
    const bool positive_area = area > 0.0;

    std::size_t written = 0;
    for (int y = min_y; y <= max_y; ++y) {
        for (int x = min_x; x <= max_x; ++x) {
            const double sample_x = static_cast<double>(x) + 0.5;
            const double sample_y = static_cast<double>(y) + 0.5;

            const double w0 = edge_function(b, c, sample_x, sample_y);
            const double w1 = edge_function(c, a, sample_x, sample_y);
            const double w2 = edge_function(a, b, sample_x, sample_y);

            const bool inside = positive_area
                ? (w0 >= 0.0 && w1 >= 0.0 && w2 >= 0.0)
                : (w0 <= 0.0 && w1 <= 0.0 && w2 <= 0.0);
            if (!inside) {
                continue;
            }

            const double inverse_area = 1.0 / area;
            const double depth =
                (w0 * static_cast<double>(a.depth) +
                 w1 * static_cast<double>(b.depth) +
                 w2 * static_cast<double>(c.depth)) * inverse_area;
            if (!std::isfinite(depth)) {
                continue;
            }

            const std::size_t index = index_of(x, y);
            if (depth < static_cast<double>(depth_buffer_[index])) {
                depth_buffer_[index] = static_cast<float>(depth);
                pixels_[index] = color;
                ++written;
            }
        }
    }

    return written;
}

bool Framebuffer::read_pixel(int x, int y, Color& result) const noexcept {
    if (x < 0 || y < 0 || x >= width_ || y >= height_) {
        return false;
    }
    result = pixels_[index_of(x, y)];
    return true;
}

bool Framebuffer::read_depth(int x, int y, float& result) const noexcept {
    if (x < 0 || y < 0 || x >= width_ || y >= height_) {
        return false;
    }
    result = depth_buffer_[index_of(x, y)];
    return true;
}

std::size_t Framebuffer::memory_usage_bytes() const noexcept {
    return pixels_.size() * sizeof(Color) +
           depth_buffer_.size() * sizeof(float);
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
