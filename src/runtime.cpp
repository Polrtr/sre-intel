#include "sre/runtime.hpp"

#include "sre/image.hpp"
#include "sre/larp_hle.hpp"
#include "sre/larp_loader.hpp"
#include "sre/translation.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace sre {

namespace {

std::string machine_name(std::uint16_t machine) {
    switch (machine) {
    case 0x8664: return "x86-64";
    case 0x014C: return "x86-32";
    case 0xAA64: return "ARM64";
    default: return "unknown";
    }
}

#ifdef _WIN32
// Per-process DOS device mapping (what `subst` does): makes a drive letter
// resolve for EVERY file API in this process, including host DLLs that open
// paths themselves (msxml6, xgameruntime) and never see the title's IAT.
// Only a letter the host does not use is taken: a host drive is never hidden.
bool map_dos_device(wchar_t letter, const std::wstring& root,
                    std::vector<wchar_t>& mapped) {
    const wchar_t upper = static_cast<wchar_t>(towupper(letter));
    if (upper < L'A' || upper > L'Z') return false;
    if (GetLogicalDrives() & (1u << (upper - L'A'))) return false;
    std::wstring device(1, upper);
    device += L':';
    const std::wstring target = L"\\??\\" + root;
    if (!DefineDosDeviceW(DDD_RAW_TARGET_PATH, device.c_str(),
                          target.c_str())) {
        return false;
    }
    mapped.push_back(upper);
    return true;
}
#endif

// Every "<name>.dll" ASCII string in the image's .rdata (the title lists its
// DLLs in its import-name table there).
std::vector<std::string> dll_names_in_image(const PeImage& image) {
    std::vector<std::string> names;
    for (const PeSection& s : image.sections) {
        if (s.name != ".rdata") continue;
        const std::size_t begin = static_cast<std::size_t>(s.virtual_address);
        const std::size_t end = std::min<std::size_t>(
            static_cast<std::size_t>(s.virtual_address + s.virtual_size),
            image.image_memory.size());
        for (std::size_t i = begin; i + 4 < end; ++i) {
            const char* p =
                reinterpret_cast<const char*>(image.image_memory.data() + i);
            // Match the ".dll" suffix of a module name.
            if (p[0] == '.' && (p[1] == 'd' || p[1] == 'D') &&
                (p[2] == 'l' || p[2] == 'L') && (p[3] == 'l' || p[3] == 'L')) {
                std::size_t start = i;
                while (start > begin) {
                    const unsigned char c = image.image_memory[start - 1];
                    if (!std::isalnum(c) && c != '_' && c != '-') break;
                    --start;
                }
                std::string name(
                    reinterpret_cast<const char*>(image.image_memory.data() +
                                                  start),
                    i + 4 - start);
                if (name.size() > 4) names.push_back(std::move(name));
                i += 3;
            }
        }
    }
    // Deduplicate case-insensitively, keeping the first spelling.
    std::vector<std::string> unique;
    for (const std::string& n : names) {
        bool seen = false;
        for (const std::string& u : unique) {
            if (u.size() != n.size()) continue;
            bool same = true;
            for (std::size_t k = 0; k < n.size(); ++k)
                if (std::tolower(static_cast<unsigned char>(u[k])) !=
                    std::tolower(static_cast<unsigned char>(n[k]))) {
                    same = false;
                    break;
                }
            if (same) { seen = true; break; }
        }
        if (!seen) unique.push_back(n);
    }
    return unique;
}

// DLLs the host already provides (never mapped from the game folder).
bool is_host_provided_dll(const std::string& name) {
    std::string l = name;
    for (char& c : l)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (l.rfind("api-ms-win", 0) == 0 || l.rfind("ext-ms-win", 0) == 0)
        return true;
    static const char* host[] = {
        "kernel32.dll", "msvcrt.dll", "ucrtbase.dll", "advapi32.dll",
        "user32.dll", "shell32.dll", "ole32.dll", "combase.dll",
        "sechost.dll", "bcrypt.dll", "bcryptprimitives.dll", "imm32.dll",
        "version.dll", "ws2_32.dll", "winhttp.dll", "mfplat.dll",
        "mfreadwrite.dll", "dxgi.dll", "d3d12.dll", "vcruntime140.dll",
        "vcruntime140_1.dll", "msvcp140.dll", "msvcp140_1.dll",
        "msvcp140_2.dll", "msvcp140_atomic_wait.dll",
        "msvcp140_codecvt_ids.dll", "concrt140.dll", "vccorlib140.dll",
        "vcomp140.dll",
    };
    for (const char* h : host)
        if (l == h) return true;
    return false;
}

} // namespace

