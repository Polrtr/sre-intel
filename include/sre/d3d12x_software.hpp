#pragma once

// Software D3D12.X device: the bridge between the title's D3D12 command
// stream and SRE-INTEL's CPU graphics backend.
//
// In --cpu-only mode there is no ID3D12Device and no physical GPU. The title's
// D3D12.X calls are recorded into a command buffer (the D3D12-like model in
// d3d12_commands.hpp) and executed on CpuBackend, which rasterizes in
// software. This layer never creates a hardware device.
//
// Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include "sre/core.hpp"
#include "sre/cpu_backend.hpp"
#include "sre/d3d12_commands.hpp"

#include <cstdint>

namespace sre {

// One software D3D12.X device for the process. The runtime binds its CPU
// backend before the title records commands.
class D3D12XSoftwareDevice {
public:
    static D3D12XSoftwareDevice& instance();

    // Bind the CPU backend that will execute recorded command lists. The
    // runtime binds it during init(); without it, execute_command_list()
    // fails instead of pretending to render.
    void bind(CpuBackend* backend);
    void unbind();
    bool bound() const noexcept { return backend_ != nullptr; }

    // The bound CPU backend (nullptr when unbound). Set once by the runtime.
    CpuBackend* backend() const noexcept { return backend_; }

    // Returns a stable non-zero handle for the software device (the value the
    // title sees as its ID3D12Device*). No hardware object is created.
    std::uint64_t create_handle();

    // Record one D3D12 command (resource creation, state, draw, ...).
    Result record(const Command& command);

    // Discard the recorded commands (command allocator reset).
    void reset();

    // Execute the recorded commands on the CPU backend and clear the list.
    // Fails if no backend is bound (never fakes rendering).
    Result execute_command_list();

    // Commands recorded but not yet executed.
    const CommandBuffer& recorded() const noexcept { return buffer_; }

    // Number of command lists executed so far.
    std::uint64_t executed_lists() const noexcept { return executed_lists_; }

private:
    D3D12XSoftwareDevice() = default;

    CpuBackend* backend_ = nullptr;
    CommandBuffer buffer_;
    std::uint64_t executed_lists_ = 0;
    std::uint64_t next_handle_ = 1;
};

} // namespace sre
