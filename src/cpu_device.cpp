#include "sre/cpu_device.hpp"

#include <cstring>

namespace sre {

CpuDevice::CpuDevice() = default;

CpuDevice::~CpuDevice() = default;

Result CpuDevice::init(bool cpu_only, const Config& config) {
    config_ = config;
    cpu_only_ = cpu_only;
    hardware_gpu_created_ = false;
    allocated_memory_ = 0;
    next_handle_ = 1;

    adapter_ = AdapterDesc{};
    adapter_.kind = AdapterKind::Software;
    adapter_.name = "SRE-INTEL CPU Backend (software)";
    adapter_.vendor_id = 0;
    adapter_.device_id = 0;
    adapter_.dedicated_video_memory = 0;
    // Shared system memory: report a conservative fraction of the budget so
    // the title sees a bounded, documented card rather than an infinite pool.
    adapter_.shared_system_memory = config_.memory_budget_bytes;
    adapter_.hardware_accelerated = false;

    // --cpu-only means: never create or query a physical GPU adapter. We do
    // not call IDXGIFactory/EnumAdapters, ID3D12CreateDevice, or any driver.
    // The software adapter is the only device.
    if (cpu_only) {
        adapter_.hardware_accelerated = false;
    }

    return Result::ok_result("CPU-only software device initialised; no physical GPU");
}

Result enumerate_adapters(bool /*cpu_only*/,
                          std::vector<AdapterDesc>& out) {
    out.clear();
    AdapterDesc adapter;
    adapter.kind = AdapterKind::Software;
    adapter.name = "SRE-INTEL CPU Backend (software)";
    adapter.vendor_id = 0;
    adapter.device_id = 0;
    adapter.dedicated_video_memory = 0;
    adapter.shared_system_memory = 256ull * 1024ull * 1024ull; // 256 MiB
    adapter.hardware_accelerated = false;
    out.push_back(std::move(adapter));
    return Result::ok_result("Software adapter enumerated; no hardware GPU queried");
}

} // namespace sre
