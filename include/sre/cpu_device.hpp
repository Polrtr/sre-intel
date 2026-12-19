#pragma once

// CPU-only graphics device.
// Mirrors the LARP-AMD device/adapter concept (one device per process,
// DXGI adapter side) but implemented entirely in software. In --cpu-only
// mode this is the only device: no ID3D12Device, no IDXGIFactory, no
// adapter enumeration and no GPU memory are ever touched, which the unit
// tests assert explicitly.
// Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include "sre/core.hpp"
#include "sre/d3d12_commands.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace sre {

// What kind of adapter the runtime sees.
enum class AdapterKind {
    None,            // no adapter queried (default before init)
    Software,        // SRE-INTEL CPU backend (used in --cpu-only mode)
    Hardware,        // a real physical GPU adapter (NOT used in --cpu-only)
};

// A software adapter description. Reports a single warp processor so the
// title sees a device with bounded, documented capabilities.
struct AdapterDesc {
    AdapterKind kind = AdapterKind::None;
    std::string name;
    std::uint32_t vendor_id = 0;
    std::uint32_t device_id = 0;
    std::uint64_t dedicated_video_memory = 0;   // 0 for software (shared RAM)
    std::uint64_t shared_system_memory = 0;
    bool hardware_accelerated = false;
};

// Software device: owns all graphics objects in RAM (textures, buffers,
// pipelines, views) and exposes the D3D12-like command model as in-process
// operations. It is the target of --cpu-only.
class CpuDevice {
public:
    CpuDevice();
    ~CpuDevice();

    CpuDevice(const CpuDevice&) = delete;
    CpuDevice& operator=(const CpuDevice&) = delete;

    // Initialise the software device. When cpu_only is true it verifies no
    // hardware adapter is created. Returns an error if a GPU is required but
    // unavailable.
    Result init(bool cpu_only, const Config& config);

    const AdapterDesc& adapter() const noexcept { return adapter_; }
    bool cpu_only() const noexcept { return cpu_only_; }
    const Config& config() const noexcept { return config_; }

    // Whether any physical GPU handle has been created (must stay false in
    // --cpu-only mode).
    bool hardware_gpu_created() const noexcept { return hardware_gpu_created_; }

    // Object-table access (used by the CPU backend).
    Handle alloc_handle() noexcept { return next_handle_++; }

    // Bounded object storage so a single-frame run stays within the memory
    // budget.
    std::size_t allocated_memory_bytes() const noexcept {
        return allocated_memory_;
    }

private:
    AdapterDesc adapter_;
    Config config_;
    bool cpu_only_ = false;
    bool hardware_gpu_created_ = false;
    Handle next_handle_ = 1;
    std::size_t allocated_memory_ = 0;
};

// Enumerate adapters. In --cpu-only mode returns exactly one software
// adapter and never queries the display driver or GPU hardware.
Result enumerate_adapters(bool cpu_only, std::vector<AdapterDesc>& out);

} // namespace sre