std::vector<std::string> topological_dll_order(
    const std::vector<std::string>& names,
    const std::vector<std::pair<std::string, std::string>>& edges) {
    const auto lower = [](const std::string& s) {
        std::string out = s;
        for (char& c : out)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return out;
    };
    std::unordered_map<std::string, std::string> display;
    std::unordered_map<std::string, std::vector<std::string>> deps;
    std::unordered_map<std::string, int> state; // 0 new, 1 visiting, 2 done
    for (const std::string& n : names) {
        const std::string l = lower(n);
        if (display.emplace(l, n).second) deps[l] = {};
    }
    for (const auto& [dependent, dependency] : edges) {
        const std::string d = lower(dependent);
        const std::string p = lower(dependency);
        if (deps.count(d) && deps.count(p)) deps[d].push_back(p);
    }
    std::vector<std::string> order;
    std::function<void(const std::string&)> visit = [&](const std::string& node) {
        if (state[node] != 0) return; // done, or a cycle: stop
        state[node] = 1;
        for (const std::string& dep : deps[node]) visit(dep);
        state[node] = 2;
        order.push_back(display[node]);
    };
    for (const std::string& n : names) visit(lower(n));
    return order;
}

Runtime::Runtime() = default;

Runtime::~Runtime() {
    shutdown();
}

Result Runtime::init(const Config& config) {
    config_ = config;
    state_ = State::Initialising;

    // --cpu-only: refuse to create or query any physical GPU adapter. The
    // device enumerates a software adapter only.
    Result r = device_.init(config.cpu_only, config);
    if (!r) {
        state_ = State::Failed;
        return Result::fail("runtime: device init failed: " + r.message);
    }
    if (config.cpu_only && device_.hardware_gpu_created()) {
        state_ = State::Failed;
        return Result::fail("runtime: --cpu-only requested but a physical GPU was created");
    }

    fb_ = std::make_unique<Framebuffer>(config.width, config.height);
    backend_ = std::make_unique<CpuBackend>(device_, *fb_, config);
    r = backend_->init();
    if (!r) {
        state_ = State::Failed;
        return Result::fail("runtime: backend init failed: " + r.message);
    }

    // Bind the CPU backend to the software D3D12.X device so the title's
    // D3D12 command stream can be recorded and executed on the CPU.
    D3D12XSoftwareDevice::instance().bind(backend_.get());

    state_ = State::Ready;
    return Result::ok_result("runtime initialised (CPU-only software device)");
}

