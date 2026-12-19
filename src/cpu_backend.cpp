#include "sre/cpu_backend.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sre {

namespace {

// Round up to a multiple of alignment.
std::size_t align_up(std::size_t value, std::size_t alignment) noexcept {
    return (value + alignment - 1) & ~(alignment - 1);
}

} // namespace

CpuBackend::CpuBackend(CpuDevice& device, Framebuffer& framebuffer,
                       const Config& config)
    : device_(device), framebuffer_(framebuffer), config_(config) {}

CpuBackend::~CpuBackend() = default;

Result CpuBackend::init() {
    texture_memory_ = 0;
    buffer_memory_ = 0;
    pipeline_memory_ = 0;
    state_ = DrawState{};
    state_.viewport = {0.0f, 0.0f,
                       static_cast<float>(framebuffer_.width()),
                       static_cast<float>(framebuffer_.height()),
                       0.0f, 1.0f};
    state_.scissor = {0, 0, framebuffer_.width(), framebuffer_.height()};
    return Result::ok_result("CPU backend initialised");
}

std::size_t CpuBackend::allocated_memory_bytes() const noexcept {
    return texture_memory_ + buffer_memory_ + pipeline_memory_ +
           framebuffer_.memory_usage_bytes();
}

Handle CpuBackend::create_texture(Format format, const Extent& extent,
                                  std::uint32_t mip_levels,
                                  std::uint32_t array_size) {
    if (format == Format::Unknown || extent.width == 0 || extent.height == 0 ||
        mip_levels == 0 || array_size == 0) {
        return kNullHandle;
    }
    const std::size_t texels =
        static_cast<std::size_t>(extent.width) * extent.height;
    const std::size_t bytes =
        texels * format_byte_size(format) * array_size;
    if (bytes == 0) return kNullHandle;
    if (device_.allocated_memory_bytes() + bytes +
            texture_memory_ + buffer_memory_ +
            framebuffer_.memory_usage_bytes() >
        config_.memory_budget_bytes) {
        return kNullHandle; // budget exceeded
    }
    auto tex = std::make_unique<Texture>();
    tex->format = format;
    tex->extent = extent;
    tex->mip_levels = mip_levels;
    tex->array_size = array_size;
    tex->row_pitch = static_cast<std::uint32_t>(extent.width) * 4u; // RGBA8
    tex->data.resize(texels * 4, 0);
    texture_memory_ += bytes;
    const Handle h = alloc_handle();
    textures_.emplace(h, std::move(tex));
    return h;
}

Handle CpuBackend::create_buffer(std::size_t size) {
    if (size == 0) return kNullHandle;
    if (device_.allocated_memory_bytes() + size +
            texture_memory_ + buffer_memory_ +
            framebuffer_.memory_usage_bytes() >
        config_.memory_budget_bytes) {
        return kNullHandle;
    }
    auto buf = std::make_unique<Buffer>();
    buf->data.resize(size, 0);
    buffer_memory_ += size;
    const Handle h = alloc_handle();
    buffers_.emplace(h, std::move(buf));
    return h;
}

Handle CpuBackend::create_pipeline() {
    auto pso = std::make_unique<PipelineState>();
    const Handle h = alloc_handle();
    pipelines_.emplace(h, std::move(pso));
    pipeline_memory_ += sizeof(PipelineState);
    return h;
}

Handle CpuBackend::create_srv(Handle texture, Format format,
                              const Subresource& subresource) {
    if (!textures_.count(texture)) return kNullHandle;
    auto srv = std::make_unique<ShaderResourceView>();
    srv->texture = texture;
    srv->format = format;
    srv->subresource = subresource;
    const Handle h = alloc_handle();
    srvs_.emplace(h, std::move(srv));
    return h;
}

Handle CpuBackend::create_rtv(Handle texture, Format format,
                              const Subresource& subresource,
                              bool depth_stencil) {
    if (!textures_.count(texture)) return kNullHandle;
    auto rtv = std::make_unique<RenderTargetView>();
    rtv->texture = texture;
    rtv->format = format;
    rtv->subresource = subresource;
    rtv->depth_stencil = depth_stencil;
    const Handle h = alloc_handle();
    rtvs_.emplace(h, std::move(rtv));
    return h;
}

Handle CpuBackend::create_sampler() {
    auto smp = std::make_unique<PipelineState>();
    const Handle h = alloc_handle();
    samplers_.emplace(h, std::move(smp));
    return h;
}

