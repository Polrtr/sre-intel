#include "sre/larp_hle.hpp"
#include "sre/alloc_tracker.hpp"
#include "sre/d3d12x_com.hpp"
#include "sre/dstorage_hle.hpp"
#include "sre/larp_loader.hpp"
#include "sre/memory_guard.hpp"
#include "sre/title_executor.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <malloc.h>
#include <windows.h>
#endif

namespace sre {
namespace {

// Case-insensitive DLL comparison key.
std::string dll_key(const std::string& dll) {
    std::string out = dll;
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// Optional trace of the file APIs the title calls through the HLE
// (SRE_FILE_LOG=1 -> sre-files.log). Off by default: it is for diagnosing
// virtual-path resolution, not for normal runs.
void log_file_call(const char* api, const wchar_t* path) {
    static const bool enabled = std::getenv("SRE_FILE_LOG") != nullptr;
    if (!enabled) return;
    if (FILE* f = std::fopen("sre-files.log", "a")) {
        std::fprintf(f, "%s path=%ls\n", api, path ? path : L"<null>");
        std::fflush(f);
        std::fclose(f);
    }
}

} // namespace

// ---------------------------------------------------------------------------
// HleRegistry (defined in larp_loader.cpp) -- no-op here; it lives there.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// runtime state
// ---------------------------------------------------------------------------

namespace runtime {

namespace {
std::uintptr_t g_main_image_base = 0;
std::mutex g_image_paths_mutex;
std::vector<std::pair<std::uintptr_t, std::string>> g_image_paths;
TitleDllLoader g_title_dll_loader;
} // namespace

void set_main_image(std::uintptr_t base) {
    g_main_image_base = base;
}

std::uintptr_t main_image() {
    return g_main_image_base;
}

void set_image_path(std::uintptr_t base, const std::string& path) {
    std::lock_guard<std::mutex> lock(g_image_paths_mutex);
    g_image_paths.erase(
        std::remove_if(g_image_paths.begin(), g_image_paths.end(),
                       [base](const auto& p) { return p.first == base; }),
        g_image_paths.end());
    g_image_paths.emplace_back(base, path);
}

std::string image_path(std::uintptr_t base) {
    std::lock_guard<std::mutex> lock(g_image_paths_mutex);
    for (const auto& [b, p] : g_image_paths) {
        if (b == base) {
            return p;
        }
    }
    return {};
}

void forget_image(std::uintptr_t base) {
    std::lock_guard<std::mutex> lock(g_image_paths_mutex);
    g_image_paths.erase(
        std::remove_if(g_image_paths.begin(), g_image_paths.end(),
                       [base](const auto& p) { return p.first == base; }),
        g_image_paths.end());
}

bool image_named(const std::string& file) {
    std::lock_guard<std::mutex> lock(g_image_paths_mutex);
    for (const auto& [b, p] : g_image_paths) {
        // Compare file name only, case-insensitive.
        auto pos = p.find_last_of("/\\");
        std::string name = (pos == std::string::npos) ? p : p.substr(pos + 1);
        if (name.size() == file.size()) {
            bool match = true;
            for (std::size_t i = 0; i < name.size(); ++i) {
                if (static_cast<char>(std::tolower(static_cast<unsigned char>(name[i]))) !=
                    static_cast<char>(std::tolower(static_cast<unsigned char>(file[i])))) {
                    match = false;
                    break;
                }
            }
            if (match) {
                return true;
            }
        }
    }
    return false;
}

void set_title_dll_loader(TitleDllLoader loader) {
    g_title_dll_loader = std::move(loader);
}

std::uintptr_t load_title_dll(const std::string& file) {
    if (g_title_dll_loader) {
        return g_title_dll_loader(file);
    }
    return 0;
}

std::uintptr_t image_base_named(const std::string& file) {
    std::lock_guard<std::mutex> lock(g_image_paths_mutex);
    for (const auto& [base, path] : g_image_paths) {
        const auto pos = path.find_last_of("/\\");
        const std::string name =
            pos == std::string::npos ? path : path.substr(pos + 1);
        if (name.size() != file.size()) continue;
        bool match = true;
        for (std::size_t i = 0; i < name.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(name[i])) !=
                std::tolower(static_cast<unsigned char>(file[i]))) {
                match = false;
                break;
            }
        }
        if (match) return base;
    }
    return 0;
}

} // namespace runtime

// ---------------------------------------------------------------------------
// Virtual drives over host folders (larp-hle::modules::files equivalent)
// ---------------------------------------------------------------------------