Result Runtime::load_game(const std::string& game_dir) {
    if (game_dir.empty())
        return Result::fail("load_game: no game directory provided");
    const std::string exe = game_dir + "/game_scarlett_master.exe";

    // --- larp-loader: prepare the PE for non-executing load ---------------
    // Patch the image so the Windows loader maps it like a DLL but runs none
    // of its code and resolves none of its imports. Pure byte manipulation;
    // no title code runs and no physical GPU is touched.
    std::ifstream exe_file(exe, std::ios::binary);
    if (!exe_file) {
        return Result::fail("load_game: cannot open " + exe);
    }
    std::vector<std::uint8_t> original((std::istreambuf_iterator<char>(exe_file)),
                                       std::istreambuf_iterator<char>());
    if (original.empty()) {
        return Result::fail("load_game: empty PE image: " + exe);
    }

    PreparedPeImage prepared;
    const Result prep_result = prepare_pe_image(original, prepared);
    if (!prep_result.ok) {
        return Result::fail("load_game: could not prepare PE image: " + exe +
                            " (" + prep_result.message + ")");
    }

    // --- larp-hle: resolve imports against HLE registry + host ------------
    // Register the Xbox modules (xmem, d3d12_xs, kernel32) into the HLE
    // registry so import resolution can find their software stubs.
    register_all_xbox_modules();

    // The console's fixed drives: the title package as G:, temporary files as
    // T:. Titles build paths on that assumption; the file HLE rewrites those
    // paths to host folders before calling the host. The same letters are also
    // mapped with DefineDosDevice so host DLLs (msxml6, xgameruntime) that
    // open files themselves resolve them too.
    const std::wstring game_root =
        std::filesystem::path(game_dir).wstring();
    files::mount_at(L'G', game_root);
#ifdef _WIN32
    {
        const bool mapped = map_dos_device(L'G', game_root,
                                           dos_device_letters_);
        std::cout << "[files] G: -> " << game_dir
                  << (mapped ? "" : " (HLE only: host drive in use or map failed)")
                  << '\n';
        wchar_t temp[MAX_PATH] = {0};
        const DWORD temp_len = GetTempPathW(MAX_PATH, temp);
        if (temp_len > 0 && temp_len < MAX_PATH) {
            std::wstring title_temp =
                std::wstring(temp) + L"sre-intel-title-temp";
            CreateDirectoryW(title_temp.c_str(), nullptr);
            files::mount_at(L'T', title_temp);
            const bool temp_mapped =
                map_dos_device(L'T', title_temp, dos_device_letters_);
            std::cout << "[files] T: -> "
                      << std::filesystem::path(title_temp).string()
                      << (temp_mapped ? ""
                                      : " (HLE only: host drive in use or map failed)")
                      << '\n';
        }
    }
#endif

    HleResolver resolver(/*allow_host_pass_through=*/true);
    std::uint64_t resolved = 0;
    std::uint64_t missing = 0;
    for (const auto& imp : prepared.info.imports) {
        const auto r = resolver.resolve(imp.dll, imp.name);
        if (r) {
            ++resolved;
        } else {
            ++missing;
        }
    }

    // --- IAT binding --------------------------------------------------------
    // The title has no Import Directory; its IAT/INT entries are arrays of
    // 32-bit name RVAs in .rdata. Bind each slot to its resolved address
    // (HLE stub first, then host pass-through); unknown symbols stay
    // unchanged and are reported.
    IatBindResult iat;
    const Result iat_result = bind_iat(prepared.info, resolver, iat);
    if (!iat_result.ok) {
        return Result::fail("load_game: IAT binding failed: " +
                            iat_result.message);
    }

    // Record the title's main image so HLE stubs (GetModuleHandle, etc.)
    // can answer for it.
    runtime::set_main_image(prepared.info.image_base);
    runtime::set_image_path(prepared.info.image_base, exe);

    // LoadLibrary of the title's companion DLLs maps them from the game
    // directory through SRE-INTEL's own PE loader (never a host GPU module).
    runtime::set_title_dll_loader(
        [this, game_dir](const std::string& file) -> std::uintptr_t {
            return this->map_title_dll(game_dir, file);
        });

    // Save relocation/TLS stats before moving info into pe_image_.
    const std::uint64_t relocations_applied = prepared.relocations_applied;
    const bool tls_has_callbacks = prepared.info.tls_has_callbacks;

    // Keep the prepared (non-executing) bytes for loader-mode execution.
    prepared_file_name_ = prepared.file_name;
    prepared_bytes_ = std::move(prepared.bytes);

    pe_image_ = std::move(prepared.info);

    // Pre-map the companion DLLs the title references (dependency order),
    // so its initialisation finds them already present. Runs after the image
    // is available for scanning.
    const Result companion = load_companion_dlls(game_dir);
    if (!companion.ok) {
        return Result::fail("load_game: companion DLLs failed: " +
                            companion.message);
    }

    game_info_.valid = true;
    game_info_.pe_loaded = true;
    game_info_.exe_path = exe;
    game_info_.machine = machine_name(pe_image_.machine);
    game_info_.entry_point = static_cast<std::uint32_t>(pe_image_.entry_point);
    game_info_.entry_point_64 = pe_image_.entry_point;
    game_info_.image_base = pe_image_.image_base;
    game_info_.size_of_image = pe_image_.size_of_image;
    game_info_.imported_resolved = resolved;
    game_info_.imported_missing = missing;
    game_info_.relocations_applied = relocations_applied;
    game_info_.tls_has_callbacks = tls_has_callbacks;
    game_info_.iat_scanned = iat.slots_scanned;
    game_info_.iat_resolved_hle = iat.resolved_hle;
    game_info_.iat_resolved_host = iat.resolved_host;
    game_info_.iat_unresolved = iat.unresolved;

    std::ostringstream detail;
    detail << "sections=" << pe_image_.sections.size();
    detail << " imports_resolved=" << resolved;
    detail << " imports_missing=" << missing;
    detail << " relocations_applied=" << relocations_applied;
    detail << " tls_has_callbacks=" << (tls_has_callbacks ? "true" : "false");
    detail << " iat_scanned=" << iat.slots_scanned;
    detail << " iat_hle=" << iat.resolved_hle;
    detail << " iat_host=" << iat.resolved_host;
    detail << " iat_unresolved=" << iat.unresolved;
    detail << " iat_stubbed=" << iat.stubbed;

    std::ostringstream msg;
    msg << "PE prepared (non-executing): " << game_info_.machine
        << " entry=0x" << std::hex << pe_image_.entry_point << std::dec
        << " image_base=0x" << std::hex << pe_image_.image_base << std::dec
        << " size_of_image=" << pe_image_.size_of_image
        << " " << detail.str();

    return Result::ok_result(msg.str());
}

