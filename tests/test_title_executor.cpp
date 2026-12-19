#include "sre/larp_hle.hpp"
#include "sre/larp_loader.hpp"
#include "sre/title_executor.hpp"
#include "sre/tls_redirect.hpp"

// Tests for the controlled x86-64 execution harness and HLE name resolution.
// Uses tiny synthetic machine-code blobs (not game code). Licensed under GNU
// GPL-3.0-or-later (see LICENSE).

#include <cstdint>
#include <cstring>
#include <cwchar>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace sre;

namespace {

int failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

#ifdef _WIN32
void* alloc_exec(const std::vector<std::uint8_t>& code) {
    void* mem = VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE,
                             PAGE_EXECUTE_READWRITE);
    if (!mem) return nullptr;
    std::memcpy(mem, code.data(), code.size());
    return mem;
}
#endif

void test_success_blob() {
#ifdef _WIN32
    // mov rax, 42 ; ret
    const std::vector<std::uint8_t> code = {0x48, 0xC7, 0xC0, 0x2A, 0x00,
                                           0x00, 0x00, 0xC3};
    void* mem = alloc_exec(code);
    expect(mem != nullptr, "executable memory allocated");
    if (!mem) return;
    const ExecutionReport r = run_guarded(mem, 1000, 0);
    expect(r.reached_entry, "success blob reached entry");
    expect(r.completed, "success blob completed");
    expect(!r.faulted && !r.timed_out, "success blob did not fault/timeout");
    expect(r.return_value == 42, "success blob returned 42 in RAX");
    VirtualFree(mem, 0, MEM_RELEASE);
#else
    expect(true, "non-windows: skipped");
#endif
}

void test_fault_blob() {
#ifdef _WIN32
    // mov rax, 0 ; mov rax, [rax] ; ret  -> access violation at [0]
    const std::vector<std::uint8_t> code = {0x48, 0xC7, 0xC0, 0x00, 0x00,
                                           0x00, 0x00, 0x48, 0x8B, 0x00, 0xC3};
    void* mem = alloc_exec(code);
    expect(mem != nullptr, "executable memory allocated (fault)");
    if (!mem) return;
    const ExecutionReport r = run_guarded(mem, 1000, 0);
    expect(r.reached_entry, "fault blob reached entry");
    expect(r.faulted, "fault blob faulted");
    expect(!r.completed, "fault blob did not complete");
    expect(r.exception_status != 0, "fault blob reported an exception code");
    // Fault address lies within the code page.
    const auto base = reinterpret_cast<std::uint64_t>(mem);
    expect(r.fault_address >= base && r.fault_address < base + 0x1000,
           "fault address inside the code page");
    VirtualFree(mem, 0, MEM_RELEASE);
#else
    expect(true, "non-windows: skipped");
#endif
}

void test_hang_blob() {
#ifdef _WIN32
    // jmp $ (infinite loop)
    const std::vector<std::uint8_t> code = {0xEB, 0xFE};
    void* mem = alloc_exec(code);
    expect(mem != nullptr, "executable memory allocated (hang)");
    if (!mem) return;
    const ExecutionReport r = run_guarded(mem, 300, 0);
    expect(r.timed_out, "hang blob timed out via watchdog");
    VirtualFree(mem, 0, MEM_RELEASE);
#else
    expect(true, "non-windows: skipped");
#endif
}

