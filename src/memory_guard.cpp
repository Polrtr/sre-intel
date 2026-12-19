#include "sre/memory_guard.hpp"

#include <cstdio>
#include <cstring>

#ifdef _WIN32
#include <windows.h>
#endif

namespace sre {

namespace {
constexpr std::uint64_t k_page = 0x1000;
} // namespace

MemoryGuard& MemoryGuard::instance() {
    static MemoryGuard guard;
    return guard;
}

void MemoryGuard::set_log_path(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    log_path_ = path;
}

void MemoryGuard::log(const std::string& line) {
    // Flushed immediately: the entry must survive a later fast-fail.
    if (FILE* f = std::fopen(log_path_.c_str(), "a")) {
        std::fprintf(f, "%s\n", line.c_str());
        std::fflush(f);
        std::fclose(f);
    }
}

void* MemoryGuard::allocate(std::size_t size) {
    if (size == 0) return nullptr;
#ifdef _WIN32
    const std::uint64_t data_pages = (size + k_page - 1) / k_page;
    const std::uint64_t region_size = (data_pages + 1) * k_page;
    void* base = VirtualAlloc(nullptr, static_cast<std::size_t>(region_size),
                              MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!base) return nullptr;

    const std::uint64_t base_addr = reinterpret_cast<std::uint64_t>(base);
    const std::uint64_t guard = base_addr + data_pages * k_page;
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(guard), k_page, PAGE_NOACCESS,
                        &old)) {
        VirtualFree(base, 0, MEM_RELEASE);
        return nullptr;
    }

    // Place the block at the end of the accessible region, 16-byte aligned,
    // so an overflow hits the guard page immediately.
    std::uint64_t user = guard - size;
    user &= ~static_cast<std::uint64_t>(0xF);

    GuardBlock block;
    block.base = base_addr;
    block.region_size = region_size;
    block.user = user;
    block.requested = size;
    block.guard_page = guard;
    block.owner = reinterpret_cast<std::uint64_t>(__builtin_return_address(0));

    {
        std::lock_guard<std::mutex> lock(mutex_);
        blocks_[user] = block;
    }
    return reinterpret_cast<void*>(user);
#else
    (void)size;
    return nullptr;
#endif
}

bool MemoryGuard::release(void* p) {
    if (!p) return false;
    const std::uint64_t user = reinterpret_cast<std::uint64_t>(p);
    GuardBlock block;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = blocks_.find(user);
        if (it == blocks_.end()) return false;
        block = it->second;
        blocks_.erase(it);
    }
#ifdef _WIN32
    return VirtualFree(reinterpret_cast<void*>(block.base), 0, MEM_RELEASE) != 0;
#else
    return false;
#endif
}

bool MemoryGuard::owns(const void* p) const {
    if (!p) return false;
    const std::uint64_t user = reinterpret_cast<std::uint64_t>(p);
    std::lock_guard<std::mutex> lock(mutex_);
    return blocks_.count(user) != 0;
}

std::size_t MemoryGuard::live_blocks() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return blocks_.size();
}

std::uint64_t MemoryGuard::faults() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return faults_;
}

std::vector<GuardBlock> MemoryGuard::blocks() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<GuardBlock> out;
    out.reserve(blocks_.size());
    for (const auto& [user, b] : blocks_) {
        (void)user;
        out.push_back(b);
    }
    return out;
}

bool MemoryGuard::check_fault(void* exception_pointers,
                              std::uint64_t image_base) {
#ifdef _WIN32
    auto* info = static_cast<EXCEPTION_POINTERS*>(exception_pointers);
    if (!info || !info->ExceptionRecord) return false;
    const EXCEPTION_RECORD* rec = info->ExceptionRecord;
    if (rec->ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
        rec->ExceptionCode != EXCEPTION_GUARD_PAGE) {
        return false;
    }
    if (rec->NumberParameters < 2) return false;
    const std::uint64_t fault_addr =
        static_cast<std::uint64_t>(rec->ExceptionInformation[1]);

    GuardBlock owner;
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& [user, b] : blocks_) {
            (void)user;
            if (fault_addr >= b.guard_page &&
                fault_addr < b.guard_page + k_page) {
                owner = b;
                found = true;
                break;
            }
        }
        if (found) ++faults_;
    }
    if (!found) return false;

    const CONTEXT* ctx = info->ContextRecord;
    const std::uint64_t rip = ctx ? static_cast<std::uint64_t>(ctx->Rip) : 0;
    const std::uint64_t rsp = ctx ? static_cast<std::uint64_t>(ctx->Rsp) : 0;

    // Writer module and RVA.
    std::string module = "?";
    std::uint64_t rva = 0;
    if (rip) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(rip), &mbi, sizeof(mbi))) {
            const std::uint64_t alloc_base =
                reinterpret_cast<std::uint64_t>(mbi.AllocationBase);
            if (image_base && alloc_base == image_base) {
                module = "title";
                rva = rip - image_base;
            } else {
                char path[MAX_PATH] = {0};
                if (GetModuleFileNameA(reinterpret_cast<HMODULE>(alloc_base),
                                       path, MAX_PATH)) {
                    std::string p = path;
                    const auto pos = p.find_last_of("/\\");
                    module = pos == std::string::npos ? p : p.substr(pos + 1);
                }
            }
        }
    }

    char line[1024];
    std::snprintf(
        line, sizeof(line),
        "[guard_fault] fault=0x%llx rip=0x%llx rsp=0x%llx module=%s rva=0x%llx "
        "block_user=0x%llx requested=%llu region=%llu owner=0x%llx "
        "regs: rax=0x%llx rbx=0x%llx rcx=0x%llx rdx=0x%llx rsi=0x%llx rdi=0x%llx "
        "r8=0x%llx r9=0x%llx",
        static_cast<unsigned long long>(fault_addr),
        static_cast<unsigned long long>(rip),
        static_cast<unsigned long long>(rsp), module.c_str(),
        static_cast<unsigned long long>(rva),
        static_cast<unsigned long long>(owner.user),
        static_cast<unsigned long long>(owner.requested),
        static_cast<unsigned long long>(owner.region_size),
        static_cast<unsigned long long>(owner.owner),
        static_cast<unsigned long long>(ctx ? ctx->Rax : 0),
        static_cast<unsigned long long>(ctx ? ctx->Rbx : 0),
        static_cast<unsigned long long>(ctx ? ctx->Rcx : 0),
        static_cast<unsigned long long>(ctx ? ctx->Rdx : 0),
        static_cast<unsigned long long>(ctx ? ctx->Rsi : 0),
        static_cast<unsigned long long>(ctx ? ctx->Rdi : 0),
        static_cast<unsigned long long>(ctx ? ctx->R8 : 0),
        static_cast<unsigned long long>(ctx ? ctx->R9 : 0));

    {
        std::lock_guard<std::mutex> lock(mutex_);
        log(line);
    }
    return true;
#else
    (void)exception_pointers; (void)image_base;
    return false;
#endif
}

void* guarded_alloc(std::size_t size) {
    return MemoryGuard::instance().allocate(size);
}

void guarded_free(void* p) {
    (void)MemoryGuard::instance().release(p);
}

bool guarded_owns(const void* p) {
    return MemoryGuard::instance().owns(p);
}

} // namespace sre