namespace files {

namespace {

std::mutex g_drives_mutex;
std::wstring g_drive_roots[26]; // index = letter - 'A'; empty = not mounted

bool is_sep(wchar_t c) { return c == L'\\' || c == L'/'; }

// Host root with '/' as '\' and no trailing separator (a drive root keeps
// its own).
std::wstring normalise_root(std::wstring root) {
    for (wchar_t& c : root) {
        if (c == L'/') c = L'\\';
    }
    while (root.size() > 3 && root.back() == L'\\') {
        root.pop_back();
    }
    if (root.size() == 2 && root[1] == L':') {
        root.push_back(L'\\');
    }
    return root;
}

// `root` and the title's `tail` as a `\\?\` path, which lifts the host's
// MAX_PATH limit. That form turns off the host's own clean-up, so '/' becomes
// '\' and '.'/'..' are resolved here ('..' stops at the root).
std::wstring verbatim_join(const std::wstring& root, std::wstring_view tail) {
    std::wstring out;
    if (root.rfind(L"\\\\?\\", 0) == 0) {
        out = root;
    } else if (root.rfind(L"\\\\", 0) == 0) {
        out = L"\\\\?\\UNC\\" + root.substr(2);
    } else {
        out = L"\\\\?\\" + root;
    }
    while (!out.empty() && out.back() == L'\\') {
        out.pop_back();
    }
    std::vector<std::wstring_view> parts;
    std::size_t begin = 0;
    for (std::size_t i = 0; i <= tail.size(); ++i) {
        if (i == tail.size() || is_sep(tail[i])) {
            const std::wstring_view part = tail.substr(begin, i - begin);
            begin = i + 1;
            if (part.empty() || part == L".") continue;
            if (part == L"..") {
                if (!parts.empty()) parts.pop_back();
                continue;
            }
            parts.push_back(part);
        }
    }
    for (const std::wstring_view part : parts) {
        out.push_back(L'\\');
        out.append(part);
    }
    return out;
}

// Host directory limit before the \\?\ form is required.
constexpr std::size_t k_max_path = 248;

} // namespace

void mount_at(wchar_t letter, const std::wstring& root) {
    letter = static_cast<wchar_t>(towupper(letter));
    if (letter < L'A' || letter > L'Z' || root.empty()) return;
    std::lock_guard<std::mutex> lock(g_drives_mutex);
    g_drive_roots[letter - L'A'] = normalise_root(root);
}

void unmount(wchar_t letter) {
    letter = static_cast<wchar_t>(towupper(letter));
    if (letter < L'A' || letter > L'Z') return;
    std::lock_guard<std::mutex> lock(g_drives_mutex);
    g_drive_roots[letter - L'A'].clear();
}

std::wstring host_path(const std::wstring& title_path) {
    std::wstring_view rest(title_path);
    bool verbatim = false;
    if (rest.size() >= 4 && rest.substr(0, 4) == L"\\\\?\\") {
        verbatim = true;
        rest.remove_prefix(4);
    }
    if (rest.size() < 2 || rest[1] != L':' || !iswalpha(rest[0])) {
        return {};
    }
    const wchar_t letter = static_cast<wchar_t>(towupper(rest[0]));
    std::wstring root;
    {
        std::lock_guard<std::mutex> lock(g_drives_mutex);
        root = g_drive_roots[letter - L'A'];
    }
    if (root.empty()) return {};
    const std::wstring_view tail = rest.substr(2);
    const bool tail_sep = !tail.empty() && is_sep(tail.front());
    if (!verbatim && root.size() + tail.size() < k_max_path) {
        std::wstring out = root;
        // `X:` and `X:name` are relative to the root.
        if (!tail_sep) out.push_back(L'\\');
        for (const wchar_t c : tail) {
            out.push_back(c == L'/' ? L'\\' : c);
        }
        return out;
    }
    return verbatim_join(root, tail);
}

std::wstring narrow_host_path(const char* title_path) {
#ifdef _WIN32
    if (!title_path) return {};
    // The drive part is ASCII in every code page: only widen candidates.
    const char* p = title_path;
    if (p[0] == '\\' && p[1] == '\\' && p[2] == '?' && p[3] == '\\') p += 4;
    const bool letter =
        (p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z');
    if (!letter || p[1] != ':') return {};
    const int n = MultiByteToWideChar(CP_ACP, 0, title_path, -1, nullptr, 0);
    if (n <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_ACP, 0, title_path, -1, wide.data(), n);
    if (!wide.empty() && wide.back() == L'\0') wide.pop_back();
    return host_path(wide);
#else
    (void)title_path;
    return {};
#endif
}

} // namespace files

// ---------------------------------------------------------------------------
// Xbox module registration
// ---------------------------------------------------------------------------

namespace {
std::mutex g_xbox_modules_mutex;
std::vector<XboxModule> g_xbox_modules;
} // namespace

bool register_xbox_module(const XboxModule& module) {
    std::lock_guard<std::mutex> lock(g_xbox_modules_mutex);
    g_xbox_modules.push_back(module);

    // Also feed the HLE registry used by HleResolver for name-based
    // resolution of the title's dynamic imports.
    HleModule hle;
    hle.name = module.name;
    hle.dlls = module.dlls;
    hle.exports = module.exports;
    return HleRegistry::instance().register_module(hle);
}

std::uint64_t lookup_hle_export(const std::string& dll,
                                const std::string& symbol) {
    std::lock_guard<std::mutex> lock(g_xbox_modules_mutex);
    for (const auto& mod : g_xbox_modules) {
        // An empty DLL means name-only resolution (the title often asks for
        // a symbol without naming the module).
        bool dll_matches = dll.empty();
        for (const auto& d : mod.dlls) {
            if (dll_key(d) == dll_key(dll)) {
                dll_matches = true;
                break;
            }
        }
        if (!dll_matches) continue;
        for (const auto& exp : mod.exports) {
            if (exp.name == symbol) {
                return exp.address;
            }
        }
    }
    return 0;
}

const std::vector<XboxModule>& xbox_modules() {
    return g_xbox_modules;
}

// ---------------------------------------------------------------------------
// Kernel stubs
// ---------------------------------------------------------------------------

extern "C" {

__declspec(dllexport) void* hle_GetModuleHandleW(const wchar_t* name) {
    if (!name) {
        const auto base = sre::runtime::main_image();
        return base ? reinterpret_cast<void*>(base) : nullptr;
    }
    // Convert wide to narrow, then fall back to host if not a title module.
    std::string narrow;
    narrow.reserve(wcslen(name));
    for (size_t i = 0; name[i]; ++i) {
        narrow.push_back(static_cast<char>(name[i]));
    }
    const std::uintptr_t base = sre::runtime::image_base_named(narrow);
    if (base != 0) {
        // The named title module is loaded; return its own base address.
        return reinterpret_cast<void*>(base);
    }
#ifdef _WIN32
    // System module: the host's own handle (LARP-AMD host pass-through).
    return reinterpret_cast<void*>(::GetModuleHandleW(name));
#else
    return nullptr;
#endif
}

__declspec(dllexport) void* hle_GetModuleHandleA(const char* name) {
    if (!name) {
        const auto base = sre::runtime::main_image();
        return base ? reinterpret_cast<void*>(base) : nullptr;
    }
    const std::uintptr_t base = sre::runtime::image_base_named(name);
    if (base != 0) {
        return reinterpret_cast<void*>(base);
    }
#ifdef _WIN32
    return reinterpret_cast<void*>(::GetModuleHandleA(name));
#else
    return nullptr;
#endif
}

__declspec(dllexport) unsigned int hle_GetModuleFileNameW(void* module,
                                                          wchar_t* out,
                                                          unsigned int size) {
    const std::uintptr_t base = module ? reinterpret_cast<std::uintptr_t>(module)
                                       : sre::runtime::main_image();
    const std::string path = sre::runtime::image_path(base);
    if (path.empty() || size == 0) {
#ifdef _WIN32
        if (size != 0)
            return ::GetModuleFileNameW(static_cast<HMODULE>(module), out, size);
#endif
        return 0;
    }
    const std::size_t copy = std::min(path.size(), static_cast<size_t>(size - 1));
    for (std::size_t i = 0; i < copy; ++i) {
        out[i] = static_cast<wchar_t>(static_cast<unsigned char>(path[i]));
    }
    out[copy] = L'\0';
    return static_cast<unsigned int>(copy);
}

__declspec(dllexport) unsigned int hle_GetModuleFileNameA(void* module,
                                                          char* out,
                                                          unsigned int size) {
    const std::uintptr_t base = module ? reinterpret_cast<std::uintptr_t>(module)
                                       : sre::runtime::main_image();
    const std::string path = sre::runtime::image_path(base);
    if (path.empty() || size == 0) {
#ifdef _WIN32
        if (size != 0)
            return ::GetModuleFileNameA(static_cast<HMODULE>(module), out, size);
#endif
        return 0;
    }
    const std::size_t copy = std::min(path.size(), static_cast<size_t>(size - 1));
    std::memcpy(out, path.data(), copy);
    out[copy] = '\0';
    return static_cast<unsigned int>(copy);
}

// GetProcAddress: HLE registry first (by name), then the host's own lookup.
// This is how the title's dynamic symbol resolution is redirected to our
// software implementations.
namespace {

// Calls into the host's xgameruntime are logged through a trampoline: the
// title resolves them by name here, and the sequence says which API makes the
// host runtime parse the title manifest.
std::mutex g_host_stub_mutex;
std::uint8_t* g_host_stub_page = nullptr;
std::size_t g_host_stub_used = 0;

void log_host_call(const char* name, void* target) {
    if (FILE* f = std::fopen("sre-host-calls.log", "a")) {
        std::fprintf(f, "%s target=%p tid=%lu\n", name, target,
                     static_cast<unsigned long>(GetCurrentThreadId()));
        std::fflush(f);
        std::fclose(f);
    }
}

void log_unimplemented(const char* name) {
    if (FILE* f = std::fopen("sre-host-calls.log", "a")) {
        std::fprintf(f, "unimplemented %s tid=%lu\n", name,
                     static_cast<unsigned long>(GetCurrentThreadId()));
        std::fflush(f);
        std::fclose(f);
    }
}

// Writes `mov r64, imm64` at `p`; `opcode` is 0xB8+reg (0xB8 rax, 0xB9 rcx,
// 0xBA rdx).
std::size_t emit_mov_imm64(std::uint8_t* p, std::uint8_t rex,
                          std::uint8_t opcode, std::uint64_t value) {
    p[0] = rex;
    p[1] = opcode;
    std::memcpy(p + 2, &value, 8);
    return 10;
}

// Trampoline: save the argument registers, log the call, restore, then
// either jump to the host function (`target`) or, for a trap, return
// E_NOTIMPL. Only volatile state is touched.
void* make_logging_stub(const char* name, void* target) {
    std::lock_guard<std::mutex> lock(g_host_stub_mutex);
    constexpr std::size_t k_stub = 80;
    if (!g_host_stub_page || g_host_stub_used + k_stub > 0x1000) {
        g_host_stub_page = static_cast<std::uint8_t*>(
            VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE,
                         PAGE_EXECUTE_READWRITE));
        g_host_stub_used = 0;
    }
    if (!g_host_stub_page) return target;

    char* stable_name = static_cast<char*>(std::malloc(std::strlen(name) + 1));
    if (!stable_name) return target;
    std::strcpy(stable_name, name);

    std::uint8_t* s = g_host_stub_page + g_host_stub_used;
    std::size_t i = 0;
    s[i++] = 0x51;             // push rcx
    s[i++] = 0x52;             // push rdx
    s[i++] = 0x41; s[i++] = 0x50; // push r8
    s[i++] = 0x41; s[i++] = 0x51; // push r9
    s[i++] = 0x48; s[i++] = 0x83; s[i++] = 0xEC; s[i++] = 0x28; // sub rsp,0x28
    i += emit_mov_imm64(s + i, 0x48, 0xB9,
                       reinterpret_cast<std::uint64_t>(stable_name)); // rcx
    if (target) {
        i += emit_mov_imm64(s + i, 0x48, 0xBA,
                           reinterpret_cast<std::uint64_t>(target));  // rdx
        i += emit_mov_imm64(s + i, 0x48, 0xB8,
                           reinterpret_cast<std::uint64_t>(&log_host_call));
    } else {
        i += emit_mov_imm64(
            s + i, 0x48, 0xB8,
            reinterpret_cast<std::uint64_t>(&log_unimplemented));
    }
    s[i++] = 0xFF; s[i++] = 0xD0; // call rax
    s[i++] = 0x48; s[i++] = 0x83; s[i++] = 0xC4; s[i++] = 0x28; // add rsp,0x28
    s[i++] = 0x41; s[i++] = 0x59; // pop r9
    s[i++] = 0x41; s[i++] = 0x58; // pop r8
    s[i++] = 0x5A;               // pop rdx
    s[i++] = 0x59;               // pop rcx
    if (target) {
        i += emit_mov_imm64(s + i, 0x48, 0xB8,
                           reinterpret_cast<std::uint64_t>(target));  // rax
        s[i++] = 0xFF; s[i++] = 0xE0; // jmp rax
    } else {
        // E_NOTIMPL, the honest answer of a stub with no implementation.
        s[i++] = 0xB8;
        const std::uint32_t notimpl = 0x80004001u;
        std::memcpy(s + i, &notimpl, 4);
        i += 4;
        s[i++] = 0xC3; // ret
    }
    g_host_stub_used += k_stub;
    return s;
}

bool module_is_xgameruntime(void* module) {
    char path[MAX_PATH] = {0};
    if (!GetModuleFileNameA(static_cast<HMODULE>(module), path, MAX_PATH)) {
        return false;
    }
    std::string lower = path;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower.find("xgameruntime.dll") != std::string::npos;
}

} // namespace

__declspec(dllexport) void* hle_GetProcAddress(void* module, const char* name) {
    if (!name) return nullptr;
    // GetProcAddress also accepts an ordinal in the low word; never treat it
    // as a string.
    if (reinterpret_cast<std::uintptr_t>(name) < 0x10000) {
#ifdef _WIN32
        return reinterpret_cast<void*>(
            ::GetProcAddress(static_cast<HMODULE>(module), name));
#else
        return nullptr;
#endif
    }
    const std::uint64_t hle = sre::lookup_hle_export("", name);
    if (hle != 0) return reinterpret_cast<void*>(hle);
#ifdef _WIN32
    void* host = reinterpret_cast<void*>(
        ::GetProcAddress(static_cast<HMODULE>(module), name));
    if (host && module_is_xgameruntime(module)) {
        return make_logging_stub(name, host);
    }
    return host;
#else
    (void)module;
    return nullptr;
#endif
}

// LoadLibraryA: first the title's own DLLs (mapped by SRE-INTEL from the game
// directory), then the host loader.
__declspec(dllexport) void* hle_LoadLibraryA(const char* name) {
    if (name) {
        const std::uintptr_t base = sre::runtime::load_title_dll(name);
        if (base != 0) return reinterpret_cast<void*>(base);
    }
#ifdef _WIN32
    return reinterpret_cast<void*>(::LoadLibraryA(name));
#else
    (void)name;
    return nullptr;
#endif
}

__declspec(dllexport) void* hle_LoadLibraryW(const wchar_t* name) {
    if (name) {
        std::string narrow;
        for (size_t i = 0; name[i]; ++i)
            narrow.push_back(static_cast<char>(name[i]));
        const std::uintptr_t base = sre::runtime::load_title_dll(narrow);
        if (base != 0) return reinterpret_cast<void*>(base);
    }
#ifdef _WIN32
    return reinterpret_cast<void*>(::LoadLibraryW(name));
#else
    (void)name;
    return nullptr;
#endif
}

// ---------------------------------------------------------------------------
// File APIs over the virtual drives. A path on a mounted drive is rewritten
// to its host folder first (files::host_path); every other path is handed to
// the host unchanged. The wrappers call the host's own entry point directly
// (never through the title's IAT), so there is no recursion.
// ---------------------------------------------------------------------------

__declspec(dllexport) void* hle_CreateFileW(
    const wchar_t* path, unsigned int access, unsigned int share,
    void* security, unsigned int disposition, unsigned int flags,
    void* template_file) {
#ifdef _WIN32
    log_file_call("CreateFileW", path);
    const std::wstring host =
        path ? sre::files::host_path(path) : std::wstring();
    return ::CreateFileW(host.empty() ? path : host.c_str(), access, share,
                         static_cast<LPSECURITY_ATTRIBUTES>(security),
                         disposition, flags,
                         static_cast<HANDLE>(template_file));
#else
    (void)path; (void)access; (void)share; (void)security; (void)disposition;
    (void)flags; (void)template_file;
    return reinterpret_cast<void*>(static_cast<std::intptr_t>(-1));
#endif
}

__declspec(dllexport) void* hle_CreateFileA(
    const char* path, unsigned int access, unsigned int share,
    void* security, unsigned int disposition, unsigned int flags,
    void* template_file) {
#ifdef _WIN32
    const std::wstring host = sre::files::narrow_host_path(path);
    if (!host.empty()) {
        return ::CreateFileW(host.c_str(), access, share,
                             static_cast<LPSECURITY_ATTRIBUTES>(security),
                             disposition, flags,
                             static_cast<HANDLE>(template_file));
    }
    return ::CreateFileA(path, access, share,
                         static_cast<LPSECURITY_ATTRIBUTES>(security),
                         disposition, flags,
                         static_cast<HANDLE>(template_file));
#else
    (void)path; (void)access; (void)share; (void)security; (void)disposition;
    (void)flags; (void)template_file;
    return reinterpret_cast<void*>(static_cast<std::intptr_t>(-1));
#endif
}

__declspec(dllexport) void* hle_CreateFile2(
    const wchar_t* path, unsigned int access, unsigned int share,
    unsigned int disposition, void* parameters) {
#ifdef _WIN32
    // MinGW's headers do not declare CreateFile2; resolve it from kernel32.
    using CreateFile2Fn = void*(WINAPI*)(const wchar_t*, unsigned int,
                                         unsigned int, unsigned int, void*);
    static CreateFile2Fn create_file2 = [] {
        CreateFile2Fn fn = nullptr;
        const FARPROC proc =
            ::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"),
                             "CreateFile2");
        static_assert(sizeof(fn) == sizeof(proc), "function pointer size");
        std::memcpy(&fn, &proc, sizeof(fn));
        return fn;
    }();
    if (!create_file2) {
        ::SetLastError(127); // ERROR_PROC_NOT_FOUND
        return reinterpret_cast<void*>(static_cast<std::intptr_t>(-1));
    }
    const std::wstring host =
        path ? sre::files::host_path(path) : std::wstring();
    return create_file2(host.empty() ? path : host.c_str(), access, share,
                        disposition, parameters);
#else
    (void)path; (void)access; (void)share; (void)disposition; (void)parameters;
    return reinterpret_cast<void*>(static_cast<std::intptr_t>(-1));
#endif
}

