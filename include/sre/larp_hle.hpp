#pragma once

// LARP-AMD HLE (High-Level Emulation) design ported to C++17 for SRE-INTEL.
// Implements Xbox system API stubs that the title imports: kernel, xmem,
// files, and related modules. Resolution order: HLE modules → host
// (Windows API pass-through) → Missing.
// Adapted from larp-hle (GPL-3.0-or-later). See THIRD_PARTY_NOTICES.txt.

#include "sre/larp_loader.hpp"
#include "sre/cpu_device.hpp"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace sre {

// Process-wide state the HLE implementations need.
// Mirrors larp-hle::runtime.
namespace runtime {

/// Records where the title's main image is mapped. The title expects
/// `GetModuleHandle(NULL)` to return this, not our own exe.
void set_main_image(std::uintptr_t base);
std::uintptr_t main_image(); // 0 if not set

/// Original file of each title image we mapped, by base address.
void set_image_path(std::uintptr_t base, const std::string& path);
std::string image_path(std::uintptr_t base);
void forget_image(std::uintptr_t base);
bool image_named(const std::string& file); // any case

/// Base address of the mapped image whose file name is `file` (any case),
/// or 0 if it is not one of the title's images.
std::uintptr_t image_base_named(const std::string& file);

/// Maps a title DLL the title loads itself (LoadLibrary) and returns its
/// base; returns nullopt if `file` is not one of the title's DLLs.
using TitleDllLoader = std::function<std::uintptr_t(const std::string& file)>;
void set_title_dll_loader(TitleDllLoader loader);
std::uintptr_t load_title_dll(const std::string& file);

} // namespace runtime

// Virtual drives over host folders (mirrors larp-hle::modules::files): on the
// console the title's package is a drive of its own (G:) and temporary files
// live on T:, so titles build paths on that assumption. Every HLE file API
// rewrites a path on a mounted drive to the host folder behind it; any other
// path reaches the host unchanged. Letters are chosen among those the host
// does not use, so no host drive is hidden.
namespace files {

/// Mount host directory `root` at drive `letter` (e.g. L'G'). Replaces an
/// existing mount of that letter.
void mount_at(wchar_t letter, const std::wstring& root);

/// Remove the mount at `letter`, if any.
void unmount(wchar_t letter);

/// Host path for `title_path` when it is on a mounted drive; empty string
/// otherwise. Handles `X:\...`, `X:/...`, `X:relative`, `\\?\X:\...`, and
/// switches to the `\\?\` form for paths at or beyond the host MAX_PATH limit.
std::wstring host_path(const std::wstring& title_path);

/// Narrow (ANSI) counterpart used by the A-suffixed wrappers: the host path as
/// wide text, or empty when the path is not on a mounted drive.
std::wstring narrow_host_path(const char* title_path);

} // namespace files

// One Xbox API module's exports. Mirrors larp-hle::HleModule.
struct XboxModule {
    std::string name;                    // e.g. "xmem"
    std::vector<std::string> dlls;       // e.g. ["xmem.dll"]
    std::vector<HleExport> exports;      // name → stub address
};

// Register an Xbox module's exports into the HLE registry.
bool register_xbox_module(const XboxModule& module);

// Build a callable trap stub for an import with no implementation: it logs
// the symbol name when called and returns E_NOTIMPL. Returns its address, or
// 0 if no executable stub could be created.
std::uint64_t make_unimplemented_import(const std::string& name);

// Look up `dll!symbol` in the HLE registry. Returns the stub address or 0.
std::uint64_t lookup_hle_export(const std::string& dll,
                                const std::string& symbol);

// All registered Xbox modules (for diagnostics).
const std::vector<XboxModule>& xbox_modules();

// ---------------------------------------------------------------------------
// Xbox API stubs (implemented here, in software, no GPU required)
// ---------------------------------------------------------------------------

// kernel32-style overrides whose console meaning differs from the host.
// These are declared extern "C" so they can be bound as import targets.

