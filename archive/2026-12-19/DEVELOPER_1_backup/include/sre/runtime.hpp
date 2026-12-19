#pragma once

// Unified SRE-INTEL runtime: device, CPU backend, framebuffer and the
// single-frame execution path. Licensed under GNU GPL-3.0-or-later (see
// LICENSE).

#include "sre/core.hpp"
#include "sre/cpu_backend.hpp"
#include "sre/cpu_device.hpp"
#include "sre/d3d12_commands.hpp"
#include "sre/d3d12x_software.hpp"
#include "sre/framebuffer.hpp"
#include "sre/pe_loader.hpp"
#include "sre/title_executor.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sre {

// Orders DLL names so that every dependency appears before its dependents
// (VODKA/LARP initialisation order). `edges` are (dependent, dependency)
// pairs; names not in `names` are ignored. Cycles are broken deterministically
// (input order) and never drop a name.
std::vector<std::string> topological_dll_order(
    const std::vector<std::string>& names,
    const std::vector<std::pair<std::string, std::string>>& edges);

struct GameInfo {
    bool valid = false;
    bool pe_loaded = false;   // true only after sections are mapped in memory
    std::string exe_path;
    std::string machine;      // e.g. "x86-64"
    std::uint32_t entry_point = 0;
    std::uint64_t entry_point_64 = 0;
    std::uint64_t image_base = 0;
    std::uint64_t size_of_image = 0;
    std::uint64_t imported_resolved = 0;
    std::uint64_t imported_missing = 0;
    std::uint64_t relocations_applied = 0;  // DIR64 relocations applied from .reloc section
    bool tls_has_callbacks = false;         // Whether TLS directory has valid callbacks
    std::uint64_t iat_scanned = 0;          // IAT slots discovered
    std::uint64_t iat_resolved_hle = 0;     // bound to HLE stubs
    std::uint64_t iat_resolved_host = 0;    // bound to host functions
    std::uint64_t iat_unresolved = 0;       // left unchanged (unknown)
};

enum class State {
    Initialising,
    Ready,
    Rendering,
    Rendered,
    Failed,
    Shutdown,
};

// The runtime owns the framebuffer (so the CPU backend's reference stays
// valid) and drives init / load-game / single-frame / shutdown.
class Runtime {
public:
    Runtime();
    ~Runtime();

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    // Initialise the software device + backend. With cpu_only no physical
    // GPU adapter is ever created or queried.
    Result init(const Config& config);

    // Read the title's PE headers (identification only; no title code runs).
    Result load_game(const std::string& game_dir);

    // Execute exactly one frame and write config_.output_path. After this,
    // shutdown() must be called.
    Result run_single_frame();

    // Release all backend/device resources.
    Result shutdown();

    CpuDevice& device() noexcept { return device_; }
    CpuBackend& backend() noexcept { return *backend_; }
    Framebuffer& framebuffer() noexcept { return *fb_; }
    Config config() const noexcept { return config_; }
    State state() const noexcept { return state_; }
    bool cpu_only() const noexcept { return config_.cpu_only; }
    bool hardware_gpu_created() const noexcept {
        return device_.hardware_gpu_created();
    }
    std::size_t allocated_memory_bytes() const noexcept {
        return device_.allocated_memory_bytes() +
               (backend_ ? backend_->allocated_memory_bytes() : 0);
    }

    const GameInfo& game_info() const noexcept { return game_info_; }

    void associate_d3d12_device(std::uint64_t handle, CpuDevice* device);
    CpuDevice* get_d3d12_device(std::uint64_t handle) noexcept;

    // Controlled execution of the title's entry point in a guarded worker
    // thread (own stack, VEH guard, watchdog). The image is mapped at its
    // preferred base in executable memory and entered by RVA -- never as a
    // normal Windows executable. `watch_rvas` lists image RVAs whose pages
    // are write-protected so every write is captured with its writer RIP.
    // Returns the execution report.
    ExecutionReport execute_entry(std::uint32_t timeout_ms,
                                  const std::vector<std::uint32_t>& watch_rvas = {},
                                  bool loader_mode = false);

private:
    CpuDevice device_;
    Config config_;
    State state_ = State::Initialising;
    GameInfo game_info_;
    PeImage pe_image_;
    std::unique_ptr<Framebuffer> fb_;
    std::unique_ptr<CpuBackend> backend_;

    // Map from D3D12 device handle (software) to CpuDevice. Used when the
    // title's D3D12 commands need to be translated to CPU backend operations.
    std::unordered_map<std::uint64_t, CpuDevice*> d3d12_devices_;

    // Title DLLs mapped on demand by LoadLibrary, kept alive until shutdown.
    std::mutex title_dll_mutex_;
    std::vector<std::pair<std::string, void*>> title_dll_mappings_;

    // Prepared (non-executing) copy of the title image, kept for
    // loader-mode execution (LoadLibraryExW).
    std::vector<std::uint8_t> prepared_bytes_;
    std::string prepared_file_name_;

    // Drive letters mapped to host folders with DefineDosDevice for this
    // process (G: package, T: temp), removed at shutdown.
    std::vector<wchar_t> dos_device_letters_;

    // Map a title DLL from the game directory on demand (LoadLibrary). The
    // mapping stays alive until shutdown. Returns its base or 0.
    std::uintptr_t map_title_dll(const std::string& game_dir,
                                 const std::string& file);

    // Map the title's companion DLLs (referenced by the main image, present
    // in game_dir, not host-provided) in dependency order before entry.
    Result load_companion_dlls(const std::string& game_dir);

    const PeImage& pe_image() const noexcept { return pe_image_; }
};

} // namespace sre