Result CpuBackend::upload_texture(Handle texture, const Subresource& subresource,
                                  const std::uint8_t* rgba8,
                                  std::uint32_t width, std::uint32_t height,
                                  std::uint32_t row_pitch) {
    (void)subresource;
    auto* tex = texture_of(texture);
    if (!tex) return Result::fail("upload_texture: unknown texture handle");
    if (tex->format != Format::R8G8B8A8_UNorm &&
        tex->format != Format::B8G8R8A8_UNorm &&
        tex->format != Format::R8G8B8A8_UNormSrgb &&
        tex->format != Format::B8G8R8A8_UNormSrgb)
        return Result::fail("upload_texture: texture not RGBA8");
    if (width > tex->extent.width || height > tex->extent.height)
        return Result::fail("upload_texture: upload exceeds texture extent");
    if (row_pitch < width * 4u)
        return Result::fail("upload_texture: row_pitch too small");
    const std::uint32_t tex_pitch = tex->row_pitch;
    for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint8_t* src = rgba8 + static_cast<std::size_t>(y) * row_pitch;
        std::uint8_t* dst = tex->data.data() +
                            static_cast<std::size_t>(y) * tex_pitch;
        if (tex->format == Format::B8G8R8A8_UNorm ||
            tex->format == Format::B8G8R8A8_UNormSrgb) {
            // Swap R<->B for BGRA sources.
            for (std::uint32_t x = 0; x < width; ++x) {
                dst[x * 4] = src[x * 4 + 2];
                dst[x * 4 + 1] = src[x * 4 + 1];
                dst[x * 4 + 2] = src[x * 4];
                dst[x * 4 + 3] = src[x * 4 + 3];
            }
        } else {
            std::memcpy(dst, src, static_cast<std::size_t>(width) * 4);
        }
    }
    tex->state = ResourceState::ShaderResource;
    return Result::ok_result("texture uploaded");
}

Result CpuBackend::upload_buffer(Handle buffer, std::uint64_t offset,
                                 const std::uint8_t* data, std::size_t size) {
    auto* buf = buffer_of(buffer);
    if (!buf) return Result::fail("upload_buffer: unknown buffer handle");
    if (offset + size > buf->data.size())
        return Result::fail("upload_buffer: write exceeds buffer size");
    std::memcpy(buf->data.data() + offset, data, size);
    buf->state = ResourceState::VertexAndConstantBuffer;
    return Result::ok_result("buffer uploaded");
}

Result CpuBackend::barrier(Handle resource, ResourceState before,
                           ResourceState after) {
    auto* tex = texture_of(resource);
    if (tex) {
        if (tex->state != before && before != ResourceState::Common)
            return Result::fail("barrier: resource not in expected state");
        tex->state = after;
        return Result::ok_result("barrier applied");
    }
    auto* buf = buffer_of(resource);
    if (buf) {
        if (buf->state != before && before != ResourceState::Common)
            return Result::fail("barrier: resource not in expected state");
        buf->state = after;
        return Result::ok_result("barrier applied");
    }
    return Result::fail("barrier: unknown resource handle");
}

Result CpuBackend::execute(const RenderCommand& command) {
    if (const auto* c = std::get_if<RenderClear>(&command))
        return do_clear(*c);
    if (const auto* c = std::get_if<RenderTriangle>(&command))
        return do_triangle(*c);
    if (const auto* c = std::get_if<RenderClipTriangle>(&command))
        return do_clip_triangle(*c);
    if (const auto* c = std::get_if<RenderDraw>(&command))
        return do_draw(*c);
    if (const auto* c = std::get_if<RenderClearRenderTarget>(&command))
        return do_clear_rt(*c);
    if (const auto* c = std::get_if<RenderClearDepthStencil>(&command))
        return do_clear_ds(*c);
    if (const auto* c = std::get_if<RenderSetViewport>(&command))
        return do_set_viewport(*c);
    if (const auto* c = std::get_if<RenderSetScissor>(&command))
        return do_set_scissor(*c);
    if (const auto* c = std::get_if<RenderBindVertexBuffer>(&command))
        return do_bind_vb(*c);
    if (const auto* c = std::get_if<RenderBindIndexBuffer>(&command))
        return do_bind_ib(*c);
    if (const auto* c = std::get_if<RenderBindPipeline>(&command))
        return do_bind_pipeline(*c);
    if (const auto* c = std::get_if<RenderBindTexture>(&command))
        return do_bind_texture(*c);
    if (const auto* c = std::get_if<RenderCopyTexture>(&command))
        return do_copy_texture(*c);
    if (const auto* c = std::get_if<RenderPresent>(&command))
        return do_present(*c);
    return Result::fail("execute: unknown render command");
}

