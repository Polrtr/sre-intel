#pragma once

// Command intermediate representation (IR).
//
// Source commands (tagged with their origin, as in the original SRE-INTEL)
// are normalised into ApiCommand, translated by CommandTranslator into the
// internal RenderCommand, and executed by the CPU backend. Operations the
// CPU backend cannot perform are rejected explicitly (Result::fail) rather
// than silently pretended to be supported -- the LARP-AMD translation
// boundary applied to software rendering.
// Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include "sre/core.hpp"
#include "sre/d3d12_commands.hpp"
#include "sre/framebuffer.hpp"

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace sre {

// Identifies which source supplied a normalised command. These are source
// labels only; they do not mean native API capture or interception is
// implemented. In --cpu-only mode every command arrives through an
// in-process D3D12 command buffer translated to the CPU backend.
enum class CommandOrigin {
    Internal,
    Direct3D12Adapter,
    VulkanAdapter,
};

// ---------------------------------------------------------------------------
// Normalised source command payloads (what an adapter hands to the translator)
// ---------------------------------------------------------------------------

struct ClearColor {
    Color color;
};

struct DrawTriangle {
    Vertex a;
    Vertex b;
    Vertex c;
    Color color;
};

struct ClearRenderTarget {
    Color color;
};

struct ClearDepthStencil {
    float depth = 1.0f;
    std::uint8_t stencil = 0;
    bool clear_depth = true;
    bool clear_stencil = false;
};

struct UnsupportedCommand {
    std::string name;
};

// A normalised source command.
using ApiPayload = std::variant<ClearColor, DrawTriangle,
                                ClearRenderTarget, ClearDepthStencil,
                                UnsupportedCommand>;

struct ApiCommand {
    CommandOrigin origin = CommandOrigin::Internal;
    ApiPayload payload;
};

// ---------------------------------------------------------------------------
// Internal render commands (what the CPU backend executes)
// ---------------------------------------------------------------------------

struct RenderClear {
    Color color;
};

struct RenderTriangle {
    Vertex a;
    Vertex b;
    Vertex c;
    Color color;
};

// Clip-space triangle with perspective-correct attributes; produced by the
// geometry stage from clip-space vertices.
struct RenderClipTriangle {
    ClipVertex a;
    ClipVertex b;
    ClipVertex c;
};

struct RenderDraw {
    // Which bound vertex/index buffers and pipeline state to use (resolved
    // by the backend at execution time from its current state).
    std::uint32_t vertex_count = 0;
    std::uint32_t index_count = 0;
    std::uint32_t start_vertex = 0;
    std::uint32_t start_index = 0;
    std::int32_t base_vertex = 0;
    std::uint32_t instance_count = 1;
    std::uint32_t start_instance = 0;
    bool indexed = false;
};

struct RenderClearRenderTarget {
    Color color;
};

struct RenderClearDepthStencil {
    float depth = 1.0f;
    std::uint8_t stencil = 0;
    bool clear_depth = true;
    bool clear_stencil = false;
};

struct RenderSetViewport { Viewport viewport; };
struct RenderSetScissor { ScissorRect scissor; };

// Binding commands reference backend state by handle.
struct RenderBindVertexBuffer {
    std::uint64_t buffer_handle = 0;
    std::uint32_t stride = 0;
    std::uint32_t offset = 0;
};
struct RenderBindIndexBuffer {
    std::uint64_t buffer_handle = 0;
    Format format = Format::Unknown;
    std::uint32_t offset = 0;
};
struct RenderBindPipeline {
    std::uint64_t pipeline_handle = 0;
};
struct RenderBindTexture {
    std::uint32_t slot = 0;
    std::uint64_t texture_handle = 0;
};

struct RenderCopyTexture {
    std::uint64_t src_handle = 0;
    std::uint64_t dst_handle = 0;
};

struct RenderPresent {};

using RenderCommand = std::variant<RenderClear, RenderTriangle,
                                   RenderClipTriangle, RenderDraw,
                                   RenderClearRenderTarget,
                                   RenderClearDepthStencil,
                                   RenderSetViewport, RenderSetScissor,
                                   RenderBindVertexBuffer, RenderBindIndexBuffer,
                                   RenderBindPipeline, RenderBindTexture,
                                   RenderCopyTexture, RenderPresent>;

struct TranslationResult {
    bool success = false;
    std::string message;
};

// Stateless translation of a normalised source command into an internal
// render command. Does not touch GPU or backend state.
class CommandTranslator {
public:
    TranslationResult translate(const ApiCommand& source,
                                RenderCommand& destination) const;
};

// Legacy software executor: handles clear and solid-colour triangle commands
// directly on a Framebuffer. Used by the original unit tests and the demo.
class SoftwareCommandExecutor {
public:
    explicit SoftwareCommandExecutor(Framebuffer& framebuffer) noexcept;
    bool execute(const RenderCommand& command) noexcept;

private:
    Framebuffer& framebuffer_;
};

} // namespace sre
