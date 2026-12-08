#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace sre {

struct Color {
    std::uint8_t r = 0;
    std::uint8_t g = 0;
    std::uint8_t b = 0;
};

// Screen-space position plus normalized depth. Smaller depth values are nearer.
struct Vertex {
    float x = 0.0f;
    float y = 0.0f;
    float depth = 1.0f;
};

class Framebuffer {
public:
    Framebuffer(int width, int height,
                std::size_t memory_limit_bytes =
                    std::numeric_limits<std::size_t>::max());

    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }

    void clear(Color color) noexcept;
    void put_pixel(int x, int y, Color color) noexcept;

    // Draws a depth-tested triangle and returns the number of pixels written.
    std::size_t draw_triangle(const Vertex& a,
                              const Vertex& b,
                              const Vertex& c,
                              Color color) noexcept;

    bool read_pixel(int x, int y, Color& result) const noexcept;
    bool read_depth(int x, int y, float& result) const noexcept;

    std::size_t memory_usage_bytes() const noexcept;
    bool write_ppm(const std::string& path) const;

private:
    std::size_t index_of(int x, int y) const noexcept;

    int width_;
    int height_;
    std::vector<Color> pixels_;
    std::vector<float> depth_buffer_;
};

} // namespace sre