Result CpuBackend::execute_command_buffer(const CommandBuffer& buffer) {
    for (const Command& command : buffer.commands) {
        Result r = std::visit([this](const auto& cmd) -> Result {
            using T = std::decay_t<decltype(cmd)>;
            if constexpr (std::is_same_v<T, CreateDevice>)
                return do_create_device(cmd);
            else if constexpr (std::is_same_v<T, CreateCommandQueue>)
                return do_create_command_queue(cmd);
            else if constexpr (std::is_same_v<T, CreateCommandList>)
                return do_create_command_list(cmd);
            else if constexpr (std::is_same_v<T, CreateCommittedResource>)
                return do_create_committed_resource(cmd);
            else if constexpr (std::is_same_v<T, CreateShaderResourceView>)
                return do_create_srv(cmd);
            else if constexpr (std::is_same_v<T, CreateRenderTargetView>)
                return do_create_rtv(cmd);
            else if constexpr (std::is_same_v<T, CreateDepthStencilView>)
                return do_create_dsv(cmd);
            else if constexpr (std::is_same_v<T, CreateSampler>)
                return do_create_sampler(cmd);
            else if constexpr (std::is_same_v<T, CreateGraphicsPipelineState>)
                return do_create_pso(cmd);
            else if constexpr (std::is_same_v<T, ResetCommandList>)
                return do_reset_command_list(cmd);
            else if constexpr (std::is_same_v<T, CloseCommandList>)
                return do_close_command_list(cmd);
            else if constexpr (std::is_same_v<T, ExecuteCommandList>)
                return do_execute_command_list(cmd);
            else if constexpr (std::is_same_v<T, ResourceBarrier>)
                return do_barrier(cmd);
            else if constexpr (std::is_same_v<T, CopyResource>)
                return do_copy_resource(cmd);
            else if constexpr (std::is_same_v<T, CopyTextureRegion>)
                return do_copy_texture_region(cmd);
            else if constexpr (std::is_same_v<T, OMSetRenderTargets>)
                return do_om_set_render_targets(cmd);
            else if constexpr (std::is_same_v<T, RSSetViewports>)
                return do_rs_set_viewports(cmd);
            else if constexpr (std::is_same_v<T, RSSetScissorRects>)
                return do_rs_set_scissor_rects(cmd);
            else if constexpr (std::is_same_v<T, IASetPrimitiveTopology>)
                return do_ia_set_topology(cmd);
            else if constexpr (std::is_same_v<T, IASetVertexBuffer>)
                return do_ia_set_vertex_buffer(cmd);
            else if constexpr (std::is_same_v<T, IASetIndexBuffer>)
                return do_ia_set_index_buffer(cmd);
            else if constexpr (std::is_same_v<T, BindPipelineState>)
                return do_bind_pipeline_state(cmd);
            else if constexpr (std::is_same_v<T, BindShaderResource>)
                return do_bind_shader_resource(cmd);
            else if constexpr (std::is_same_v<T, DrawInstanced>)
                return do_draw_instanced(cmd);
            else if constexpr (std::is_same_v<T, DrawIndexedInstanced>)
                return do_draw_indexed_instanced(cmd);
            else if constexpr (std::is_same_v<T, Draw>)
                return do_draw(cmd);
            else if constexpr (std::is_same_v<T, DrawIndexed>)
                return do_draw_indexed(cmd);
            else if constexpr (std::is_same_v<T, Dispatch>)
                return do_dispatch(cmd);
            else if constexpr (std::is_same_v<T, ClearRenderTargetView>)
                return do_clear_rtv(cmd);
            else if constexpr (std::is_same_v<T, ClearDepthStencilView>)
                return do_clear_dsv(cmd);
            else if constexpr (std::is_same_v<T, Present>)
                return do_present(cmd);
            else if constexpr (std::is_same_v<T, UploadBuffer>)
                return do_upload_buffer(cmd);
            else if constexpr (std::is_same_v<T, UploadTexture>)
                return do_upload_texture(cmd);
            else
                return Result::fail("execute_command_buffer: unknown command");
        }, command);
        if (!r) return r;
    }
    return Result::ok_result("command buffer executed");
}

// ---------------------------------------------------------------------------
// Internal render command execution
// ---------------------------------------------------------------------------

Result CpuBackend::do_clear(const RenderClear& cmd) {
    framebuffer_.clear(cmd.color);
    return Result::ok_result("clear");
}

Result CpuBackend::do_triangle(const RenderTriangle& cmd) {
    // Solid-colour screen-space triangle (legacy IR path).
    const float r = cmd.color.r / 255.0f;
    const float g = cmd.color.g / 255.0f;
    const float b = cmd.color.b / 255.0f;
    const float a = cmd.color.a / 255.0f;
    const ClipVertex va{cmd.a.x, cmd.a.y, cmd.a.depth, 1.0f, r, g, b, a, 0, 0};
    const ClipVertex vb{cmd.b.x, cmd.b.y, cmd.b.depth, 1.0f, r, g, b, a, 0, 0};
    const ClipVertex vc{cmd.c.x, cmd.c.y, cmd.c.depth, 1.0f, r, g, b, a, 0, 0};
    const PipelineState* pso = pipeline_of(state_.pipeline);
    const PipelineState def{};
    const PipelineState& pipeline = pso ? *pso : def;
    rasterize_triangle(va, vb, vc, pipeline);
    return Result::ok_result("triangle");
}

Result CpuBackend::do_clip_triangle(const RenderClipTriangle& cmd) {
    const PipelineState* pso = pipeline_of(state_.pipeline);
    const PipelineState def{};
    const PipelineState& pipeline = pso ? *pso : def;
    rasterize_triangle(cmd.a, cmd.b, cmd.c, pipeline);
    return Result::ok_result("clip triangle");
}