void test_hle_name_lookup() {
    HleModule module;
    module.name = "test-module";
    module.dlls = {"test.dll"};
    module.exports = {{"TestFunction", 0x1234}, {"TestFunction2", 0x5678}};
    expect(HleRegistry::instance().register_module(module),
           "HLE module registered");
    expect(HleRegistry::instance().lookup("test.dll", "TestFunction") == 0x1234,
           "HLE lookup by dll+name");
    expect(HleRegistry::instance().lookup_by_name("TestFunction2") == 0x5678,
           "HLE lookup by name alone");
    expect(HleRegistry::instance().lookup_by_name("NoSuchFunction") == 0,
           "HLE lookup of unknown name returns 0");

    // lookup_hle_export (the dynamic GetProcAddress path) resolves by name
    // alone and by dll+name.
    register_xbox_module(XboxModule{
        "lookup-test", {"lookup-test.dll"}, {{"LookupOnly", 0xABCD}}});
    expect(lookup_hle_export("", "LookupOnly") == 0xABCD,
           "lookup_hle_export resolves by name alone");
    expect(lookup_hle_export("lookup-test.dll", "LookupOnly") == 0xABCD,
           "lookup_hle_export resolves by dll+name");
    expect(lookup_hle_export("other.dll", "LookupOnly") == 0,
           "lookup_hle_export rejects a different dll");
}