Result Runtime::run_single_frame() {
    if (state_ != State::Ready)
        return Result::fail("run_single_frame: runtime not ready");

    state_ = State::Rendering;
    Framebuffer& fb = *fb_;
    CommandTranslator translator;

    // 1. Clear the render target: a real clear command, translated and
    //    executed on the CPU framebuffer.
    {
        sre::RenderCommand translated;
        const auto result = translator.translate(
            {CommandOrigin::Direct3D12Adapter,
             sre::ClearColor{{40, 44, 52, 255}}},
            translated);
        if (!result.success)
            return Result::fail("run_single_frame: clear translation failed: " +
                                result.message);
        if (auto e = backend_->execute(translated); !e)
            return Result::fail("run_single_frame: clear execution failed: " +
                                e.message);
    }

    // 2. Clear depth to 1.0 (far).
    {
        sre::RenderCommand translated;
        const auto result = translator.translate(
            {CommandOrigin::Direct3D12Adapter,
             sre::ClearDepthStencil{1.0f, 0, true, false}},
            translated);
        if (!result.success)
            return Result::fail("run_single_frame: depth-clear translation failed");
        if (auto e = backend_->execute(translated); !e)
            return Result::fail("run_single_frame: depth-clear execution failed");
    }

    // 3. Render a software test pattern through the CPU rasterizer:
    //    two depth-tested triangles forming a quad. This proves the backend
    //    works (rasterizer + Z-buffer + software framebuffer). It is NOT
    //    game output -- the title's entry point has not been executed, so
    //    no real game graphics commands exist yet.
    const float w = static_cast<float>(fb.width());
    const float h = static_cast<float>(fb.height());
    for (const auto& tri : std::array<RenderTriangle, 2>{{
        RenderTriangle{{0, 0, 0.5f}, {w, 0, 0.5f}, {0, h, 0.5f}, {200, 120, 60, 255}},
        RenderTriangle{{w, 0, 0.5f}, {w, h, 0.5f}, {0, h, 0.5f}, {200, 120, 60, 255}},
    }}) {
        if (auto e = backend_->execute(tri); !e)
            return Result::fail("run_single_frame: test triangle failed");
    }

    // 4. Present (software: framebuffer already holds the frame).
    (void)backend_->execute(RenderPresent{});

    // 5. Write the single frame to PNG.
    if (config_.output_path.empty())
        return Result::fail("run_single_frame: no output path");
    if (!encode_png_framebuffer(config_.output_path, fb))
        return Result::fail("run_single_frame: could not write " +
                            config_.output_path);

    state_ = State::Rendered;
    return Result::ok_result(
        "single frame rendered (CPU software rasterizer, test pattern -- "
        "not game output): " + config_.output_path);
}

