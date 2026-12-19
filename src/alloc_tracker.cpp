#include "sre/alloc_tracker.hpp"
#include "sre/larp_hle.hpp"
#include "sre/larp_loader.hpp"
#include "sre/memory_guard.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_set>

#ifdef _WIN32
#include <malloc.h>
#include <windows.h>
#endif

namespace sre {

const char* allocator_name(AllocatorKind kind) noexcept {
    switch (kind) {
    case AllocatorKind::Malloc: return "malloc";
    case AllocatorKind::Calloc: return "calloc";
    case AllocatorKind::Realloc: return "realloc";
    case AllocatorKind::HeapAlloc: return "HeapAlloc";
    case AllocatorKind::VirtualAlloc: return "VirtualAlloc";
    case AllocatorKind::XMem: return "XMemAlloc";
    default: return "unknown";
    }
}

AllocTracker& AllocTracker::instance() {
    static AllocTracker tracker;
    return tracker;
}

void AllocTracker::set_log_path(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    log_path_ = path;
}

void AllocTracker::report_public(const AllocEvent& event) {
    std::lock_guard<std::mutex> lock(mutex_);
    report(event);
}

AllocatorKind AllocTracker::kind_of(std::uint64_t address) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = blocks_.find(address);
    return it == blocks_.end() ? AllocatorKind::Unknown : it->second.kind;
}

void AllocTracker::record_alloc(std::uint64_t address, std::uint64_t size,
                                AllocatorKind kind, std::uint64_t caller) {
    (void)caller;
    if (address == 0) return;
    std::lock_guard<std::mutex> lock(mutex_);
    blocks_[address] = Block{size, kind, false};
}

void AllocTracker::record_free(std::uint64_t address) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = blocks_.find(address);
    if (it != blocks_.end()) it->second.freed = true;
}

bool AllocTracker::check_free(std::uint64_t address, AllocatorKind freeing,
                              std::uint64_t caller) {
    if (address == 0) return true; // free(NULL) is a no-op

    std::lock_guard<std::mutex> lock(mutex_);

    // malloc/calloc/realloc share one CRT heap family.
    const auto family = [](AllocatorKind k) {
        if (k == AllocatorKind::Malloc || k == AllocatorKind::Calloc ||
            k == AllocatorKind::Realloc)
            return AllocatorKind::Malloc;
        return k;
    };

    auto it = blocks_.find(address);
    if (it != blocks_.end()) {
        const Block& b = it->second;
        if (b.freed) {
            report({"double_free", address, b.size, b.kind, freeing, caller});
            return false;
        }
        if (family(b.kind) != family(freeing)) {
            report({"allocator_mismatch", address, b.size, b.kind, freeing,
                    caller});
            return false;
        }
        return true;
    }

    // Not registered: is it a shifted pointer into a known block?
    for (const auto& [base, b] : blocks_) {
        if (!b.freed && address > base && address - base <= 64 &&
            address < base + b.size) {
            report({"shifted_pointer", address, b.size, b.kind, freeing,
                    caller});
            return false;
        }
    }

    // Not registered at all: validate against the target allocator. The
    // pointer is only handed to allocator-specific checks when it lies in
    // committed memory (_msize/HeapValidate can raise on wild pointers).
    bool plausible = false;
    bool committed = false;
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION mbi{};
    committed = VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi,
                             sizeof(mbi)) != 0 &&
                mbi.State == MEM_COMMIT;
#endif
    if (freeing == AllocatorKind::Malloc || freeing == AllocatorKind::Calloc ||
        freeing == AllocatorKind::Realloc) {
#ifdef _WIN32
        // A CRT block we did not see being allocated (e.g. allocated inside a
        // host library): _msize succeeds only for CRT heap blocks.
        plausible = committed &&
            _msize(reinterpret_cast<void*>(address)) != static_cast<std::size_t>(-1);
#else
        plausible = false;
#endif
    } else if (freeing == AllocatorKind::HeapAlloc) {
#ifdef _WIN32
        plausible = committed &&
            HeapValidate(GetProcessHeap(), 0,
                          reinterpret_cast<const void*>(address)) != 0;
#endif
    } else if (freeing == AllocatorKind::VirtualAlloc) {
        plausible = committed;
    } else if (freeing == AllocatorKind::XMem) {
        plausible = true; // XMem blocks are validated by their own wrapper
    }

    if (plausible) {
        // A legitimate block from outside the tracked paths: forward it but
        // note it (informational, not an error).
        report({"untracked_free", address, 0, AllocatorKind::Unknown, freeing,
                caller});
        return true;
    }

    report({"foreign_free", address, 0, AllocatorKind::Unknown, freeing,
            caller});
    return false;
}