__declspec(dllexport) unsigned int hle_GetFileAttributesW(
    const wchar_t* path) {
#ifdef _WIN32
    log_file_call("GetFileAttributesW", path);
    const std::wstring host =
        path ? sre::files::host_path(path) : std::wstring();
    return ::GetFileAttributesW(host.empty() ? path : host.c_str());
#else
    (void)path;
    return 0xFFFFFFFFu; // INVALID_FILE_ATTRIBUTES
#endif
}

__declspec(dllexport) unsigned int hle_GetFileAttributesA(
    const char* path) {
#ifdef _WIN32
    const std::wstring host = sre::files::narrow_host_path(path);
    if (!host.empty()) return ::GetFileAttributesW(host.c_str());
    return ::GetFileAttributesA(path);
#else
    (void)path;
    return 0xFFFFFFFFu;
#endif
}

__declspec(dllexport) int hle_GetFileAttributesExW(
    const wchar_t* path, int level, void* info) {
#ifdef _WIN32
    const std::wstring host =
        path ? sre::files::host_path(path) : std::wstring();
    return ::GetFileAttributesExW(
        host.empty() ? path : host.c_str(),
        static_cast<GET_FILEEX_INFO_LEVELS>(level), info);
#else
    (void)path; (void)level; (void)info;
    return 0;
#endif
}

