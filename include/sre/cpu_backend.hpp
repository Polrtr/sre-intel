#pragma once

// CPU graphics backend.
// Software implementation of the D3D12-like command model: a rasterizer with
// depth testing, perspective-correct attribute interpolation, texture
// sampling, vertex/index/constant buffers and render targets, all in RAM.
// No hardware acceleration is used; this is the target of --cpu-only.
// Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include "sre/cpu_device.hpp"
#include "sre/d3d12_commands.hpp"
#include "sre/framebuffer.hpp"
#include "sre/translation.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sre {

// One software texture: decoded RGBA8 texels plus metadata. Mip chain is
// stored level 0 only; higher mips are reported as explicitly unsupported
// on the CPU backend until a software mip generator is added.
class Texture {
public:
    Format format = Format::Unknown;
    Extent extent{};
    std::uint32_t mip_levels = 1;
    std::uint32_t array_size = 1;
    // Decoded level-0 texels, RGBA8, row-major, row_pitch bytes per row.
    std::vector<std::uint8_t> data;
    std::uint32_t row_pitch = 0;
    ResourceState state = ResourceState::Common;

    std::size_t memory_bytes() const noexcept {
        return static_cast<std::size_t>(data.size());
    }
};

// One software buffer: raw bytes in RAM.
class Buffer {
public:
    std::vector<std::uint8_t> data;
    ResourceState state = ResourceState::Common;

    std::size_t memory_bytes() const noexcept {
        return data.size();
    }
};

// One software pipeline state object.
class PipelineState {
public:
    PrimitiveTopology topology = PrimitiveTopology::TriangleList;
    Format rt_format = Format::R8G8B8A8_UNorm;
    Format ds_format = Format::Unknown;
    ComparisonFunc depth_func = ComparisonFunc::Less;
    bool depth_test_enabled = true;
    bool depth_write_enabled = true;
    bool blend_enabled = false;
    BlendFactor src_blend = BlendFactor::One;
    BlendFactor dst_blend = BlendFactor::Zero;
    // Shader bytecode (DXIL or the CPU backend's own bytecode). Real DXIL is
    // not executable by the CPU shader interpreter; it is reported as
    // explicitly unsupported so a title never silently gets wrong shading.
    std::vector<std::uint8_t> shader_bytecode;
    bool shader_is_dxil = false;
};

// One shader-resource view (texture + slot binding metadata).
class ShaderResourceView {
public:
    Handle texture = kNullHandle;
    Format format = Format::Unknown;
    Subresource subresource;
};

// One render-target / depth-stencil view into a texture subresource.
class RenderTargetView {
public:
    Handle texture = kNullHandle;
    Format format = Format::Unknown;
    Subresource subresource;
    bool depth_stencil = false;
};

// The current render/draw state the backend holds between commands.
class DrawState {
public:
    PrimitiveTopology topology = PrimitiveTopology::TriangleList;
    Viewport viewport{};
    ScissorRect scissor{};
    std::vector<Handle> render_targets;
    Handle depth_stencil = kNullHandle;
    Handle vertex_buffer = kNullHandle;
    std::uint32_t vertex_stride = 0;
    std::uint32_t vertex_offset = 0;
    Handle index_buffer = kNullHandle;
    Format index_format = Format::Unknown;
    std::uint32_t index_offset = 0;
    Handle pipeline = kNullHandle;
    // Bound shader-resource views per slot (slot 0 = the texture sampled by
    // the default pixel shader).
    std::vector<Handle> shader_resources;
};

// Vertex layout understood by the CPU backend (documented, fixed for the
// software rasterizer). A title's real vertex declaration is translated to
// this layout by the adapter; until then draws with other layouts are
// explicitly rejected.
struct CpuVertex {
    float pos[3] = {0.0f, 0.0f, 0.0f};
    float color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    float uv[2] = {0.0f, 0.0f};
};

class CpuBackend {
public:
    CpuBackend(CpuDevice& device, Framebuffer& framebuffer,
               const Config& config);
    ~CpuBackend();

    CpuBackend(const CpuBackend&) = delete;
    CpuBackend& operator=(const CpuBackend&) = delete;

    // Initialise backend tables within the memory budget.
    Result init();

    // Execute one internal render command (produced by the translator).
    Result execute(const RenderCommand& command);

    // Execute a full D3D12 command buffer (the path a real title uses).
    Result execute_command_buffer(const CommandBuffer& buffer);

    // Object management
    Handle create_texture(Format format, const Extent& extent,
                          std::uint32_t mip_levels, std::uint32_t array_size);
    Handle create_buffer(std::size_t size);
    Handle create_pipeline();
    Handle create_srv(Handle texture, Format format,
                      const Subresource& subresource);
    Handle create_rtv(Handle texture, Format format,
                      const Subresource& subresource, bool depth_stencil);
    Handle create_sampler();

    Result upload_texture(Handle texture, const Subresource& subresource,
                          const std::uint8_t* rgba8,
                          std::uint32_t width, std::uint32_t height,
                          std::uint32_t row_pitch);
    Result upload_buffer(Handle buffer, std::uint64_t offset,
                         const std::uint8_t* data, std::size_t size);

    // Resource barriers (tracked in software; no GPU stall).
    Result barrier(Handle resource, ResourceState before,
                   ResourceState after);