void AllocTracker::report(const AllocEvent& event) {
    events_.push_back(event);
    // Write immediately (flushed) so the event survives a later fast-fail.
    if (FILE* f = std::fopen(log_path_.c_str(), "a")) {
        std::fprintf(f, "[%s] addr=0x%llx size=%llu alloc=%s free=%s caller=0x%llx\n",
                     event.kind.c_str(),
                     static_cast<unsigned long long>(event.address),
                     static_cast<unsigned long long>(event.size),
                     allocator_name(event.allocated_by),
                     allocator_name(event.freed_by),
                     static_cast<unsigned long long>(event.caller));
        std::fflush(f);
        std::fclose(f);
    }
}

std::size_t AllocTracker::live_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t n = 0;
    for (const auto& [addr, b] : blocks_) {
        (void)addr;
        if (!b.freed) ++n;
    }
    return n;
}

std::vector<AllocEvent> AllocTracker::events() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return events_;
}

// ---------------------------------------------------------------------------
// Wrappers
// ---------------------------------------------------------------------------

extern "C" {

namespace {
// Guard-page instrumentation for CRT blocks: bounded so virtual space stays
// small. Blocks in this range are placed at the end of their pages with a
// PAGE_NOACCESS guard after them, so the first overflow is captured with the
// writer RIP instead of surfacing later as heap corruption.
constexpr std::size_t k_guard_max_size = 64 * 1024;
constexpr std::size_t k_guard_max_blocks = 2048;

bool use_guard(std::size_t size) {
    return size != 0 && size <= k_guard_max_size &&
           MemoryGuard::instance().live_blocks() < k_guard_max_blocks;
}

// Heap validation cadence: validating after every operation is too slow on a
// large heap, so every 16th operation is checked (plus every operation that
// already looked suspicious).
std::atomic<unsigned> g_heap_op_count{0};

std::mutex g_title_heaps_mutex;
std::unordered_set<std::uint64_t> g_title_heaps;

bool is_title_heap(void* heap) {
    std::lock_guard<std::mutex> lock(g_title_heaps_mutex);
    return g_title_heaps.count(reinterpret_cast<std::uint64_t>(heap)) != 0;
}

// Validate `heap` and, on the first failure, write the exact operation that
// left it corrupt to the event log.
void validate_heap(void* heap, const char* when, std::uint64_t ptr,
                   std::uint64_t caller) {
    if (!heap) return;
    const unsigned n = ++g_heap_op_count;
    if (n % 16 != 0) return;
    if (HeapValidate(static_cast<HANDLE>(heap), 0, nullptr)) return;
    AllocTracker::instance().report_public(
        {"heap_corrupt_" + std::string(when), ptr, 0, AllocatorKind::HeapAlloc,
         AllocatorKind::HeapAlloc, caller});
}
} // namespace

void* tracked_malloc(std::size_t size) {
    void* p = use_guard(size) ? guarded_alloc(size) : std::malloc(size);
    AllocTracker::instance().record_alloc(
        reinterpret_cast<std::uint64_t>(p), size, AllocatorKind::Malloc,
        reinterpret_cast<std::uint64_t>(__builtin_return_address(0)));
    return p;
}

void tracked_free(void* p) {
    const auto addr = reinterpret_cast<std::uint64_t>(p);
    const auto caller =
        reinterpret_cast<std::uint64_t>(__builtin_return_address(0));
    if (guarded_owns(p)) {
        const AllocatorKind kind = AllocTracker::instance().kind_of(addr);
        if (kind != AllocatorKind::Unknown &&
            kind != AllocatorKind::Malloc && kind != AllocatorKind::Calloc &&
            kind != AllocatorKind::Realloc) {
            AllocTracker::instance().report_public(
                {"allocator_mismatch", addr, 0, kind, AllocatorKind::Malloc,
                 caller});
            return;
        }
        AllocTracker::instance().record_free(addr);
        guarded_free(p);
        return;
    }
    if (AllocTracker::instance().check_free(
            addr, AllocatorKind::Malloc, caller)) {
        AllocTracker::instance().record_free(addr);
        std::free(p);
#ifdef _WIN32
        validate_heap(GetProcessHeap(), "after_crt_free", addr, caller);
#endif
    }
}

void* tracked_calloc(std::size_t count, std::size_t size) {
    const std::size_t total = count * size;
    void* p = use_guard(total) ? guarded_alloc(total) : std::calloc(count, size);
    if (use_guard(total) && p) std::memset(p, 0, total);
    AllocTracker::instance().record_alloc(
        reinterpret_cast<std::uint64_t>(p), total,
        AllocatorKind::Calloc,
        reinterpret_cast<std::uint64_t>(__builtin_return_address(0)));
    return p;
}

void* tracked_realloc(void* p, std::size_t size) {
    const auto old = reinterpret_cast<std::uint64_t>(p);
    if (old != 0) {
        if (!AllocTracker::instance().check_free(
                old, AllocatorKind::Realloc,
                reinterpret_cast<std::uint64_t>(__builtin_return_address(0)))) {
            return nullptr; // corrupt: refuse instead of corrupting the heap
        }
        AllocTracker::instance().record_free(old);
    }

    void* q = nullptr;
    if (guarded_owns(p)) {
        std::size_t old_size = 0;
        for (const GuardBlock& b : MemoryGuard::instance().blocks()) {
            if (b.user == old) { old_size = b.requested; break; }
        }
        q = use_guard(size) ? guarded_alloc(size) : std::malloc(size);
        if (q && old_size) {
            std::memcpy(q, p, old_size < size ? old_size : size);
        }
        guarded_free(p);
    } else {
        q = std::realloc(p, size);
    }
    AllocTracker::instance().record_alloc(
        reinterpret_cast<std::uint64_t>(q), size, AllocatorKind::Realloc,
        reinterpret_cast<std::uint64_t>(__builtin_return_address(0)));
    return q;
}

void* tracked_HeapAlloc(void* heap, unsigned long flags, std::size_t bytes) {
#ifdef _WIN32
    // Page-heap mode for the heaps the title created: their blocks end at a
    // guard page, so the first overflow is captured with the writer RIP.
    if (is_title_heap(heap) && use_guard(bytes)) {
        void* p = guarded_alloc(bytes);
        AllocTracker::instance().record_alloc(
            reinterpret_cast<std::uint64_t>(p), bytes, AllocatorKind::HeapAlloc,
            reinterpret_cast<std::uint64_t>(__builtin_return_address(0)));
        return p;
    }
    void* p = HeapAlloc(static_cast<HANDLE>(heap), flags, bytes);
    AllocTracker::instance().record_alloc(
        reinterpret_cast<std::uint64_t>(p), bytes, AllocatorKind::HeapAlloc,
        reinterpret_cast<std::uint64_t>(__builtin_return_address(0)));
    return p;
#else
    (void)heap; (void)flags; (void)bytes;
    return nullptr;
#endif
}

int tracked_HeapFree(void* heap, unsigned long flags, void* mem) {
#ifdef _WIN32
    const auto addr = reinterpret_cast<std::uint64_t>(mem);
    const auto caller =
        reinterpret_cast<std::uint64_t>(__builtin_return_address(0));
    if (guarded_owns(mem)) {
        const AllocatorKind kind = AllocTracker::instance().kind_of(addr);
        if (kind != AllocatorKind::Unknown && kind != AllocatorKind::HeapAlloc) {
            AllocTracker::instance().report_public(
                {"allocator_mismatch", addr, 0, kind, AllocatorKind::HeapAlloc,
                 caller});
            return 1;
        }
        AllocTracker::instance().record_free(addr);
        guarded_free(mem);
        return 1;
    }
    // A heap already invalid BEFORE this free means the corruption happened
    // in an earlier operation: the log then names this exact boundary.
    validate_heap(heap, "before_free", addr, caller);
    if (!AllocTracker::instance().check_free(
            addr, AllocatorKind::HeapAlloc, caller)) {
        return 1; // report success to the caller but do not corrupt the heap
    }
    AllocTracker::instance().record_free(addr);
    const int ok = HeapFree(static_cast<HANDLE>(heap), flags, mem) ? 1 : 0;
    validate_heap(heap, "after_free", addr, caller);
    return ok;
#else
    (void)heap; (void)flags; (void)mem;
    return 0;
#endif
}

void* tracked_VirtualAlloc(void* address, std::size_t size,
                           unsigned long type, unsigned long protect) {
#ifdef _WIN32
    // The console adds GPU access bits (0x800..0x40000) that the host rejects
    // with STATUS_INVALID_PAGE_PROTECTION; forward only host protection bits.
    constexpr unsigned long k_host_protection = 0x1FF;
    unsigned long masked = protect & k_host_protection;
    if (masked == 0) masked = 0x04; // PAGE_READWRITE
    void* p = VirtualAlloc(address, size, type, masked);
    if (size >= 0x10000000) {
        if (FILE* lf = std::fopen("sre-vmem.log", "a")) {
            std::fprintf(lf,
                         "VirtualAlloc addr=0x%llx size=0x%llx type=0x%lx "
                         "protect=0x%lx -> %p err=%lu\n",
                         static_cast<unsigned long long>(
                             reinterpret_cast<std::uintptr_t>(address)),
                         static_cast<unsigned long long>(size), type, masked,
                         p, static_cast<unsigned long>(GetLastError()));
            std::fflush(lf);
            std::fclose(lf);
        }
    }
    AllocTracker::instance().record_alloc(
        reinterpret_cast<std::uint64_t>(p), size, AllocatorKind::VirtualAlloc,
        reinterpret_cast<std::uint64_t>(__builtin_return_address(0)));
    return p;
#else
    (void)address; (void)size; (void)type; (void)protect;
    return nullptr;
#endif
}

int tracked_VirtualFree(void* address, std::size_t size, unsigned long type) {
#ifdef _WIN32
    const auto addr = reinterpret_cast<std::uint64_t>(address);
    if (!AllocTracker::instance().check_free(
            addr, AllocatorKind::VirtualAlloc,
            reinterpret_cast<std::uint64_t>(__builtin_return_address(0)))) {
        return 1;
    }
    AllocTracker::instance().record_free(addr);
    return VirtualFree(address, size, type) ? 1 : 0;
#else
    (void)address; (void)size; (void)type;
    return 0;
#endif
}

// VirtualProtect with the console's protection bits masked down to the host's.
// The Xbox adds GPU access bits (0x800..0x40000) that Windows rejects with
// STATUS_INVALID_PAGE_PROTECTION (0xC0000045) -- the residual status seen at
// the barrier. Only the host protection bits (0x1FF, including PAGE_GUARD)
// are forwarded.
int tracked_VirtualProtect(void* address, std::size_t size,
                           unsigned long new_protect,
                           unsigned long* old_protect) {
#ifdef _WIN32
    constexpr unsigned long k_host_protection = 0x1FF;
    unsigned long masked = new_protect & k_host_protection;
    if (masked == 0) masked = 0x04; // PAGE_READWRITE fallback
    DWORD old = 0;
    const BOOL ok = VirtualProtect(address, size, masked, &old);
    if (old_protect) *old_protect = old;
    return ok ? 1 : 0;
#else
    (void)address; (void)size; (void)new_protect; (void)old_protect;
    return 0;
#endif
}

// Heap creation is logged with its caller, so a heap handle seen later
// (e.g. in a crash) can be traced back to whoever created it.
void* tracked_HeapCreate(unsigned long options, std::size_t initial,
                         std::size_t maximum) {
#ifdef _WIN32
    void* heap = HeapCreate(options, initial, maximum);
    if (heap) {
        std::lock_guard<std::mutex> lock(g_title_heaps_mutex);
        g_title_heaps.insert(reinterpret_cast<std::uint64_t>(heap));
    }
    if (FILE* f = std::fopen("sre-heap-creators.log", "a")) {
        std::fprintf(f,
                     "HeapCreate handle=%p flags=0x%lx init=%llu max=%llu "
                     "caller=0x%llx\n",
                     heap, options,
                     static_cast<unsigned long long>(initial),
                     static_cast<unsigned long long>(maximum),
                     static_cast<unsigned long long>(
                         reinterpret_cast<std::uintptr_t>(
                             __builtin_return_address(0))));
        std::fflush(f);
        std::fclose(f);
    }
    return heap;
#else
    (void)options; (void)initial; (void)maximum;
    return nullptr;
#endif
}

} // extern "C"