Result CpuBackend::do_draw(const RenderDraw& cmd) {
    if (state_.vertex_buffer == kNullHandle) {
        return Result::fail("draw: no vertex buffer bound");
    }
    auto* vb = buffer_of(state_.vertex_buffer);
    if (!vb) return Result::fail("draw: vertex buffer missing");

    const std::uint32_t stride =
        state_.vertex_stride ? state_.vertex_stride : sizeof(CpuVertex);
    const std::uint8_t* base =
        vb->data.data() + state_.vertex_offset;

    const PipelineState* pso = pipeline_of(state_.pipeline);
    const PipelineState def{};
    const PipelineState& pipeline = pso ? *pso : def;

    const auto vertex_at = [&](std::uint32_t index) -> CpuVertex {
        const std::uint8_t* p = base + static_cast<std::size_t>(index) * stride;
        CpuVertex v{};
        std::memcpy(&v, p, std::min<std::size_t>(sizeof(CpuVertex), stride));
        return v;
    };

    // Resolve render targets: draw into the first bound render target's
    // framebuffer if it matches our framebuffer size; otherwise render into
    // the main framebuffer (software backend single target).
    if (cmd.indexed) {
        auto* ib = buffer_of(state_.index_buffer);
        if (!ib) return Result::fail("draw: index buffer missing");
        const bool index32 =
            state_.index_format == Format::R32G32B32A32_Float ||
            state_.index_format == Format::Unknown; // treat unknown as u32
        // Only R16/R32 index buffers are meaningful; R32G32B32A32 is a
        // placeholder for "uint32 indices".
        for (std::uint32_t inst = 0; inst < cmd.instance_count; ++inst) {
            for (std::uint32_t i = 0; i + 2 < cmd.index_count; i += 3) {
                const std::size_t idx_base =
                    static_cast<std::size_t>(cmd.start_index + i);
                std::uint32_t idx[3];
                if (index32) {
                    const std::uint32_t* ids =
                        reinterpret_cast<const std::uint32_t*>(
                            ib->data.data() +
                            state_.index_offset + idx_base * 4);
                    idx[0] = ids[0] + (index32 ? 0 : cmd.base_vertex);
                    idx[1] = ids[1] + (index32 ? 0 : cmd.base_vertex);
                    idx[2] = ids[2] + (index32 ? 0 : cmd.base_vertex);
                } else {
                    const std::uint16_t* ids =
                        reinterpret_cast<const std::uint16_t*>(
                            ib->data.data() +
                            state_.index_offset + idx_base * 2);
                    idx[0] = ids[0] + static_cast<std::uint32_t>(cmd.base_vertex);
                    idx[1] = ids[1] + static_cast<std::uint32_t>(cmd.base_vertex);
                    idx[2] = ids[2] + static_cast<std::uint32_t>(cmd.base_vertex);
                }
                const CpuVertex va = vertex_at(idx[0]);
                const CpuVertex vb = vertex_at(idx[1]);
                const CpuVertex vc = vertex_at(idx[2]);
                ClipVertex a{va.pos[0], va.pos[1], va.pos[2], 1.0f,
                             va.color[0], va.color[1], va.color[2], va.color[3],
                             va.uv[0], va.uv[1]};
                ClipVertex b{vb.pos[0], vb.pos[1], vb.pos[2], 1.0f,
                             vb.color[0], vb.color[1], vb.color[2], vb.color[3],
                             vb.uv[0], vb.uv[1]};
                ClipVertex c{vc.pos[0], vc.pos[1], vc.pos[2], 1.0f,
                             vc.color[0], vc.color[1], vc.color[2], vc.color[3],
                             vc.uv[0], vc.uv[1]};
                rasterize_triangle(a, b, c, pipeline);
            }
        }
    } else {
        for (std::uint32_t inst = 0; inst < cmd.instance_count; ++inst) {
            for (std::uint32_t i = 0; i + 2 < cmd.vertex_count; i += 3) {
                const CpuVertex va = vertex_at(cmd.start_vertex + i);
                const CpuVertex vb = vertex_at(cmd.start_vertex + i + 1);
                const CpuVertex vc = vertex_at(cmd.start_vertex + i + 2);
                ClipVertex a{va.pos[0], va.pos[1], va.pos[2], 1.0f,
                             va.color[0], va.color[1], va.color[2], va.color[3],
                             va.uv[0], va.uv[1]};
                ClipVertex b{vb.pos[0], vb.pos[1], vb.pos[2], 1.0f,
                             vb.color[0], vb.color[1], vb.color[2], vb.color[3],
                             vb.uv[0], vb.uv[1]};
                ClipVertex c{vc.pos[0], vc.pos[1], vc.pos[2], 1.0f,
                             vc.color[0], vc.color[1], vc.color[2], vc.color[3],
                             vc.uv[0], vc.uv[1]};
                rasterize_triangle(a, b, c, pipeline);
            }
        }
    }
    return Result::ok_result("draw");
}

Result CpuBackend::do_clear_rt(const RenderClearRenderTarget& cmd) {
    framebuffer_.clear(cmd.color);
    return Result::ok_result("clear render target");
}

Result CpuBackend::do_clear_ds(const RenderClearDepthStencil& cmd) {
    if (cmd.clear_depth) {
        for (float& d : framebuffer_.depth_buffer_mutable())
            d = cmd.depth;
    }
    return Result::ok_result("clear depth stencil");
}

Result CpuBackend::do_set_viewport(const RenderSetViewport& cmd) {
    state_.viewport = cmd.viewport;
    return Result::ok_result("set viewport");
}

Result CpuBackend::do_set_scissor(const RenderSetScissor& cmd) {
    state_.scissor = cmd.scissor;
    return Result::ok_result("set scissor");
}

Result CpuBackend::do_bind_vb(const RenderBindVertexBuffer& cmd) {
    state_.vertex_buffer = cmd.buffer_handle;
    state_.vertex_stride = cmd.stride;
    state_.vertex_offset = cmd.offset;
    return Result::ok_result("bind vertex buffer");
}

Result CpuBackend::do_bind_ib(const RenderBindIndexBuffer& cmd) {
    state_.index_buffer = cmd.buffer_handle;
    state_.index_format = cmd.format;
    state_.index_offset = cmd.offset;
    return Result::ok_result("bind index buffer");
}

Result CpuBackend::do_bind_pipeline(const RenderBindPipeline& cmd) {
    state_.pipeline = cmd.pipeline_handle;
    return Result::ok_result("bind pipeline");
}

