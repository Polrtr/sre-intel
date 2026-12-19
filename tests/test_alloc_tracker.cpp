#include "sre/alloc_tracker.hpp"

// Tests for the live-allocation tracker: round-trip, double free, allocator
// mismatch, shifted pointers, foreign frees, HeapAlloc and VirtualAlloc.
// Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include <cstring>
#include <iostream>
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

bool has_event(const std::vector<AllocEvent>& events, std::size_t from,
               const char* kind) {
    for (std::size_t i = from; i < events.size(); ++i) {
        if (events[i].kind == kind) return true;
    }
    return false;
}

void test_malloc_free_roundtrip() {
    AllocTracker& t = AllocTracker::instance();
    t.set_log_path("sre_tests-alloc-events.log");
    const std::size_t live = t.live_count();
    void* p = tracked_malloc(100);
    expect(p != nullptr, "malloc returns memory");
    expect(t.live_count() == live + 1, "live count grows on malloc");
    tracked_free(p);
    expect(t.live_count() == live, "live count returns after free");
}

void test_double_free_detected() {
    AllocTracker& t = AllocTracker::instance();
    const std::size_t from = t.events().size();
    void* p = tracked_malloc(64);
    tracked_free(p);
    tracked_free(p); // second free of the same block
    expect(has_event(t.events(), from, "double_free"),
           "double free is detected and refused");
}

void test_allocator_mismatch_detected() {
#ifdef _WIN32
    AllocTracker& t = AllocTracker::instance();
    const std::size_t from = t.events().size();
    void* p = tracked_malloc(64);
    (void)tracked_HeapFree(GetProcessHeap(), 0, p); // wrong family
    expect(has_event(t.events(), from, "allocator_mismatch"),
           "malloc block freed via HeapFree is detected");
    tracked_free(p); // release it with the right family
#endif
}

void test_shifted_pointer_detected() {
    AllocTracker& t = AllocTracker::instance();
    const std::size_t from = t.events().size();
    void* p = tracked_malloc(64);
    tracked_free(static_cast<char*>(p) + 8); // interior pointer
    expect(has_event(t.events(), from, "shifted_pointer"),
           "shifted interior pointer is detected");
    tracked_free(p);
}

void test_foreign_pointer_detected() {
    AllocTracker& t = AllocTracker::instance();
    const std::size_t from = t.events().size();
    tracked_free(reinterpret_cast<void*>(0x12345)); // never allocated
    expect(has_event(t.events(), from, "foreign_free"),
           "foreign pointer free is detected");
}

void test_realloc() {
    AllocTracker& t = AllocTracker::instance();
    const std::size_t live = t.live_count();
    void* p = tracked_malloc(32);
    std::memset(p, 0x7, 32);
    void* q = tracked_realloc(p, 64);
    expect(q != nullptr, "realloc returns memory");
    expect(t.live_count() == live + 1, "realloc keeps one live block");
    tracked_free(q);
    expect(t.live_count() == live, "reallocated block freed");
}

void test_heap_alloc_free() {
#ifdef _WIN32
    const std::size_t live = AllocTracker::instance().live_count();
    void* h = tracked_HeapAlloc(GetProcessHeap(), 0, 128);
    expect(h != nullptr, "HeapAlloc returns memory");
    expect(tracked_HeapFree(GetProcessHeap(), 0, h) != 0,
           "HeapFree of the same family succeeds");
    expect(AllocTracker::instance().live_count() == live,
           "HeapAlloc block freed");
#endif
}

void test_virtual_alloc_free() {
#ifdef _WIN32
    void* v = tracked_VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE,
                                   PAGE_READWRITE);
    expect(v != nullptr, "VirtualAlloc returns memory");
    if (v) {
        expect(tracked_VirtualFree(v, 0, MEM_RELEASE) != 0,
               "VirtualFree of the same family succeeds");
    }
#endif
}

void test_virtual_protect_masks_console_bits() {
#ifdef _WIN32
    void* p = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE,
                           PAGE_READWRITE);
    expect(p != nullptr, "page allocated for protect test");
    if (!p) return;
    DWORD old = 0;
    // Console-only protection bits (GPU access) that Windows rejects with
    // STATUS_INVALID_PAGE_PROTECTION.
    const DWORD console_protect = PAGE_READWRITE | 0x800 | 0x40000;
    SetLastError(0);
    expect(VirtualProtect(p, 4096, console_protect, &old) == 0,
           "host rejects console-only protection bits");
    expect(tracked_VirtualProtect(p, 4096, console_protect, &old) != 0,
           "tracked VirtualProtect masks console bits and succeeds");
    VirtualFree(p, 0, MEM_RELEASE);
#endif
}

void test_virtual_alloc_masks_console_bits() {
#ifdef _WIN32
    // Console-only protection bits: the host rejects them.
    const DWORD console_protect = PAGE_READWRITE | 0x800 | 0x40000;
    SetLastError(0);
    expect(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE,
                        console_protect) == nullptr,
           "host rejects console protection bits on VirtualAlloc");
    void* p = tracked_VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE,
                                   console_protect);
    expect(p != nullptr,
           "tracked VirtualAlloc masks console bits and succeeds");
    if (p) tracked_VirtualFree(p, 0, MEM_RELEASE);
#endif
}

} // namespace

int main() {
    test_malloc_free_roundtrip();
    test_double_free_detected();
    test_allocator_mismatch_detected();
    test_shifted_pointer_detected();
    test_foreign_pointer_detected();
    test_realloc();
    test_heap_alloc_free();
    test_virtual_alloc_free();
    test_virtual_protect_masks_console_bits();
    test_virtual_alloc_masks_console_bits();

    if (failures != 0) {
        std::cerr << failures << " alloc-tracker test(s) failed\n";
        return 1;
    }
    std::cout << "All allocation tracker tests passed\n";
    return 0;
}