Result Runtime::shutdown() {
    // Release all backend objects (textures, buffers, pipelines) and reset
    // the device. No physical GPU was ever created in --cpu-only mode, so
    // there is no GPU memory to release.
    d3d12_devices_.clear();
    D3D12XSoftwareDevice::instance().unbind();
    runtime::set_title_dll_loader({});
#ifdef _WIN32
    // Remove the per-process drive mappings (G:, T:).
    for (const wchar_t letter : dos_device_letters_) {
        std::wstring device(1, letter);
        device += L':';
        DefineDosDeviceW(DDD_REMOVE_DEFINITION, device.c_str(), nullptr);
    }
    dos_device_letters_.clear();
#endif
    {
        std::lock_guard<std::mutex> lock(title_dll_mutex_);
#ifdef _WIN32
        for (auto& [name, mem] : title_dll_mappings_) {
            (void)name;
            VirtualFree(mem, 0, MEM_RELEASE);
        }
#endif
        title_dll_mappings_.clear();
    }
    backend_.reset();
    fb_.reset();
    state_ = State::Shutdown;
    return Result::ok_result("runtime shut down; resources released");
}

std::uintptr_t Runtime::map_title_dll(const std::string& game_dir,
                                      const std::string& file) {
    std::lock_guard<std::mutex> lock(title_dll_mutex_);
    // Already mapped?
    for (const auto& [name, mem] : title_dll_mappings_) {
        if (name.size() == file.size()) {
            bool same = true;
            for (std::size_t i = 0; i < name.size(); ++i) {
                if (std::tolower(static_cast<unsigned char>(name[i])) !=
                    std::tolower(static_cast<unsigned char>(file[i]))) {
                    same = false;
                    break;
                }
            }
            if (same) return reinterpret_cast<std::uintptr_t>(mem);
        }
    }

    const std::string path = game_dir + "/" + file;
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        std::cout << "[title-dll] " << file << ": file not found\n";
        return 0;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(f)),
                                   std::istreambuf_iterator<char>());
    if (bytes.empty()) {
        std::cout << "[title-dll] " << file << ": empty file\n";
        return 0;
    }

    PreparedPeImage prep;
    const Result prep_result = prepare_pe_image(bytes, prep);
    if (!prep_result.ok) {
        std::cout << "[title-dll] " << file
                  << ": prepare failed: " << prep_result.message << '\n';
        return 0;
    }

#ifdef _WIN32
    const std::uint64_t preferred = prep.info.image_base;
    const std::size_t size =
        static_cast<std::size_t>(prep.info.size_of_image);
    void* mem = VirtualAlloc(reinterpret_cast<void*>(preferred), size,
                             MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    std::uint64_t actual = reinterpret_cast<std::uint64_t>(mem);
    if (!mem || actual != preferred) {
        // Preferred base unavailable: map elsewhere and apply the DIR64
        // relocations with the real delta BEFORE binding the IAT (binding
        // writes absolute addresses that must not be relocated afterwards).
        if (mem) VirtualFree(mem, 0, MEM_RELEASE);
        mem = VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT,
                           PAGE_EXECUTE_READWRITE);
        if (!mem) {
            std::cout << "[title-dll] " << file
                      << ": no mapping address available (" << GetLastError()
                      << ")\n";
            return 0;
        }
        actual = reinterpret_cast<std::uint64_t>(mem);
        const std::int64_t delta =
            static_cast<std::int64_t>(actual - preferred);
        (void)apply_dir64_relocations(prep.info, delta);
        // The binder resolves name RVAs relative to the actual base.
        prep.info.image_base = actual;
        std::cout << "[title-dll] " << file << ": relocated from 0x"
                  << std::hex << preferred << " to 0x" << actual
                  << " (delta 0x" << delta << ")" << std::dec << '\n';
    }

    HleResolver resolver(true);
    IatBindResult iat;
    if (!bind_iat(prep.info, resolver, iat).ok) {
        std::cout << "[title-dll] " << file << ": IAT binding failed\n";
        VirtualFree(mem, 0, MEM_RELEASE);
        return 0;
    }

    std::memcpy(mem, prep.info.image_memory.data(),
                prep.info.image_memory.size());
    runtime::set_image_path(reinterpret_cast<std::uintptr_t>(mem), path);
    title_dll_mappings_.emplace_back(file, mem);
    return reinterpret_cast<std::uintptr_t>(mem);
#else
    return 0;
