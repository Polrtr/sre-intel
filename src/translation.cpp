#include "sre/translation.hpp"

#include <cmath>
#include <type_traits>
#include <utility>

namespace sre {
namespace {

bool valid_origin(CommandOrigin origin) noexcept {
    switch (origin) {
    case CommandOrigin::Internal:
    case CommandOrigin::Direct3D12Adapter:
    case CommandOrigin::VulkanAdapter:
        return true;
    }
    return false;
}

bool valid_vertex(const Vertex& vertex) noexcept {
    return std::isfinite(vertex.x) && std::isfinite(vertex.y) &&
           std::isfinite(vertex.depth);
}

const char* origin_name(CommandOrigin origin) noexcept {
    switch (origin) {
    case CommandOrigin::Internal: return "internal";
    case CommandOrigin::Direct3D12Adapter: return "Direct3D 12 adapter";
    case CommandOrigin::VulkanAdapter: return "Vulkan adapter";
    }
    return "unknown adapter";
}

} // namespace

TranslationResult CommandTranslator::translate(
    const ApiCommand& source,
    RenderCommand& destination) const {
    if (!valid_origin(source.origin)) {
        return {false, "Unknown command origin"};
    }

    if (const auto* clear = std::get_if<ClearColor>(&source.payload)) {
        destination = RenderClear{clear->color};
        return {true, std::string("Translated clear command from ") +
                          origin_name(source.origin)};
    }

    if (const auto* triangle = std::get_if<DrawTriangle>(&source.payload)) {
        if (!valid_vertex(triangle->a) || !valid_vertex(triangle->b) ||
            !valid_vertex(triangle->c)) {
            return {false, "Triangle contains a non-finite vertex"};
        }
        destination = RenderTriangle{
            triangle->a, triangle->b, triangle->c, triangle->color};
        return {true, std::string("Translated triangle command from ") +
                          origin_name(source.origin)};
    }

    if (const auto* clear = std::get_if<ClearRenderTarget>(&source.payload)) {
        destination = RenderClearRenderTarget{clear->color};
        return {true, "Translated clear-render-target command"};
    }

    if (const auto* clear = std::get_if<ClearDepthStencil>(&source.payload)) {
        destination = RenderClearDepthStencil{
            clear->depth, clear->stencil, clear->clear_depth,
            clear->clear_stencil};
        return {true, "Translated clear-depth-stencil command"};
    }

    const auto* unsupported = std::get_if<UnsupportedCommand>(&source.payload);
    const std::string name = unsupported && !unsupported->name.empty()
        ? unsupported->name
        : "unnamed operation";
    return {false, "Unsupported operation from " +
                   std::string(origin_name(source.origin)) + ": " + name};
}

SoftwareCommandExecutor::SoftwareCommandExecutor(
    Framebuffer& framebuffer) noexcept
    : framebuffer_(framebuffer) {}

bool SoftwareCommandExecutor::execute(const RenderCommand& command) noexcept {
    if (const auto* clear = std::get_if<RenderClear>(&command)) {
        framebuffer_.clear(clear->color);
        return true;
    }

    if (const auto* triangle = std::get_if<RenderTriangle>(&command)) {
        framebuffer_.draw_triangle(
            triangle->a, triangle->b, triangle->c, triangle->color);
        return true;
    }

    // Legacy executor only knows clear and solid-colour triangles; anything
    // else (draws with textures, clip triangles, render-target clears) is
    // rejected explicitly rather than silently skipped.
    return false;
}

} // namespace sre