__declspec(dllexport) void* hle_FindFirstFileW(const wchar_t* path,
                                               void* find_data) {
#ifdef _WIN32
    log_file_call("FindFirstFileW", path);
    const std::wstring host =
        path ? sre::files::host_path(path) : std::wstring();
    return ::FindFirstFileW(host.empty() ? path : host.c_str(),
                            static_cast<LPWIN32_FIND_DATAW>(find_data));
#else
    (void)path; (void)find_data;
    return reinterpret_cast<void*>(static_cast<std::intptr_t>(-1));
#endif
}

__declspec(dllexport) void* hle_FindFirstFileA(const char* path,
                                               void* find_data) {
#ifdef _WIN32
    const std::wstring host = sre::files::narrow_host_path(path);
    if (!host.empty()) {
        return ::FindFirstFileW(host.c_str(),
                                static_cast<LPWIN32_FIND_DATAW>(find_data));
    }
    return ::FindFirstFileA(path,
                            static_cast<LPWIN32_FIND_DATAA>(find_data));
#else
    (void)path; (void)find_data;
    return reinterpret_cast<void*>(static_cast<std::intptr_t>(-1));
#endif
}

__declspec(dllexport) void* hle_FindFirstFileExW(
    const wchar_t* path, int level, void* find_data, int search_op,
    void* search_filter, unsigned int flags) {
#ifdef _WIN32
    const std::wstring host =
        path ? sre::files::host_path(path) : std::wstring();
    return ::FindFirstFileExW(
        host.empty() ? path : host.c_str(),
        static_cast<FINDEX_INFO_LEVELS>(level), find_data,
        static_cast<FINDEX_SEARCH_OPS>(search_op), search_filter, flags);
#else
    (void)path; (void)level; (void)find_data; (void)search_op;
    (void)search_filter; (void)flags;
    return reinterpret_cast<void*>(static_cast<std::intptr_t>(-1));
#endif
}

