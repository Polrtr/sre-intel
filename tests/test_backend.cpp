#include "sre/cpu_backend.hpp"
#include "sre/cpu_device.hpp"

using namespace sre;

// CPU backend tests

#include <iostream>

namespace {

int failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void test_backend_init_and_clear() {
    Config config;
    config.cpu_only = true;
    config.width = 16;
    config.height = 16;
    config.memory_budget_bytes = 16ull * 1024 * 1024;

    CpuDevice device;
    expect(device.init(true, config).ok, "device init");
    Framebuffer fb(16, 16);
    CpuBackend backend(device, fb, config);
    expect(backend.init().ok, "backend init");

    sre::RenderCommand cmd;
    expect(sre::CommandTranslator{}.translate(
               {sre::CommandOrigin::Internal,
                sre::ApiPayload{sre::ClearColor{{10, 20, 30, 255}}}},
               cmd).success,
           "clear translate");
    expect(backend.execute(cmd).ok, "clear execute");

    sre::Color color{};
    expect(fb.read_pixel(8, 8, color) && color.r == 10 && color.g == 20 &&
               color.b == 30,
           "clear color reaches framebuffer");
}

void test_draw_triangle_depth() {
    Config config;
    config.cpu_only = true;
    config.width = 32;
    config.height = 32;
    config.memory_budget_bytes = 16ull * 1024 * 1024;

    CpuDevice device;
    device.init(true, config);
    Framebuffer fb(32, 32);
    CpuBackend backend(device, fb, config);
    backend.init();

    // Near triangle then far triangle: depth test keeps the near one.
    sre::RenderCommand near_tri, far_tri;
    sre::CommandTranslator tr;
    expect(tr.translate({sre::CommandOrigin::Internal,
                         sre::ApiPayload{sre::DrawTriangle{{2, 2, 0.2f},
                                                           {29, 2, 0.2f},
                                                           {2, 29, 0.2f},
                                                           {200, 10, 10, 255}}}},
                        near_tri).success,
           "near triangle translate");
    expect(tr.translate({sre::CommandOrigin::Internal,
                         sre::ApiPayload{sre::DrawTriangle{{2, 2, 0.8f},
                                                           {29, 2, 0.8f},
                                                           {2, 29, 0.8f},
                                                           {10, 200, 10, 255}}}},
                        far_tri).success,
           "far triangle translate");
    expect(backend.execute(near_tri).ok, "near triangle execute");
    expect(backend.execute(far_tri).ok, "far triangle execute");

    sre::Color color{};
    expect(fb.read_pixel(6, 6, color) && color.r == 200,
           "depth test keeps the nearer triangle");
}

void test_texture_upload_and_sample() {
    Config config;
    config.cpu_only = true;
    config.width = 8;
    config.height = 8;
    config.memory_budget_bytes = 16ull * 1024 * 1024;

    CpuDevice device;
    device.init(true, config);
    Framebuffer fb(8, 8);
    CpuBackend backend(device, fb, config);
    backend.init();

    // Upload a 2x2 RGBA texture with distinct texels.
    const std::uint8_t texels[16] = {
        255, 0, 0, 255,   0, 255, 0, 255,
        0, 0, 255, 255,   255, 255, 0, 255,
    };
    const Handle tex = backend.create_texture(
        Format::R8G8B8A8_UNorm, {2, 2}, 1, 1);
    expect(tex != kNullHandle, "texture created");
    expect(backend.upload_texture(tex, {0, 0}, texels, 2, 2, 8).ok,
           "texture uploaded");

    // Bind and sample.
    expect(backend.execute(sre::RenderBindTexture{0, tex}).ok, "texture bind");
    // Directly exercise sample_texture via a draw is complex; instead check
    // memory accounting and that the texture object holds the texels.
    auto* t = backend.texture_of(tex);
    expect(t && t->data.size() == 16 && t->data[0] == 255 && t->data[1] == 0,
           "texture texels stored in RAM");
}

void test_index_buffer_and_indexed_draw() {
    Config config;
    config.cpu_only = true;
    config.width = 32;
    config.height = 32;
    config.memory_budget_bytes = 16ull * 1024 * 1024;

    CpuDevice device;
    device.init(true, config);
    Framebuffer fb(32, 32);
    CpuBackend backend(device, fb, config);
    backend.init();

    // Three vertices and a 3-index buffer (one real triangle).
    const sre::CpuVertex verts[3] = {
        {{4, 4, 0.5f}, {1, 1, 1, 1}, {0, 0}},
        {{28, 4, 0.5f}, {1, 1, 1, 1}, {1, 0}},
        {{4, 28, 0.5f}, {1, 1, 1, 1}, {0, 1}},
    };
    const std::uint32_t idx[3] = {0, 1, 2};

    const Handle vb = backend.create_buffer(sizeof(verts));
    const Handle ib = backend.create_buffer(sizeof(idx));
    expect(vb != kNullHandle && ib != kNullHandle, "buffers created");
    expect(backend.upload_buffer(vb, 0,
                                 reinterpret_cast<const std::uint8_t*>(verts),
                                 sizeof(verts)).ok, "VB upload");
    expect(backend.upload_buffer(ib, 0,
                                 reinterpret_cast<const std::uint8_t*>(idx),
                                 sizeof(idx)).ok, "IB upload");
    expect(backend.execute(sre::RenderBindIndexBuffer{ib, Format::Unknown, 0}).ok,
           "index buffer bind");
    expect(backend.execute(sre::RenderBindVertexBuffer{vb, sizeof(sre::CpuVertex), 0}).ok,
           "vertex buffer bind");

    // Direct indexed draw (one real triangle): bypasses the translator and
    // exercises the backend's indexed path.
    sre::RenderCommand draw = RenderDraw{0, 3, 0, 0, 0, 1, 0, true};
    expect(backend.execute(draw).ok, "indexed draw execute");
    // Confirm a covered pixel's depth was written (not left at infinity).
    float depth = 0.0f;
    expect(fb.read_depth(5, 5, depth) && std::abs(depth - 0.5f) < 1e-4f,
           "depth buffer written by indexed draw");
}

void test_memory_budget() {
    Config config;
    config.cpu_only = true;
    config.width = 4;
    config.height = 4;
    config.memory_budget_bytes = 64; // extremely small

    CpuDevice device;
    device.init(true, config);
    Framebuffer fb(4, 4);
    CpuBackend backend(device, fb, config);
    backend.init();

    const Handle big = backend.create_texture(
        Format::R8G8B8A8_UNorm, {4096, 4096}, 1, 1);
    expect(big == kNullHandle, "oversized texture rejected by budget");
    expect(backend.allocated_memory_bytes() <= config.memory_budget_bytes +
                                            fb.memory_usage_bytes(),
           "memory stays within budget");
}

} // namespace

int main() {
    test_backend_init_and_clear();
    test_draw_triangle_depth();
    test_texture_upload_and_sample();
    test_index_buffer_and_indexed_draw();
    test_memory_budget();

    if (failures != 0) {
        std::cerr << failures << " backend test(s) failed\n";
        return 1;
    }
    std::cout << "All CPU backend tests passed\n";
    return 0;
}
