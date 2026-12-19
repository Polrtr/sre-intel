#include "sre/runtime.hpp"
#include "sre/image.hpp"

using namespace sre;

// Single-frame end-to-end tests

#include <cmath>
#include <fstream>
#include <iostream>

namespace {

int failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

// Returns true if the PNG at path decodes to the expected size and contains
// at least one non-black pixel.
bool output_is_real(const std::string& path, int w, int h) {
    sre::Image img;
    const auto r = sre::decode_png(path, img);
    if (!r.ok) return false;
    if (img.width != w || img.height != h) return false;
    const std::size_t stride = img.row_pitch;
    for (int y = 0; y < h; y += 4) {
        for (int x = 0; x < w; x += 4) {
            const std::uint8_t* p = img.rgba8.data() +
                                    static_cast<std::size_t>(y) * stride +
                                    static_cast<std::size_t>(x) * 4;
            if (p[0] || p[1] || p[2]) return true;
        }
    }
    return false;
}

void test_single_frame_produces_png() {
    Config config;
    config.cpu_only = true;
    config.single_frame = true;
    config.width = 160;
    config.height = 90;
    config.output_path = "sre_tests-single-frame.png";

    Runtime runtime;
    expect(runtime.init(config).ok, "runtime init");
    expect(!runtime.hardware_gpu_created(),
           "single-frame cpu-only creates no physical GPU");

    const Result r = runtime.run_single_frame();
    expect(r.ok, "run_single_frame succeeds");

    expect(output_is_real(config.output_path, config.width, config.height),
           "output PNG decodes to requested size and is non-black (real "
           "rendered frame, not a black/invented image)");

    const std::size_t used = runtime.allocated_memory_bytes();
    std::cout << "  single-frame memory used: " << used << " bytes\n";

    const Result s = runtime.shutdown();
    expect(s.ok, "shutdown succeeds");
    expect(runtime.state() == State::Shutdown, "state Shutdown after shutdown");
    expect(runtime.allocated_memory_bytes() == 0,
           "all memory released after shutdown");
}

void test_single_frame_respects_dimensions() {
    Config config;
    config.cpu_only = true;
    config.single_frame = true;
    config.width = 64;
    config.height = 36;
    config.output_path = "sre_tests-single-frame-small.png";

    Runtime runtime;
    expect(runtime.init(config).ok, "runtime init");
    expect(runtime.run_single_frame().ok, "run_single_frame (small)");
    expect(output_is_real(config.output_path, 64, 36),
           "small frame decodes to 64x36 non-black");
    runtime.shutdown();
}

} // namespace

int main() {
    test_single_frame_produces_png();
    test_single_frame_respects_dimensions();

    if (failures != 0) {
        std::cerr << failures << " single-frame test(s) failed\n";
        return 1;
    }
    std::cout << "All single-frame tests passed\n";
    return 0;
}
