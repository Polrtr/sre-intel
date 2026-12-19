#pragma once

// SRE-INTEL core types and result handling.
// Part of the SRE-INTEL reconstruction integrated with the LARP-AMD runtime
// architecture. Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include <cstdint>
#include <cstddef>
#include <string>

namespace sre {

// A return value carrying success/failure and a human-readable message.
// Used across the runtime, the translator and the CPU backend instead of
// exceptions for recoverable graphics errors.
struct Result {
    bool ok = false;
    std::string message;

    static Result ok_result(std::string message = {}) {
        return {true, std::move(message)};
    }
    static Result fail(std::string message) {
        return {false, std::move(message)};
    }
    explicit operator bool() const noexcept { return ok; }
};

// Unsigned normalized 8-bit RGBA colour. The framebuffer stores colour as
// RGBA8; the legacy RGB API is a three-channel subset.
struct Color {
    std::uint8_t r = 0;
    std::uint8_t g = 0;
    std::uint8_t b = 0;
    std::uint8_t a = 255;

    constexpr Color() = default;
    constexpr Color(std::uint8_t r_, std::uint8_t g_, std::uint8_t b_,
                    std::uint8_t a_ = 255)
        : r(r_), g(g_), b(b_), a(a_) {}
};

// Screen-space position plus normalized depth. Smaller depth values are
// nearer. Kept for API compatibility with the original SRE-INTEL IR.
struct Vertex {
    float x = 0.0f;
    float y = 0.0f;
    float depth = 1.0f;
};

// Clip-space vertex (homogeneous, -w <= x,y <= w, 0 <= z <= w, Direct3D
// depth range) used by the CPU backend's geometry stage.
struct ClipVertex {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;
    // Perspective-correct vertex attributes carried alongside the position.
    float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
    float u = 0.0f, v = 0.0f;
};

// A two-dimensional extent used for textures, render targets and viewports.
struct Extent {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

// A viewport (Direct3D convention: top-left origin, 0 <= z <= 1).
struct Viewport {
    float top_left_x = 0.0f;
    float top_left_y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    float min_depth = 0.0f;
    float max_depth = 1.0f;
};

// A scissor rectangle in screen pixels.
struct ScissorRect {
    std::int32_t left = 0;
    std::int32_t top = 0;
    std::int32_t right = 0;
    std::int32_t bottom = 0;
};

// Resource usage states tracked by the CPU backend for explicit resource
// barriers (mirrors the D3D12 RESOURCE_BARRIER model, executed in software).
enum class ResourceState {
    Common,
    VertexAndConstantBuffer,
    IndexBuffer,
    RenderTarget,
    DepthStencilWrite,
    DepthStencilRead,
    ShaderResource,
    CopySource,
    CopyDest,
    Present,
};

// DXGI format subset understood by the CPU backend. Block-compressed and
// typeless formats are reported as explicitly unsupported instead of being
// silently mis-decoded.
enum class Format {
    Unknown,
    R8G8B8A8_UNorm,
    B8G8R8A8_UNorm,
    R8G8B8A8_UNormSrgb,
    B8G8R8A8_UNormSrgb,
    R16G16B16A16_Float,
    R32G32B32A32_Float,
    D32_Float,
    D24_UNorm_S8_UInt,
    R8_UNorm,
    R8G8_UNorm,
    Bc1_UNorm,      // explicitly unsupported on the CPU backend
    Bc2_UNorm,      // explicitly unsupported on the CPU backend
    Bc3_UNorm,      // explicitly unsupported on the CPU backend
    Bc7_UNorm,      // explicitly unsupported on the CPU backend
};

// Number of bytes per texel for uncompressed formats; 0 for compressed /
// unsupported formats.
constexpr std::size_t format_byte_size(Format format) noexcept {
    switch (format) {
    case Format::R8G8B8A8_UNorm:
    case Format::B8G8R8A8_UNorm:
    case Format::R8G8B8A8_UNormSrgb:
    case Format::B8G8R8A8_UNormSrgb:
        return 4;
    case Format::R16G16B16A16_Float:
        return 8;
    case Format::R32G32B32A32_Float:
        return 16;
    case Format::D32_Float:
        return 4;
    case Format::D24_UNorm_S8_UInt:
        return 4; // depth plane only (stencil tracked separately)
    case Format::R8_UNorm:
        return 1;
    case Format::R8G8_UNorm:
        return 2;
    default:
        return 0;
    }
}

inline bool is_compressed(Format format) noexcept {
    return format == Format::Bc1_UNorm || format == Format::Bc2_UNorm ||
           format == Format::Bc3_UNorm || format == Format::Bc7_UNorm;
}

inline bool is_depth(Format format) noexcept {
    return format == Format::D32_Float || format == Format::D24_UNorm_S8_UInt;
}

// Runtime configuration. Kept small so a single-frame run has bounded memory.
struct Config {
    std::int32_t width = 1280;
    std::int32_t height = 720;
    // Maximum memory the backend may hold for textures and buffers combined.
    std::size_t memory_budget_bytes = 256ull * 1024ull * 1024ull; // 256 MiB
    // Worker threads for the backend (1 = single-threaded, default on this
    // hardware). Configurable via --jobs.
    std::uint32_t worker_threads = 1;
    // When true the runtime must not create or query a physical GPU adapter.
    bool cpu_only = false;
    // Process exactly one frame and exit.
    bool single_frame = false;
    // Output image path for single-frame mode.
    std::string output_path = "sre-intel-frame.png";
    // User-supplied game directory (contains game_scarlett_master.exe and the
    // .rpf archives). Empty means "not set".
    std::string game_dir;
};

} // namespace sre
