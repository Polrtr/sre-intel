#include "sre/memory_guard.hpp"
#include "sre/title_executor.hpp"

// Tests for the guard-page diagnostic allocator: intentional overflow faults
// on the guard and is logged, in-bounds access completes, blocks release
// correctly, and non-instrumented allocations are unaffected.
// Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include <cstdint>
#include <cstdlib>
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

#ifdef _WIN32
void* alloc_exec(const std::vector<std::uint8_t>& code) {
    void* mem = VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE,
                             PAGE_EXECUTE_READWRITE);
    if (mem) std::memcpy(mem, code.data(), code.size());
    return mem;
}

// movabs rax, addr ; mov byte [rax], value ; ret
std::vector<std::uint8_t> write_blob(std::uint64_t addr, std::uint8_t value) {
    std::vector<std::uint8_t> code = {0x48, 0xB8};
    for (int i = 0; i < 8; ++i)
        code.push_back(static_cast<std::uint8_t>((addr >> (i * 8)) & 0xFF));
    code.insert(code.end(), {0xC6, 0x00, value, 0xC3});
    return code;
}
#endif

void test_guard_alloc_free() {
    MemoryGuard::instance().set_log_path("sre_tests-memory-guard.log");
    const std::size_t before = MemoryGuard::instance().live_blocks();
    void* p = guarded_alloc(64);
    expect(p != nullptr, "guarded_alloc returns memory");
    expect(guarded_owns(p), "guarded_owns recognizes the block");
    expect(MemoryGuard::instance().live_blocks() == before + 1,
           "live blocks grows");
    std::memset(p, 0x5A, 64);
    expect(static_cast<std::uint8_t*>(p)[63] == 0x5A,
           "valid write inside bounds");
    guarded_free(p);
    expect(!guarded_owns(p), "block released");
    expect(MemoryGuard::instance().live_blocks() == before,
           "live blocks returns after release");
}

void test_valid_execution_no_fault() {
#ifdef _WIN32
    void* p = guarded_alloc(64);
    const auto code = write_blob(reinterpret_cast<std::uint64_t>(p) + 10, 0x41);
    void* mem = alloc_exec(code);
    const ExecutionReport r = run_guarded(mem, 1000, 0);
    expect(r.completed, "write inside the guard block completes");
    expect(!r.faulted, "no fault for an in-bounds write");
    VirtualFree(mem, 0, MEM_RELEASE);
    guarded_free(p);
#endif
}

void test_overflow_faults_on_guard() {
#ifdef _WIN32
    const std::uint64_t faults_before = MemoryGuard::instance().faults();
    void* p = guarded_alloc(64);
    // Exactly at the guard page (block is placed at the end of its pages).
    const auto code = write_blob(reinterpret_cast<std::uint64_t>(p) + 64, 0x41);
    void* mem = alloc_exec(code);
    const ExecutionReport r = run_guarded(mem, 1000, 0);
    expect(r.reached_entry, "overflow blob reached entry");
    expect(r.faulted, "overflow faults on the guard page");
    expect(!r.completed, "overflow does not complete");
    expect(MemoryGuard::instance().faults() == faults_before + 1,
           "guard recorded the fault with its block");
    VirtualFree(mem, 0, MEM_RELEASE);
    guarded_free(p);
#endif
}

void test_non_instrumented_unaffected() {
    void* m = std::malloc(128);
    expect(m != nullptr, "plain malloc still works");
    expect(!guarded_owns(m), "plain malloc block is not guarded");
    std::memset(m, 1, 128);
    std::free(m);
}

} // namespace

int main() {
    test_guard_alloc_free();
    test_valid_execution_no_fault();
    test_overflow_faults_on_guard();
    test_non_instrumented_unaffected();

    if (failures != 0) {
        std::cerr << failures << " memory-guard test(s) failed\n";
        return 1;
    }
    std::cout << "All memory guard tests passed\n";
    return 0;
}
