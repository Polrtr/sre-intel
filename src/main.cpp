#include "sre/framebuffer.hpp"

#include <iostream>

int main() {
    try {
        constexpr int width = 640;
        constexpr int height = 360;

        sre::Framebuffer framebuffer(width, height);
        framebuffer.clear({18, 22, 32});

        // A simple scene made from CPU-rasterized triangles.
        framebuffer.fill_triangle(
            {width * 0.50f, height * 0.12f},
            {width * 0.18f, height * 0.82f},
            {width * 0.82f, height * 0.82f},
            {60, 170, 230}
        );

        framebuffer.fill_triangle(
            {width * 0.50f, height * 0.30f},
            {width * 0.38f, height * 0.58f},
            {width * 0.62f, height * 0.58f},
            {245, 190, 70}
        );

        const char* output = "sre-intel-output.ppm";
        if (!framebuffer.write_ppm(output)) {
            std::cerr << "Error: could not write " << output << '\n';
            return 1;
        }

        std::cout << "SRE-INTEL CPU renderer initialized\n"
                  << "Resolution: " << width << "x" << height << '\n'
                  << "Output: " << output << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Fatal error: " << error.what() << '\n';
        return 1;
    }
}