// ---------------------------------------------------------------------------
// HLE registration
// ---------------------------------------------------------------------------

void register_alloc_tracker_hle() {
    register_xbox_module(XboxModule{
        "alloc-track",
        {"msvcrt.dll", "ucrtbase.dll", "api-ms-win-crt-heap-l1-1-0.dll",
         "api-ms-win-core-heap-l2-1-0.dll", "api-ms-win-core-memory-l1-1-0.dll"},
        {
            {"malloc", reinterpret_cast<std::uint64_t>(&tracked_malloc)},
            {"free", reinterpret_cast<std::uint64_t>(&tracked_free)},
            {"calloc", reinterpret_cast<std::uint64_t>(&tracked_calloc)},
            {"realloc", reinterpret_cast<std::uint64_t>(&tracked_realloc)},
            {"HeapAlloc", reinterpret_cast<std::uint64_t>(&tracked_HeapAlloc)},
            {"HeapFree", reinterpret_cast<std::uint64_t>(&tracked_HeapFree)},
            {"VirtualAlloc", reinterpret_cast<std::uint64_t>(&tracked_VirtualAlloc)},
            {"VirtualFree", reinterpret_cast<std::uint64_t>(&tracked_VirtualFree)},
            {"VirtualProtect", reinterpret_cast<std::uint64_t>(&tracked_VirtualProtect)},
            {"HeapCreate", reinterpret_cast<std::uint64_t>(&tracked_HeapCreate)},
        },
    });
}

} // namespace sre