__declspec(dllexport) int hle_CreateDirectoryW(const wchar_t* path,
                                                void* security) {
#ifdef _WIN32
    const std::wstring host =
        path ? sre::files::host_path(path) : std::wstring();
    return ::CreateDirectoryW(
        host.empty() ? path : host.c_str(),
        static_cast<LPSECURITY_ATTRIBUTES>(security));
#else
    (void)path; (void)security;
    return 0;
#endif
}

__declspec(dllexport) int hle_RemoveDirectoryW(const wchar_t* path) {
#ifdef _WIN32
    const std::wstring host =
        path ? sre::files::host_path(path) : std::wstring();
    return ::RemoveDirectoryW(host.empty() ? path : host.c_str());
#else
    (void)path;
    return 0;
#endif
}

__declspec(dllexport) int hle_DeleteFileW(const wchar_t* path) {
#ifdef _WIN32
    const std::wstring host =
        path ? sre::files::host_path(path) : std::wstring();
    return ::DeleteFileW(host.empty() ? path : host.c_str());
#else
    (void)path;
    return 0;
#endif
}

__declspec(dllexport) int hle_DeleteFileA(const char* path) {
#ifdef _WIN32
    const std::wstring host = sre::files::narrow_host_path(path);
    if (!host.empty()) return ::DeleteFileW(host.c_str());
    return ::DeleteFileA(path);
#else
    (void)path;
    return 0;
#endif
}

__declspec(dllexport) int hle_MoveFileExW(const wchar_t* from,
                                          const wchar_t* to,
                                          unsigned int flags) {
#ifdef _WIN32
    const std::wstring host_from =
        from ? sre::files::host_path(from) : std::wstring();
    const std::wstring host_to =
        to ? sre::files::host_path(to) : std::wstring();
    return ::MoveFileExW(host_from.empty() ? from : host_from.c_str(),
                         host_to.empty() ? to : host_to.c_str(), flags);
#else
    (void)from; (void)to; (void)flags;
    return 0;
#endif
}

__declspec(dllexport) int hle_SetFileAttributesW(const wchar_t* path,
                                                  unsigned int attributes) {
#ifdef _WIN32
    const std::wstring host =
        path ? sre::files::host_path(path) : std::wstring();
    return ::SetFileAttributesW(host.empty() ? path : host.c_str(),
                                attributes);
#else
    (void)path; (void)attributes;
    return 0;
#endif
}

__declspec(dllexport) int hle_GetDiskFreeSpaceExW(const wchar_t* path,
                                                  void* available,
                                                  void* total,
                                                  void* free) {
#ifdef _WIN32
    const std::wstring host =
        path ? sre::files::host_path(path) : std::wstring();
    return ::GetDiskFreeSpaceExW(
        host.empty() ? path : host.c_str(),
        static_cast<PULARGE_INTEGER>(available),
        static_cast<PULARGE_INTEGER>(total),
        static_cast<PULARGE_INTEGER>(free));
#else
    (void)path; (void)available; (void)total; (void)free;
    return 0;
#endif
}

// ---------------------------------------------------------------------------
// CRT string wrappers: validate arguments (buffer, length, termination)
// before forwarding to the host CRT. Invalid arguments are logged and
// rejected with EINVAL instead of corrupting memory. Valid calls keep the
// real host behaviour (never a fake success).
// ---------------------------------------------------------------------------

namespace {

void crt_log(const char* what, const char* detail) {
    if (FILE* f = std::fopen("sre-crt-calls.log", "a")) {
        std::fprintf(f, "%s: %s\n", what, detail);
        std::fflush(f);
        std::fclose(f);
    }
}

} // namespace

__declspec(dllexport) int hle_wcslwr_s(wchar_t* str, std::size_t size_in_words) {
    if (!str || size_in_words == 0) {
        crt_log("_wcslwr_s", "EINVAL: null buffer or zero size");
        return 22; // EINVAL
    }
    std::size_t len = 0;
    while (len < size_in_words && str[len] != L'\0') ++len;
    if (len == size_in_words) {
        crt_log("_wcslwr_s", "EINVAL: string not NUL-terminated within size");
        return 22; // EINVAL
    }
#ifdef _WIN32
    return _wcslwr_s(str, size_in_words);
#else
    for (std::size_t i = 0; i < len; ++i)
        str[i] = static_cast<wchar_t>(towlower(str[i]));
    return 0;
#endif
}

__declspec(dllexport) int hle_wcslwr_s_l(wchar_t* str, std::size_t size_in_words,
                                         void* locale) {
    if (!str || size_in_words == 0) {
        crt_log("_wcslwr_s_l", "EINVAL: null buffer or zero size");
        return 22;
    }
    std::size_t len = 0;
    while (len < size_in_words && str[len] != L'\0') ++len;
    if (len == size_in_words) {
        crt_log("_wcslwr_s_l", "EINVAL: string not NUL-terminated within size");
        return 22;
    }
#ifdef _WIN32
    return _wcslwr_s_l(str, size_in_words, static_cast<_locale_t>(locale));
#else
    (void)locale;
    for (std::size_t i = 0; i < len; ++i)
        str[i] = static_cast<wchar_t>(towlower(str[i]));
    return 0;
#endif
}

// ---------------------------------------------------------------------------
// xmem.dll: the title's general allocator (LARP-AMD signatures).
//   void* XMemAlloc(size_t size, uint64_t attributes)
//   void  XMemFree(void* address, uint64_t attributes)
//   void* XMemAllocDefault(size_t size, uint64_t attributes)
//   void  XMemFreeDefault(void* address, uint64_t attributes)
// Attributes select GPU/32-bit memory classes on the console; in software
// they are ignored (host RAM is used) and the memory is zero-filled.
// ---------------------------------------------------------------------------

__declspec(dllexport) void* hle_XMemAllocDefault(std::size_t size,
                                                 std::uint64_t attributes) {
    (void)attributes;
    if (size == 0) return nullptr;
    // Instrumented blocks (bounded so virtual space stays small) end at a
    // guard page; larger blocks use the CRT heap. Either way the title frees
    // them through XMemFree, which dispatches by ownership.
    void* p = nullptr;
    if (size <= (1ull << 20) &&
        MemoryGuard::instance().live_blocks() < 4096) {
        p = guarded_alloc(size);
    } else {
        p = std::malloc(size);
    }
    if (p) {
        std::memset(p, 0, size);
        AllocTracker::instance().record_alloc(
            reinterpret_cast<std::uint64_t>(p), size, AllocatorKind::XMem,
            reinterpret_cast<std::uint64_t>(__builtin_return_address(0)));
    }
    return p;
}

