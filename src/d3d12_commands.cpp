#include "sre/d3d12_commands.hpp"

namespace sre {

std::size_t CommandBuffer::memory_bytes() const noexcept {
    std::size_t total = commands.capacity() * sizeof(Command);
    for (const Command& command : commands) {
        const auto size = [&](auto&& payload) -> std::size_t {
            using T = std::decay_t<decltype(payload)>;
            if constexpr (std::is_same_v<T, CreateGraphicsPipelineState>) {
                return sizeof(T) + payload.shader_bytecode.capacity();
            } else if constexpr (std::is_same_v<T, UploadBuffer>) {
                return sizeof(T) + payload.data.capacity();
            } else if constexpr (std::is_same_v<T, UploadTexture>) {
                return sizeof(T) + payload.data.capacity();
            } else if constexpr (std::is_same_v<T, OMSetRenderTargets>) {
                return sizeof(T) +
                       payload.render_targets.capacity() * sizeof(Handle);
            } else if constexpr (std::is_same_v<T, RSSetViewports>) {
                return sizeof(T) + payload.viewports.capacity() *
                                       sizeof(Viewport);
            } else if constexpr (std::is_same_v<T, RSSetScissorRects>) {
                return sizeof(T) +
                       payload.scissors.capacity() * sizeof(ScissorRect);
            } else {
                return sizeof(T);
            }
        };
        std::visit(size, command);
    }
    return total;
}

} // namespace sre