void test_iat_binding() {
    // Synthetic image: one .rdata section, a 2-entry IAT at 0x1100 whose
    // entries are name RVAs, and the names at 0x1200.
    PeImage img;
    img.valid = true;
    img.image_base = 0x10000000;
    img.size_of_image = 0x4000;
    img.image_memory.assign(0x4000, 0);
    img.sections.push_back(PeSection{".rdata", 0x1000, 0x3000, 0, 0x3000});

    // Explicit length: "TestIatFn\0OtherIatFn\0" (embedded NULs).
    const char names_raw[] = "TestIatFn\0OtherIatFn\0";
    const std::size_t names_len = sizeof(names_raw) - 1;
    std::memcpy(img.image_memory.data() + 0x1200, names_raw, names_len);

    const std::uint64_t slot0 = 0x1200;          // "TestIatFn"
    const std::uint64_t slot1 = 0x1200 + 10;      // "OtherIatFn"
    std::memcpy(img.image_memory.data() + 0x1100, &slot0, 8);
    std::memcpy(img.image_memory.data() + 0x1108, &slot1, 8);
    // 0x1110 is the NULL terminator.

    HleModule module;
    module.name = "iat-test-module";
    module.dlls = {"iat-test.dll"};
    module.exports = {{"TestIatFn", 0xAAAAull}, {"OtherIatFn", 0xBBBBull}};
    HleRegistry::instance().register_module(module);

    HleResolver resolver(/*allow_host_pass_through=*/false);
    IatBindResult out;
    const Result r = bind_iat(img, resolver, out);
    expect(r.ok, "bind_iat succeeds");
    expect(static_cast<bool>(resolver.resolve(
               "api-ms-win-core-unknown-l1-1-0.dll", "TestIatFn")),
           "HLE resolves through an API-set dll name by name fallback");
#ifdef _WIN32
    {
        HleResolver host_resolver(/*allow_host_pass_through=*/true);
        expect(static_cast<bool>(host_resolver.resolve(
                   "api-ms-win-core-processthreads-l1-1-0.dll",
                   "GetCurrentThreadId")),
               "host resolves through an API-set dll name by fallback");
    }
#endif
    expect(out.slots_scanned == 2, "bind_iat scanned 2 slots");
    expect(out.resolved_hle == 2, "bind_iat resolved 2 via HLE");
    expect(out.unresolved == 0, "bind_iat had no unresolved slots");

    std::uint64_t v0 = 0, v1 = 0;
    std::memcpy(&v0, img.image_memory.data() + 0x1100, 8);
    std::memcpy(&v1, img.image_memory.data() + 0x1108, 8);
    expect(v0 == 0xAAAAull, "slot 0 written with HLE address");
    expect(v1 == 0xBBBBull, "slot 1 written with HLE address");

    // Unknown symbol: the slot must be LEFT UNCHANGED (never invented).
    PeImage img2;
    img2.valid = true;
    img2.image_base = 0x10000000;
    img2.size_of_image = 0x4000;
    img2.image_memory.assign(0x4000, 0);
    img2.sections.push_back(PeSection{".rdata", 0x1000, 0x3000, 0, 0x3000});
    const char unknown_names_raw[] = "NoSuchHleFn1\0NoSuchHleFn2\0";
    const std::size_t unknown_len = sizeof(unknown_names_raw) - 1;
    std::memcpy(img2.image_memory.data() + 0x1200, unknown_names_raw,
                unknown_len);
    const std::uint64_t u0 = 0x1200;
    const std::uint64_t u1 = 0x1200 + 13;
    std::memcpy(img2.image_memory.data() + 0x1100, &u0, 8);
    std::memcpy(img2.image_memory.data() + 0x1108, &u1, 8);

    IatBindResult out2;
    expect(bind_iat(img2, resolver, out2).ok, "bind_iat (unknown) succeeds");
    expect(out2.unresolved == 0,
           "all-unknown group is not counted as an import table");
    expect(out2.discarded == 2,
           "all-unknown group discarded as false positive");
    std::uint64_t w0 = 0;
    std::memcpy(&w0, img2.image_memory.data() + 0x1100, 8);
    expect(w0 == u0, "unknown slot left unchanged (no invented address)");

    // Inside a region established by a resolving group, an all-unknown group
    // is a real import array: its slots get a logged trap, never a name RVA.
    PeImage img3;
    img3.valid = true;
    img3.image_base = 0x10000000;
    img3.size_of_image = 0x4000;
    img3.image_memory.assign(0x4000, 0);
    img3.sections.push_back(PeSection{".rdata", 0x1000, 0x3000, 0, 0x3000});
    // Place each name exactly where the slots point.
    std::memcpy(img3.image_memory.data() + 0x1200, "TestIatFn\0", 11);
    std::memcpy(img3.image_memory.data() + 0x1220, "UnknownA\0", 9);
    std::memcpy(img3.image_memory.data() + 0x1230, "UnknownB\0", 9);
    std::memcpy(img3.image_memory.data() + 0x1240, "OtherIatFn\0", 11);
    const std::uint64_t m0 = 0x1200, m1 = 0x1240; // resolving group
    const std::uint64_t m2 = 0, m3 = 0x1220, m4 = 0x1230, m5 = 0;
    std::memcpy(img3.image_memory.data() + 0x1100, &m0, 8);
    std::memcpy(img3.image_memory.data() + 0x1108, &m1, 8);
    std::memcpy(img3.image_memory.data() + 0x1110, &m2, 8);
    std::memcpy(img3.image_memory.data() + 0x1118, &m3, 8);
    std::memcpy(img3.image_memory.data() + 0x1120, &m4, 8);
    std::memcpy(img3.image_memory.data() + 0x1128, &m5, 8);

    IatBindResult out3;
    expect(bind_iat(img3, resolver, out3).ok, "bind_iat (mixed) succeeds");
    expect(out3.resolved_hle == 2, "mixed: resolving group bound via HLE");
    expect(out3.stubbed == 2, "mixed: unknown group bound to trap stubs");
    std::uint64_t v3 = 0, v4 = 0;
    std::memcpy(&v3, img3.image_memory.data() + 0x1118, 8);
    std::memcpy(&v4, img3.image_memory.data() + 0x1120, 8);
    expect(v3 != m3 && v3 > 0x10000,
           "mixed: unknown slot no longer holds the name RVA");
    expect(v4 != m4 && v4 > 0x10000,
           "mixed: second unknown slot no longer holds the name RVA");

    // PE import descriptors found in .rdata are authoritative: they name the
    // DLL and include ordinal imports (IMAGE_ORDINAL_FLAG64 | ordinal).
    PeImage img4;
    img4.valid = true;
    img4.image_base = 0x10000000;
    img4.size_of_image = 0x4000;
    img4.image_memory.assign(0x4000, 0);
    img4.sections.push_back(PeSection{".rdata", 0x1000, 0x3000, 0, 0x3000});
    std::memcpy(img4.image_memory.data() + 0x1200, "TestIatFn\0", 11);
    std::memcpy(img4.image_memory.data() + 0x1500, "iat-test.dll\0", 13);
    // Descriptor {OFT=0x1400, 0, 0, Name=0x1500, FT=0x1600}.
    const std::uint32_t desc[] = {0x1400, 0, 0, 0x1500, 0x1600};
    std::memcpy(img4.image_memory.data() + 0x1300, desc, sizeof(desc));
    const std::uint64_t ord = 0x800000000000002Aull; // ordinal 42
    const std::uint64_t nm = 0x1200;
    std::memcpy(img4.image_memory.data() + 0x1400, &nm, 8);
    std::memcpy(img4.image_memory.data() + 0x1408, &ord, 8);

    register_xbox_module(XboxModule{
        "iat-ordinal", {"iat-test.dll"}, {{"Ordinal#42", 0xCCCCull}}});

    const auto descriptors = find_import_descriptors(img4);
    expect(descriptors.size() == 1, "one import descriptor found in .rdata");
    if (descriptors.size() == 1) {
        expect(descriptors[0].dll == "iat-test.dll",
               "descriptor names the DLL");
        expect(descriptors[0].first_thunk_rva == 0x1600,
               "descriptor IAT RVA");
    }
    img4.import_descriptors = descriptors;

    IatBindResult out4;
    expect(bind_iat(img4, resolver, out4).ok,
           "bind_iat (descriptors) succeeds");
    expect(out4.slots_scanned == 2, "descriptor pass scanned 2 slots");
    expect(out4.resolved_hle == 2,
           "descriptor pass resolved named+ordinal via HLE");
    std::uint64_t d0 = 0, d1 = 0;
    std::memcpy(&d0, img4.image_memory.data() + 0x1600, 8);
    std::memcpy(&d1, img4.image_memory.data() + 0x1608, 8);
    expect(d0 == 0xAAAAull, "named descriptor slot bound");
    expect(d1 == 0xCCCCull, "ordinal descriptor slot bound");
}

