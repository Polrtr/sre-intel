#include "sre/larp_loader.hpp"
#include "sre/larp_hle.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <unordered_map>

namespace sre {
namespace {

// Lowercase a string for case-insensitive DLL comparison.
std::string to_lower_dll(const std::string& s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// HleRegistry
// ---------------------------------------------------------------------------

HleRegistry& HleRegistry::instance() {
    static HleRegistry reg;
    return reg;
}

bool HleRegistry::register_module(const HleModule& module) {
    // Check for duplicates: first registration wins.
    for (const auto& dll : module.dlls) {
        const std::string dll_l = to_lower_dll(dll);
        for (const auto& exp : module.exports) {
            // Search existing index for this dll+symbol.
            for (auto& [d, syms] : index_) {
                if (d == dll_l) {
                    for (const auto& [s, a] : syms) {
                        if (s == exp.name) {
                            return false; // duplicate
                        }
                    }
                }
            }
        }
    }

    // Register.
    for (const auto& dll : module.dlls) {
        const std::string dll_l = to_lower_dll(dll);
        bool found = false;
        for (auto& [d, syms] : index_) {
            if (d == dll_l) {
                for (const auto& exp : module.exports) {
                    syms.emplace_back(exp.name, exp.address);
                }
                found = true;
                break;
            }
        }
        if (!found) {
            std::vector<std::pair<std::string, std::uint64_t>> syms;
            for (const auto& exp : module.exports) {
                syms.emplace_back(exp.name, exp.address);
            }
            index_.emplace_back(dll_l, std::move(syms));
        }
    }

    modules_.push_back(module);
    return true;
}

std::uint64_t HleRegistry::lookup(const std::string& dll,
                                  const std::string& symbol) const {
    const std::string dll_l = to_lower_dll(dll);
    for (const auto& [d, syms] : index_) {
        if (d == dll_l) {
            for (const auto& [s, a] : syms) {
                if (s == symbol) {
                    return a;
                }
            }
        }
    }
    return 0;
}

std::uint64_t HleRegistry::lookup_by_name(const std::string& symbol) const {
    for (const auto& [d, syms] : index_) {
        (void)d;
        for (const auto& [s, a] : syms) {
            if (s == symbol) {
                return a;
            }
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// HleResolver
// ---------------------------------------------------------------------------

HleResolver::HleResolver(bool allow_host_pass_through)
    : allow_host_(allow_host_pass_through) {}

ImportResolution HleResolver::resolve(const std::string& dll,
                                      const std::string& symbol) const {
    // 1. HLE registry (our implementation of the console API). The title
    //    resolves many APIs by name alone, so an empty dll uses the
    //    name-only lookup; a descriptor may also name an API set
    //    (api-ms-win-*) that forwards to the same symbol.
    std::uint64_t addr = dll.empty()
        ? HleRegistry::instance().lookup_by_name(symbol)
        : HleRegistry::instance().lookup(dll, symbol);
    if (addr == 0) {
        addr = HleRegistry::instance().lookup_by_name(symbol);
    }
    if (addr != 0) {
        return ImportResolution::make_found(addr, ImportProvenance::Hle);
    }

    // 2. Host pass-through (Windows API sets the console shares with PC).
    if (allow_host_) {
        const std::uint64_t host_addr = resolve_host(dll, symbol);
        if (host_addr != 0) {
            return ImportResolution::make_found(host_addr, ImportProvenance::Host);
        }
    }

    // 3. Missing.
    return ImportResolution::make_missing();
}

std::uint64_t HleResolver::resolve_host(const std::string& dll,
                                        const std::string& symbol) const {
    // API sets the console shares with PC, tried in order. When the caller
    // knows no DLL (name-only resolution), every module is tried.
    static const std::vector<std::string> k_host_dlls = {
        "kernel32.dll", "msvcrt.dll", "ucrtbase.dll", "user32.dll",
        "advapi32.dll", "shell32.dll", "ole32.dll", "combase.dll",
        "sechost.dll", "bcryptprimitives.dll", "bcrypt.dll", "imm32.dll",
        "version.dll", "ws2_32.dll", "winhttp.dll", "mfplat.dll",
        "mfreadwrite.dll", "dxgi.dll", "d3d12.dll", "vcruntime140.dll",
        "msvcp140.dll", "gameinput.dll",
    };

#ifdef _WIN32
    const std::string dll_l = to_lower_dll(dll);
    // IMAGE_ORDINAL_FLAG64 entries ("Ordinal#N") resolve by ordinal, exactly
    // as the Windows loader does for ordinal imports.
    const bool by_ordinal = symbol.rfind("Ordinal#", 0) == 0;
    WORD ordinal = 0;
    const char* ordinal_alias = nullptr;
    if (by_ordinal) {
        try {
            ordinal = static_cast<WORD>(std::stoul(symbol.substr(8)));
        } catch (...) {
            return 0;
        }
        // The console GameInput.dll exports GameInputCreate as ordinal 1
        // (its only export); the host's GameInput.dll exports it by name
        // (ordinal 0, which GetProcAddress does not accept). Calling the
        // host's ordinal 1 (DllCanUnloadNow) as GameInputCreate is wrong.
        if (dll_l == "gameinput.dll" && ordinal == 1) {
            ordinal_alias = "GameInputCreate";
        }
    }
    for (int pass = 0; pass < 2; ++pass) {
        // An ordinal only means something in its own DLL: never search the
        // other host DLLs (their ordinal N is an unrelated function).
        if (by_ordinal && pass == 1) break;
        for (const auto& hd : k_host_dlls) {
            if (pass == 0) {
                if (dll.empty() || hd != dll_l) continue;
            } else if (!dll.empty() && hd == dll_l) {
                continue; // already tried in the first pass
            }
            HMODULE hmod = GetModuleHandleA(hd.c_str());
            if (!hmod) hmod = LoadLibraryA(hd.c_str());
            if (!hmod) continue;
            FARPROC proc = ordinal_alias
                ? GetProcAddress(hmod, ordinal_alias)
                : by_ordinal
                      ? GetProcAddress(hmod, MAKEINTRESOURCEA(ordinal))
                      : GetProcAddress(hmod, symbol.c_str());
            if (proc) {
                return reinterpret_cast<std::uint64_t>(proc);
            }
        }
    }
#else
    (void)dll; (void)symbol;
#endif
    return 0;
}

// ---------------------------------------------------------------------------
// PE preparation
// ---------------------------------------------------------------------------

namespace {

constexpr std::uint16_t k_magic_mz = 0x5A4D;
constexpr std::uint32_t k_magic_pe = 0x00004550;
constexpr std::uint16_t k_magic_pe32_plus = 0x20B;
constexpr std::uint16_t k_machine_amd64 = 0x8664;

// PE file header offsets (relative to COFF header start).
constexpr std::size_t coff_machine = 0;
constexpr std::size_t coff_number_of_sections = 2;
constexpr std::size_t coff_size_of_optional_header = 16;
constexpr std::size_t coff_characteristics = 18;

// PE optional header offsets (PE32+).
constexpr std::size_t opt_magic = 0;
constexpr std::size_t opt_address_of_entry_point = 16;
constexpr std::size_t opt_image_base = 24;
constexpr std::size_t opt_size_of_image = 56;
constexpr std::size_t opt_dll_characteristics = 94;

// Data directory offsets (relative to optional header start).
constexpr std::size_t opt_number_of_rva_and_sizes = 92;
constexpr std::size_t data_dir_start = 96;
constexpr std::size_t data_dir_entry_size = 8;
constexpr std::size_t dir_import = 1;
constexpr std::size_t dir_bound_import = 12;

// Section header size.
constexpr std::size_t section_header_size = 40;

// File header characteristics flags.
constexpr std::uint16_t file_dll = 0x2000;

// DLL characteristics flags.
constexpr std::uint16_t dll_force_integrity = 0x0080;

template <typename T>
T read_le(const std::uint8_t* p) {
    T v{};
    std::memcpy(&v, p, sizeof(T));
    return v;
}

void write_u16(std::uint8_t* p, std::uint16_t v) {
    std::memcpy(p, &v, 2);
}
void write_u32(std::uint8_t* p, std::uint32_t v) {
    std::memcpy(p, &v, 4);
}
void write_u64(std::uint8_t* p, std::uint64_t v) {
    std::memcpy(p, &v, 8);
}

std::uint32_t rva_to_file_offset(const PeImage& img, std::uint32_t rva) {
    for (const auto& s : img.sections) {
        if (rva >= s.virtual_address &&
            rva < s.virtual_address + s.virtual_size) {
            return s.raw_address + (rva - s.virtual_address);
        }
    }
    return 0xFFFFFFFFu;
}

} // namespace

std::vector<ImportDescriptor> find_import_descriptors(const PeImage& image) {
    std::vector<ImportDescriptor> out;
    if (!image.valid || image.image_memory.empty()) return out;

    const auto mapped = [&image](std::uint64_t rva, std::size_t len) {
        if (rva + len > image.image_memory.size()) return false;
        for (const PeSection& s : image.sections) {
            if (rva >= s.virtual_address &&
                rva + len <= s.virtual_address + s.virtual_size) {
                return true;
            }
        }
        return false;
    };
    const auto ascii_at = [&image](std::uint32_t rva, std::size_t max_len,
                                  std::string& out) {
        out.clear();
        for (std::size_t i = 0; i < max_len; ++i) {
            const std::size_t at = static_cast<std::size_t>(rva) + i;
            if (at >= image.image_memory.size()) return false;
            const char c = static_cast<char>(image.image_memory[at]);
            if (c == '\0') return !out.empty();
            if (c < 32 || c > 126) return false;
            out.push_back(c);
        }
        return !out.empty();
    };
    const auto dll_name = [&ascii_at](std::uint32_t rva, std::string& out) {
        if (!ascii_at(rva, 260, out) || out.size() < 4) return false;
        std::string lower = out;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return lower.compare(lower.size() - 4, 4, ".dll") == 0;
    };
    const auto in_data = [&image](std::uint64_t rva) {
        for (const PeSection& s : image.sections) {
            if ((s.name == ".rdata" || s.name == ".data") &&
                rva >= s.virtual_address &&
                rva < s.virtual_address + s.virtual_size) {
                return true;
            }
        }
        return false;
    };
    // A thunk is plausible when it is an ordinal reference or points at a
    // hint/name entry with a printable symbol name.
    const auto plausible_thunk = [&image, &mapped](std::uint64_t v) {
        if (v == 0) return false;
        if ((v >> 63) != 0) {
            // IMAGE_ORDINAL_FLAG64 | ordinal: ordinal 0 is not a valid import.
            return (v & 0xFFFF) != 0;
        }
        const std::uint32_t name_rva = static_cast<std::uint32_t>(v);
        if (!mapped(name_rva, 3)) return false;
        const char* p =
            reinterpret_cast<const char*>(image.image_memory.data() + name_rva);
        for (std::size_t i = 2; i < 130 && name_rva + i < image.image_memory.size();
             ++i) {
            const char c = p[i];
            if (c == '\0') return i > 2;
            if (c < 32 || c > 126) return false;
        }
        return false;
    };

    constexpr std::size_t k_descriptor = 20;
    constexpr std::size_t k_max_descriptors = 4096;
    for (const PeSection& s : image.sections) {
        if (s.name != ".rdata") continue;
        const std::uint64_t begin = s.virtual_address;
        const std::uint64_t end = std::min<std::uint64_t>(
            s.virtual_address + s.virtual_size, image.image_memory.size());
        for (std::uint64_t at = begin; at + k_descriptor <= end; at += 4) {
            const std::uint8_t* p = image.image_memory.data() + at;
            const std::uint32_t oft = read_le<std::uint32_t>(p);
            const std::uint32_t timestamp = read_le<std::uint32_t>(p + 4);
            const std::uint32_t forwarder = read_le<std::uint32_t>(p + 8);
            const std::uint32_t name_rva = read_le<std::uint32_t>(p + 12);
            const std::uint32_t ft = read_le<std::uint32_t>(p + 16);
            if (timestamp != 0 || forwarder != 0) continue;
            std::string dll;
            if (!dll_name(name_rva, dll)) continue;
            // Thunk lists live in read-only/writable data, never in code.
            if (ft == 0 || !in_data(ft)) continue;
            if (oft != 0 && !in_data(oft)) continue;
            const std::uint32_t int_base = oft != 0 ? oft : ft;
            bool list_ok = true;
            for (int k = 0; k < 2 && list_ok; ++k) {
                const std::uint64_t e_at =
                    static_cast<std::uint64_t>(int_base) +
                    static_cast<std::uint64_t>(k) * 8;
                if (e_at + 8 > image.image_memory.size()) {
                    list_ok = false;
                    break;
                }
                const std::uint64_t e =
                    read_le<std::uint64_t>(image.image_memory.data() + e_at);
                if (k == 0) {
                    list_ok = plausible_thunk(e);
                } else if (e != 0) {
                    list_ok = plausible_thunk(e);
                }
            }
            if (!list_ok) continue;

            // Skip the whole record even when it is a duplicate, so the scan
            // does not re-read it at every 4-byte offset.
            at += k_descriptor - 4; // the loop's +=4 lands after the record
            const bool duplicate =
                std::any_of(out.begin(), out.end(),
                            [oft, ft](const ImportDescriptor& e) {
                                return e.original_thunk_rva == oft &&
                                       e.first_thunk_rva == ft;
                            });
            if (duplicate) continue;

            ImportDescriptor d;
            d.dll = dll;
            d.original_thunk_rva = oft;
            d.first_thunk_rva = ft;
            out.push_back(std::move(d));
            if (out.size() >= k_max_descriptors) return out;
        }
    }
    return out;
}

Result prepare_pe_image(const std::vector<std::uint8_t>& original,
                        PreparedPeImage& out) {
    out = PreparedPeImage{};

    if (original.size() < 64) {
        return Result::fail("PE file too small");
    }
    if (read_le<std::uint16_t>(original.data()) != k_magic_mz) {
        return Result::fail("not a PE image: missing MZ signature");
    }

    const std::uint32_t pe_off = read_le<std::uint32_t>(original.data() + 0x3C);
    if (pe_off + 24 > original.size()) {
        return Result::fail("PE header offset out of bounds");
    }
    if (read_le<std::uint32_t>(original.data() + pe_off) != k_magic_pe) {
        return Result::fail("not a PE image: missing PE signature");
    }

    const std::uint8_t* coff = original.data() + pe_off + 4;
    const std::uint16_t machine = read_le<std::uint16_t>(coff + coff_machine);
    if (machine != k_machine_amd64) {
        return Result::fail("only PE32+ (x86-64) images are supported");
    }
    const std::uint16_t number_of_sections =
        read_le<std::uint16_t>(coff + coff_number_of_sections);
    const std::uint16_t size_of_optional_header =
        read_le<std::uint16_t>(coff + coff_size_of_optional_header);

    const std::uint8_t* opt = coff + 20;
    const std::uint16_t magic = read_le<std::uint16_t>(opt + opt_magic);
    if (magic != k_magic_pe32_plus) {
        return Result::fail("only PE32+ (x86-64) images are supported");
    }

    const std::uint32_t address_of_entry_point =
        read_le<std::uint32_t>(opt + opt_address_of_entry_point);
    const std::uint64_t image_base = read_le<std::uint64_t>(opt + opt_image_base);
    const std::uint32_t size_of_image = read_le<std::uint32_t>(opt + opt_size_of_image);
    const std::uint32_t number_of_rva_and_sizes =
        read_le<std::uint32_t>(opt + opt_number_of_rva_and_sizes);

    // Parse the original image info (imports, sections, TLS, etc.).
    PeImage info;
    info.valid = true;
    info.is_pe32_plus = true;
    info.machine = machine;
    info.entry_point = address_of_entry_point;
    info.image_base = image_base;
    info.size_of_image = size_of_image;

    // Sections.
    const std::uint8_t* section_table = opt + size_of_optional_header;
    info.image_memory.assign(static_cast<std::size_t>(size_of_image), 0);

    for (std::uint16_t i = 0; i < number_of_sections; ++i) {
        const std::uint8_t* sh = section_table +
                               static_cast<std::size_t>(i) * section_header_size;
        PeSection s;
        char name_buf[9] = {0};
        std::memcpy(name_buf, sh, 8);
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

        if (s.raw_size > 0 &&
            s.raw_address + s.raw_size <= original.size()) {
            const std::size_t dst = static_cast<std::size_t>(s.virtual_address);
            if (dst + s.raw_size <= info.image_memory.size()) {
                std::memcpy(info.image_memory.data() + dst,
                            original.data() + s.raw_address,
                            static_cast<std::size_t>(s.raw_size));
            }
        }
        info.sections.push_back(std::move(s));
    }

    // Import directory: DataDirectory[1].
    if (number_of_rva_and_sizes > 1) {
        const std::uint8_t* dd = opt + data_dir_start +
                                 static_cast<std::size_t>(dir_import) *
                                     data_dir_entry_size;
        const std::uint32_t import_rva = read_le<std::uint32_t>(dd);
        if (import_rva != 0) {
            const std::size_t import_file_off = rva_to_file_offset(info, import_rva);
            if (import_file_off != 0xFFFFFFFFu) {
                const std::uint8_t* id = original.data() + import_file_off;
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
                        break;
                    }

                    std::string dll_name;
                    if (name_rva != 0) {
                        const std::size_t name_off =
                            rva_to_file_offset(info, name_rva);
                        if (name_off != 0xFFFFFFFFu) {
                            dll_name.assign(
                                reinterpret_cast<const char*>(
                                    original.data() + name_off));
                            // Truncate at NUL.
                            auto nul = dll_name.find('\0');
                            if (nul != std::string::npos) {
                                dll_name.resize(nul);
                            }
                        }
                    }

                    // Walk thunks.
                    std::size_t thunk_off = rva_to_file_offset(info, first_thunk_rva);
                    if (thunk_off != 0xFFFFFFFFu) {
                        const std::uint8_t* thunks =
                            original.data() + thunk_off;
                        std::uint32_t t = 0;
                        while (true) {
                            const std::uint64_t thunk =
                                read_le<std::uint64_t>(thunks + t * 8);
                            if (thunk == 0) break;
                            bool by_ordinal =
                                (thunk & 0x8000'0000'0000'0000ull) != 0;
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
                                    rva_to_file_offset(info, hint_name_rva);
                                if (hn_off != 0xFFFFFFFFu) {
                                    func_name.assign(
                                        reinterpret_cast<const char*>(
                                            original.data() + hn_off + 2));
                                    auto nul = func_name.find('\0');
                                    if (nul != std::string::npos) {
                                        func_name.resize(nul);
                                    }
                                }
                            }
                            info.imports.push_back(
                                ImportedFunction{dll_name, func_name, 0, false});
                            ++t;
                        }
                    }
                    ++idx;
                }
            }
        }
    }

    // The import directory is not referenced from the optional header, but
    // the descriptor array is still present in .rdata. Parse it: it names the
    // DLL of every thunk list and distinguishes named imports from imports by
    // ordinal (IMAGE_ORDINAL_FLAG64 | ordinal, e.g. ws2_32 ordinal 0x73).
    info.import_descriptors = find_import_descriptors(info);
    for (const ImportDescriptor& d : info.import_descriptors) {
        const std::uint32_t int_rva =
            d.original_thunk_rva != 0 ? d.original_thunk_rva
                                      : d.first_thunk_rva;
        for (std::uint32_t i = 0; i < 0x10000; ++i) {
            const std::uint64_t at =
                static_cast<std::uint64_t>(int_rva) + i * 8ull;
            if (at + 8 > info.image_memory.size()) break;
            const std::uint64_t v =
                read_le<std::uint64_t>(info.image_memory.data() + at);
            if (v == 0) break;
            std::string fn;
            if ((v >> 63) != 0) {
                fn = "Ordinal#" +
                     std::to_string(static_cast<unsigned>(v & 0xFFFF));
            } else {
                const std::uint32_t name_rva = static_cast<std::uint32_t>(v);
                if (name_rva + 2 < info.image_memory.size()) {
                    const char* q = reinterpret_cast<const char*>(
                        info.image_memory.data() + name_rva + 2);
                    for (std::size_t k = 0;
                         k < 512 && name_rva + 2 + k < info.image_memory.size();
                         ++k) {
                        const char c = q[k];
                        if (c == '\0') break;
                        if (c < 32 || c > 126) {
                            fn.clear();
                            break;
                        }
                        fn.push_back(c);
                    }
                }
                if (fn.empty()) {
                    // No separate INT: the list is the IAT itself, so an
                    // entry that is not a name RVA is already bound.
                    if (d.original_thunk_rva == 0) break;
                    continue;
                }
            }
            info.imports.push_back(ImportedFunction{d.dll, fn, 0, false});
        }
    }

    // If no import directory was parsed (NumberOfRvaAndSizes==0), scan the
    // .rdata section for DLL name strings as a fallback.  The game under
    // test has 57 such strings (kernel32, xmem, d3d12_xs, GameInput, amd_fidelityfx,
    // api-ms-win-crt-*, etc.) but no standard Import Directory.
    if (info.imports.empty()) {
        for (const auto& sec : info.sections) {
            if (sec.name == ".rdata" && sec.virtual_size > 0) {
                const std::uint8_t* rdata =
                    info.image_memory.data() + sec.virtual_address;
                const std::uint8_t* rdata_end = rdata + sec.virtual_size;
                // Scan for null-terminated ASCII strings.
                const std::uint8_t* p = rdata;
                while (p + 1 <= rdata_end) {
                    if (*p == '\0') {
                        // Found a null byte; extract the string before it.
                        const std::uint8_t* q = p - 1;
                        while (q >= rdata && q[-1] == '\0') { --q; }
                        std::string candidate;
                        const std::uint8_t* s = q;
                        while (s < p && *s >= 32 && *s < 127) {
                            candidate += static_cast<char>(*s);
                            ++s;
                        }
                        if (candidate.size() >= 3) {
                            // Heuristic: if the candidate looks like a DLL name
                            // (contains '.', or is a known short name), record it.
                            if (candidate.find('.') != std::string::npos ||
                                candidate == "kernel32" ||
                                candidate == "xmem" ||
                                candidate == "d3d12_xs" ||
                                candidate == "GameInput" ||
                                candidate == "api-ms-win-crt") {
                                // Avoid duplicates.
                                bool found = false;
                                for (const auto& existing : info.imports) {
                                    if (existing.dll == candidate) {
                                        found = true;
                                        break;
                                    }
                                }
                                if (!found) {
                                    info.imports.push_back(
                                        ImportedFunction{candidate, {}, 0, false});
                                }
                            }
                        }
                        // Advance p past the null byte to continue scanning.
                        ++p;
                        continue;
                    }
                    ++p;
                }
            }
        }
    }

// Build the patched copy.
    std::vector<std::uint8_t> bytes = original;

    // Byte offsets within the image (original and patched copy have identical
    // layout).
    const std::ptrdiff_t coff_offset = coff - original.data();
    const std::ptrdiff_t opt_offset = opt - original.data();

    // Mark as DLL, clear entry point.
    write_u16(bytes.data() + coff_offset + coff_characteristics,
              read_le<std::uint16_t>(coff + coff_characteristics) | file_dll);
    write_u32(bytes.data() + opt_offset + opt_address_of_entry_point, 0);

    // Clear checksum (PE32+ offset 0x40 from optional header start).
    write_u32(bytes.data() + opt_offset + 0x40, 0);

    // Clear FORCE_INTEGRITY in DLL characteristics.
    const std::uint16_t dll_char =
        read_le<std::uint16_t>(opt + opt_dll_characteristics);
    write_u16(bytes.data() + opt_offset + opt_dll_characteristics,
              dll_char & ~dll_force_integrity);

    // Import directory: point to empty terminator, clear bound-import dir.
    if (number_of_rva_and_sizes > 1) {
        const std::size_t dd_imp_offset =
            data_dir_start + static_cast<std::size_t>(dir_import) *
                                 data_dir_entry_size;
        const std::uint32_t import_rva =
            read_le<std::uint32_t>(opt + dd_imp_offset);
        if (import_rva != 0) {
            const std::uint32_t terminator_rva =
                import_rva +
                static_cast<std::uint32_t>(info.imports.size() * 20);
            write_u32(bytes.data() + pe_off + 4 + 20 +
                      static_cast<std::size_t>(dir_import) * data_dir_entry_size,
                      terminator_rva);
            // Size of import directory = count * 20.
            write_u32(bytes.data() + pe_off + 4 + 20 +
                          static_cast<std::size_t>(dir_import) *
                              data_dir_entry_size +
                      4,
                      static_cast<std::uint32_t>(info.imports.size() * 20));
        }

        // Clear bound import directory (DataDirectory[12]).
        const std::size_t dd_bound_offset =
            data_dir_start + static_cast<std::size_t>(dir_bound_import) *
                                 data_dir_entry_size;
        write_u32(bytes.data() + pe_off + 4 + 20 + dd_bound_offset, 0);
        write_u32(bytes.data() + pe_off + 4 + 20 + dd_bound_offset + 4, 0);
    }

    // Clear TLS callback pointer.
    // TLS is DataDirectory[9].
    if (number_of_rva_and_sizes > 9) {
        const std::size_t dd_tls_offset =
            data_dir_start + static_cast<std::size_t>(9) * data_dir_entry_size;
        const std::uint32_t tls_rva =
            read_le<std::uint32_t>(opt + dd_tls_offset);
        if (tls_rva != 0) {
            const std::size_t tls_off = rva_to_file_offset(info, tls_rva);
            if (tls_off != 0xFFFFFFFFu) {
                // AddressOfCallBacks is at offset 8 in IMAGE_TLS_DIRECTORY64.
                write_u64(bytes.data() + tls_off + 8, 0);
            }
        }
    }

    // BLAKE3-ish hash (simple FNV for now, since we don't have blake3 in C++).
    // Use a deterministic hash of the original bytes.
    std::uint64_t hash = 14695981039346656037ull; // FNV offset basis
    for (std::uint8_t b : original) {
        hash ^= b;
        hash *= 1099511628211ull; // FNV prime
    }
    char hash_buf[17];
    for (int i = 0; i < 8; ++i) {
        const unsigned nibble = static_cast<unsigned>(
            (hash >> (i * 8)) & 0xFF);
        hash_buf[i * 2] = "0123456789abcdef"[nibble >> 4];
        hash_buf[i * 2 + 1] = "0123456789abcdef"[nibble & 0x0F];
    }
    hash_buf[16] = '\0';
    out.original_hash = hash_buf;

    out.valid = true;
    out.file_name = "larp-image-" + out.original_hash + ".dll";
    out.bytes = std::move(bytes);

    // Apply DIR64 base relocations from the .reloc section into image_memory.
    // The game's PE has NumberOfRvaAndSizes=0, so the relocation directory is
    // not referenced from DataDirectory; we must scan the .reloc section
    // directly.
    out.relocations_applied = apply_dir64_relocations(info, 0);

    // Validate TLS directory format before reporting callbacks.
    out.info.tls_has_callbacks = validate_tls_directory(info);

    out.info = std::move(info);

    return Result::ok_result("PE image prepared for non-executing load");
}

// ---------------------------------------------------------------------------
// DIR64 base relocation application
// ---------------------------------------------------------------------------

namespace {

constexpr std::uint8_t k_reloc_dir64 = 10; // IMAGE_REL_BASED_DIR64

} // namespace

std::uint64_t apply_dir64_relocations(PeImage& image, std::int64_t delta) {
    std::uint64_t applied = 0;

    // Find the .reloc section.
    std::size_t reloc_section_index = static_cast<std::size_t>(-1);
    for (std::size_t i = 0; i < image.sections.size(); ++i) {
        if (image.sections[i].name == ".reloc") {
            reloc_section_index = i;
            break;
        }
    }
    if (reloc_section_index == static_cast<std::size_t>(-1)) {
        return 0; // No relocation section; nothing to apply.
    }

    const PeSection& reloc_sec = image.sections[reloc_section_index];
    if (reloc_sec.virtual_size == 0 ||
        reloc_sec.virtual_address + reloc_sec.virtual_size >
            image.image_memory.size()) {
        return 0; // Invalid section bounds.
    }

    const std::uint8_t* reloc_data =
        image.image_memory.data() + reloc_sec.virtual_address;

    std::size_t offset = 0;
    while (offset + 8 <= reloc_sec.virtual_size) {
        const std::uint32_t page_rva =
            read_le<std::uint32_t>(reloc_data + offset);
        const std::uint32_t block_size =
            read_le<std::uint32_t>(reloc_data + offset + 4);

        // Null block terminates the relocation directory.
        if (page_rva == 0 && block_size == 0) {
            break;
        }

        // Validate block size.
        if (block_size < 8 || offset + block_size > reloc_sec.virtual_size) {
            break; // Malformed block; stop processing.
        }

        const std::uint32_t entry_count = (block_size - 8) / 2;
        const std::uint16_t* entries =
            reinterpret_cast<const std::uint16_t*>(reloc_data + offset + 8);

        for (std::uint32_t e = 0; e < entry_count; ++e) {
            const std::uint16_t entry = entries[e];
            const std::uint8_t type = static_cast<std::uint8_t>(entry >> 12);
            const std::uint16_t offset_within_page =
                static_cast<std::uint16_t>(entry & 0xFFF);

            if (type != k_reloc_dir64) {
                continue; // Only process DIR64 entries.
            }

            // Target RVA = page_rva + offset_within_page.
            const std::uint32_t target_rva = page_rva + offset_within_page;

            // image_memory is indexed by VA, so target_offset == target_rva.
            // Validate bounds.
            if (target_rva + 8 > image.image_memory.size()) {
                continue; // Target RVA out of bounds; skip.
            }

            // Read the current 8-byte value, add the load delta, write back.
            // (delta = actual base - preferred base; 0 at the preferred base.)
            if (delta != 0) {
                std::uint64_t current_value =
                    read_le<std::uint64_t>(image.image_memory.data() +
                                           target_rva);
                current_value = static_cast<std::uint64_t>(
                    static_cast<std::int64_t>(current_value) + delta);
                write_u64(image.image_memory.data() + target_rva,
                          current_value);
            }

            ++applied;
        }

        offset += block_size;
    }

    return applied;
}

// ---------------------------------------------------------------------------
// TLS directory validation
// ---------------------------------------------------------------------------

bool validate_tls_directory(const PeImage& image) {
    // TLS is DataDirectory[9].
    if (image.size_of_image == 0) {
        return false;
    }

    // We cannot rely on DataDirectory (NumberOfRvaAndSizes may be 0).
    // Instead, check if the .tls section exists and contains a valid
    // IMAGE_TLS_DIRECTORY64 structure.
    bool found_tls_section = false;
    std::size_t tls_section_index = static_cast<std::size_t>(-1);
    for (std::size_t i = 0; i < image.sections.size(); ++i) {
        if (image.sections[i].name == ".tls") {
            found_tls_section = true;
            tls_section_index = i;
            break;
        }
    }
    if (!found_tls_section) {
        return false;
    }

    const PeSection& tls_sec = image.sections[tls_section_index];
    if (tls_sec.raw_size < 56) {
        return false; // Too small for IMAGE_TLS_DIRECTORY64.
    }

    const std::uint8_t* tls_data =
        image.image_memory.data() + tls_sec.raw_address;

    // IMAGE_TLS_DIRECTORY64 layout:
    //   0: StartAddressOfRawData (8)
    //   8: EndAddressOfRawData (8)
    //   16: AddressOfIndex (8)
    //   24: AddressOfCallBacks (8)
    //   32: SizeOfZeroFill (4)
    //   36: Characteristics (4)
    const std::uint64_t start_address =
        read_le<std::uint64_t>(tls_data);
    const std::uint64_t end_address =
        read_le<std::uint64_t>(tls_data + 8);
    const std::uint64_t address_of_index =
        read_le<std::uint64_t>(tls_data + 16);
    (void)address_of_index; // unused: only checking callbacks below
    const std::uint64_t address_of_callbacks =
        read_le<std::uint64_t>(tls_data + 24);

    // Valid TLS directory must have non-zero StartAddressOfRawData and
    // EndAddressOfRawData > StartAddressOfRawData.
    if (start_address == 0 || end_address == 0 ||
        end_address <= start_address) {
        return false;
    }

    // If AddressOfCallBacks is non-zero, validate that it points into the
    // TLS section's raw data range.
    if (address_of_callbacks != 0) {
        const std::uint64_t callback_rva =
            address_of_callbacks - image.image_base;
        if (callback_rva < tls_sec.virtual_address ||
            callback_rva >= tls_sec.virtual_address + tls_sec.virtual_size) {
            return false; // Callbacks point outside TLS section.
        }
        return true; // Has valid callbacks.
    }

    // No callbacks but directory is structurally valid.
    return true;
}

// ---------------------------------------------------------------------------
// IAT binding
// ---------------------------------------------------------------------------

namespace {

// Whether `rva` lies inside a section and maps to readable image bytes.
bool rva_mapped(const PeImage& image, std::uint32_t rva) {
    for (const auto& s : image.sections) {
        if (rva >= s.virtual_address && rva < s.virtual_address + s.virtual_size) {
            return static_cast<std::size_t>(rva) < image.image_memory.size();
        }
    }
    return false;
}

// A NUL-terminated printable string at `rva`, bounded to `max_len`.
std::string string_at(const PeImage& image, std::uint32_t rva,
                      std::size_t max_len = 128) {
    std::string out;
    if (!rva_mapped(image, rva)) return out;
    for (std::size_t i = 0; i < max_len; ++i) {
        const std::size_t at = static_cast<std::size_t>(rva) + i;
        if (at >= image.image_memory.size()) return {};
        const char c = static_cast<char>(image.image_memory[at]);
        if (c == '\0') return out;
        const unsigned char uc = static_cast<unsigned char>(c);
        if (uc < 32 || uc >= 127) return {};
        out.push_back(c);
    }
    return {};
}

// Whether the 32-bit RVA value looks like a symbol-name reference. The
// targets are IMAGE_IMPORT_BY_NAME entries: a 2-byte hint followed by the
// NUL-terminated name, so the name may start at rva or rva+2.
bool is_name_rva(const PeImage& image, std::uint32_t rva) {
    if (!rva_mapped(image, rva)) return false;
    if (string_at(image, rva).size() >= 3) return true;
    if (rva + 2 < image.image_memory.size() &&
        string_at(image, rva + 2).size() >= 3) return true;
    return false;
}

// The symbol name for a name RVA, stripping the 2-byte hint when present.
std::string symbol_name_at(const PeImage& image, std::uint32_t rva) {
    std::string s = string_at(image, rva);
    if (s.size() >= 3) return s;
    return string_at(image, rva + 2);
}

} // namespace

Result bind_iat(PeImage& image, const ImportResolver& resolver,
                IatBindResult& out) {
    out = IatBindResult{};
    if (!image.valid || image.image_memory.empty()) {
        return Result::fail("bind_iat: image not loaded");
    }

    // Optional diagnostic: every binding with its DLL, slot and result.
    FILE* blog = std::getenv("SRE_BINDINGS_LOG") ? std::fopen("sre-bindings.log", "a") : nullptr;
    const auto log_binding = [blog](const std::string& dll,
                                    const IatBinding& b) {
        if (!blog) return;
        std::fprintf(blog, "%s!%s slot=0x%x -> %s 0x%llx (orig 0x%llx)\n",
                     dll.empty() ? "?" : dll.c_str(), b.name.c_str(),
                     b.slot_rva, b.resolved ? "resolved" : "UNRESOLVED",
                     static_cast<unsigned long long>(b.address),
                     static_cast<unsigned long long>(b.original_value));
        std::fflush(blog);
    };

    // Authoritative pass: the PE import descriptor array found in .rdata. It
    // gives the DLL of every thunk list and resolves ordinal imports, which
    // carry no symbol name (IMAGE_ORDINAL_FLAG64 | ordinal).
    std::vector<std::uint32_t> descriptor_slots;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> descriptor_pairs;
    for (const ImportDescriptor& d : image.import_descriptors) {
        const std::pair<std::uint32_t, std::uint32_t> pair{
            d.original_thunk_rva, d.first_thunk_rva};
        if (std::find(descriptor_pairs.begin(), descriptor_pairs.end(), pair) !=
            descriptor_pairs.end()) {
            continue; // duplicate descriptor: these slots are already bound
        }
        descriptor_pairs.push_back(pair);
        const std::uint32_t int_rva =
            d.original_thunk_rva != 0 ? d.original_thunk_rva
                                      : d.first_thunk_rva;
        for (std::uint32_t i = 0; i < 0x10000; ++i) {
            const std::uint64_t int_at =
                static_cast<std::uint64_t>(int_rva) + i * 8ull;
            const std::uint64_t iat_at =
                static_cast<std::uint64_t>(d.first_thunk_rva) + i * 8ull;
            // Both arrays must be readable image bytes inside a mapped
            // section: a descriptor is untrusted input.
            if (int_at + 8 > image.image_memory.size() ||
                iat_at + 8 > image.image_memory.size() ||
                int_at > 0xFFFFFFFFull || iat_at > 0xFFFFFFFFull ||
                !rva_mapped(image, static_cast<std::uint32_t>(int_at)) ||
                !rva_mapped(image, static_cast<std::uint32_t>(iat_at))) {
                break;
            }
            const std::uint64_t v =
                read_le<std::uint64_t>(image.image_memory.data() + int_at);
            if (v == 0) break;
            std::string name;
            std::uint32_t name_rva = 0;
            if ((v >> 63) != 0) {
                const unsigned ordinal = static_cast<unsigned>(v & 0xFFFF);
                if (ordinal == 0) break; // not a valid import ordinal
                name = "Ordinal#" + std::to_string(ordinal);
            } else {
                name_rva = static_cast<std::uint32_t>(v);
                name = symbol_name_at(image, name_rva);
                if (name.empty()) {
                    if (d.original_thunk_rva == 0) break; // already bound
                    continue;
                }
            }

            const ImportResolution res = resolver.resolve(d.dll, name);
            IatBinding binding;
            binding.slot_rva = static_cast<std::uint32_t>(iat_at);
            binding.name_rva = name_rva;
            binding.name = name;
            binding.original_value =
                read_le<std::uint64_t>(image.image_memory.data() + iat_at);
            binding.resolved = static_cast<bool>(res);
            binding.provenance = res.provenance;
            binding.address = res.address;

            ++out.slots_scanned;
            if (res) {
                if (res.provenance == ImportProvenance::Hle) ++out.resolved_hle;
                else if (res.provenance == ImportProvenance::Host) ++out.resolved_host;
                write_u64(image.image_memory.data() + iat_at, res.address);
            } else {
                ++out.unresolved;
                const std::uint64_t trap = make_unimplemented_import(name);
                if (trap != 0) {
                    binding.address = trap;
                    write_u64(image.image_memory.data() + iat_at, trap);
                    ++out.stubbed;
                }
            }
            descriptor_slots.push_back(binding.slot_rva);
            // The INT entry itself is not an IAT slot: keep the heuristic pass
            // from binding it a second time.
            if (int_rva != d.first_thunk_rva) {
                descriptor_slots.push_back(
                    static_cast<std::uint32_t>(int_at));
            }
            log_binding(d.dll, binding);
            out.bindings.push_back(std::move(binding));
        }
    }
    std::sort(descriptor_slots.begin(), descriptor_slots.end());
    const auto already_bound = [&descriptor_slots](std::uint32_t rva) {
        return std::binary_search(descriptor_slots.begin(),
                                  descriptor_slots.end(), rva);
    };

    // Collect candidate slots: 8-byte entries whose value is a zero-extended
    // 32-bit RVA pointing at a printable symbol name. Keep only slots inside
    // runs of at least two adjacent candidates, so isolated pointers in data
    // are not mistaken for import tables.
    struct Candidate {
        std::uint32_t slot_rva;
        std::uint32_t name_rva;
    };
    std::vector<Candidate> candidates;

    for (const auto& sec : image.sections) {
        // Only read-only data sections can hold IAT/INT tables.
        if (sec.name != ".rdata" && sec.name != ".data") continue;
        const std::uint64_t start = sec.virtual_address;
        const std::uint64_t end = start + sec.virtual_size;
        for (std::uint64_t rva = start; rva + 8 <= end; rva += 8) {
            const std::size_t at = static_cast<std::size_t>(rva);
            if (at + 8 > image.image_memory.size()) break;
            // Already handled by the descriptor pass.
            if (already_bound(static_cast<std::uint32_t>(rva))) continue;
            const std::uint64_t v =
                read_le<std::uint64_t>(image.image_memory.data() + at);
            // Entries are 32-bit name RVAs in the file. If the relocation
            // pass already turned them into VAs (they can be listed as
            // DIR64), accept the relocated form too.
            std::uint32_t name_rva = 0;
            if ((v >> 32) == 0) {
                name_rva = static_cast<std::uint32_t>(v);
            } else if (v >= image.image_base &&
                       ((v - image.image_base) >> 32) == 0) {
                name_rva = static_cast<std::uint32_t>(v - image.image_base);
            } else {
                continue;
            }
            if (!is_name_rva(image, name_rva)) continue;
            candidates.push_back({static_cast<std::uint32_t>(rva), name_rva});
        }
    }

    // Group candidates into runs of adjacent (+8) slots. Each run is a
    // candidate import array (a DLL's INT/IAT, separated by NULL entries).
    struct Group {
        std::vector<Candidate> entries;
    };
    std::vector<Group> groups;
    for (const Candidate& c : candidates) {
        if (groups.empty() ||
            groups.back().entries.back().slot_rva + 8 != c.slot_rva) {
            groups.push_back({});
        }
        groups.back().entries.push_back(c);
    }

    // Pass 1: a multi-entry group is a real import array if at least one of
    // its names resolves. Record the IAT region and the name window it spans.
    struct GroupInfo {
        bool accept = false;
    };
    std::vector<GroupInfo> gi(groups.size());
    std::uint64_t slot_lo = UINT64_MAX, slot_hi = 0;
    std::uint64_t name_lo = UINT64_MAX, name_hi = 0;
    bool have_region = false;
    for (std::size_t g = 0; g < groups.size(); ++g) {
        std::size_t resolved_count = 0;
        for (const Candidate& c : groups[g].entries) {
            const std::string name = symbol_name_at(image, c.name_rva);
            if (!name.empty() && resolver.resolve("", name)) ++resolved_count;
        }
        if (groups[g].entries.size() >= 2 && resolved_count > 0) {
            gi[g].accept = true;
            have_region = true;
            for (const Candidate& c : groups[g].entries) {
                slot_lo = std::min<std::uint64_t>(slot_lo, c.slot_rva);
                slot_hi = std::max<std::uint64_t>(slot_hi, c.slot_rva);
                name_lo = std::min<std::uint64_t>(name_lo, c.name_rva);
                name_hi = std::max<std::uint64_t>(name_hi, c.name_rva);
            }
        }
    }
    // Pass 2: any candidate group inside the already-established IAT region
    // and name window is an import array, even when none of its own names
    // resolve (a group of unknown APIs is still a group of import slots).
    if (have_region) {
        for (std::size_t g = 0; g < groups.size(); ++g) {
            if (gi[g].accept) continue;
            bool inside = true;
            for (const Candidate& c : groups[g].entries) {
                const bool near_region =
                    c.slot_rva + 0x1000 >= slot_lo && c.slot_rva <= slot_hi + 0x1000;
                const bool in_names = c.name_rva >= name_lo && c.name_rva <= name_hi;
                if (!near_region || !in_names) {
                    inside = false;
                    break;
                }
            }
            if (inside) gi[g].accept = true;
        }
    }

    for (std::size_t g = 0; g < groups.size(); ++g) {
        struct Resolved {
            Candidate c;
            std::string name;
            ImportResolution res;
        };
        std::vector<Resolved> rs;
        for (const Candidate& c : groups[g].entries) {
            Resolved r;
            r.c = c;
            r.name = symbol_name_at(image, c.name_rva);
            r.res = r.name.empty() ? ImportResolution::make_missing()
                                   : resolver.resolve("", r.name);
            rs.push_back(std::move(r));
        }

        const bool accept = gi[g].accept;

        for (Resolved& r : rs) {
            if (r.name.empty()) continue;
            IatBinding binding;
            binding.slot_rva = r.c.slot_rva;
            binding.name_rva = r.c.name_rva;
            binding.name = r.name;
            binding.original_value = read_le<std::uint64_t>(
                image.image_memory.data() + r.c.slot_rva);
            binding.resolved = static_cast<bool>(r.res);
            binding.provenance = r.res.provenance;
            binding.address = r.res.address;

            if (!accept) {
                // False-positive group: leave the slot untouched.
                ++out.discarded;
                out.bindings.push_back(std::move(binding));
                continue;
            }

            ++out.slots_scanned;
            if (binding.resolved) {
                if (r.res.provenance == ImportProvenance::Hle) ++out.resolved_hle;
                else if (r.res.provenance == ImportProvenance::Host) ++out.resolved_host;
                // Write the resolved absolute address into the slot.
                write_u64(image.image_memory.data() + r.c.slot_rva,
                          binding.address);
            } else {
                ++out.unresolved;
                // Inside an established import region the slot is a real
                // import. Give it a logged trap (E_NOTIMPL) instead of
                // leaving a name RVA the title would jump to as code.
                if (accept) {
                    const std::uint64_t trap = make_unimplemented_import(r.name);
                    if (trap != 0) {
                        binding.address = trap;
                        write_u64(image.image_memory.data() + r.c.slot_rva,
                                  trap);
                        ++out.stubbed;
                    }
                }
            }
            log_binding("", binding);
            out.bindings.push_back(std::move(binding));
        }
    }

    if (blog) std::fclose(blog);

    return Result::ok_result(
        "IAT bound: scanned=" + std::to_string(out.slots_scanned) +
        " hle=" + std::to_string(out.resolved_hle) +
        " host=" + std::to_string(out.resolved_host) +
        " unresolved=" + std::to_string(out.unresolved) +
        " stubbed=" + std::to_string(out.stubbed) +
        " discarded_false_positives=" + std::to_string(out.discarded));
}

Result bind_iat_in_memory(std::uint8_t* memory, std::size_t memory_size,
                          const std::vector<PeSection>& sections,
                          std::uint64_t image_base,
                          const ImportResolver& resolver,
                          IatBindResult& out) {
    if (!memory || memory_size == 0) {
        return Result::fail("bind_iat_in_memory: empty image");
    }
    // Analyse a copy, then write back ONLY the slots whose value actually
    // changed, so unrelated loader state in the mapped image is preserved.
    // The OS loader commits sections but only reserves the gaps, so copy
    // committed regions only (zero elsewhere) to avoid reading reserved pages.
    PeImage view;
    view.valid = true;
    view.machine = 0x8664;
    view.image_base = image_base;
    view.size_of_image = memory_size;
    view.sections = sections;
    view.image_memory.assign(memory_size, 0);
#ifdef _WIN32
    std::size_t at = 0;
    while (at < memory_size) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(memory + at, &mbi, sizeof(mbi))) break;
        const std::size_t region_left =
            mbi.RegionSize -
            (reinterpret_cast<std::uintptr_t>(memory + at) -
             reinterpret_cast<std::uintptr_t>(mbi.BaseAddress));
        const std::size_t chunk = std::min(region_left, memory_size - at);
        const DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                               PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                               PAGE_EXECUTE_WRITECOPY;
        if (mbi.State == MEM_COMMIT && (mbi.Protect & readable) != 0 &&
            (mbi.Protect & PAGE_GUARD) == 0) {
            // ReadProcessMemory never raises: unreadable bytes are skipped.
            SIZE_T got = 0;
            if (ReadProcessMemory(GetCurrentProcess(), memory + at,
                                  view.image_memory.data() + at, chunk,
                                  &got)) {
                (void)got;
            }
        }
        at += chunk;
    }
#else
    std::memcpy(view.image_memory.data(), memory, memory_size);
#endif

    const Result r = bind_iat(view, resolver, out);
    if (!r.ok) return r;

    for (const IatBinding& b : out.bindings) {
        if (!b.resolved) continue;
        const std::size_t at = b.slot_rva;
        if (at + 8 > memory_size) continue;
        if (std::memcmp(memory + at, view.image_memory.data() + at, 8) != 0) {
#ifdef _WIN32
            // The mapped image's .rdata is read-only: make the slot page
            // writable for the write and restore it afterwards.
            DWORD old_protect = 0;
            if (VirtualProtect(memory + at, 8, PAGE_READWRITE, &old_protect)) {
                std::memcpy(memory + at, view.image_memory.data() + at, 8);
                DWORD restored = 0;
                VirtualProtect(memory + at, 8, old_protect, &restored);
            }
#else
            std::memcpy(memory + at, view.image_memory.data() + at, 8);
#endif
        }
    }
    return Result::ok_result("IAT bound in mapped memory");
}

} // namespace sre