__declspec(dllexport) void* hle_XMemAlloc(std::size_t size,
                                          std::uint64_t attributes) {
    return hle_XMemAllocDefault(size, attributes);
}

__declspec(dllexport) void hle_XMemFreeDefault(void* address,
                                               std::uint64_t attributes) {
    (void)attributes;
    if (!address) return;
    const auto addr = reinterpret_cast<std::uint64_t>(address);
    if (guarded_owns(address)) {
        AllocTracker::instance().record_free(addr);
        guarded_free(address);
        return;
    }
    if (AllocTracker::instance().check_free(
            addr, AllocatorKind::XMem,
            reinterpret_cast<std::uint64_t>(__builtin_return_address(0)))) {
        AllocTracker::instance().record_free(addr);
        std::free(address);
    }
}

__declspec(dllexport) void hle_XMemFree(void* address,
                                        std::uint64_t attributes) {
    hle_XMemFreeDefault(address, attributes);
}

// ---------------------------------------------------------------------------
// xgameruntime.dll: XGameRuntimeInitialize / Uninitialize.
// LARP-AMD returns S_OK from initialize (the runtime is already up).
// ---------------------------------------------------------------------------

__declspec(dllexport) std::int32_t hle_XGameRuntimeInitialize() {
    return 0; // S_OK
}

__declspec(dllexport) void hle_XGameRuntimeUninitialize() {}

// The runtime's internal initialisation/query entry points. The console stub
// initialises itself; the host runtime instead parses the title manifest and
// requires package identity, which a manually mapped title does not have.
// Returning S_OK (as LARP-AMD does) keeps the title on its own path.
__declspec(dllexport) std::int32_t hle_InitializeApiImpl(std::uint64_t version,
                                                         std::uint64_t build) {
    (void)version;
    (void)build;
    return 0; // S_OK
}

__declspec(dllexport) std::int32_t hle_InitializeApiImplEx(
    std::uint64_t version, std::uint64_t build, std::uint64_t flags) {
    (void)version;
    (void)build;
    (void)flags;
    return 0; // S_OK
}

__declspec(dllexport) std::int32_t hle_InitializeApiImplEx2(
    std::uint64_t version, std::uint64_t build, std::uint64_t flags,
    void* options) {
    (void)version;
    (void)build;
    (void)flags;
    (void)options;
    return 0; // S_OK
}

__declspec(dllexport) void hle_UninitializeApiImpl() {}

namespace {

std::string guid_text(const void* p) {
    const auto* b = static_cast<const std::uint8_t*>(p);
    std::uint32_t d1 = 0;
    std::uint16_t d2 = 0, d3 = 0;
    std::memcpy(&d1, b, 4);
    std::memcpy(&d2, b + 4, 2);
    std::memcpy(&d3, b + 6, 2);
    char buf[64];
    std::snprintf(buf, sizeof(buf),
                  "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  static_cast<unsigned long>(d1), d2, d3, b[8], b[9], b[10],
                  b[11], b[12], b[13], b[14], b[15]);
    return buf;
}

} // namespace

// Each requested runtime area (provider, interface) is logged: it says which
// xgameruntime services the title actually uses.
__declspec(dllexport) std::int32_t hle_QueryApiImpl(const void* provider,
                                                    const void* iid,
                                                    void** out) {
    if (out) *out = nullptr;
    if (provider && iid) {
        if (FILE* f = std::fopen("sre-host-calls.log", "a")) {
            const std::string p = guid_text(provider);
            const std::string i = guid_text(iid);
            std::fprintf(f, "QueryApiImpl provider=%s iid=%s\n", p.c_str(),
                         i.c_str());
            std::fflush(f);
            std::fclose(f);
        }
    }
    return static_cast<std::int32_t>(0x80004001); // E_NOTIMPL
}

__declspec(dllexport) void hle_XErrorReport(std::int32_t hr,
                                            const char* message) {
    if (FILE* f = std::fopen("sre-host-calls.log", "a")) {
        std::fprintf(f, "XErrorReport hr=0x%08lx %s\n",
                     static_cast<unsigned long>(static_cast<std::uint32_t>(hr)),
                     message ? message : "");
        std::fflush(f);
        std::fclose(f);
    }
}

// CRT abort/terminate: the title has given up. Record the caller and the
// call chain, then end this thread so the execution report can show where,
// instead of dying with an undiagnosable fast-fail.
__declspec(dllexport) void hle_abort() {
    const std::uint64_t caller =
        reinterpret_cast<std::uint64_t>(__builtin_return_address(0));
    sre::record_title_abort(caller);
    ExitThread(0);
}

__declspec(dllexport) void hle_terminate() {
    hle_abort();
}

__declspec(dllexport) void hle_invalid_parameter_noinfo_noreturn() {
    hle_abort();
}

} // extern "C"

// Trap for an IAT slot that is known to be an import but has no HLE or host
// implementation: logs the symbol when called and returns E_NOTIMPL instead
// of leaving the slot as a name RVA (which is not callable code).
std::uint64_t make_unimplemented_import(const std::string& name) {
    return reinterpret_cast<std::uint64_t>(
        make_logging_stub(name.c_str(), nullptr));
}

// ---------------------------------------------------------------------------
// xmem virtual memory (software, no GPU)
// ---------------------------------------------------------------------------

namespace {

std::mutex g_low4g_mutex;
std::uintptr_t g_low4g_cushion = 0;
bool g_low4g_reserved = false;

// Demand-paged ranges: reserved up front, committed page by page on access.
std::mutex g_demand_mutex;
std::vector<std::pair<std::uint64_t, std::uint64_t>> g_demand_ranges;

} // namespace

void reserve_low4g_cushion() {
    std::lock_guard<std::mutex> lock(g_low4g_mutex);
    if (g_low4g_reserved) {
        return;
    }
#ifdef _WIN32
    // Reserve 512 MiB below 4 GiB: MEM_RESERVE, zero commit.
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const std::size_t size = 512ull * 1024ull * 1024ull;
    void* addr = VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS);
    if (addr) {
        g_low4g_cushion = reinterpret_cast<std::uintptr_t>(addr);
        g_low4g_reserved = true;
    }
#else
    (void)g_low4g_mutex;
#endif
}