// HLE exports implemented by SRE-INTEL (declared extern "C").
extern "C" void* hle_XMemAlloc(std::size_t size, std::uint64_t attributes);
extern "C" void hle_XMemFree(void* address, std::uint64_t attributes);
extern "C" std::int32_t hle_XGameRuntimeInitialize();
extern "C" void* hle_GetModuleHandleA(const char* name);
extern "C" unsigned int hle_GetModuleFileNameW(void* module, wchar_t* out,
                                               unsigned int size);
extern "C" unsigned int hle_GetModuleFileNameA(void* module, char* out,
                                               unsigned int size);
extern "C" int hle_wcslwr_s(wchar_t* str, std::size_t size_in_words);
extern "C" int hle_wcslwr_s_l(wchar_t* str, std::size_t size_in_words,
                              void* locale);

void test_xmem_and_xgameruntime_hle() {
    void* p = hle_XMemAlloc(128, 0);
    expect(p != nullptr, "XMemAlloc returns memory");
    if (p) {
        // The block is zero-filled and writable for 128 bytes.
        bool zero = true;
        const auto* bytes = static_cast<const std::uint8_t*>(p);
        for (int i = 0; i < 128; ++i) if (bytes[i] != 0) { zero = false; break; }
        expect(zero, "XMemAlloc memory is zero-filled");
        std::memset(p, 0xAB, 128);
        expect(static_cast<std::uint8_t*>(p)[127] == 0xAB,
               "XMemAlloc memory is writable");
        hle_XMemFree(p, 0);
    }
    expect(hle_XGameRuntimeInitialize() == 0,
           "XGameRuntimeInitialize returns S_OK");
}