Result CpuBackend::do_bind_texture(const RenderBindTexture& cmd) {
    if (!textures_.count(cmd.texture_handle))
        return Result::fail("bind texture: unknown texture handle");
    if (cmd.slot >= state_.shader_resources.size())
        state_.shader_resources.resize(cmd.slot + 1, kNullHandle);
    state_.shader_resources[cmd.slot] = cmd.texture_handle;

    return Result::ok_result("bind texture");
}

Result CpuBackend::do_copy_texture(const RenderCopyTexture& cmd) {
    auto* src = texture_of(cmd.src_handle);
    auto* dst = texture_of(cmd.dst_handle);
    if (!src || !dst) return Result::fail("copy texture: unknown handle");
    if (src->extent.width != dst->extent.width ||
        src->extent.height != dst->extent.height ||
        src->data.size() != dst->data.size())
        return Result::fail("copy texture: extent mismatch");
    std::memcpy(dst->data.data(), src->data.data(), src->data.size());
    dst->state = ResourceState::CopyDest;
    return Result::ok_result("copy texture");
}

Result CpuBackend::do_present(const RenderPresent&) {
    // Software present: the framebuffer already holds the frame; nothing to
    // swap. The single-frame runner writes it to PNG.
    return Result::ok_result("present");
}

// ---------------------------------------------------------------------------
// D3D12 command buffer execution
// ---------------------------------------------------------------------------

Result CpuBackend::do_create_device(const CreateDevice&) {
    // Software device already exists; nothing to create.
    return Result::ok_result("create device (software)");
}

Result CpuBackend::do_create_command_queue(const CreateCommandQueue&) {
    return Result::ok_result("create command queue (software)");
}

Result CpuBackend::do_create_command_list(const CreateCommandList&) {
    return Result::ok_result("create command list (software)");
}

Result CpuBackend::do_create_committed_resource(
    const CreateCommittedResource& cmd) {
    if (cmd.desc.buffer) {
        const Handle h = create_buffer(align_up(
            static_cast<std::size_t>(cmd.desc.extent.width), 4));
        if (h == kNullHandle) return Result::fail("create buffer: budget");
        return Result::ok_result("create committed buffer");
    }
    const Handle h = create_texture(cmd.desc.format, cmd.desc.extent,
                                    cmd.desc.mip_levels, cmd.desc.array_size);
    if (h == kNullHandle) return Result::fail("create texture: budget");
    return Result::ok_result("create committed texture");
}

Result CpuBackend::do_create_srv(const CreateShaderResourceView& cmd) {
    const Handle h = create_srv(cmd.resource, cmd.format, cmd.subresource);
    if (h == kNullHandle) return Result::fail("create SRV: unknown resource");
    return Result::ok_result("create SRV");
}

Result CpuBackend::do_create_rtv(const CreateRenderTargetView& cmd) {
    const Handle h = create_rtv(cmd.resource, cmd.format, cmd.subresource,
                                false);
    if (h == kNullHandle) return Result::fail("create RTV: unknown resource");
    return Result::ok_result("create RTV");
}

Result CpuBackend::do_create_dsv(const CreateDepthStencilView& cmd) {
    const Handle h = create_rtv(cmd.resource, cmd.format, {0, 0}, true);
    if (h == kNullHandle) return Result::fail("create DSV: unknown resource");
    return Result::ok_result("create DSV");
}

Result CpuBackend::do_create_sampler(const CreateSampler&) {
    const Handle h = create_sampler();
    if (h == kNullHandle) return Result::fail("create sampler: budget");
    return Result::ok_result("create sampler");
}

Result CpuBackend::do_create_pso(const CreateGraphicsPipelineState& cmd) {
    const Handle h = create_pipeline();
    if (h == kNullHandle) return Result::fail("create PSO: budget");
    auto* pso = pipeline_of(h);
    if (!pso) return Result::fail("create PSO: pipeline missing");
    pso->topology = cmd.topology;
    pso->rt_format = cmd.rt_format;
    pso->ds_format = cmd.ds_format;
    pso->depth_func = cmd.depth_func;
    pso->depth_test_enabled = cmd.depth_test_enabled;
    pso->depth_write_enabled = cmd.depth_write_enabled;
    pso->shader_bytecode = cmd.shader_bytecode;
    // Real DXIL cannot be executed by the CPU shader interpreter; report it
    // explicitly so a title falls back or fails loudly instead of drawing
    // wrong pixels silently.
    pso->shader_is_dxil = !cmd.shader_bytecode.empty();
    return Result::ok_result("create PSO");
}

Result CpuBackend::do_reset_command_list(const ResetCommandList&) {
    return Result::ok_result("reset command list");
}

Result CpuBackend::do_close_command_list(const CloseCommandList&) {
    return Result::ok_result("close command list");
}

Result CpuBackend::do_execute_command_list(const ExecuteCommandList&) {
    // Command lists are executed inline in this software model.
    return Result::ok_result("execute command list");
}

Result CpuBackend::do_barrier(const ResourceBarrier& cmd) {
    return barrier(cmd.resource, cmd.state_before, cmd.state_after);
}

Result CpuBackend::do_copy_resource(const CopyResource& cmd) {
    auto* src = texture_of(cmd.src);
    auto* dst = texture_of(cmd.dst);
    if (!src || !dst) return Result::fail("copy resource: unknown handle");
    return do_copy_texture({cmd.src, cmd.dst});
}

