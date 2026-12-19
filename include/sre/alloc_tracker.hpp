#pragma once

// Live-allocation tracker for the title's memory APIs.
//
// Every allocator family the title uses (CRT malloc/free, HeapAlloc/HeapFree,
// VirtualAlloc/VirtualFree, XMemAlloc/XMemFree) is routed through a wrapper
// that keeps a registry of live blocks. A free is validated BEFORE it reaches
// the allocator, so the first corrupt operation is reported instead of the
// last ntdll heap failure.
//
// Detected: double free, free with the wrong allocator family, shifted
// pointers, and frees of blocks no known allocator produced. Events are
// written (and flushed) to `sre-alloc-events.log` immediately, so they
// survive a later fast-fail.
//
// Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace sre {

enum class AllocatorKind {
    Unknown = 0,
    Malloc,
    Calloc,
    Realloc,
    HeapAlloc,
    VirtualAlloc,
    XMem,
};

const char* allocator_name(AllocatorKind kind) noexcept;

// One detected memory error.
struct AllocEvent {
    std::string kind;   // "double_free", "allocator_mismatch", "foreign_free",
                        // "shifted_pointer", "untracked_free"
    std::uint64_t address = 0;
    std::uint64_t size = 0;
    AllocatorKind allocated_by = AllocatorKind::Unknown;
    AllocatorKind freed_by = AllocatorKind::Unknown;
    std::uint64_t caller = 0;   // return address inside the title/HLE
};

// Process-wide registry of live allocations and detected errors.
class AllocTracker {
public:
    static AllocTracker& instance();

    // Register a successful allocation.
    void record_alloc(std::uint64_t address, std::uint64_t size,
                      AllocatorKind kind, std::uint64_t caller);

    // Validate a free. Returns true when it is legitimate and must be
    // forwarded to the allocator; false when it is corrupt (the wrapper must
    // NOT free it). On the first corrupt free of each kind the block is kept
    // alive so execution can continue and the next barrier can be observed.
    bool check_free(std::uint64_t address, AllocatorKind freeing_kind,
                    std::uint64_t caller);

    // Mark a block freed (after a legitimate free).
    void record_free(std::uint64_t address);

    std::size_t live_count() const;
    std::vector<AllocEvent> events() const;

    // Path of the event log (default: sre-alloc-events.log).
    void set_log_path(const std::string& path);

    // Record and log an event from outside the tracker (e.g. heap validation).
    void report_public(const AllocEvent& event);

    // The allocator family that registered `address` (Unknown if untracked).
    AllocatorKind kind_of(std::uint64_t address) const;

private:
    AllocTracker() = default;

    struct Block {
        std::uint64_t size = 0;
        AllocatorKind kind = AllocatorKind::Unknown;
        bool freed = false;
    };

    void report(const AllocEvent& event);

    mutable std::mutex mutex_;
    std::unordered_map<std::uint64_t, Block> blocks_;
    std::vector<AllocEvent> events_;
    std::string log_path_ = "sre-alloc-events.log";
};

// Register the wrappers as HLE exports (by name) so the title's IAT slots for
// malloc/free/calloc/realloc/HeapAlloc/HeapFree/VirtualAlloc/VirtualFree are
// bound to them.
void register_alloc_tracker_hle();

// Wrappers (Windows ABI). Declared extern "C" with the exact SDK signatures.
extern "C" {
void* tracked_malloc(std::size_t size);
void tracked_free(void* p);
void* tracked_calloc(std::size_t count, std::size_t size);
void* tracked_realloc(void* p, std::size_t size);
void* tracked_HeapAlloc(void* heap, unsigned long flags, std::size_t bytes);
int tracked_HeapFree(void* heap, unsigned long flags, void* mem);
void* tracked_VirtualAlloc(void* address, std::size_t size,
                           unsigned long type, unsigned long protect);
int tracked_VirtualFree(void* address, std::size_t size, unsigned long type);
int tracked_VirtualProtect(void* address, std::size_t size,
                           unsigned long new_protect,
                           unsigned long* old_protect);
void* tracked_HeapCreate(unsigned long options, std::size_t initial,
                         std::size_t maximum);
}

} // namespace sre
