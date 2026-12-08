#include "sre/framebuffer.hpp"
#include "sre/geometry.hpp"
#include "sre/mesh.hpp"
#include "sre/memory.hpp"
#include "sre/translation.hpp"

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {

int failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void test_invalid_dimensions() {
    bool threw = false;
    try {
        sre::Framebuffer framebuffer(0, 10);
        (void)framebuffer;
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    expect(threw, "zero-sized framebuffer is rejected");
}

void test_clear_and_memory() {
    sre::Framebuffer framebuffer(16, 16);
    framebuffer.clear({10, 20, 30});
    sre::Color color{};
    float depth = 0.0f;
    expect(framebuffer.read_pixel(3, 4, color), "pixel can be read");
    expect(color.r == 10 && color.g == 20 && color.b == 30,
           "clear fills the color buffer");
    expect(framebuffer.read_depth(3, 4, depth) && std::isinf(depth),
           "clear resets depth to infinity");
    expect(framebuffer.memory_usage_bytes() == 16u * 16u * 7u,
           "memory accounting includes RGB and depth buffers");
}

void test_triangle_and_depth() {
    sre::Framebuffer framebuffer(32, 32);
    framebuffer.clear({0, 0, 0});
    const sre::Vertex a{2.0f, 2.0f, 0.7f};
    const sre::Vertex b{29.0f, 2.0f, 0.7f};
    const sre::Vertex c{2.0f, 29.0f, 0.7f};
    const auto first = framebuffer.draw_triangle(a, b, c, {200, 10, 10});
    expect(first > 0, "triangle rasterizer writes covered pixels");

    const auto second = framebuffer.draw_triangle(
        {2.0f, 2.0f, 0.9f}, {29.0f, 2.0f, 0.9f},
        {2.0f, 29.0f, 0.9f}, {10, 200, 10});
    expect(second == 0, "farther triangle fails the depth test");

    sre::Color color{};
    float depth = 0.0f;
    expect(framebuffer.read_pixel(6, 6, color), "covered pixel can be read");
    expect(color.r == 200 && color.g == 10,
           "near triangle remains visible after farther draw");
    expect(framebuffer.read_depth(6, 6, depth) && std::abs(depth - 0.7f) < 1e-5f,
           "depth buffer stores interpolated depth");
}

void test_translation_and_execution() {
    sre::Framebuffer framebuffer(24, 24);
    sre::CommandTranslator translator;
    sre::SoftwareCommandExecutor executor(framebuffer);
    sre::RenderCommand output;

    const sre::ApiCommand command{
        sre::CommandOrigin::VulkanAdapter,
        sre::DrawTriangle{
            {1.0f, 1.0f, 0.3f}, {22.0f, 1.0f, 0.3f},
            {1.0f, 22.0f, 0.3f}, {20, 40, 220}}};
    const auto result = translator.translate(command, output);
    expect(result.success, "supported normalized API command translates");
    expect(executor.execute(output), "translated command executes");

    sre::Color color{};
    expect(framebuffer.read_pixel(5, 5, color) && color.b == 220,
           "translated triangle reaches software framebuffer");

    sre::RenderCommand untouched;
    const auto unsupported = translator.translate(
        {sre::CommandOrigin::Internal, sre::UnsupportedCommand{"compute dispatch"}},
        untouched);
    expect(!unsupported.success, "unsupported command is rejected explicitly");
    expect(unsupported.message.find("compute dispatch") != std::string::npos,
           "unsupported result names the operation");
}



void test_framebuffer_memory_limit() {
    constexpr std::size_t required_bytes = 16u * 16u * 7u;
    bool rejected = false;
    try {
        sre::Framebuffer too_large(16, 16, required_bytes - 1u);
        (void)too_large;
    } catch (const std::length_error&) {
        rejected = true;
    }
    expect(rejected, "framebuffer refuses allocations above its memory budget");

    bool accepted = true;
    try {
        sre::Framebuffer within_budget(16, 16, required_bytes);
        expect(within_budget.memory_usage_bytes() == required_bytes,
               "framebuffer reports its RGB and depth payload size");
    } catch (...) {
        accepted = false;
    }
    expect(accepted, "framebuffer accepts an allocation equal to its budget");
}

void test_memory_budget() {
    constexpr std::uint64_t gib = 1024ull * 1024ull * 1024ull;
    const sre::SystemMemorySnapshot snapshot{
        8ull * gib, 4ull * gib, 50u
    };
    const auto budget = sre::calculate_memory_budget(snapshot);
    expect(budget.available_bytes == 4ull * gib,
           "memory budget uses currently available physical RAM");
    expect(budget.safety_reserve_bytes == 2ull * gib,
           "memory budget keeps the larger of 1 GiB and 25 percent reserve");
    expect(budget.suggested_budget_bytes == 2ull * gib,
           "memory budget leaves the safety reserve untouched");

    const sre::SystemMemorySnapshot low_memory{
        8ull * gib, 1ull * gib, 87u
    };
    const auto exhausted = sre::calculate_memory_budget(low_memory);
    expect(exhausted.suggested_budget_bytes == 0u,
           "memory budget becomes zero when available RAM is below reserve");

    const sre::SystemMemorySnapshot reported_too_high{
        8ull * gib, 10ull * gib, 0u
    };
    const auto clamped = sre::calculate_memory_budget(reported_too_high);
    expect(clamped.available_bytes == 8ull * gib,
           "available RAM is clamped to installed RAM");

    const sre::SystemMemorySnapshot no_memory{};
    const auto invalid = sre::calculate_memory_budget(no_memory);
    expect(invalid.available_bytes == 0u &&
               invalid.suggested_budget_bytes == 0u,
           "invalid memory snapshot never produces an allocation budget");

    const auto bounded_percent =
        sre::calculate_memory_budget(snapshot, 0u, 100u);
    expect(bounded_percent.safety_reserve_bytes == (8ull * gib * 90ull) / 100ull,
           "caller reserve percentage is clamped to 90 percent");
    expect(bounded_percent.suggested_budget_bytes == 0u,
           "large safety reserve prevents a suggested allocation budget");
}

void test_non_finite_vertices() {
    sre::CommandTranslator translator;
    sre::RenderCommand output;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const auto result = translator.translate(
        {sre::CommandOrigin::Internal,
         sre::DrawTriangle{{nan, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {1, 2, 3}}},
        output);
    expect(!result.success, "non-finite triangle coordinates are rejected");
}

} // namespace

int main() {
    test_invalid_dimensions();
    test_clear_and_memory();
    test_triangle_and_depth();
    test_translation_and_execution();
    test_non_finite_vertices();
    test_memory_budget();
    test_framebuffer_memory_limit();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "All SRE-INTEL tests passed\n";
    return 0;
}
