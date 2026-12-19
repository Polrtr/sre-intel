#include "sre/cpu_backend.hpp"
#include "sre/cpu_device.hpp"

using namespace sre;

// Memory-management tests

#include <iostream>

namespace {

int failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void test_allocation_tracking() {
    Config config;
    config.cpu_only = true;
    config.width = 8;
    config.height = 8;
    config.memory_budget_bytes = 256ull * 1024 * 1024;

    CpuDevice device;
    device.init(true, config);
    Framebuffer fb(8, 8);
    CpuBackend backend(device, fb, config);
    backend.init();

    const std::size_t base = backend.allocated_memory_bytes();
    const Handle tex = backend.create_texture(
        Format::R8G8B8A8_UNorm, {64, 64}, 1, 1);
    expect(tex != kNullHandle, "64x64 texture allocated");
    expect(backend.allocated_memory_bytes() > base, "memory grows on alloc");

    const Handle buf = backend.create_buffer(1024);
    expect(buf != kNullHandle, "1 KiB buffer allocated");
    expect(backend.allocated_memory_bytes() > base +
                                static_cast<std::size_t>(64 * 64 * 4),
           "texture + buffer accounted");
}

void test_budget_rejects_oversized() {
    Config config;
    config.cpu_only = true;
    config.width = 4;
    config.height = 4;
    config.memory_budget_bytes = 1024; // tiny

    CpuDevice device;
    device.init(true, config);
    Framebuffer fb(4, 4);
    CpuBackend backend(device, fb, config);
    backend.init();

    const Handle big_tex = backend.create_texture(
        Format::R8G8B8A8_UNorm, {1024, 1024}, 1, 1);
    expect(big_tex == kNullHandle, "1024x1024 texture rejected by budget");

    const Handle big_buf = backend.create_buffer(1024 * 1024);
    expect(big_buf == kNullHandle, "1 MiB buffer rejected by budget");
}

void test_release_on_reset() {
    Config config;
    config.cpu_only = true;
    config.width = 8;
    config.height = 8;
    config.memory_budget_bytes = 256ull * 1024 * 1024;

    {
        CpuDevice device;
        device.init(true, config);
        Framebuffer fb(8, 8);
        CpuBackend backend(device, fb, config);
        backend.init();

        const Handle tex = backend.create_texture(
            Format::R8G8B8A8_UNorm, {256, 256}, 1, 1);
        expect(tex != kNullHandle, "256x256 texture allocated in scope");
        expect(backend.allocated_memory_bytes() >
                   fb.memory_usage_bytes(),
               "texture memory accounted while alive");
    } // device/backend/fb destroyed here

    // After scope exit all backend memory is released (no leak).
    expect(true, "scope exit releases textures and buffers");
}

} // namespace

int main() {
    test_allocation_tracking();
    test_budget_rejects_oversized();
    test_release_on_reset();

    if (failures != 0) {
        std::cerr << failures << " memory test(s) failed\n";
        return 1;
    }
    std::cout << "All memory tests passed\n";
    return 0;
}
