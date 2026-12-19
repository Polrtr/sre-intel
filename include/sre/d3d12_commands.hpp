#pragma once

// D3D12-like graphics command model, reimplemented in C++17 from the
// LARP-AMD GPU architecture (larp-gpu: device, dxgi, resource, texture,
// pipeline, draw, queue, list, descriptor, fence).
//
// These structures describe the operations a title issues against a
// Direct3D 12 device. SRE-INTEL records them into a command buffer and the
// CPU backend translates/executes them. No physical GPU object is created:
// in --cpu-only mode this is purely a software command model.
// Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include "sre/core.hpp"

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace sre {

// A handle into the backend's object tables (textures, buffers, pipelines,
// samplers, render-target / depth-stencil views). Zero is the null handle.
using Handle = std::uint64_t;
constexpr Handle kNullHandle = 0;

// Primitive topology for the input-assembly stage.
enum class PrimitiveTopology {
    TriangleList,
    TriangleStrip,
    LineList,
    PointList,
};

// Comparison functions for depth/stencil.
enum class ComparisonFunc {
    Never,
    Less,
    Equal,
    LessEqual,
    Greater,
    NotEqual,
    GreaterEqual,
    Always,
};

// Blend factors (subset).
enum class BlendFactor {
    Zero,
    One,
    SrcColor,
    InvSrcColor,
    SrcAlpha,
    InvSrcAlpha,
    DestAlpha,
    InvDestAlpha,
};

// ---------------------------------------------------------------------------
// Resource descriptions
// ---------------------------------------------------------------------------

struct ResourceDesc {
    Format format = Format::Unknown;
    Extent extent{};
    std::uint32_t mip_levels = 1;
    std::uint32_t array_size = 1;
    std::uint32_t sample_count = 1;
    // True for a buffer, false for a texture.
    bool buffer = false;
    // Allowed usage (bitmask of ResourceState).
    std::uint32_t allowed_states = 0;
};

// A subresource (mip slice + array slice) for copies and views.
struct Subresource {
    std::uint32_t mip_level = 0;
    std::uint32_t array_slice = 0;
};

// ---------------------------------------------------------------------------
// Command buffer: one command per variant
// ---------------------------------------------------------------------------

// Device / resource lifecycle
struct CreateDevice {};                                              // software only
struct CreateCommandQueue {};                                        // software only
struct CreateCommandList {};                                         // software only
struct CreateCommittedResource {
    Handle handle = kNullHandle;
    ResourceDesc desc;
    ResourceState initial_state = ResourceState::Common;
};
struct CreateShaderResourceView {
    Handle handle = kNullHandle;
    Handle resource = kNullHandle;
    Format format = Format::Unknown;
    Subresource subresource;
};
struct CreateRenderTargetView {
    Handle handle = kNullHandle;
    Handle resource = kNullHandle;
    Format format = Format::Unknown;
    Subresource subresource;
};
struct CreateDepthStencilView {
    Handle handle = kNullHandle;
    Handle resource = kNullHandle;
    Format format = Format::Unknown;
};
struct CreateSampler {
    Handle handle = kNullHandle;
};
struct CreateGraphicsPipelineState {
    Handle handle = kNullHandle;
    PrimitiveTopology topology = PrimitiveTopology::TriangleList;
    Format rt_format = Format::R8G8B8A8_UNorm;
    Format ds_format = Format::Unknown;
    ComparisonFunc depth_func = ComparisonFunc::Less;
    bool depth_write_enabled = true;
    bool depth_test_enabled = true;
    // Shader bytecode (e.g. DXIL). The CPU backend can interpret a small
    // subset; real DXIL is rejected explicitly.
    std::vector<std::uint8_t> shader_bytecode;
};

// Command recording
struct ResetCommandList {};
struct CloseCommandList {};
struct ExecuteCommandList {};

struct ResourceBarrier {
    Handle resource = kNullHandle;
    ResourceState state_before = ResourceState::Common;
    ResourceState state_after = ResourceState::Common;
};

struct CopyResource {
    Handle src = kNullHandle;
    Handle dst = kNullHandle;
};

struct CopyTextureRegion {
    Handle src = kNullHandle;
    Subresource src_subresource;
    Handle dst = kNullHandle;
    Subresource dst_subresource;
    std::uint32_t dst_x = 0;
    std::uint32_t dst_y = 0;
    std::uint32_t dst_z = 0;
};

// Pipeline state binding
struct OMSetRenderTargets {
    std::vector<Handle> render_targets;
    Handle depth_stencil = kNullHandle;
};
struct RSSetViewports {
    std::vector<Viewport> viewports;
};
struct RSSetScissorRects {
    std::vector<ScissorRect> scissors;
};
struct IASetPrimitiveTopology {
    PrimitiveTopology topology = PrimitiveTopology::TriangleList;
};
struct IASetVertexBuffer {
    Handle buffer = kNullHandle;
    std::uint32_t stride = 0;
    std::uint32_t offset = 0;
};
struct IASetIndexBuffer {
    Handle buffer = kNullHandle;
    Format format = Format::Unknown;
    std::uint32_t offset = 0;
};
struct BindPipelineState {
    Handle pipeline = kNullHandle;
};
struct BindShaderResource {
    std::uint32_t slot = 0;
    Handle view = kNullHandle;
};

// Draw / dispatch
struct DrawInstanced {
    std::uint32_t vertex_count = 0;
    std::uint32_t instance_count = 1;
    std::uint32_t start_vertex = 0;
    std::uint32_t start_instance = 0;
};
struct DrawIndexedInstanced {
    std::uint32_t index_count = 0;
    std::uint32_t instance_count = 1;
    std::uint32_t start_index = 0;
    std::int32_t base_vertex = 0;
    std::uint32_t start_instance = 0;
};
struct Draw { std::uint32_t vertex_count = 0; };
struct DrawIndexed { std::uint32_t index_count = 0; };
struct Dispatch {
    std::uint32_t group_x = 0, group_y = 0, group_z = 0;
};

// Clear / present
struct ClearRenderTargetView {
    Handle view = kNullHandle;
    float color[4] = {0.0f, 0.0f, 0.0f, 1.0f};
};
struct ClearDepthStencilView {
    Handle view = kNullHandle;
    float depth = 1.0f;
    std::uint8_t stencil = 0;
    bool clear_depth = true;
    bool clear_stencil = false;
};
struct Present {
    Handle render_target = kNullHandle;
};

// Buffer / texture data upload (host -> GPU-visible software memory)
struct UploadBuffer {
    Handle buffer = kNullHandle;
    std::uint64_t offset = 0;
    std::vector<std::uint8_t> data;
};
struct UploadTexture {
    Handle texture = kNullHandle;
    Subresource subresource;
    std::vector<std::uint8_t> data;      // row-major RGBA8, row_pitch bytes/row
    std::uint32_t row_pitch = 0;
};

using Command = std::variant<
    CreateDevice, CreateCommandQueue, CreateCommandList,
    CreateCommittedResource, CreateShaderResourceView, CreateRenderTargetView,
    CreateDepthStencilView, CreateSampler, CreateGraphicsPipelineState,
    ResetCommandList, CloseCommandList, ExecuteCommandList,
    ResourceBarrier, CopyResource, CopyTextureRegion,
    OMSetRenderTargets, RSSetViewports, RSSetScissorRects,
    IASetPrimitiveTopology, IASetVertexBuffer, IASetIndexBuffer,
    BindPipelineState, BindShaderResource,
    DrawInstanced, DrawIndexedInstanced, Draw, DrawIndexed, Dispatch,
    ClearRenderTargetView, ClearDepthStencilView, Present,
    UploadBuffer, UploadTexture>;

struct CommandBuffer {
    std::vector<Command> commands;
    std::size_t memory_bytes() const noexcept;
};

} // namespace sre
