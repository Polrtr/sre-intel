#include "sre/d3d12_commands.hpp"
#include "sre/framebuffer.hpp"
#include "sre/translation.hpp"

#include <iostream>

using namespace sre;

// Translation-layer tests for the extended IR. Licensed under GNU
// GPL-3.0-or-later (see LICENSE).

namespace {

int failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void test_supported_commands_translate() {
    CommandTranslator translator;
    RenderCommand out;

    // ClearColor
    {
        ApiCommand cmd{CommandOrigin::Direct3D12Adapter,
                       ClearColor{{10, 20, 30}}};
        const auto r = translator.translate(cmd, out);
        expect(r.success, "ClearColor translates");
        expect(std::get_if<RenderClear>(&out), "ClearColor -> RenderClear");
    }
    // DrawTriangle
    {
        ApiCommand cmd{CommandOrigin::Direct3D12Adapter,
                       DrawTriangle{{1, 1, 0.5f}, {14, 1, 0.5f},
                                    {1, 14, 0.5f}, {5, 6, 7, 255}}};
        const auto r = translator.translate(cmd, out);
        expect(r.success, "DrawTriangle translates");
        expect(std::get_if<RenderTriangle>(&out), "DrawTriangle -> RenderTriangle");
    }
    // ClearRenderTarget
    {
        ApiCommand cmd{CommandOrigin::Direct3D12Adapter,
                       ClearRenderTarget{{10, 20, 30}}};
        const auto r = translator.translate(cmd, out);
        expect(r.success, "ClearRenderTarget translates");
        expect(std::get_if<RenderClearRenderTarget>(&out),
               "ClearRenderTarget -> RenderClearRenderTarget");
    }
    // ClearDepthStencil
    {
        ApiCommand cmd{CommandOrigin::Direct3D12Adapter,
                       ClearDepthStencil{1.0f, 0, true, false}};
        const auto r = translator.translate(cmd, out);
        expect(r.success, "ClearDepthStencil translates");
        expect(std::get_if<RenderClearDepthStencil>(&out),
               "ClearDepthStencil -> RenderClearDepthStencil");
    }
}

void test_unsupported_rejected() {
    CommandTranslator translator;
    RenderCommand out;

    const auto r = translator.translate(
        {CommandOrigin::Internal,
         ApiPayload{UnsupportedCommand{"ray tracing dispatch"}}},
        out);
    expect(!r.success, "ray tracing rejected");
    expect(r.message.find("ray tracing") != std::string::npos,
           "rejection names the operation");

    // A zero-origin command is rejected.
    const auto r2 = translator.translate(
        {static_cast<CommandOrigin>(99), ApiPayload{ClearColor{{1, 2, 3}}}},
        out);
    expect(!r2.success, "unknown origin rejected");
}

void test_legacy_still_works() {
    Framebuffer framebuffer(16, 16);
    CommandTranslator translator;
    SoftwareCommandExecutor executor(framebuffer);
    RenderCommand out;

    const auto r = translator.translate(
        {CommandOrigin::Direct3D12Adapter,
         ApiPayload{ClearColor{{1, 2, 3, 4}}}},
        out);
    expect(r.success && executor.execute(out), "clear executes");

    const auto r2 = translator.translate(
        {CommandOrigin::Internal,
         ApiPayload{DrawTriangle{{1, 1, 0.5f}, {14, 1, 0.5f},
                                 {1, 14, 0.5f}, {5, 6, 7, 255}}}},
        out);
    expect(r2.success && executor.execute(out), "legacy triangle executes");

    Color color{};
    expect(framebuffer.read_pixel(7, 7, color) && color.r == 5 &&
               color.g == 6 && color.b == 7,
           "legacy rendered pixel matches");
}

} // namespace

int main() {
    test_supported_commands_translate();
    test_unsupported_rejected();
    test_legacy_still_works();

    if (failures != 0) {
        std::cerr << failures << " translation test(s) failed\n";
        return 1;
    }
    std::cout << "All translation tests passed\n";
    return 0;
}
