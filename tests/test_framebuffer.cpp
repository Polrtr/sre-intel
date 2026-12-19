#include "sre/framebuffer.hpp"
#include "sre/image.hpp"

using namespace sre;

// Framebuffer + PNG codec tests

#include <cmath>
#include <fstream>
#include <iostream>
#include <vector>

namespace {

int failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void test_write_ppm() {
    sre::Framebuffer fb(4, 4);
    fb.clear({10, 20, 30, 255});
    expect(fb.write_ppm("sre_tests-framebuffer.ppm"), "PPM write succeeds");
    std::ifstream file("sre_tests-framebuffer.ppm", std::ios::binary);
    expect(file.good(), "PPM file exists");
    std::string header;
    std::getline(file, header);
    expect(header == "P6", "PPM magic is P6");
    file.close();
}

void test_png_round_trip() {
    sre::Framebuffer fb(8, 8);
    fb.clear({10, 20, 30, 255});
    // Draw a contrasting pixel so the round trip is not a flat colour.
    fb.put_pixel(3, 3, {255, 128, 64, 255});

    expect(fb.write_png("sre_tests-framebuffer.png"), "PNG write succeeds");

    sre::Image img;
    const auto r = sre::decode_png("sre_tests-framebuffer.png", img);
    expect(r.ok, "PNG decode succeeds");
    expect(img.width == 8 && img.height == 8, "decoded size matches");
    // Row pitch is width*4; check the clear colour at (0,0).
    const std::uint8_t* p =
        img.rgba8.data() + static_cast<std::size_t>(3) * img.row_pitch +
        3 * 4;
    expect(p[0] == 255 && p[1] == 128 && p[2] == 64 && p[3] == 255,
           "contrasting pixel survives encode/decode");
    const std::uint8_t* q = img.rgba8.data();
    expect(q[0] == 10 && q[1] == 20 && q[2] == 30 && q[3] == 255,
           "clear colour survives encode/decode");
}

void test_read_pixel_and_depth() {
    sre::Framebuffer fb(16, 16);
    fb.clear({1, 2, 3, 4});
    sre::Color color{};
    float depth = 0.0f;
    expect(fb.read_pixel(7, 7, color), "read_pixel in bounds");
    expect(!fb.read_pixel(16, 7, color), "read_pixel out of bounds rejected");
    expect(color.r == 1 && color.g == 2 && color.b == 3 && color.a == 4,
           "read_pixel returns clear colour");
    expect(fb.read_depth(7, 7, depth), "read_depth in bounds");
    expect(std::isinf(depth), "cleared depth is infinity");
    expect(fb.memory_usage_bytes() == 16u * 16u * 8u, "memory accounting");
}

} // namespace

int main() {
    test_write_ppm();
    test_png_round_trip();
    test_read_pixel_and_depth();

    if (failures != 0) {
        std::cerr << failures << " framebuffer test(s) failed\n";
        return 1;
    }
    std::cout << "All framebuffer tests passed\n";
    return 0;
}