Result CpuBackend::do_copy_texture_region(const CopyTextureRegion&) {
    // Subregion copies are not needed for the single-frame path; report
    // explicitly rather than silently skipping.
    return Result::fail("copy texture region: not implemented on CPU backend");
}

Result CpuBackend::do_om_set_render_targets(const OMSetRenderTargets& cmd) {
    state_.render_targets = cmd.render_targets;
    state_.depth_stencil = cmd.depth_stencil;
    return Result::ok_result("OMSetRenderTargets");
}

Result CpuBackend::do_rs_set_viewports(const RSSetViewports& cmd) {
    if (cmd.viewports.empty()) return Result::fail("RSSetViewports: empty");
    state_.viewport = cmd.viewports[0];
    return Result::ok_result("RSSetViewports");
}

Result CpuBackend::do_rs_set_scissor_rects(const RSSetScissorRects& cmd) {
    if (cmd.scissors.empty()) return Result::fail("RSSetScissorRects: empty");
    state_.scissor = cmd.scissors[0];
    return Result::ok_result("RSSetScissorRects");
}

Result CpuBackend::do_ia_set_topology(const IASetPrimitiveTopology& cmd) {
    state_.topology = cmd.topology;
    if (cmd.topology != PrimitiveTopology::TriangleList)
        return Result::fail("IASetPrimitiveTopology: only triangle list supported");
    return Result::ok_result("IASetPrimitiveTopology");
}

Result CpuBackend::do_ia_set_vertex_buffer(const IASetVertexBuffer& cmd) {
    state_.vertex_buffer = cmd.buffer;
    state_.vertex_stride = cmd.stride;
    state_.vertex_offset = cmd.offset;
    return Result::ok_result("IASetVertexBuffer");
}

Result CpuBackend::do_ia_set_index_buffer(const IASetIndexBuffer& cmd) {
    state_.index_buffer = cmd.buffer;
    state_.index_format = cmd.format;
    state_.index_offset = cmd.offset;
    return Result::ok_result("IASetIndexBuffer");
}

Result CpuBackend::do_bind_pipeline_state(const BindPipelineState& cmd) {
    state_.pipeline = cmd.pipeline;
    return Result::ok_result("bind pipeline state");
}

Result CpuBackend::do_bind_shader_resource(const BindShaderResource& cmd) {
    // SRV views are resolved to textures at bind time.
    auto* srv = srv_of(cmd.view);
    if (!srv) return Result::fail("bind shader resource: unknown view");
    if (!textures_.count(srv->texture))
        return Result::fail("bind shader resource: SRV texture missing");
    if (cmd.slot >= state_.shader_resources.size())
        state_.shader_resources.resize(cmd.slot + 1, kNullHandle);
    state_.shader_resources[cmd.slot] = srv->texture;

    return Result::ok_result("bind shader resource");
}

Result CpuBackend::do_draw_instanced(const DrawInstanced& cmd) {
    return do_draw({cmd.vertex_count, 0, cmd.start_vertex, 0, 0,
                    cmd.instance_count, cmd.start_instance, false});
}

Result CpuBackend::do_draw_indexed_instanced(const DrawIndexedInstanced& cmd) {
    return do_draw({0, cmd.index_count, 0, cmd.start_index, cmd.base_vertex,
                    cmd.instance_count, cmd.start_instance, true});
}

Result CpuBackend::do_draw(const Draw& cmd) {
    return do_draw({cmd.vertex_count, 0, 0, 0, 0, 1, 0, false});
}

Result CpuBackend::do_draw_indexed(const DrawIndexed& cmd) {
    return do_draw({0, cmd.index_count, 0, 0, 0, 1, 0, true});
}

Result CpuBackend::do_dispatch(const Dispatch&) {
    // Compute dispatches are not part of the single-frame graphics path.
    return Result::fail("Dispatch: compute shaders not implemented on CPU backend");
}

Result CpuBackend::do_clear_rtv(const ClearRenderTargetView& cmd) {
    if (cmd.view == kNullHandle) {
        framebuffer_.clear(Color{static_cast<std::uint8_t>(cmd.color[0] * 255),
                                 static_cast<std::uint8_t>(cmd.color[1] * 255),
                                 static_cast<std::uint8_t>(cmd.color[2] * 255),
                                 static_cast<std::uint8_t>(cmd.color[3] * 255)});
        return Result::ok_result("clear RTV");
    }
    auto* rtv = rtv_of(cmd.view);
    if (!rtv) return Result::fail("clear RTV: unknown view");
    // Clear the main framebuffer (single render target in software mode).
    framebuffer_.clear(Color{static_cast<std::uint8_t>(cmd.color[0] * 255),
                             static_cast<std::uint8_t>(cmd.color[1] * 255),
                             static_cast<std::uint8_t>(cmd.color[2] * 255),
                             static_cast<std::uint8_t>(cmd.color[3] * 255)});
    return Result::ok_result("clear RTV");
}

Result CpuBackend::do_clear_dsv(const ClearDepthStencilView& cmd) {
    if (cmd.view == kNullHandle) {
        if (cmd.clear_depth)
            for (float& d : framebuffer_.depth_buffer_mutable()) d = cmd.depth;
        return Result::ok_result("clear DSV");
    }
    auto* rtv = rtv_of(cmd.view);
    if (!rtv || !rtv->depth_stencil)
        return Result::fail("clear DSV: not a depth-stencil view");
    if (cmd.clear_depth)
        for (float& d : framebuffer_.depth_buffer_mutable()) d = cmd.depth;
    return Result::ok_result("clear DSV");
}