#endif
}

Result Runtime::load_companion_dlls(const std::string& game_dir) {
    // 1. DLLs the main image references (its name table), present in the game
    //    folder, and not provided by the host.
    const std::vector<std::string> referenced = dll_names_in_image(pe_image_);
    std::cout << "[title-dll] referenced in image: " << referenced.size()
              << '\n';
    std::vector<std::string> names;
    for (const std::string& n : referenced) {
        if (is_host_provided_dll(n)) continue;
        std::ifstream f(game_dir + "/" + n, std::ios::binary);
        if (!f) continue;
        names.push_back(n);
    }

    // 2. Dependencies among them, from each DLL's own import table.
    std::vector<std::pair<std::string, std::string>> edges;
    for (const std::string& n : names) {
        std::ifstream f(game_dir + "/" + n, std::ios::binary);
        if (!f) continue;
        std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(f)),
                                       std::istreambuf_iterator<char>());
        if (bytes.empty()) continue;
        PreparedPeImage prep;
        if (!prepare_pe_image(bytes, prep).ok) continue;
        for (const ImportedFunction& imp : prep.info.imports) {
            edges.emplace_back(n, imp.dll);
        }
    }

    // 3. Dependency order (VODKA/LARP: dependencies first), then map each
    //    through SRE-INTEL's own PE loader.
    const std::vector<std::string> ordered =
        topological_dll_order(names, edges);
    std::size_t mapped = 0;
    for (const std::string& n : ordered) {
        const std::uintptr_t base = map_title_dll(game_dir, n);
        if (base) ++mapped;
        std::cout << "[title-dll] " << n << " -> 0x" << std::hex << base
                  << std::dec << (base ? "" : " (not mapped)") << '\n';
    }
    return Result::ok_result(
        "companion DLLs: " + std::to_string(mapped) + " mapped of " +
        std::to_string(ordered.size()));
}

void Runtime::associate_d3d12_device(std::uint64_t handle,
                                     CpuDevice* device) {    d3d12_devices_[handle] = device;
}

CpuDevice* Runtime::get_d3d12_device(std::uint64_t handle) noexcept {
    auto it = d3d12_devices_.find(handle);
    return it == d3d12_devices_.end() ? nullptr : it->second;
}

