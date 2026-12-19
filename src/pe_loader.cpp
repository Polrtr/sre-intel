#include "sre/pe_loader.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <unordered_map>

namespace sre {
namespace {

constexpr std::uint16_t k_magic_mz = 0x5A4D;      // "MZ"
constexpr std::uint32_t k_magic_pe = 0x00004550; // "PE\0\0"
constexpr std::uint16_t k_magic_pe32_plus = 0x20B;
constexpr std::uint16_t k_image_file_machine_amd64 = 0x8664;

template <typename T>
T read_le(const std::uint8_t* p) {
    T v{};
    std::memcpy(&v, p, sizeof(T));
    return v;
}

// Convert an RVA to a file offset using the section table. Returns the size of
// the file (as a not-found sentinel) if the RVA does not fall inside any
// mapped section.
std::size_t rva_to_file_offset(const PeImage& img, std::uint64_t rva) {
    for (const auto& s : img.sections) {
        if (rva >= s.virtual_address &&
            rva < s.virtual_address + s.virtual_size) {
            return static_cast<std::size_t>(
                s.raw_address + (rva - s.virtual_address));
        }
    }
    return static_cast<std::size_t>(-1);
}

std::string read_c_string(const std::vector<std::uint8_t>& file,
                          std::size_t offset) {
    std::string out;
    while (offset < file.size() && file[offset] != 0) {
        out.push_back(static_cast<char>(file[offset++]));
    }
    return out;
}

} // namespace

const char* sre_hle_module_name = "sre-hle-stub";

// Minimal HLE stub table: synthetic addresses for imports the title may
// reference. These are NOT real function pointers into the title; they are
// placeholders so the Import Address Table can be "resolved" and the loader
// can report which imports are covered vs missing. Stub implementations are
// intentionally absent -- the title's code is not executed.
namespace {

std::uint64_t g_next_stub_address = 0x0001'0000ull;

std::uint64_t alloc_stub() {
    return g_next_stub_address++;
}

struct HleStub {
    const char* dll;
    const char* name;
};

const HleStub k_hle_stubs[] = {
    // kernel32.dll
    {"kernel32.dll", "GetProcAddress"},
    {"kernel32.dll", "LoadLibraryA"},
    {"kernel32.dll", "GetModuleHandleA"},
    {"kernel32.dll", "GetModuleHandleW"},
    {"kernel32.dll", "SetLastError"},
    {"kernel32.dll", "GetLastError"},
    {"kernel32.dll", "GetCurrentProcessId"},
    {"kernel32.dll", "GetCurrentThreadId"},
    {"kernel32.dll", "GetSystemInfo"},
    {"kernel32.dll", "GetVersion"},
    {"kernel32.dll", "CreateFileA"},
    {"kernel32.dll", "ReadFile"},
    {"kernel32.dll", "WriteFile"},
    {"kernel32.dll", "CloseHandle"},
    {"kernel32.dll", "GetFileSize"},
    {"kernel32.dll", "SetFilePointer"},
    {"kernel32.dll", "VirtualAlloc"},
    {"kernel32.dll", "VirtualFree"},
    {"kernel32.dll", "HeapAlloc"},
    {"kernel32.dll", "HeapFree"},
    {"kernel32.dll", "GetCommandLineA"},
    {"kernel32.dll", "ExitProcess"},
    // msvcrt.dll
    {"msvcrt.dll", "malloc"},
    {"msvcrt.dll", "free"},
    {"msvcrt.dll", "memcpy"},
    {"msvcrt.dll", "memset"},
    {"msvcrt.dll", "memcmp"},
    {"msvcrt.dll", "strlen"},
    {"msvcrt.dll", "strcmp"},
    {"msvcrt.dll", "strcpy"},
    {"msvcrt.dll", "sprintf"},
    {"msvcrt.dll", "vsprintf"},
    {"msvcrt.dll", "qsort"},
    {"msvcrt.dll", "printf"},
    {"msvcrt.dll", "fopen"},
    {"msvcrt.dll", "fclose"},
    {"msvcrt.dll", "fread"},
    {"msvcrt.dll", "fwrite"},
    {"msvcrt.dll", "fseek"},
    {"msvcrt.dll", "ftell"},
    // user32.dll
    {"user32.dll", "MessageBoxA"},
    {"user32.dll", "DefWindowProcA"},
    {"user32.dll", "RegisterClassA"},
    {"user32.dll", "CreateWindowExA"},
    {"user32.dll", "ShowWindow"},
    {"user32.dll", "UpdateWindow"},
    {"user32.dll", "GetMessageA"},
    {"user32.dll", "TranslateMessage"},
    {"user32.dll", "DispatchMessageA"},
    // dxgi.dll / d3d12 (addressed by the title's import table)
    {"dxgi.dll", "CreateDXGIFactory"},
    {"dxgi.dll", "CreateDXGIFactory1"},
    {"d3d12.dll", "D3D12CreateDevice"},
    {"d3d12.dll", "D3D12GetDebugInterface"},
};

} // namespace

bool resolve_import_stub(const std::string& dll,
                         const std::string& name,
                         std::uint64_t& out_address) {
    std::string dll_l = dll;
    std::transform(dll_l.begin(), dll_l.end(), dll_l.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const auto& stub : k_hle_stubs) {
        std::string s_dll = stub.dll;
        std::transform(s_dll.begin(), s_dll.end(), s_dll.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (s_dll == dll_l && stub.name == name) {
            out_address = alloc_stub();
            return true;
        }
    }
    return false;
}

Result load_pe_image(const std::string& path, PeImage& out) {
    out = PeImage{};

    std::ifstream file(path, std::ios::binary);
    if (!file) return Result::fail("cannot open PE file: " + path);

    std::vector<std::uint8_t> file_bytes((std::istreambuf_iterator<char>(file)),
                                         std::istreambuf_iterator<char>());
    if (file_bytes.size() < 64) return Result::fail("PE file too small");

    // MZ signature
    if (read_le<std::uint16_t>(file_bytes.data()) != k_magic_mz)
        return Result::fail("not a PE image: missing MZ signature");

    const std::uint32_t pe_off = read_le<std::uint32_t>(file_bytes.data() + 0x3C);
    if (pe_off + 24 > file_bytes.size())
        return Result::fail("PE header offset out of bounds");
    if (read_le<std::uint32_t>(file_bytes.data() + pe_off) != k_magic_pe)
        return Result::fail("not a PE image: missing PE signature");

    const std::uint8_t* coff = file_bytes.data() + pe_off + 4;
    out.machine = read_le<std::uint16_t>(coff);
    const std::uint16_t number_of_sections = read_le<std::uint16_t>(coff + 2);
    const std::uint16_t size_of_optional_header =
        read_le<std::uint16_t>(coff + 16);
    out.is_pe32_plus = false;

    if (out.machine != k_image_file_machine_amd64) {
        // Still loadable structurally, but flagged as non-AMD64.
    }

    const std::uint8_t* opt = coff + 20;
    const std::uint16_t magic = read_le<std::uint16_t>(opt);
    if (magic != k_magic_pe32_plus) {
        return Result::fail("only PE32+ (x86-64) images are supported");
    }
    out.is_pe32_plus = true;

    // AddressOfEntryPoint is at offset 16 in PE32+ optional header.
    const std::uint32_t address_of_entry_point = read_le<std::uint32_t>(opt + 16);
    // ImageBase is at offset 24 in PE32+ (8 bytes).
    const std::uint64_t image_base = read_le<std::uint64_t>(opt + 24);
    // SizeOfImage is at offset 56 in PE32+ (offset 60 is SizeOfHeaders).
    const std::uint32_t size_of_image = read_le<std::uint32_t>(opt + 56);
    // NumberOfRvaAndSizes at offset 92.
    const std::uint32_t number_of_rva_and_sizes = read_le<std::uint32_t>(opt + 92);

    out.entry_point = address_of_entry_point;
    out.image_base = image_base;
    out.size_of_image = size_of_image;
    out.valid = true;

    // Map sections into image_memory.
    const std::uint8_t* section_table = opt + size_of_optional_header;
    out.image_memory.assign(static_cast<std::size_t>(size_of_image), 0);

    for (std::uint16_t i = 0; i < number_of_sections; ++i) {
        const std::uint8_t* sh = section_table + static_cast<std::size_t>(i) * 40;
        PeSection s;
        char name_buf[9] = {0};
        std::memcpy(name_buf, sh, 8);
        // Trim at spaces/null.
        for (int j = 0; j < 8; ++j) {
            if (name_buf[j] == '\0' || name_buf[j] == ' ') {
                name_buf[j] = '\0';
                break;
            }
        }
        s.name = name_buf;
        s.virtual_size = read_le<std::uint32_t>(sh + 8);
        s.virtual_address = read_le<std::uint32_t>(sh + 12);
        s.raw_size = read_le<std::uint32_t>(sh + 16);
        s.raw_address = read_le<std::uint32_t>(sh + 20);

        if (s.raw_size > 0 && s.raw_address + s.raw_size <= file_bytes.size()) {
            const std::size_t dst =
                static_cast<std::size_t>(s.virtual_address);
            if (dst + s.raw_size <= out.image_memory.size()) {
                std::memcpy(out.image_memory.data() + dst,
                            file_bytes.data() + s.raw_address,
                            static_cast<std::size_t>(s.raw_size));
            }
        }
        out.sections.push_back(std::move(s));
    }

    // Import Directory: DataDirectory[1].
    if (number_of_rva_and_sizes > 1) {
        const std::uint8_t* dd = opt + 96 + static_cast<std::size_t>(1) * 8;
        const std::uint32_t import_rva = read_le<std::uint32_t>(dd);
        const std::uint32_t import_size = read_le<std::uint32_t>(dd + 4);
        (void)import_size; // the directory is walked until the null terminator

        if (import_rva != 0) {
            const std::size_t import_file_off =
                rva_to_file_offset(out, import_rva);
            if (import_file_off != static_cast<std::size_t>(-1)) {
                const std::uint8_t* id = file_bytes.data() + import_file_off;
                std::uint32_t idx = 0;
                while (true) {
                    const std::uint32_t characteristics =
                        read_le<std::uint32_t>(id + idx * 20);
                    const std::uint32_t name_rva =
                        read_le<std::uint32_t>(id + idx * 20 + 12);
                    const std::uint32_t first_thunk_rva =
                        read_le<std::uint32_t>(id + idx * 20 + 16);
                    if (characteristics == 0 && name_rva == 0 &&
                        first_thunk_rva == 0) {
                        break; // null terminator descriptor
                    }

                    std::string dll_name;
                    if (name_rva != 0) {
                        const std::size_t name_off =
                            rva_to_file_offset(out, name_rva);
                        if (name_off != static_cast<std::size_t>(-1))
                            dll_name = read_c_string(file_bytes, name_off);
                    }

                    // Walk the IAT / INT thunks.
                    std::size_t thunk_off =
                        rva_to_file_offset(out, first_thunk_rva);
                    if (thunk_off == static_cast<std::size_t>(-1)) {
                        // Cannot walk thunks; record the dll as missing.
                        out.imports.push_back(
                            ImportedFunction{dll_name, "", 0, false});
                        ++out.imported_missing;
                    } else {
                        const std::uint8_t* thunks =
                            file_bytes.data() + thunk_off;
                        std::uint32_t t = 0;
                        while (true) {
                            const std::uint64_t thunk =
                                read_le<std::uint64_t>(thunks + t * 8);
                            if (thunk == 0) break;
                            bool by_ordinal = (thunk & 0x8000'0000'0000'0000ull) != 0;
                            std::string func_name;
                            if (by_ordinal) {
                                func_name = "Ordinal#" +
                                    std::to_string(
                                        static_cast<std::uint32_t>(
                                            thunk & 0xFFFFull));
                            } else {
                                const std::uint32_t hint_name_rva =
                                    static_cast<std::uint32_t>(
                                        thunk & 0x0000'FFFF'FFFF'FFFFull);
                                const std::size_t hn_off =
                                    rva_to_file_offset(out, hint_name_rva);
                                if (hn_off != static_cast<std::size_t>(-1)) {
                                    // skip 2-byte hint
                                    func_name = read_c_string(file_bytes, hn_off + 2);
                                }
                            }
                            ImportedFunction imp{dll_name, func_name, 0, false};
                            if (resolve_import_stub(dll_name, func_name,
                                                    imp.address)) {
                                imp.resolved = true;
                                ++out.imported_resolved;
                            } else {
                                ++out.imported_missing;
                            }
                            out.imports.push_back(std::move(imp));
                            ++t;
                        }
                    }
                    ++idx;
                }
            }
        }
    }

    return Result::ok_result("PE image loaded into virtual memory");
}

} // namespace sre
