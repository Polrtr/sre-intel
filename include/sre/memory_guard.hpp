#pragma once

// Guard-page diagnostic allocator.
//
// Instrumented blocks are VirtualAlloc'ed with a PAGE_NOACCESS guard page
// directly after the accessible region. A write past the end faults on the
// guard, and the execution harness logs the exact writer RIP/RSP/registers,
// the faulting address, the writer's module/RVA and the owning block
// (base, requested size, reserved size, owner) to sre-memory-guard.log with
// an immediate flush.
//
// Only blocks allocated through this API are instrumented: the rest of the
// process's allocations are untouched. The guard never disables heap
// protections and never converts an exception into success.
//
// Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace sre {

struct GuardBlock {
    std::uint64_t base = 0;        // region base returned by VirtualAlloc
    std::uint64_t region_size = 0; // whole reservation (data pages + guard)
    std::uint64_t user = 0;        // pointer handed to the caller
    std::uint64_t requested = 0;   // requested size
    std::uint64_t guard_page = 0;  // address of the PAGE_NOACCESS page
    std::uint64_t owner = 0;       // return address of the caller
};

class MemoryGuard {
public:
    static MemoryGuard& instance();

    void set_log_path(const std::string& path);

    // Allocate `size` bytes ending at a guard page. Returns nullptr on
    // failure. Thread-safe.
    void* allocate(std::size_t size);

    // Release a block previously returned by allocate(). Returns false if the
    // pointer is not owned by the guard.
    bool release(void* p);

    bool owns(const void* p) const;

    std::size_t live_blocks() const;
    std::uint64_t faults() const;
    std::vector<GuardBlock> blocks() const;

    // Called by the exception harness when an access violation happens.
    // Logs and returns true when the fault address belongs to a guard page.
    bool check_fault(void* exception_pointers, std::uint64_t image_base);

private:
    MemoryGuard() = default;
    void log(const std::string& line);

    mutable std::mutex mutex_;
    std::unordered_map<std::uint64_t, GuardBlock> blocks_;
    std::string log_path_ = "sre-memory-guard.log";
    std::uint64_t faults_ = 0;
};

// Convenience wrappers recording the caller as the owner.
void* guarded_alloc(std::size_t size);
void guarded_free(void* p);
bool guarded_owns(const void* p);

} // namespace sre