ExecutionReport Runtime::execute_entry(
    std::uint32_t timeout_ms, const std::vector<std::uint32_t>& watch_rvas,
    bool loader_mode) {
    ExecutionReport report;
    if (!pe_image_.valid || pe_image_.image_memory.empty()) {
        report.faulted = true;
        return report;
    }

    // TLS: the title's CRT reads its TLS index from a global (the instruction
    // at RVA 0x1e0a33d loads it from RVA 0x6e08b2c) and the template from the
    // .tls section. Used in both modes (DONT_RESOLVE does not allocate TLS).
    TlsConfig tls;
    for (const PeSection& s : pe_image_.sections) {
        if (s.name == ".tls") {
            tls.data_rva = static_cast<std::uint32_t>(s.virtual_address);
            tls.data_size = static_cast<std::uint32_t>(s.virtual_size);
            break;
        }
    }
    tls.index_rva = 0x6e08b2c;

#ifdef _WIN32
    if (loader_mode) {
        // VODKA/LARP architecture: let the Windows loader map the prepared
        // (non-executing) DLL copy, so TLS, PEB registration, .pdata and the
        // CRT module context are all set up by the OS. Then bind imports and
        // call the original entry point ourselves.
        if (prepared_bytes_.empty() || prepared_file_name_.empty()) {
            report.faulted = true;
            return report;
        }
        std::error_code ec;
        const std::filesystem::path cache =
            std::filesystem::path(config_.game_dir) / "sre-cache";
        std::filesystem::create_directories(cache, ec);
        const std::filesystem::path file = cache / prepared_file_name_;
        {
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(prepared_bytes_.data()),
                      static_cast<std::streamsize>(prepared_bytes_.size()));
            if (!out) {
                std::cerr << "loader-mode: could not write " << file.string()
                          << '\n';
                report.faulted = true;
                return report;
            }
        }
        // DONT_RESOLVE_DLL_REFERENCES: map the image (relocations applied)
        // without resolving its dependencies or running DllMain. We bind the
        // imports ourselves, and the entry point in the prepared copy is 0.
        // (A normal load fails with ERROR_MOD_NOT_FOUND for this image.)
        HMODULE module = LoadLibraryExW(
            file.wstring().c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
        if (!module) {
            std::cerr << "loader-mode: LoadLibraryExW(" << file.string()
                      << ") failed: " << GetLastError() << '\n';
            report.faulted = true;
            return report;
        }
        const std::uint64_t base =
            reinterpret_cast<std::uint64_t>(module);

        HleResolver resolver(/*allow_host_pass_through=*/true);
        IatBindResult iat;
        (void)bind_iat_in_memory(
            reinterpret_cast<std::uint8_t*>(module),
            static_cast<std::size_t>(pe_image_.size_of_image),
            pe_image_.sections, base, resolver, iat);

        std::vector<std::uint64_t> watch;
        watch.reserve(watch_rvas.size());
        for (const std::uint32_t rva : watch_rvas)
            watch.push_back(base + rva);

        void* entry = reinterpret_cast<std::uint8_t*>(module) +
                      pe_image_.entry_point;
        // EXE-built code assumes TLS index 0: redirect its gs:[0x58] loads.
        tls.redirect_gs = true;
        tls.image = reinterpret_cast<std::uint8_t*>(module);
        tls.image_size = static_cast<std::size_t>(pe_image_.size_of_image);
        tls.sections = &pe_image_.sections;
        report = run_guarded(entry, timeout_ms, base, watch, tls);

        FreeLibrary(module);
        return report;
    }
#endif

    const std::uint64_t base = pe_image_.image_base;
    const std::size_t size = pe_image_.image_memory.size();

#ifdef _WIN32
    // Map at the preferred base so the DIR64 relocations (already applied
    // for that base) are correct. Executable for the title's code section.
    void* mem = VirtualAlloc(reinterpret_cast<void*>(base), size,
                             MEM_RESERVE | MEM_COMMIT,
                             PAGE_EXECUTE_READWRITE);
    if (!mem) {
        // Preferred base unavailable: do NOT execute with wrong relocations.
        report.faulted = true;
        return report;
    }
    if (reinterpret_cast<std::uint64_t>(mem) != base) {
        // Mapped elsewhere: relocations would be wrong. Fail honestly.
        VirtualFree(mem, 0, MEM_RELEASE);
        report.faulted = true;
        return report;
    }
    std::memcpy(mem, pe_image_.image_memory.data(), size);

    // Register the image's exception table (.pdata) with the OS unwinder so
    // a fault inside the title can be unwound into a real call chain.
    PRUNTIME_FUNCTION pdata = nullptr;
    DWORD pdata_count = 0;
    for (const PeSection& s : pe_image_.sections) {
        if (s.name == ".pdata" && s.virtual_size >= sizeof(RUNTIME_FUNCTION)) {
            pdata = reinterpret_cast<PRUNTIME_FUNCTION>(
                static_cast<std::uint8_t*>(mem) + s.virtual_address);
            pdata_count = static_cast<DWORD>(
                s.virtual_size / sizeof(RUNTIME_FUNCTION));
            break;
        }
    }
    const bool pdata_added =
        pdata && pdata_count &&
        RtlAddFunctionTable(pdata, pdata_count, static_cast<DWORD64>(base));

    void* entry = static_cast<std::uint8_t*>(mem) + pe_image_.entry_point;

    std::vector<std::uint64_t> watch;
    watch.reserve(watch_rvas.size());
    for (const std::uint32_t rva : watch_rvas) {
        watch.push_back(base + rva);
    }

    // TLS configuration was computed above.
    // EXE-built code assumes TLS index 0: redirect its gs:[0x58] loads.
    tls.redirect_gs = true;
    tls.image = static_cast<std::uint8_t*>(mem);
    tls.image_size = size;
    tls.sections = &pe_image_.sections;

    report = run_guarded(entry, timeout_ms, base, watch, tls);

    if (pdata_added) RtlDeleteFunctionTable(pdata);
    VirtualFree(mem, 0, MEM_RELEASE);
#else
    (void)timeout_ms;
    report.faulted = true;
#endif
    return report;
}

} // namespace sre