void test_getmodulefilename_bounds() {
    // size == 0 must not write (the old code underflowed size - 1).
    wchar_t wbuf[2] = {L'X', L'Y'};
    expect(hle_GetModuleFileNameW(nullptr, wbuf, 0) == 0,
           "GetModuleFileNameW(size=0) returns 0");
    expect(wbuf[0] == L'X' && wbuf[1] == L'Y',
           "GetModuleFileNameW(size=0) leaves the buffer untouched");

    char abuf[2] = {'X', 'Y'};
    expect(hle_GetModuleFileNameA(nullptr, abuf, 0) == 0,
           "GetModuleFileNameA(size=0) returns 0");
    expect(abuf[0] == 'X' && abuf[1] == 'Y',
           "GetModuleFileNameA(size=0) leaves the buffer untouched");

    // With a registered image path and a small buffer, the result is
    // truncated to size-1 characters plus a NUL.
    runtime::set_main_image(0x1000);
    runtime::set_image_path(0x1000, "C:\\game\\title.exe");
    wchar_t small[8] = {};
    const unsigned int n = hle_GetModuleFileNameW(nullptr, small, 8);
    expect(n == 7, "GetModuleFileNameW truncates to size-1");
    expect(small[7] == L'\0', "GetModuleFileNameW terminates the string");
    runtime::forget_image(0x1000);

    // System modules fall back to the host (LARP-AMD pass-through), not NULL.
    void* kernel32 = hle_GetModuleHandleA("kernel32.dll");
    expect(kernel32 != nullptr,
           "GetModuleHandleA(kernel32.dll) returns the host handle");
    char host_path[260] = {0};
    expect(hle_GetModuleFileNameA(kernel32, host_path, 260) > 0,
           "GetModuleFileNameA(host module) returns a path");
}

void test_wcslwr_s_argument_validation() {
    // Null buffer and zero size are rejected with EINVAL (not forwarded).
    expect(hle_wcslwr_s(nullptr, 8) == 22, "_wcslwr_s(null) -> EINVAL");
    wchar_t ok0[4] = {L'A', L'B', L'C', L'\0'};
    expect(hle_wcslwr_s(ok0, 0) == 22, "_wcslwr_s(size=0) -> EINVAL");

    // Unterminated buffer within the given size is rejected.
    wchar_t unterminated[4] = {L'A', L'B', L'C', L'D'};
    expect(hle_wcslwr_s(unterminated, 4) == 22,
           "_wcslwr_s(unterminated) -> EINVAL");
    expect(hle_wcslwr_s_l(unterminated, 4, nullptr) == 22,
           "_wcslwr_s_l(unterminated) -> EINVAL");

    // A valid string really is lowercased by the host CRT.
    wchar_t valid[8] = L"HeLLo";
    expect(hle_wcslwr_s(valid, 8) == 0, "_wcslwr_s(valid) succeeds");
    expect(std::wcscmp(valid, L"hello") == 0, "_wcslwr_s lowercases");
}

void test_module_base_by_name() {
    runtime::set_main_image(0x1000);
    runtime::set_image_path(0x1000, "C:\\game\\title.exe");
    runtime::set_image_path(0x2000, "C:\\game\\Bink2Scarlett.dll");

    // Each named image answers with its OWN base (not always the main image).
    expect(hle_GetModuleHandleA("Bink2Scarlett.dll") ==
               reinterpret_cast<void*>(0x2000),
           "GetModuleHandleA returns the companion DLL's own base");
    expect(hle_GetModuleHandleA("title.exe") ==
               reinterpret_cast<void*>(0x1000),
           "GetModuleHandleA returns the main image's base");
    expect(runtime::image_base_named("bink2scarlett.DLL") == 0x2000,
           "image_base_named is case-insensitive");

    runtime::forget_image(0x1000);
    runtime::forget_image(0x2000);
}

