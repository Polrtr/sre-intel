#pragma once

// CPU framebuffer: RGBA8 colour buffer + float depth (Z) buffer, with
// checked dimensions and explicit memory accounting.
// Extended from the original SRE-INTEL framebuffer (RGB + Z) to RGBA8 so
// the CPU backend can output full colour and the single-frame pipeline can
// write a real PNG. Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include "sre/core.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace sre {

class Framebuffer {
public:
    Framebuffer(int width, int height);

    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }

    void clear(Color color) noexcept;
    void put_pixel(int x, int y, Color color) noexcept;

    // Direct pixel/depth access used by the CPU backend (bounds-checked;
    // returns false outside the framebuffer).
    bool pixel(int x, int y, Color& result) const noexcept;
    bool depth(int x, int y, float& result) const noexcept;
    Color& pixel_ref(int x, int y) noexcept;
    float& depth_ref(int x, int y) noexcept;

    // Draws a depth-tested, solid-colour triangle and returns the number of
    // pixels written. Kept for the legacy IR and the unit tests.
    std::size_t draw_triangle(const Vertex& a,
                              const Vertex& b,
                              const Vertex& c,
                              Color color) noexcept;

    bool read_pixel(int x, int y, Color& result) const noexcept;
    bool read_depth(int x, int y, float& result) const noexcept;

    std::size_t memory_usage_bytes() const noexcept;

    bool write_ppm(const std::string& path) const;
    bool write_png(const std::string& path) const;

    const std::vector<Color>& pixels() const noexcept { return pixels_; }
    const std::vector<float>& depth_buffer() const noexcept {
        return depth_buffer_;
    }
    std::vector<float>& depth_buffer_mutable() noexcept {
        return depth_buffer_;
    }

private:
    std::size_t index_of(int x, int y) const noexcept;

    int width_;
    int height_;
    std::vector<Color> pixels_;
    std::vector<float> depth_buffer_;
};

} // namespace sre
