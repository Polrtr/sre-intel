#include "sre/tls_redirect.hpp"

#include <cstring>
#include <string>

#ifdef _WIN32
#include <windows.h>
#include <winternl.h>
#endif

namespace sre {

namespace {
constexpr std::size_t k_load_len = 9;   // 65 REX 8B ModRM 25 58 00 00 00
constexpr std::size_t k_thunk_size = 32;
constexpr std::size_t k_thunk_count = 16;

// One writable page within rel32 reach of [base, base + size). Leaked: title
// code calls into it for the life of the process.
void* near_page(std::uint64_t base, std::uint64_t size) {
#ifdef _WIN32
    constexpr std::uint64_t granule = 0x10000;
    const std::uint64_t above =
        ((base + size) + granule - 1) & ~(granule - 1);
    for (std::uint64_t k = 0; k < (1ull << 14); ++k) {
        std::uint64_t hints[2] = {0, 0};
        int n = 0;
        if (base >= granule + k * granule)
            hints[n++] = base - granule - k * granule;
        hints[n++] = above + k * granule;
        for (int i = 0; i < n; ++i) {
            void* p = VirtualAlloc(reinterpret_cast<void*>(hints[i]), 0x1000,
                                   MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (p) return p;
        }
    }
#endif
    return nullptr;
}

// Fills one thunk per register: load the slot address into r, then ret
// (flags untouched, like the load it replaces). The title's slot lives in the
// TEB's inline TlsSlots array (that is where TlsGetValue/TlsSetValue operate
// for indices < 64); ThreadLocalStoragePointer is a different array and must
// not be used for those indices.
void fill_thunks(std::uint8_t* block, std::uint32_t index,
                 std::uint32_t slots_offset) {
    const std::uint32_t disp = index * 8u;
    const bool inline_slot = index < 64;
    const std::uint32_t teb_field = inline_slot ? 0x30 : 0x58;
    const std::uint32_t lea_disp = inline_slot ? slots_offset + disp : disp;
    for (std::uint8_t reg = 0; reg < k_thunk_count; ++reg) {
        const std::uint8_t r = reg >> 3;
        const std::uint8_t low = reg & 7;
        std::uint8_t* t = block + static_cast<std::size_t>(reg) * k_thunk_size;
        std::size_t i = 0;
        // mov r, gs:[teb_field]
        t[i++] = 0x65;
        t[i++] = static_cast<std::uint8_t>(0x48 | (r << 2));
        t[i++] = 0x8B;
        t[i++] = static_cast<std::uint8_t>((low << 3) | 4);
        t[i++] = 0x25;
        std::memcpy(t + i, &teb_field, 4);
        i += 4;
        // lea r, [r + disp32]
        t[i++] = static_cast<std::uint8_t>(0x48 | (r << 2) | r);
        t[i++] = 0x8D;
        t[i++] = static_cast<std::uint8_t>(0x80 | (low << 3) | low);
        if (low == 4) t[i++] = 0x24; // SIB for rsp/r12
        std::memcpy(t + i, &lea_disp, 4);
        i += 4;
        t[i++] = 0xC3; // ret
    }
}

// Rewrites each `mov r64, gs:[0x58]` in `code` (at address `at`) as
// `call thunks[reg]; nop4`. Returns the count.
std::uint64_t patch_code(std::uint8_t* code, std::size_t len,
                         std::uint64_t at, std::uint64_t thunks) {
    std::uint64_t count = 0;
    std::size_t i = 0;
    while (i + k_load_len <= len) {
        const std::uint8_t* c = code + i;
        const std::uint8_t rex = c[1];
        const std::uint8_t reg = static_cast<std::uint8_t>(
            ((c[3] >> 3) & 7) | ((rex & 4) ? 8 : 0));
        // Byte match, not a decode: this is the exact 9-byte encoding of
        // `mov r64, gs:[0x58]`.
        if (c[0] == 0x65 && (rex == 0x48 || rex == 0x4C) && c[2] == 0x8B &&
            (c[3] & 0xC7) == 0x04 && c[4] == 0x25 && c[5] == 0x58 &&
            c[6] == 0 && c[7] == 0 && c[8] == 0 && reg != 4) {
            const std::int64_t rel =
                static_cast<std::int64_t>(thunks + reg * k_thunk_size) -
                static_cast<std::int64_t>(at + i + 5);
            code[i] = 0xE8;
            const std::int32_t rel32 = static_cast<std::int32_t>(rel);
            std::memcpy(code + i + 1, &rel32, 4);
            code[i + 5] = 0x0F;
            code[i + 6] = 0x1F;
            code[i + 7] = 0x40;
            code[i + 8] = 0x00;
            ++count;
            i += k_load_len;
        } else {
            ++i;
        }
    }
    return count;
}

} // namespace

TlsRedirectResult redirect_static_tls(std::uint8_t* image,
                                      std::size_t image_size,
                                      const std::vector<PeSection>& sections,
                                      std::uint32_t index,
                                      std::uint32_t index_field_rva) {
    TlsRedirectResult result;
    result.index = index;
    if (!image || image_size == 0) {
        result.message = "redirect_static_tls: no image";
        return result;
    }
#ifdef _WIN32
    auto* thunk_page = static_cast<std::uint8_t*>(
        near_page(reinterpret_cast<std::uint64_t>(image), image_size));
    if (!thunk_page) {
        result.message = "redirect_static_tls: no page near the image";
        return result;
    }
    fill_thunks(thunk_page, index,
                static_cast<std::uint32_t>(offsetof(TEB, TlsSlots)));
    DWORD old = 0;
    VirtualProtect(thunk_page, 0x1000, PAGE_EXECUTE_READ, &old);

    const std::uint64_t thunks = reinterpret_cast<std::uint64_t>(thunk_page);
    result.thunks = thunks;
    for (const PeSection& s : sections) {
        if (s.name != ".text") continue;
        std::uint8_t* code = image + s.virtual_address;
        const std::size_t len = static_cast<std::size_t>(s.virtual_size);
        if (s.virtual_address + len > image_size) continue;
        DWORD code_old = 0;
        if (!VirtualProtect(code, len, PAGE_EXECUTE_READWRITE, &code_old))
            continue;
        result.patched += patch_code(
            code, len, reinterpret_cast<std::uint64_t>(code), thunks);
        DWORD restored = 0;
        VirtualProtect(code, len, code_old, &restored);
        FlushInstructionCache(GetCurrentProcess(), code, len);
    }

    // CRT code adds _tls_index to the array pointer; the thunk already
    // includes index*8, so the field must read 0.
    if (index_field_rva != 0 && index_field_rva + 4 <= image_size) {
        *reinterpret_cast<std::uint32_t*>(image + index_field_rva) = 0;
    }
    result.ok = true;
    result.message = "static TLS redirected: " +
                     std::to_string(result.patched) + " loads patched";
    return result;
#else
    (void)sections; (void)index; (void)index_field_rva;
    result.message = "redirect_static_tls: Windows only";
    return result;
#endif
}

} // namespace sre