void test_tls_redirect_execution() {
#ifdef _WIN32
    // mov rax, gs:[0x58] ; mov rax, [rax] ; ret
    const std::uint8_t code[] = {0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0x00,
                                0x00, 0x00, 0x48, 0x8B, 0x00, 0xC3};
    auto* mem = static_cast<std::uint8_t*>(
        VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE,
                     PAGE_EXECUTE_READWRITE));
    expect(mem != nullptr, "tls redirect code page allocated");
    if (!mem) return;
    std::memcpy(mem, code, sizeof(code));
    std::memset(mem + 0x100, 0xAA, 4);   // _tls_index field
    std::memset(mem + 0x200, 0x11, 0x100); // TLS template

    std::vector<PeSection> sections = {{".text", 0, 0x1000, 0, 0x1000}};
    TlsConfig tls;
    tls.index_rva = 0x100;
    tls.data_rva = 0x200;
    tls.data_size = 0x100;
    tls.redirect_gs = true;
    tls.image = mem;
    tls.image_size = 0x1000;
    tls.sections = &sections;

    const ExecutionReport r =
        run_guarded(mem, 1000, reinterpret_cast<std::uint64_t>(mem), {}, tls);
    expect(r.completed, "blob with redirected TLS completes");
    expect(r.return_value != 0,
           "thunk yields the thread's TLS block (not null)");

    // The gs:[0x58] load was rewritten to a call + nop.
    expect(mem[0] == 0xE8 && mem[5] == 0x0F && mem[6] == 0x1F,
           "gs:[0x58] load patched to call thunk");
    // _tls_index was zeroed for the CRT contract.
    std::uint32_t field = 1;
    std::memcpy(&field, mem + 0x100, 4);
    expect(field == 0, "_tls_index field zeroed");

    VirtualFree(mem, 0, MEM_RELEASE);
#else
    expect(true, "non-windows: skipped");
#endif
}

void test_tls_thunk_reads_teb_slot() {
#ifdef _WIN32
    // The thunk must read the same TEB slot TlsGetValue/TlsSetValue use
    // (TlsSlots), not ThreadLocalStoragePointer (a different array).
    const std::uint8_t code[] = {0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0x00,
                                0x00, 0x00, 0x48, 0x8B, 0x00, 0xC3};
    auto* mem = static_cast<std::uint8_t*>(
        VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE,
                     PAGE_EXECUTE_READWRITE));
    expect(mem != nullptr, "tls thunk test page allocated");
    if (!mem) return;
    std::memcpy(mem, code, sizeof(code));

    const DWORD index = TlsAlloc();
    expect(index != TLS_OUT_OF_INDEXES, "tls index allocated");
    if (index == TLS_OUT_OF_INDEXES) {
        VirtualFree(mem, 0, MEM_RELEASE);
        return;
    }
    int sentinel = 0x5EED;
    TlsSetValue(index, &sentinel);

    std::vector<PeSection> sections = {{".text", 0, 0x1000, 0, 0x1000}};
    const TlsRedirectResult rr =
        redirect_static_tls(mem, 0x1000, sections, index, 0);
    expect(rr.ok, "tls redirect applied to the test blob");

    using Fn = void* (*)();
    Fn fn = nullptr;
    static_assert(sizeof(fn) == sizeof(mem), "pointer size");
    std::memcpy(&fn, &mem, sizeof(fn));
    void* got = fn();
    expect(got == &sentinel,
           "thunk yields the TEB slot TlsSetValue wrote");

    TlsFree(index);
    VirtualFree(mem, 0, MEM_RELEASE);
#else
    expect(true, "non-windows: skipped");
#endif
}