void* xmem_virtual_alloc(void* address, std::size_t size,
                         std::uint32_t allocation_type,
                         std::uint32_t protect,
                         const XMemPageSizes& /*page_sizes*/) {
#ifdef _WIN32
    DWORD flProtect = PAGE_READWRITE;
    if (protect & 0x1) flProtect = PAGE_NOACCESS;
    if (protect & 0x2) flProtect = PAGE_READONLY;
    if (protect & 0x4) flProtect = PAGE_READWRITE;
    if (protect & 0x8) flProtect = PAGE_WRITECOPY;
    if (protect & 0x10) flProtect = PAGE_EXECUTE;
    if (protect & 0x20) flProtect = PAGE_EXECUTE_READ;
    if (protect & 0x40) flProtect = PAGE_EXECUTE_READWRITE;
    if (protect & 0x80) flProtect = PAGE_EXECUTE_WRITECOPY;

    DWORD flType = 0;
    if (allocation_type & 0x1000) flType |= MEM_COMMIT;     // MEM_COMMIT
    if (allocation_type & 0x2000) flType |= MEM_RESERVE;    // MEM_RESERVE
    if (allocation_type & 0x40000) flType |= MEM_RESET;     // MEM_RESET
    if (allocation_type & 0x100000) flType |= MEM_PHYSICAL; // MEM_PHYSICAL
    if (allocation_type & 0x200000) flType |= MEM_TOP_DOWN; // MEM_TOP_DOWN

    void* addr = VirtualAlloc(address, size, flType, flProtect);
    if (!addr && (flType & MEM_COMMIT) && (flType & MEM_RESERVE)) {
        // The console can commit huge ranges; the host may not. Reserve the
        // range and page it in on demand instead.
        void* reserved = VirtualAlloc(address, size, MEM_RESERVE, PAGE_NOACCESS);
        if (reserved) {
            xmem_register_demand_range(reserved, size);
            return reserved;
        }
    }
    return addr;
#else
    (void)address; (void)size; (void)allocation_type; (void)protect;
    return nullptr;
#endif
}

bool xmem_virtual_free(void* address, std::size_t /*size*/,
                       std::uint32_t free_type) {
#ifdef _WIN32
    DWORD flType = MEM_RELEASE;
    if (free_type & 0x8000) flType |= MEM_DECOMMIT; // MEM_DECOMMIT
    return VirtualFree(address, 0, flType) != 0;
#else
    (void)address; (void)free_type;
    return false;
#endif
}

std::size_t xmem_virtual_query(void* address,
                               void* buffer, std::size_t buffer_length) {
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION mbi{};
    const std::size_t r = VirtualQuery(address, &mbi, buffer_length);
    if (r && buffer) {
        std::memcpy(buffer, &mbi, std::min(buffer_length, sizeof(mbi)));
    }
    return r;
#else
    (void)address; (void)buffer; (void)buffer_length;
    return 0;
#endif
}

// ---------------------------------------------------------------------------
// Demand-paged virtual memory
// ---------------------------------------------------------------------------

void xmem_register_demand_range(void* base, std::size_t size) {
    std::lock_guard<std::mutex> lock(g_demand_mutex);
    g_demand_ranges.emplace_back(reinterpret_cast<std::uint64_t>(base), size);
}

bool xmem_demand_fault(void* address) {
    const std::uint64_t a = reinterpret_cast<std::uint64_t>(address);
    std::lock_guard<std::mutex> lock(g_demand_mutex);
    // Diagnostic: record why a demand fault was or was not handled.
    const auto note = [a](const char* what) {
        if (FILE* f = std::fopen("sre-demand.log", "a")) {
            std::fprintf(f, "%s fault=0x%llx\n", what,
                         static_cast<unsigned long long>(a));
            std::fflush(f);
            std::fclose(f);
        }
    };
    if (g_demand_ranges.empty()) note("no demand ranges registered;");
    for (const auto& [base, size] : g_demand_ranges) {
        if (a >= base && a < base + size) {
#ifdef _WIN32
            const std::uint64_t page = a & ~0xFFFull;
            void* p = VirtualAlloc(reinterpret_cast<void*>(page), 0x1000,
                                   MEM_COMMIT, PAGE_READWRITE);
            if (!p) note("commit failed;");
            return p != nullptr;
#else
            return false;
#endif
        }
    }
    note("not in any demand range;");
    return false;
}

// ---------------------------------------------------------------------------
// d3d12_xs.dll stubs (GPU-agnostic, no physical GPU required)
// ---------------------------------------------------------------------------

namespace {

std::mutex g_d3d12xs_mutex;
std::uint64_t g_next_device_handle = 1;
std::unordered_map<std::uint64_t, SoftwareD3D12Device> g_d3d12xs_devices;

} // namespace

std::uint64_t d3d12xs_create_device(
    void* /*adapter*/, const std::uint32_t* /*parameters*/,
    std::uint64_t /*iid*/, SoftwareD3D12Device** out) {
    std::lock_guard<std::mutex> lock(g_d3d12xs_mutex);

    const std::uint64_t handle = g_next_device_handle++;
    SoftwareD3D12Device dev{};
    dev.device_handle = handle;

    // In CPU-only mode the title's D3D12XboxCreateDevice gets our software
    // COM ID3D12Device. Its vtable forwards resource/command creation to the
    // CPU backend; no physical GPU or ID3D12Device is created.
    ID3D12Device* com = create_device(D3D12XSoftwareDevice::instance());
    dev.com_device = com;

    g_d3d12xs_devices.emplace(handle, dev);

    if (out) {
        *out = &g_d3d12xs_devices.at(handle);
    }
    return com ? 0 : 0x8007000Eull; // S_OK or E_OUTOFMEMORY
}

std::uint32_t d3d12xs_configure_virtual_memory(
    void* /*process*/, std::uint64_t /*flags*/,
    std::uint64_t /*num_entries*/, void* /*entries*/) {
    // Software implementation: memory is managed by xmem stubs.
    return 0; // S_OK
}

std::uint32_t d3d12xs_serialize_root_signature(
    void* /*pRootSignatureDesc*/, std::uint32_t /*version*/,
    void** /*ppBlob*/, void** /*ppErrorBlob*/) {
    // Software implementation: return success without creating a real
    // signature blob.
    return 0; // S_OK
}

// ---------------------------------------------------------------------------
// Register all Xbox modules found in the game's import strings
// ---------------------------------------------------------------------------

