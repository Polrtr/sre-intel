#include "sre/cpu_backend.hpp"
#include "sre/cpu_device.hpp"
#include "sre/d3d12x_software.hpp"

#include <iostream>

using namespace sre;

namespace {

int failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void test_unbound_device_fails() {
    // Fresh process state: nothing bound yet.
    expect(!D3D12XSoftwareDevice::instance().bound(),
           "device starts unbound");
    const Result r = D3D12XSoftwareDevice::instance().execute_command_list();
    expect(!r.ok, "unbound execute_command_list fails (never fakes render)");
}

void test_record_and_execute_on_cpu_backend() {
    Config config;
    config.cpu_only = true;
    config.width = 64;
    config.height = 64;
    config.memory_budget_bytes = 16ull * 1024 * 1024;

    CpuDevice device;
    expect(device.init(true, config).ok, "cpu device init");
    expect(!device.hardware_gpu_created(), "no physical GPU created");

    Framebuffer fb(64, 64);
    CpuBackend backend(device, fb, config);
    expect(backend.init().ok, "backend init");

    D3D12XSoftwareDevice& d3d = D3D12XSoftwareDevice::instance();
    d3d.bind(&backend);
    expect(d3d.bound(), "device bound to CPU backend");

    const std::uint64_t handle = d3d.create_handle();
    expect(handle != 0, "software device handle is non-zero");

    // A triangle covering the upper-left area, solid red.
    const CpuVertex verts[3] = {
        {{4, 4, 0.5f}, {1, 0, 0, 1}, {0, 0}},
        {{60, 4, 0.5f}, {1, 0, 0, 1}, {1, 0}},
        {{4, 60, 0.5f}, {1, 0, 0, 1}, {0, 1}},
    };
    const Handle vb = backend.create_buffer(sizeof(verts));
    expect(vb != kNullHandle, "vertex buffer created");
    expect(backend.upload_buffer(vb, 0,
                                 reinterpret_cast<const std::uint8_t*>(verts),
                                 sizeof(verts)).ok, "vertex buffer uploaded");

    // Record a D3D12-style command stream.
    expect(d3d.record(IASetPrimitiveTopology{PrimitiveTopology::TriangleList}).ok,
           "record topology");
    expect(d3d.record(IASetVertexBuffer{vb, sizeof(CpuVertex), 0}).ok,
           "record vertex buffer");
    expect(d3d.record(DrawInstanced{3, 1, 0, 0}).ok, "record draw");
    expect(d3d.recorded().commands.size() == 3, "3 commands recorded");
    expect(d3d.executed_lists() == 0, "no list executed yet");

    // Execute on the CPU backend.
    const Result exec = d3d.execute_command_list();
    expect(exec.ok, "recorded command list executes on CPU backend");
    expect(d3d.executed_lists() == 1, "one command list executed");
    expect(d3d.recorded().commands.empty(),
           "command buffer cleared after execution");

    // The rasterizer wrote the triangle's colour into the framebuffer.
    Color c{};
    expect(fb.read_pixel(10, 10, c), "covered pixel readable");
    expect(c.r == 255 && c.g == 0 && c.b == 0,
           "CPU rasterizer produced the D3D12 draw's red pixels");

    // A second execute with nothing recorded is a no-op success.
    expect(d3d.execute_command_list().ok, "empty list executes");

    d3d.unbind();
    expect(!d3d.bound(), "device unbound");
}

} // namespace

int main() {
    test_unbound_device_fails();
    test_record_and_execute_on_cpu_backend();

    if (failures != 0) {
        std::cerr << failures << " d3d12x-software test(s) failed\n";
        return 1;
    }
    std::cout << "All D3D12X software device tests passed\n";
    return 0;
}