void test_demand_paging() {
#ifdef _WIN32
    // Reserve 64 KiB inaccessible, register it as a demand range, then write
    // into it from executed code: the VEH must commit the page and continue.
    auto* region = static_cast<std::uint8_t*>(
        VirtualAlloc(nullptr, 0x10000, MEM_RESERVE, PAGE_NOACCESS));
    expect(region != nullptr, "demand region reserved");
    if (!region) return;
    sre::xmem_register_demand_range(region, 0x10000);

    const std::uint64_t target =
        reinterpret_cast<std::uint64_t>(region) + 0x2000;
    // movabs rax, target ; mov byte [rax], 0x5A ; ret
    std::vector<std::uint8_t> code = {0x48, 0xB8};
    for (int i = 0; i < 8; ++i)
        code.push_back(static_cast<std::uint8_t>((target >> (i * 8)) & 0xFF));
    code.insert(code.end(), {0xC6, 0x00, 0x5A, 0xC3});

    auto* page = static_cast<std::uint8_t*>(
        VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE,
                     PAGE_EXECUTE_READWRITE));
    expect(page != nullptr, "demand test code page allocated");
    if (!page) return;
    std::memcpy(page, code.data(), code.size());

    const ExecutionReport r = run_guarded(page, 1000, 0);
    expect(r.completed, "write into a demand range completes");

    MEMORY_BASIC_INFORMATION mbi{};
    VirtualQuery(region + 0x2000, &mbi, sizeof(mbi));
    expect(mbi.State == MEM_COMMIT, "faulting demand page was committed");
    expect(region[0x2000] == 0x5A, "written byte persists");

    VirtualFree(page, 0, MEM_RELEASE);
    // The region stays registered for the process lifetime (kept reserved).
#endif
}

void test_write_watch_captures_writer() {
#ifdef _WIN32
    void* code_page = VirtualAlloc(nullptr, 0x1000,
                                   MEM_COMMIT | MEM_RESERVE,
                                   PAGE_EXECUTE_READWRITE);
    void* data_page = VirtualAlloc(nullptr, 0x1000,
                                   MEM_COMMIT | MEM_RESERVE,
                                   PAGE_EXECUTE_READWRITE);
    expect(code_page != nullptr && data_page != nullptr,
           "watch test pages allocated");
    if (!code_page || !data_page) return;

    const std::uint64_t data_addr =
        reinterpret_cast<std::uint64_t>(data_page) + 0x100;
    // movabs rax, data_addr ; mov qword [rax], 0x1337 ; ret
    std::vector<std::uint8_t> code = {0x48, 0xB8};
    for (int i = 0; i < 8; ++i)
        code.push_back(static_cast<std::uint8_t>((data_addr >> (i * 8)) & 0xFF));
    const std::uint8_t tail[] = {0x48, 0xC7, 0x00, 0x37, 0x13, 0x00, 0x00, 0xC3};
    code.insert(code.end(), std::begin(tail), std::end(tail));
    std::memcpy(code_page, code.data(), code.size());

    const ExecutionReport r =
        run_guarded(code_page, 1000, 0, {data_addr});
    expect(r.reached_entry, "watch run reached entry");
    expect(r.slot_writes.size() == 1, "exactly one write captured");
    if (r.slot_writes.size() == 1) {
        const SlotWrite& w = r.slot_writes[0];
        expect(w.old_value == 0, "captured old value is 0");
        expect(w.new_value == 0x1337, "captured new value is 0x1337");
        expect(w.writer_rip >= reinterpret_cast<std::uint64_t>(code_page) &&
                   w.writer_rip <
                       reinterpret_cast<std::uint64_t>(code_page) + 0x1000,
               "writer RIP lies inside the code page");
    }
    VirtualFree(code_page, 0, MEM_RELEASE);
    VirtualFree(data_page, 0, MEM_RELEASE);
#else
    expect(true, "non-windows: skipped");
#endif
}