void register_all_xbox_modules() {
    // xmem.dll - console memory management
    register_xbox_module(XboxModule{
        "xmem",
        {"xmem.dll"},
        {
            {"XMemVirtualAlloc", reinterpret_cast<std::uint64_t>(&xmem_virtual_alloc)},
            {"XMemVirtualFree", reinterpret_cast<std::uint64_t>(&xmem_virtual_free)},
            {"XMemVirtualQuery", reinterpret_cast<std::uint64_t>(&xmem_virtual_query)},
            {"XMemReserveLow4GCushion", reinterpret_cast<std::uint64_t>(&reserve_low4g_cushion)},
            {"XMemAlloc", reinterpret_cast<std::uint64_t>(&hle_XMemAlloc)},
            {"XMemAllocDefault", reinterpret_cast<std::uint64_t>(&hle_XMemAllocDefault)},
            {"XMemFree", reinterpret_cast<std::uint64_t>(&hle_XMemFree)},
            {"XMemFreeDefault", reinterpret_cast<std::uint64_t>(&hle_XMemFreeDefault)},
        },
    });

    // xgameruntime.dll - Xbox runtime initialisation
    register_xbox_module(XboxModule{
        "xgameruntime",
        {"xgameruntime.dll"},
        {
            {"XGameRuntimeInitialize", reinterpret_cast<std::uint64_t>(&hle_XGameRuntimeInitialize)},
            {"XGameRuntimeUninitialize", reinterpret_cast<std::uint64_t>(&hle_XGameRuntimeUninitialize)},
            {"InitializeApiImpl", reinterpret_cast<std::uint64_t>(&hle_InitializeApiImpl)},
            {"InitializeApiImplEx", reinterpret_cast<std::uint64_t>(&hle_InitializeApiImplEx)},
            {"InitializeApiImplEx2", reinterpret_cast<std::uint64_t>(&hle_InitializeApiImplEx2)},
            {"UninitializeApiImpl", reinterpret_cast<std::uint64_t>(&hle_UninitializeApiImpl)},
            {"QueryApiImpl", reinterpret_cast<std::uint64_t>(&hle_QueryApiImpl)},
            {"XErrorReport", reinterpret_cast<std::uint64_t>(&hle_XErrorReport)},
        },
    });

    // CRT: abort/terminate are recorded rather than killing the process
    // silently (the reason and call chain reach the execution report).
    register_xbox_module(XboxModule{
        "crt",
        {"msvcrt.dll", "ucrtbase.dll", "api-ms-win-crt-runtime-l1-1-0.dll"},
        {
            {"abort", reinterpret_cast<std::uint64_t>(&hle_abort)},
            {"terminate", reinterpret_cast<std::uint64_t>(&hle_terminate)},
            {"_invalid_parameter_noinfo_noreturn", reinterpret_cast<std::uint64_t>(&hle_invalid_parameter_noinfo_noreturn)},
            {"_wcslwr_s", reinterpret_cast<std::uint64_t>(&hle_wcslwr_s)},
            {"_wcslwr_s_l", reinterpret_cast<std::uint64_t>(&hle_wcslwr_s_l)},
        },
    });

    // Allocation wrappers: every memory family is tracked so the first
    // corrupt free is reported instead of the last ntdll heap failure.
    register_alloc_tracker_hle();

    // d3d12_xs.dll - Xbox Direct3D 12
    register_xbox_module(XboxModule{
        "d3d12x",
        {"d3d12_xs.dll"},
        {
            {"D3D12XboxCreateDevice", reinterpret_cast<std::uint64_t>(&d3d12xs_create_device)},
            {"D3D12ConfigureVirtualMemoryX", reinterpret_cast<std::uint64_t>(&d3d12xs_configure_virtual_memory)},
            {"D3D12SerializeRootSignature", reinterpret_cast<std::uint64_t>(&d3d12xs_serialize_root_signature)},
        },
    });

    // XCRDAPI.dll - Xbox DirectStorage (console factory ABI)
    register_dstorage_module();

    // kernel32.dll - declared as extern "C" stubs above
    register_xbox_module(XboxModule{
        "kernel32",
        {"kernel32.dll"},
        {
            {"GetModuleHandleW", reinterpret_cast<std::uint64_t>(&hle_GetModuleHandleW)},
            {"GetModuleHandleA", reinterpret_cast<std::uint64_t>(&hle_GetModuleHandleA)},
            {"GetModuleFileNameW", reinterpret_cast<std::uint64_t>(&hle_GetModuleFileNameW)},
            {"GetModuleFileNameA", reinterpret_cast<std::uint64_t>(&hle_GetModuleFileNameA)},
            {"GetProcAddress", reinterpret_cast<std::uint64_t>(&hle_GetProcAddress)},
            {"LoadLibraryA", reinterpret_cast<std::uint64_t>(&hle_LoadLibraryA)},
            {"LoadLibraryW", reinterpret_cast<std::uint64_t>(&hle_LoadLibraryW)},
            // File APIs over the virtual drives (G: package, T: temp).
            {"CreateFileW", reinterpret_cast<std::uint64_t>(&hle_CreateFileW)},
            {"CreateFileA", reinterpret_cast<std::uint64_t>(&hle_CreateFileA)},
            {"CreateFile2", reinterpret_cast<std::uint64_t>(&hle_CreateFile2)},
            {"GetFileAttributesW", reinterpret_cast<std::uint64_t>(&hle_GetFileAttributesW)},
            {"GetFileAttributesA", reinterpret_cast<std::uint64_t>(&hle_GetFileAttributesA)},
            {"GetFileAttributesExW", reinterpret_cast<std::uint64_t>(&hle_GetFileAttributesExW)},
            {"FindFirstFileW", reinterpret_cast<std::uint64_t>(&hle_FindFirstFileW)},
            {"FindFirstFileA", reinterpret_cast<std::uint64_t>(&hle_FindFirstFileA)},
            {"FindFirstFileExW", reinterpret_cast<std::uint64_t>(&hle_FindFirstFileExW)},
            {"CreateDirectoryW", reinterpret_cast<std::uint64_t>(&hle_CreateDirectoryW)},
            {"RemoveDirectoryW", reinterpret_cast<std::uint64_t>(&hle_RemoveDirectoryW)},
            {"DeleteFileW", reinterpret_cast<std::uint64_t>(&hle_DeleteFileW)},
            {"DeleteFileA", reinterpret_cast<std::uint64_t>(&hle_DeleteFileA)},
            {"MoveFileExW", reinterpret_cast<std::uint64_t>(&hle_MoveFileExW)},
            {"SetFileAttributesW", reinterpret_cast<std::uint64_t>(&hle_SetFileAttributesW)},
            {"GetDiskFreeSpaceExW", reinterpret_cast<std::uint64_t>(&hle_GetDiskFreeSpaceExW)},
        },
    });
}

} // namespace sre
