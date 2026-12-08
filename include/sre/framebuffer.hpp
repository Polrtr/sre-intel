#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sre {

struct Color {
    std::uint8_t r = 0;
    std::uint8_t g = 0;
    std::uint8_t b = 0;
};

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

class Framebuffer {
public:
    Framebuffer(int width, int height);

    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }

    void clear(Color color);
    void put_pixel(int x, int y, Color color);
    void fill_triangle(Vec2 a, Vec2 b, Vec2 c, Color color);

    bool write_ppm(const std::string& path) const;

private:
    int width_;
    int height_;
    std::vector<Color> pixels_;
};

} // namespace sre