void test_virtual_drive_files() {
#ifdef _WIN32
    // A host folder mounted at Z:, a real file inside it, opened through the
    // title's Z:\ path by the HLE file wrappers.
    wchar_t temp[MAX_PATH] = {0};
    const DWORD temp_len = GetTempPathW(MAX_PATH, temp);
    expect(temp_len > 0 && temp_len < MAX_PATH, "temp path available");
    if (temp_len == 0 || temp_len >= MAX_PATH) return;
    const std::wstring root = std::wstring(temp) + L"sre-test-drive-" +
                              std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(root.c_str(), nullptr);

    const std::wstring file = root + L"\\hello.txt";
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    expect(h != INVALID_HANDLE_VALUE, "test file created on the host");
    if (h != INVALID_HANDLE_VALUE) {
        const char content[] = "sre virtual drive";
        DWORD written = 0;
        WriteFile(h, content, sizeof(content) - 1, &written, nullptr);
        CloseHandle(h);
    }

    files::mount_at(L'Z', root);
    expect(files::host_path(L"Z:\\hello.txt") == file,
           "host_path rewrites a mounted drive");
    expect(files::host_path(L"Z:/hello.txt") == file,
           "host_path accepts forward slashes");
    expect(files::host_path(L"z:\\hello.txt") == file,
           "host_path is case-insensitive");
    expect(files::host_path(L"C:\\hello.txt").empty(),
           "host_path leaves unmounted drives alone");
    expect(files::host_path(L"\\\\?\\Z:\\hello.txt") ==
               L"\\\\?\\" + file,
           "host_path keeps the \\\\?\\ form");

    HANDLE r = hle_CreateFileW(L"Z:\\hello.txt", GENERIC_READ,
                              FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    expect(r != INVALID_HANDLE_VALUE,
           "CreateFileW opens a file through the virtual drive");
    if (r != INVALID_HANDLE_VALUE) {
        char buf[64] = {0};
        DWORD got = 0;
        expect(ReadFile(r, buf, sizeof(buf) - 1, &got, nullptr) != 0,
               "ReadFile through the virtual drive succeeds");
        expect(std::string(buf, got) == "sre virtual drive",
               "content read through the virtual drive matches");
        CloseHandle(r);
    }

    expect(hle_GetFileAttributesW(L"Z:\\hello.txt") != INVALID_FILE_ATTRIBUTES,
           "GetFileAttributesW finds the file through the virtual drive");

    WIN32_FIND_DATAW data{};
    HANDLE f = hle_FindFirstFileW(L"Z:\\*", &data);
    expect(f != INVALID_HANDLE_VALUE,
           "FindFirstFileW lists the virtual drive");
    bool found = false;
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (std::wcscmp(data.cFileName, L"hello.txt") == 0) found = true;
        } while (FindNextFileW(f, &data));
        FindClose(f);
    }
    expect(found, "FindFirstFileW finds hello.txt");

    // The wrapper is what the IAT gets for CreateFileW.
    register_all_xbox_modules();
    expect(lookup_hle_export("kernel32.dll", "CreateFileW") ==
               reinterpret_cast<std::uint64_t>(&hle_CreateFileW),
           "CreateFileW is registered as an HLE export");

    files::unmount(L'Z');
    expect(hle_CreateFileW(L"Z:\\hello.txt", GENERIC_READ, FILE_SHARE_READ,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                           nullptr) == INVALID_HANDLE_VALUE,
           "after unmount the drive no longer resolves");

    DeleteFileW(file.c_str());
    RemoveDirectoryW(root.c_str());
#else
    expect(true, "non-windows: skipped");
#endif
}

} // namespace

int main() {
    test_success_blob();
    test_fault_blob();
    test_hang_blob();
    test_hle_name_lookup();
    test_iat_binding();
    test_xmem_and_xgameruntime_hle();
    test_getmodulefilename_bounds();
    test_wcslwr_s_argument_validation();
    test_tls_redirect_execution();
    test_tls_thunk_reads_teb_slot();
    test_demand_paging();
    test_module_base_by_name();
    test_write_watch_captures_writer();
    test_virtual_drive_files();

    if (failures != 0) {
        std::cerr << failures << " title-executor test(s) failed\n";
        return 1;
    }
    std::cout << "All title-executor tests passed\n";
    return 0;
}