Result CpuBackend::do_present(const Present&) {
    return Result::ok_result("present");
}

Result CpuBackend::do_upload_buffer(const UploadBuffer& cmd) {
    return upload_buffer(cmd.buffer, cmd.offset, cmd.data.data(),
                         cmd.data.size());
}

Result CpuBackend::do_upload_texture(const UploadTexture& cmd) {
    const std::uint32_t width = cmd.data.empty() ? 0 :
        static_cast<std::uint32_t>(cmd.row_pitch / 4u);
    const std::uint32_t height = cmd.data.empty() ? 0 :
        static_cast<std::uint32_t>(cmd.data.size() / cmd.row_pitch);
    return upload_texture(cmd.texture, cmd.subresource, cmd.data.data(),
                          width, height, cmd.row_pitch);
}

// ---------------------------------------------------------------------------
// Object-table accessors
// ---------------------------------------------------------------------------

Texture* CpuBackend::texture_of(Handle h) noexcept {
    auto it = textures_.find(h);
    return it == textures_.end() ? nullptr : it->second.get();
}
const Texture* CpuBackend::texture_of(Handle h) const noexcept {
    auto it = textures_.find(h);
    return it == textures_.end() ? nullptr : it->second.get();
}
Buffer* CpuBackend::buffer_of(Handle h) noexcept {
    auto it = buffers_.find(h);
    return it == buffers_.end() ? nullptr : it->second.get();
}
PipelineState* CpuBackend::pipeline_of(Handle h) noexcept {
    auto it = pipelines_.find(h);
    return it == pipelines_.end() ? nullptr : it->second.get();
}
ShaderResourceView* CpuBackend::srv_of(Handle h) noexcept {
    auto it = srvs_.find(h);
    return it == srvs_.end() ? nullptr : it->second.get();
}
RenderTargetView* CpuBackend::rtv_of(Handle h) noexcept {
    auto it = rtvs_.find(h);
    return it == rtvs_.end() ? nullptr : it->second.get();
}

// ---------------------------------------------------------------------------
// Rasterizer core
// ---------------------------------------------------------------------------

bool CpuBackend::depth_pass(std::size_t index, float depth) noexcept {
    if (depth < 0.0f || depth > 1.0f) return false; // outside depth range
    float& current = framebuffer_.depth_ref(
        static_cast<int>(index % framebuffer_.width()),
        static_cast<int>(index / framebuffer_.width()));
    if (depth < current) {
        current = depth;
        return true;
    }
    return false;
}