    // Current state access
    const DrawState& state() const noexcept { return state_; }
    CpuDevice& device() const noexcept { return device_; }

    // Total memory held by textures, buffers and pipelines.
    std::size_t allocated_memory_bytes() const noexcept;

private:
    // ---- command execution -------------------------------------------------
    Result do_clear(const RenderClear& cmd);
    Result do_triangle(const RenderTriangle& cmd);
    Result do_clip_triangle(const RenderClipTriangle& cmd);
    Result do_draw(const RenderDraw& cmd);
    Result do_clear_rt(const RenderClearRenderTarget& cmd);
    Result do_clear_ds(const RenderClearDepthStencil& cmd);
    Result do_set_viewport(const RenderSetViewport& cmd);
    Result do_set_scissor(const RenderSetScissor& cmd);
    Result do_bind_vb(const RenderBindVertexBuffer& cmd);
    Result do_bind_ib(const RenderBindIndexBuffer& cmd);
    Result do_bind_pipeline(const RenderBindPipeline& cmd);
    Result do_bind_texture(const RenderBindTexture& cmd);
    Result do_copy_texture(const RenderCopyTexture& cmd);
    Result do_present(const RenderPresent& cmd);

    // ---- D3D12 command buffer ----------------------------------------------
    Result do_create_device(const CreateDevice&);
    Result do_create_command_queue(const CreateCommandQueue&);
    Result do_create_command_list(const CreateCommandList&);
    Result do_create_committed_resource(const CreateCommittedResource&);
    Result do_create_srv(const CreateShaderResourceView&);
    Result do_create_rtv(const CreateRenderTargetView&);
    Result do_create_dsv(const CreateDepthStencilView&);
    Result do_create_sampler(const CreateSampler&);
    Result do_create_pso(const CreateGraphicsPipelineState&);
    Result do_reset_command_list(const ResetCommandList&);
    Result do_close_command_list(const CloseCommandList&);
    Result do_execute_command_list(const ExecuteCommandList&);
    Result do_barrier(const ResourceBarrier&);
    Result do_copy_resource(const CopyResource&);
    Result do_copy_texture_region(const CopyTextureRegion&);
    Result do_om_set_render_targets(const OMSetRenderTargets&);
    Result do_rs_set_viewports(const RSSetViewports&);
    Result do_rs_set_scissor_rects(const RSSetScissorRects&);
    Result do_ia_set_topology(const IASetPrimitiveTopology&);
    Result do_ia_set_vertex_buffer(const IASetVertexBuffer&);
    Result do_ia_set_index_buffer(const IASetIndexBuffer&);
    Result do_bind_pipeline_state(const BindPipelineState&);
    Result do_bind_shader_resource(const BindShaderResource&);
    Result do_draw_instanced(const DrawInstanced&);
    Result do_draw_indexed_instanced(const DrawIndexedInstanced&);
    Result do_draw(const Draw&);
    Result do_draw_indexed(const DrawIndexed&);
    Result do_dispatch(const Dispatch&);
    Result do_clear_rtv(const ClearRenderTargetView&);
    Result do_clear_dsv(const ClearDepthStencilView&);
    Result do_present(const Present&);
    Result do_upload_buffer(const UploadBuffer&);
    Result do_upload_texture(const UploadTexture&);

    // ---- rendering core ----------------------------------------------------
    // Rasterize one screen-space triangle with perspective-correct attrs.
    void rasterize_triangle(const ClipVertex& a, const ClipVertex& b,
                            const ClipVertex& c,
                            const PipelineState& pipeline);
    // Shade one fragment: default textured shader or user callback.
    Color shade_fragment(float u, float v, const float color[4],
                         const PipelineState& pipeline) const;
    // Sample a bound texture (slot 0), wrap/clamp, point filter.
    Color sample_texture(std::uint32_t slot, float u, float v) const;
    // Depth test + write for one pixel.
    bool depth_pass(std::size_t index, float depth) noexcept;

    // ---- object tables -----------------------------------------------------
public:
    Handle alloc_handle() noexcept { return device_.alloc_handle(); }
    Texture* texture_of(Handle h) noexcept;
    const Texture* texture_of(Handle h) const noexcept;
    Buffer* buffer_of(Handle h) noexcept;
    PipelineState* pipeline_of(Handle h) noexcept;
    ShaderResourceView* srv_of(Handle h) noexcept;
    RenderTargetView* rtv_of(Handle h) noexcept;

private:
    std::unordered_map<Handle, std::unique_ptr<Texture>> textures_;
    std::unordered_map<Handle, std::unique_ptr<Buffer>> buffers_;
    std::unordered_map<Handle, std::unique_ptr<PipelineState>> pipelines_;
    std::unordered_map<Handle, std::unique_ptr<ShaderResourceView>> srvs_;
    std::unordered_map<Handle, std::unique_ptr<RenderTargetView>> rtvs_;
    std::unordered_map<Handle, std::unique_ptr<PipelineState>> samplers_;

    std::size_t texture_memory_ = 0;
    std::size_t buffer_memory_ = 0;
    std::size_t pipeline_memory_ = 0;

    CpuDevice& device_;
    Framebuffer& framebuffer_;
    const Config& config_;
    DrawState state_;
};

} // namespace sre