extern "C" {

/// `GetModuleHandleW(NULL)` returns the title's image base, not our exe.
__declspec(dllexport) void* hle_GetModuleHandleW(const wchar_t* name);

/// `GetModuleHandleA` narrow counterpart.
__declspec(dllexport) void* hle_GetModuleHandleA(const char* name);

/// `GetModuleFileNameW(module, out, size)`: title image path, not our cache copy.
__declspec(dllexport) unsigned int hle_GetModuleFileNameW(void* module,
                                                          wchar_t* out,
                                                          unsigned int size);

/// `GetModuleFileNameA` narrow counterpart.
__declspec(dllexport) unsigned int hle_GetModuleFileNameA(void* module,
                                                          char* out,
                                                          unsigned int size);

// File APIs: rewrite a path on a mounted virtual drive (see files::host_path)
// and forward to the host's own function. Paths not on a mounted drive are
// passed through untouched, so host behaviour is never faked.
__declspec(dllexport) void* hle_CreateFileW(
    const wchar_t* path, unsigned int access, unsigned int share,
    void* security, unsigned int disposition, unsigned int flags,
    void* template_file);
__declspec(dllexport) void* hle_CreateFileA(
    const char* path, unsigned int access, unsigned int share,
    void* security, unsigned int disposition, unsigned int flags,
    void* template_file);
__declspec(dllexport) void* hle_CreateFile2(
    const wchar_t* path, unsigned int access, unsigned int share,
    unsigned int disposition, void* parameters);
__declspec(dllexport) unsigned int hle_GetFileAttributesW(const wchar_t* path);
__declspec(dllexport) unsigned int hle_GetFileAttributesA(const char* path);
__declspec(dllexport) int hle_GetFileAttributesExW(
    const wchar_t* path, int level, void* info);
__declspec(dllexport) void* hle_FindFirstFileW(const wchar_t* path,
                                              void* find_data);
__declspec(dllexport) void* hle_FindFirstFileA(const char* path,
                                              void* find_data);
__declspec(dllexport) void* hle_FindFirstFileExW(
    const wchar_t* path, int level, void* find_data, int search_op,
    void* search_filter, unsigned int flags);
__declspec(dllexport) int hle_CreateDirectoryW(const wchar_t* path,
                                               void* security);
__declspec(dllexport) int hle_RemoveDirectoryW(const wchar_t* path);
__declspec(dllexport) int hle_DeleteFileW(const wchar_t* path);
__declspec(dllexport) int hle_DeleteFileA(const char* path);
__declspec(dllexport) int hle_MoveFileExW(const wchar_t* from,
                                         const wchar_t* to,
                                         unsigned int flags);
__declspec(dllexport) int hle_SetFileAttributesW(const wchar_t* path,
                                                 unsigned int attributes);
__declspec(dllexport) int hle_GetDiskFreeSpaceExW(const wchar_t* path,
                                                 void* available,
                                                 void* total,
                                                 void* free);

} // extern "C"

// ---------------------------------------------------------------------------
// xmem-style virtual memory (served from host RAM, no GPU)
// ---------------------------------------------------------------------------

/// Console memory page sizes honoured by XMem.
struct XMemPageSizes {
    bool pages_2m = false;   // 2 MiB pages
    bool pages_64k = false;  // 64 KiB pages
    bool graphics = false;   // GPU+CPU accessible
    bool address_32bit = false; // below 4 GiB
};

// Reserve a virtual-only cushion below 4 GiB (MEM_RESERVE, zero commit)
// so that a 32-bit descriptor heap always fits. Released automatically if a
// 32-bit XMemVirtualAlloc needs the space. Mirrors larp-hle::xmem.
void reserve_low4g_cushion();

// Allocate virtual memory in the title's address space. Returns the VA or 0.
// Mirrors XMemVirtualAlloc in software (host VirtualAlloc).
void* xmem_virtual_alloc(void* address, std::size_t size,
                         std::uint32_t allocation_type,
                         std::uint32_t protect,
                         const XMemPageSizes& page_sizes);

bool xmem_virtual_free(void* address, std::size_t size,
                       std::uint32_t free_type);

// Console virtual memory is often reserved in huge ranges (e.g. 1.2 GiB with
// 2 MiB pages) that a host with little free RAM cannot commit up front. Such
// ranges are reserved and paged in on demand: this commits the page that
// faulted. Returns true if the fault address belongs to a demand range.
bool xmem_demand_fault(void* address);

// Register a range [base, base+size) for demand paging (used when a large
// commit cannot be satisfied, and by tests).
void xmem_register_demand_range(void* base, std::size_t size);

// Query memory region information. Mirrors VirtualQueryEx in software.
std::size_t xmem_virtual_query(void* address,
                               void* buffer, std::size_t buffer_length);

// ---------------------------------------------------------------------------
// d3d12_xs.dll stubs (GPU-agnostic, no physical GPU required)
// ---------------------------------------------------------------------------

// Software D3D12 device handle created by D3D12XboxCreateDevice in CPU-only
// mode. Wraps a CpuDevice so D3D12 commands from the title can be translated
// to CPU backend operations.
struct SoftwareD3D12Device {
    CpuDevice* cpu_device = nullptr;
    std::uint64_t device_handle = 0;
    // ID3D12Device* COM object (d3d12x_com); the title's D3D12 calls land in
    // its vtable, which forwards to the CPU backend.
    void* com_device = nullptr;
};

// Create a software D3D12 device. In --cpu-only mode this returns a
// SoftwareD3D12Device wrapping a CpuDevice instead of calling
// ID3D12CreateDevice (which requires a physical GPU).
std::uint64_t d3d12xs_create_device(
    void* adapter, const std::uint32_t* parameters,
    std::uint64_t iid, SoftwareD3D12Device** out);

// Configure virtual memory for D3D12. Software implementation: no-op
// (memory is managed by xmem stubs).
std::uint32_t d3d12xs_configure_virtual_memory(
    void* process, std::uint64_t flags, std::uint64_t num_entries,
    void* entries);

// Serialize a root signature. Software implementation: returns success
// without creating a real signature.
std::uint32_t d3d12xs_serialize_root_signature(
    void* pRootSignatureDesc, std::uint32_t version,
    void** ppBlob, void** ppErrorBlob);

// ---------------------------------------------------------------------------
// Register all Xbox modules found in the game's import strings
// ---------------------------------------------------------------------------

/// Register Xbox modules (xmem, d3d12_xs, kernel32, etc.) into the HLE
/// registry so that import resolution can find their stubs.
void register_all_xbox_modules();

} // namespace sre