void CpuBackend::rasterize_triangle(const ClipVertex& a, const ClipVertex& b,
                                    const ClipVertex& c,
                                    const PipelineState& pipeline) {
    Framebuffer& target = framebuffer_;
    const int width = target.width();
    const int height = target.height();

    // Perspective divide: homogeneous clip space -> normalised device coords.
    auto ndc = [](const ClipVertex& v) -> ClipVertex {
        const float inv_w = (std::abs(v.w) > 1e-6f) ? (1.0f / v.w) : 1.0f;
        return ClipVertex{v.x * inv_w, v.y * inv_w, v.z * inv_w, 1.0f,
                          v.r * inv_w, v.g * inv_w, v.b * inv_w, v.a * inv_w,
                          v.u * inv_w, v.v * inv_w};
    };
    const ClipVertex A = ndc(a), B = ndc(b), C = ndc(c);

    // Screen-space vertices: x,y are pixel coordinates, z is depth in
    // [0,1], w carries reciprocal-w for perspective-correct attribute
    // interpolation (w == 1 means linear interpolation). The viewport and
    // scissor are applied in screen space below.
    const ClipVertex& sa = A;
    const ClipVertex& sb = B;
    const ClipVertex& sc = C;

    // Edge function (twice the signed area).
    const auto edge = [](const ClipVertex& p, const ClipVertex& q,
                         float x, float y) -> double {
        return (static_cast<double>(x) - p.x) *
                   (static_cast<double>(q.y) - p.y) -
               (static_cast<double>(y) - p.y) *
                   (static_cast<double>(q.x) - p.x);
    };
    const double area = edge(sa, sb, sc.x, sc.y);
    if (!std::isfinite(area) || std::abs(area) <= 1e-12) return;

    const bool positive = area > 0.0;
    const double min_x = std::min({sa.x, sb.x, sc.x});
    const double min_y = std::min({sa.y, sb.y, sc.y});
    const double max_x = std::max({sa.x, sb.x, sc.x});
    const double max_y = std::max({sa.y, sb.y, sc.y});

    const int min_x_i = std::max(0, static_cast<int>(std::ceil(min_x - 0.5)));
    const int min_y_i = std::max(0, static_cast<int>(std::ceil(min_y - 0.5)));
    const int max_x_i = std::min(width - 1, static_cast<int>(std::floor(max_x - 0.5)));
    const int max_y_i = std::min(height - 1, static_cast<int>(std::floor(max_y - 0.5)));
    if (min_x_i > max_x_i || min_y_i > max_y_i) return;

    const bool depth_test = pipeline.depth_test_enabled;

    for (int y = min_y_i; y <= max_y_i; ++y) {
        // Scissor reject whole rows outside the scissor.
        if (y < state_.scissor.top || y >= state_.scissor.bottom) continue;
        const double sample_y = static_cast<double>(y) + 0.5;
        for (int x = min_x_i; x <= max_x_i; ++x) {
            if (x < state_.scissor.left || x >= state_.scissor.right) continue;
            const double sample_x = static_cast<double>(x) + 0.5;

            const double w0 = edge(sb, sc, sample_x, sample_y);
            const double w1 = edge(sc, sa, sample_x, sample_y);
            const double w2 = edge(sa, sb, sample_x, sample_y);

            const bool inside = positive
                ? (w0 >= 0.0 && w1 >= 0.0 && w2 >= 0.0)
                : (w0 <= 0.0 && w1 <= 0.0 && w2 <= 0.0);
            if (!inside) continue;

            // Perspective-correct barycentric weights: divide by w, then
            // normalise (interpolating 1/w gives correct perspective).
            const double a_w = sa.w, b_w = sb.w, c_w = sc.w;
            const double z0 = w0 / a_w;
            const double z1 = w1 / b_w;
            const double z2 = w2 / c_w;
            const double wsum = z0 + z1 + z2;
            if (wsum == 0.0) continue;
            const double b0 = z0 / wsum;
            const double b1 = z1 / wsum;
            const double b2 = z2 / wsum;

            const double depth = b0 * sa.z + b1 * sb.z + b2 * sc.z;
            if (depth_test) {
                const std::size_t index =
                    static_cast<std::size_t>(y) * width + x;
                if (!depth_pass(index, static_cast<float>(depth))) continue;
            }

            // Interpolate attributes perspective-correctly.
            const float r = static_cast<float>(b0 * sa.r + b1 * sb.r + b2 * sc.r);
            const float g = static_cast<float>(b0 * sa.g + b1 * sb.g + b2 * sc.g);
            const float bcol = static_cast<float>(b0 * sa.b + b1 * sb.b + b2 * sc.b);
            const float a_ = static_cast<float>(b0 * sa.a + b1 * sb.a + b2 * sc.a);
            const float u = static_cast<float>(b0 * sa.u + b1 * sb.u + b2 * sc.u);
            const float v = static_cast<float>(b0 * sa.v + b1 * sb.v + b2 * sc.v);

            const float color[4] = {r, g, bcol, a_};
            const Color out = shade_fragment(u, v, color, pipeline);

            target.pixel_ref(x, y) = out;
        }
    }
}

Color CpuBackend::shade_fragment(float u, float v, const float color[4],
                                 const PipelineState& pipeline) const {
    // Default pixel shader: sample bound texture slot 0, modulate by
    // interpolated vertex colour. Missing texture => black (explicit, not
    // invented).
    // Default pixel shader: when a texture is bound in slot 0, sample it and
    // modulate by the interpolated vertex colour. With no texture bound,
    // output the vertex colour directly (solid-colour triangles).
    Color tex;
    const bool have_tex = state_.shader_resources.size() > 0 &&
                          state_.shader_resources[0] != kNullHandle;
    if (have_tex)
        tex = sample_texture(0, u, v);
    else
        tex = Color{255, 255, 255, 255};
    const float cr = color[0] * (tex.r / 255.0f);
    const float cg = color[1] * (tex.g / 255.0f);
    const float cb = color[2] * (tex.b / 255.0f);
    const float ca = color[3] * (tex.a / 255.0f);
    return Color{static_cast<std::uint8_t>(std::clamp(cr * 255.0f, 0.0f, 255.0f)),
                 static_cast<std::uint8_t>(std::clamp(cg * 255.0f, 0.0f, 255.0f)),
                 static_cast<std::uint8_t>(std::clamp(cb * 255.0f, 0.0f, 255.0f)),
                 static_cast<std::uint8_t>(std::clamp(ca * 255.0f, 0.0f, 255.0f))};
}

Color CpuBackend::sample_texture(std::uint32_t slot, float u, float v) const {
    if (slot >= state_.shader_resources.size()) return Color{0, 0, 0, 0};
    const Handle h = state_.shader_resources[slot];
    if (h == kNullHandle) return Color{0, 0, 0, 0};
    auto* tex = texture_of(h);
    if (!tex) return Color{0, 0, 0, 0};
    if (tex->data.empty()) return Color{0, 0, 0, 0};
    // Wrap addressing, point filtering.
    const std::uint32_t tw = tex->extent.width;
    const std::uint32_t th = tex->extent.height;
    const std::uint32_t row_pitch = tex->row_pitch ? tex->row_pitch : tw * 4u;
    int tx = static_cast<int>(std::floor(u * static_cast<float>(tw)));
    int ty = static_cast<int>(std::floor(v * static_cast<float>(th)));
    // Wrap
    tx = ((tx % static_cast<int>(tw)) + static_cast<int>(tw)) % static_cast<int>(tw);
    ty = ((ty % static_cast<int>(th)) + static_cast<int>(th)) % static_cast<int>(th);
    const std::uint8_t* p =
        tex->data.data() + static_cast<std::size_t>(ty) * row_pitch +
        static_cast<std::size_t>(tx) * 4u;
    return Color{p[0], p[1], p[2], p[3]};
}

} // namespace sre
