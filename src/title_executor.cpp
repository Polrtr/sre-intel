#include "sre/title_executor.hpp"
#include "sre/larp_hle.hpp"
#include "sre/memory_guard.hpp"
#include "sre/tls_redirect.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>

#ifdef _WIN32
#include <windows.h>
#include <winternl.h>
#endif

namespace sre {

std::string ExecutionReport::summary() const {
    std::ostringstream os;
    os << "reached_entry=" << (reached_entry ? "yes" : "no")
       << " completed=" << (completed ? "yes" : "no")
       << " faulted=" << (faulted ? "yes" : "no")
       << " timed_out=" << (timed_out ? "yes" : "no")
       << " slot_writes=" << slot_writes.size();
    if (faulted) {
        os << " exception=0x" << std::hex << exception_status << std::dec
           << " fault_va=0x" << std::hex << fault_address
           << " fault_rva=0x" << fault_rva;
        if (exception_status == 0xC0000005u) {
            os << " access_va=0x" << std::hex << access_address;
        }
        os << " caller_rva=0x" << caller_rva << std::dec;
    }
    if (completed) os << " return=0x" << std::hex << return_value << std::dec;
    return os.str();
}

#ifdef _WIN32

namespace {

// Shared state for the single in-flight guarded run (the harness runs one at
// a time; CTest tests are sequential).
std::mutex g_run_mutex;
std::uint64_t g_image_base = 0;
bool g_reached = false;
std::uint32_t g_exception = 0;
std::uint64_t g_fault_addr = 0;
std::uint64_t g_access_addr = 0;
std::uint64_t g_caller_addr = 0;
std::atomic<bool> g_started{false};
std::int64_t g_return = 0;

// TLS state for the manually mapped title: a real allocated slot and the
// per-thread block published at that slot before the entry runs.
DWORD g_tls_index = TLS_OUT_OF_INDEXES;
void* g_tls_block = nullptr;
DWORD g_worker_thread_id = 0;
std::uint64_t g_tls_thunks = 0;

// When SRE_SKIP_INT3=1, a breakpoint exception (int3) is logged and stepped
// over like a debugger does. Off by default: an int3 otherwise ends the run.
bool g_skip_int3 = false;
std::uint64_t g_int3_count = 0;

// Write-watch state: pages made non-writable for the run, and where the
// captured writes are collected.
struct WatchedPage {
    std::uint64_t page = 0;
    DWORD old_protect = 0;
    bool unarmed = false;
};
std::vector<WatchedPage> g_watched_pages;
std::vector<SlotWrite>* g_writes = nullptr;
std::vector<std::uint64_t> g_backtrace;

// Set by record_title_abort() from an HLE abort/terminate stub.
std::atomic<bool> g_aborted{false};
std::uint64_t g_abort_caller = 0;
std::vector<std::uint64_t> g_abort_frames;

// Walk the faulting stack using the image's .pdata unwind information
// (registered with RtlAddFunctionTable by the runtime before the run).
void walk_stack(CONTEXT ctx) {
    for (int i = 0; i < 24; ++i) {
        DWORD64 fn_base = 0;
        PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &fn_base, nullptr);
        if (fn) {
            PVOID handler_data = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(0, fn_base, ctx.Rip, fn, &ctx, &handler_data,
                             &establisher, nullptr);
        } else {
            // Leaf function: the return address is at RSP.
            if (!ctx.Rsp) break;
            ctx.Rip = *reinterpret_cast<const DWORD64*>(ctx.Rsp);
            ctx.Rsp += 8;
        }
        if (ctx.Rip == 0) break;
        g_backtrace.push_back(static_cast<std::uint64_t>(ctx.Rip));
    }
}

// Human name of the module containing `rip` ("title" for the mapped image).
std::string module_of(std::uint64_t rip, std::uint64_t image_base) {
    if (rip == 0) return "?";
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<LPCVOID>(rip), &mbi, sizeof(mbi)) == 0)
        return "?";
    const std::uint64_t alloc_base =
        reinterpret_cast<std::uint64_t>(mbi.AllocationBase);
    if (image_base != 0 && alloc_base == image_base) return "title";
    char path[MAX_PATH] = {0};
    if (GetModuleFileNameA(reinterpret_cast<HMODULE>(mbi.AllocationBase),
                           path, MAX_PATH)) {
        std::string p = path;
        const auto pos = p.find_last_of("/\\");
        return pos == std::string::npos ? p : p.substr(pos + 1);
    }
    return "?";
}

// Enumerate the process heaps at a fault and record their validity, so a
// corrupt heap seen by ntdll can be identified (and matched against
// sre-heap-creators.log).
void log_process_heaps(std::uint64_t fault_va) {
    HANDLE heaps[64] = {};
    const DWORD n = GetProcessHeaps(64, heaps);
    if (FILE* f = std::fopen("sre-crash-heaps.log", "a")) {
        std::fprintf(f, "--- fault=0x%llx: %lu heaps ---\n",
                     static_cast<unsigned long long>(fault_va), n);
        for (DWORD i = 0; i < n; ++i) {
            std::fprintf(f, "  heap[%lu]=%p validate=%d\n", i, heaps[i],
                         HeapValidate(heaps[i], 0, nullptr));
        }
        std::fflush(f);
        std::fclose(f);
    }
}

// Wide strings on the faulting stack that look like paths or module names:
// the innermost host frames may hold the path a host DLL tried to open.
void log_stack_strings(std::FILE* f, std::uint64_t rsp, std::size_t span) {
    std::vector<std::wstring> found;
    std::vector<std::uint8_t> page(0x1000);
    for (std::size_t off = 0; off < span; off += page.size()) {
        SIZE_T got = 0;
        if (!ReadProcessMemory(GetCurrentProcess(),
                               reinterpret_cast<LPCVOID>(rsp + off),
                               page.data(), page.size(), &got) ||
            got < 2) {
            continue;
        }
        const wchar_t* w = reinterpret_cast<const wchar_t*>(page.data());
        const std::size_t n = got / 2;
        std::size_t i = 0;
        while (i < n) {
            std::size_t j = i;
            while (j < n && w[j] >= 32 && w[j] <= 126) ++j;
            if (j - i >= 6) {
                std::wstring s(w + i, j - i);
                if (s.find(L".config") != std::wstring::npos ||
                    s.find(L":\\") != std::wstring::npos ||
                    s.find(L".xml") != std::wstring::npos ||
                    s.find(L".dll") != std::wstring::npos) {
                    bool dup = false;
                    for (const auto& e : found) dup = dup || e == s;
                    if (!dup) found.push_back(std::move(s));
                }
            }
            i = j + 1;
        }
    }
    std::size_t shown = 0;
    for (const auto& s : found) {
        if (shown++ == 20) break;
        std::fprintf(f, "stack_str: %ls\n", s.c_str());
    }
}

// ASCII strings pointed to by the faulting registers: a missing subsystem is
// often named by a string argument (e.g. rdx) that never reaches the stack.
void log_register_strings(std::FILE* f, const CONTEXT* ctx) {
    const struct {
        const char* name;
        std::uint64_t value;
    } regs[] = {
        {"rax", ctx->Rax}, {"rbx", ctx->Rbx}, {"rcx", ctx->Rcx},
        {"rdx", ctx->Rdx}, {"rsi", ctx->Rsi}, {"rdi", ctx->Rdi},
        {"rbp", ctx->Rbp}, {"r8", ctx->R8},   {"r9", ctx->R9},
        {"r10", ctx->R10}, {"r11", ctx->R11}, {"r12", ctx->R12},
        {"r13", ctx->R13}, {"r14", ctx->R14}, {"r15", ctx->R15},
    };
    for (const auto& r : regs) {
        if (r.value == 0) continue;
        char buffer[256] = {};
        SIZE_T got = 0;
        if (!ReadProcessMemory(GetCurrentProcess(),
                               reinterpret_cast<LPCVOID>(r.value), buffer,
                               sizeof(buffer) - 1, &got) ||
            got < 4) {
            continue;
        }
        // Every printable run in the window: related names (URI schemes,
        // subsystem names) are often stored next to each other.
        std::size_t i = 0;
        int shown = 0;
        while (i < got && shown < 4) {
            std::size_t j = i;
            while (j < got && buffer[j] >= 32 && buffer[j] <= 126) ++j;
            if (j - i >= 6) {
                std::fprintf(f, "reg_%s+0x%zx_str: %.*s\n", r.name, i,
                             static_cast<int>(j - i), buffer + i);
                ++shown;
            }
            i = j + 1;
        }
    }
}

// Follows a device chain: while the object's first qword is a title vtable,
// print it and continue through its +8 field (thin wrappers forward there).
void log_object_chain(std::FILE* f, std::uint64_t object, int max_depth) {
    for (int depth = 0; depth < max_depth && object != 0; ++depth) {
        std::uint64_t fields[8] = {};
        SIZE_T got = 0;
        if (!ReadProcessMemory(GetCurrentProcess(),
                               reinterpret_cast<LPCVOID>(object), fields,
                               sizeof(fields), &got) ||
            got < sizeof(fields)) {
            break;
        }
        if (module_of(fields[0], g_image_base) != "title") break;
        std::fprintf(f, "  chain[%d] obj=0x%llx vtable=0x%llx",
                     depth, static_cast<unsigned long long>(object),
                     static_cast<unsigned long long>(fields[0]));
        for (int i = 1; i < 8; ++i) {
            std::fprintf(f, " f%d=0x%llx", i,
                         static_cast<unsigned long long>(fields[i]));
        }
        std::fputc('\n', f);
        object = fields[1];
    }
}

// Object fields pointed to by registers: a register that points at memory
// whose first qword is a title code pointer is a C++ object. Dump its first
// fields and, for each field that points at readable memory, the ASCII/UTF-16
// string or the nested vtable it holds. This is how a device chain (and the
// name a mount was created with) is read from a fault without patching the
// title.
void log_object_fields(std::FILE* f, const CONTEXT* ctx) {
    const struct {
        const char* name;
        std::uint64_t value;
    } regs[] = {
        {"rax", ctx->Rax}, {"rbx", ctx->Rbx}, {"rcx", ctx->Rcx},
        {"rdx", ctx->Rdx}, {"rsi", ctx->Rsi}, {"rdi", ctx->Rdi},
        {"rbp", ctx->Rbp}, {"r8", ctx->R8},   {"r9", ctx->R9},
        {"r10", ctx->R10}, {"r11", ctx->R11}, {"r12", ctx->R12},
        {"r13", ctx->R13}, {"r14", ctx->R14}, {"r15", ctx->R15},
    };
    for (const auto& r : regs) {
        if (r.value == 0) continue;
        std::uint64_t fields[8] = {};
        SIZE_T got = 0;
        if (!ReadProcessMemory(GetCurrentProcess(),
                               reinterpret_cast<LPCVOID>(r.value), fields,
                               sizeof(fields), &got) ||
            got < sizeof(fields)) {
            continue;
        }
        if (module_of(fields[0], g_image_base) != "title") continue;
        std::fprintf(f, "obj_%s=0x%llx vtable=0x%llx\n", r.name,
                     static_cast<unsigned long long>(r.value),
                     static_cast<unsigned long long>(fields[0]));
        std::uint64_t nested_objects[2] = {};
        int nested_count = 0;
        for (int i = 1; i < 8; ++i) {
            const std::uint64_t field = fields[i];
            std::fprintf(f, "  +0x%02x=0x%llx", i * 8,
                         static_cast<unsigned long long>(field));
            if (field != 0) {
                std::uint64_t nested = 0;
                SIZE_T ngot = 0;
                if (ReadProcessMemory(GetCurrentProcess(),
                                      reinterpret_cast<LPCVOID>(field),
                                      &nested, sizeof(nested), &ngot) &&
                    ngot == sizeof(nested) &&
                    module_of(nested, g_image_base) == "title") {
                    std::fprintf(f, " nested_vtable=0x%llx",
                                 static_cast<unsigned long long>(nested));
                    if (nested_count < 2) nested_objects[nested_count++] = field;
                } else {
                    // Plain data object: its first qwords often hold a size or
                    // a buffer pointer (e.g. a file object's size at +8).
                    std::uint64_t data[4] = {};
                    SIZE_T dgot = 0;
                    if (ReadProcessMemory(GetCurrentProcess(),
                                          reinterpret_cast<LPCVOID>(field),
                                          data, sizeof(data), &dgot) &&
                        dgot == sizeof(data)) {
                        std::fprintf(f, " data=[0x%llx,0x%llx,0x%llx,0x%llx]",
                                     static_cast<unsigned long long>(data[0]),
                                     static_cast<unsigned long long>(data[1]),
                                     static_cast<unsigned long long>(data[2]),
                                     static_cast<unsigned long long>(data[3]));
                    }
                }
                char buf[65] = {};
                SIZE_T sgot = 0;
                if (ReadProcessMemory(GetCurrentProcess(),
                                      reinterpret_cast<LPCVOID>(field), buf,
                                      sizeof(buf) - 1, &sgot) &&
                    sgot > 0) {
                    std::size_t len = 0;
                    while (len < sgot && buf[len] >= 32 && buf[len] <= 126) {
                        ++len;
                    }
                    if (len >= 4) {
                        std::fprintf(f, " ascii=\"%.*s\"",
                                     static_cast<int>(len), buf);
                    }
                    wchar_t wide[33] = {};
                    std::memcpy(wide, buf, sizeof(wide) - sizeof(wchar_t));
                    std::size_t wlen = 0;
                    while (wlen < 32 && wide[wlen] >= 32 &&
                           wide[wlen] <= 126) {
                        ++wlen;
                    }
                    if (wlen >= 4) {
                        std::fprintf(f, " utf16=\"");
                        for (std::size_t k = 0; k < wlen; ++k) {
                            std::fputc(static_cast<int>(wide[k]), f);
                        }
                        std::fputc('"', f);
                    }
                }
            }
            std::fputc('\n', f);
        }
        for (int i = 0; i < nested_count; ++i) {
            log_object_chain(f, nested_objects[i], 5);
        }
    }
}

// Memory region state at `addr`, for the fault log.
std::string region_of(std::uint64_t addr) {
    if (addr == 0) return "none";
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0) {
        return "unmapped";
    }
    char buf[160];
    std::snprintf(buf, sizeof(buf),
                  "state=0x%lx protect=0x%lx alloc=0x%llx size=0x%llx",
                  static_cast<unsigned long>(mbi.State),
                  static_cast<unsigned long>(mbi.Protect),
                  static_cast<unsigned long long>(
                      reinterpret_cast<std::uint64_t>(mbi.AllocationBase)),
                  static_cast<unsigned long long>(mbi.RegionSize));
    return buf;
}

// Logs the full register state at a fatal fault (the report only carries the
// instruction and access addresses, but the next barrier usually needs the
// values that produced them).
void log_fault_context(const EXCEPTION_RECORD* rec, const CONTEXT* ctx) {
    if (!ctx) return;
    if (FILE* f = std::fopen("sre-fault.log", "a")) {
        const unsigned long long access =
            (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
             rec->NumberParameters >= 2)
                ? static_cast<unsigned long long>(rec->ExceptionInformation[1])
                : 0ull;
        std::fprintf(f,
                     "--- exception=0x%08lx rip=0x%llx rsp=0x%llx "
                     "access=0x%llx params=%lu ---\n",
                     static_cast<unsigned long>(rec->ExceptionCode),
                     static_cast<unsigned long long>(ctx->Rip),
                     static_cast<unsigned long long>(ctx->Rsp), access,
                     static_cast<unsigned long>(rec->NumberParameters));
        for (DWORD i = 0; i < rec->NumberParameters && i < 15; ++i) {
            std::fprintf(f, "info[%lu]=0x%llx\n",
                         static_cast<unsigned long>(i),
                         static_cast<unsigned long long>(
                             rec->ExceptionInformation[i]));
        }
        std::fprintf(f, "rip_module=%s access_module=%s\n",
                     module_of(ctx->Rip, g_image_base).c_str(),
                     module_of(access, g_image_base).c_str());
        std::fprintf(f,
                     "tls_block=0x%llx tls_block_is_rax=%d tid=%lu "
                     "worker_tid=%lu tls_slot=0x%llx slot_is_block=%d\n",
                     static_cast<unsigned long long>(
                         reinterpret_cast<std::uint64_t>(g_tls_block)),
                     g_tls_block == reinterpret_cast<void*>(ctx->Rax) ? 1 : 0,
                     static_cast<unsigned long>(GetCurrentThreadId()),
                     static_cast<unsigned long>(g_worker_thread_id),
                     static_cast<unsigned long long>(
                         reinterpret_cast<std::uint64_t>(
                             TlsGetValue(g_tls_index))),
                     TlsGetValue(g_tls_index) == g_tls_block ? 1 : 0);
        std::fprintf(f, "tls_index=%lu tls_thunks=0x%llx\n",
                     static_cast<unsigned long>(g_tls_index),
                     static_cast<unsigned long long>(g_tls_thunks));
        {
            // Raw read of the thread's TLS array slot: the thunk indexes the
            // array directly, so this is what the title sees.
            std::uint64_t tls_array = 0;
            __asm__ __volatile__("movq %%gs:0x58, %0" : "=r"(tls_array));
            const std::uint64_t raw_slot =
                (tls_array && g_tls_index < 64)
                    ? reinterpret_cast<const std::uint64_t*>(tls_array)
                          [g_tls_index]
                    : 0;
            std::fprintf(f,
                         "raw_tls_array=0x%llx raw_slot=0x%llx "
                         "raw_slot_is_block=%d\n",
                         static_cast<unsigned long long>(tls_array),
                         static_cast<unsigned long long>(raw_slot),
                         raw_slot == reinterpret_cast<std::uint64_t>(
                                          g_tls_block)
                             ? 1
                             : 0);
            // The TEB keeps the first 64 slots inline; ThreadLocalStoragePointer
            // may point elsewhere. Log both so the thunk's target is known.
            std::uint64_t teb = 0;
            __asm__ __volatile__("movq %%gs:0x30, %0" : "=r"(teb));
            const std::uint64_t inline_slot =
                (teb && g_tls_index < 64)
                    ? *reinterpret_cast<const std::uint64_t*>(
                          teb + 0x1480 + static_cast<std::uint64_t>(g_tls_index) * 8)
                    : 0;
            std::fprintf(f,
                         "teb=0x%llx tls_slots_addr=0x%llx inline_slot=0x%llx "
                         "inline_slot_is_block=%d\n",
                         static_cast<unsigned long long>(teb),
                         static_cast<unsigned long long>(teb + 0x1480),
                         static_cast<unsigned long long>(inline_slot),
                         inline_slot == reinterpret_cast<std::uint64_t>(
                                            g_tls_block)
                             ? 1
                             : 0);
        }
        if (g_tls_thunks != 0) {
            std::uint8_t thunks[128] = {};
            SIZE_T tgot = 0;
            if (ReadProcessMemory(GetCurrentProcess(),
                                  reinterpret_cast<LPCVOID>(g_tls_thunks),
                                  thunks, sizeof(thunks), &tgot) &&
                tgot) {
                std::fprintf(f, "thunks:");
                for (SIZE_T i = 0; i < tgot; ++i)
                    std::fprintf(f, " %02x", thunks[i]);
                std::fprintf(f, "\n");
            }
        }
        std::fprintf(f,
                     "rax=0x%llx rbx=0x%llx rcx=0x%llx rdx=0x%llx "
                     "rsi=0x%llx rdi=0x%llx rbp=0x%llx "
                     "r8=0x%llx r9=0x%llx r10=0x%llx r11=0x%llx "
                     "r12=0x%llx r13=0x%llx r14=0x%llx r15=0x%llx\n",
                     static_cast<unsigned long long>(ctx->Rax),
                     static_cast<unsigned long long>(ctx->Rbx),
                     static_cast<unsigned long long>(ctx->Rcx),
                     static_cast<unsigned long long>(ctx->Rdx),
                     static_cast<unsigned long long>(ctx->Rsi),
                     static_cast<unsigned long long>(ctx->Rdi),
                     static_cast<unsigned long long>(ctx->Rbp),
                     static_cast<unsigned long long>(ctx->R8),
                     static_cast<unsigned long long>(ctx->R9),
                     static_cast<unsigned long long>(ctx->R10),
                     static_cast<unsigned long long>(ctx->R11),
                     static_cast<unsigned long long>(ctx->R12),
                     static_cast<unsigned long long>(ctx->R13),
                     static_cast<unsigned long long>(ctx->R14),
                     static_cast<unsigned long long>(ctx->R15));
        std::fprintf(f, "access_region: %s\n",
                     region_of(access).c_str());
        std::fprintf(f, "rax_region: %s\n", region_of(ctx->Rax).c_str());
        log_register_strings(f, ctx);
        log_object_fields(f, ctx);
        log_stack_strings(f, ctx->Rsp, 0x8000);
        // Code bytes around the faulting instruction: shows whether a runtime
        // patch (the TLS redirect) is still in place where the CPU faulted.
        const std::uint64_t from = ctx->Rip >= 32 ? ctx->Rip - 32 : 0;
        std::uint8_t code[64] = {};
        SIZE_T got = 0;
        if (from && ReadProcessMemory(GetCurrentProcess(),
                                      reinterpret_cast<LPCVOID>(from), code,
                                      sizeof(code), &got) &&
            got) {
            std::fprintf(f, "code[0x%llx]:",
                         static_cast<unsigned long long>(from));
            for (SIZE_T i = 0; i < got; ++i)
                std::fprintf(f, " %02x", code[i]);
            std::fprintf(f, "\n");
        }
        std::fflush(f);
        std::fclose(f);
    }
}

// The walked call chain with module names and RVAs, after walk_stack().
void log_backtrace(const std::vector<std::uint64_t>& frames) {
    if (frames.empty()) return;
    if (FILE* f = std::fopen("sre-fault.log", "a")) {
        std::fprintf(f, "backtrace:\n");
        for (const std::uint64_t frame : frames) {
            std::uint64_t base = 0;
            char name[MAX_PATH] = {0};
            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(reinterpret_cast<LPCVOID>(frame), &mbi,
                             sizeof(mbi)) != 0) {
                base = reinterpret_cast<std::uint64_t>(mbi.AllocationBase);
                GetModuleFileNameA(reinterpret_cast<HMODULE>(base), name,
                                   MAX_PATH);
            }
            const char* file = name;
            const char* slash = std::strrchr(name, '\\');
            if (!slash) slash = std::strrchr(name, '/');
            if (slash) file = slash + 1;
            std::fprintf(f, "  0x%llx %s+0x%llx\n",
                         static_cast<unsigned long long>(frame),
                         base ? file : "?",
                         static_cast<unsigned long long>(
                             base ? frame - base : 0));
        }
        std::fflush(f);
        std::fclose(f);
    }
}

// Vectored exception handler: captures writes to watched pages and the fault
// address, and ends the worker thread when an unexpected exception happens.
LONG CALLBACK veh_handler(EXCEPTION_POINTERS* info) {
    if (!g_started.load()) return EXCEPTION_CONTINUE_SEARCH;
    const EXCEPTION_RECORD* rec = info->ExceptionRecord;

    // Opt-in: step over an int3 like a debugger, logging every occurrence.
    if (g_skip_int3 && rec->ExceptionCode == EXCEPTION_BREAKPOINT &&
        info->ContextRecord) {
        const auto rip = static_cast<std::uint64_t>(info->ContextRecord->Rip);
        ++g_int3_count;
        if (FILE* f = std::fopen("sre-int3.log", "a")) {
            std::fprintf(f, "int3 #%llu at rip=0x%llx rva=0x%llx\n",
                         static_cast<unsigned long long>(g_int3_count),
                         static_cast<unsigned long long>(rip),
                         static_cast<unsigned long long>(
                             rip >= g_image_base ? rip - g_image_base : 0));
            std::fflush(f);
            std::fclose(f);
        }
        info->ContextRecord->Rip += 1; // int3 is one byte
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    // A fault in a demand-paged console range: commit the page and continue.
    if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        rec->NumberParameters >= 2) {
        if (sre::xmem_demand_fault(
                reinterpret_cast<void*>(rec->ExceptionInformation[1]))) {
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }

    // A write to a watched page: record the writer and let the write proceed.
    if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        rec->NumberParameters >= 2 && rec->ExceptionInformation[0] == 1 &&
        g_writes != nullptr) {
        const std::uint64_t addr =
            static_cast<std::uint64_t>(rec->ExceptionInformation[1]);
        const std::uint64_t page = addr & ~0xFFFull;
        for (WatchedPage& wp : g_watched_pages) {
            if (wp.page == page && !wp.unarmed) {
                SlotWrite w;
                w.slot_va = addr;
                std::memcpy(&w.old_value,
                            reinterpret_cast<const void*>(addr & ~7ull), 8);
                w.writer_rip = info->ContextRecord
                    ? static_cast<std::uint64_t>(info->ContextRecord->Rip)
                    : 0;
                w.writer_module = module_of(w.writer_rip, g_image_base);
                g_writes->push_back(w);
                DWORD tmp = 0;
                VirtualProtect(reinterpret_cast<LPVOID>(page), 0x1000,
                               PAGE_EXECUTE_READWRITE, &tmp);
                wp.unarmed = true;
                return EXCEPTION_CONTINUE_EXECUTION;
            }
        }
    }

    // Any other exception ends the run. A fault on a guard page is first
    // logged by the memory guard (writer RIP/registers, owning block).
    (void)sre::MemoryGuard::instance().check_fault(info, g_image_base);
    log_process_heaps(g_fault_addr);
    log_fault_context(rec, info->ContextRecord);
    g_exception = rec->ExceptionCode;
    if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        rec->NumberParameters >= 2) {
        g_access_addr = rec->ExceptionInformation[1];
    }
    g_fault_addr = reinterpret_cast<std::uint64_t>(rec->ExceptionAddress);
    if (info->ContextRecord) {
        g_fault_addr = static_cast<std::uint64_t>(info->ContextRecord->Rip);
        const std::uint64_t rsp =
            static_cast<std::uint64_t>(info->ContextRecord->Rsp);
        if (rsp) {
            g_caller_addr = *reinterpret_cast<const std::uint64_t*>(rsp);
        }
        walk_stack(*info->ContextRecord);
        log_backtrace(g_backtrace);
    }
    ExitThread(0); // unwind this thread only
    return EXCEPTION_CONTINUE_SEARCH; // not reached
}

DWORD WINAPI worker(LPVOID param) {
    g_worker_thread_id = GetCurrentThreadId();
    // Publish this thread's TLS block at the slot allocated for the title, so
    // the CRT's per-thread data accessors find valid memory.
    if (g_tls_index != TLS_OUT_OF_INDEXES) {
        TlsSetValue(g_tls_index, g_tls_block);
    }
    // Enter the code as an integer-returning function so the ABI's RAX
    // return register is captured (meaningful for test blobs, ignored for
    // the title entry).
    using EntryFn = std::int64_t (*)();
    g_started.store(true);
    g_reached = true;
    EntryFn fn = reinterpret_cast<EntryFn>(param);
    g_return = fn();
    return 0;
}

} // namespace

void record_title_abort(std::uint64_t caller) {
    g_abort_caller = caller;
    g_abort_frames.clear();
    void* frames[16] = {};
    const USHORT n = RtlCaptureStackBackTrace(1, 16, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) {
        g_abort_frames.push_back(
            reinterpret_cast<std::uint64_t>(frames[i]));
    }
    g_aborted.store(true);
}

ExecutionReport run_guarded(void* code, std::uint32_t timeout_ms,
                            std::uint64_t image_base,
                            const std::vector<std::uint64_t>& watch,
                            const TlsConfig& tls) {
    std::lock_guard<std::mutex> lock(g_run_mutex);

    ExecutionReport report;
    g_image_base = image_base;
    g_reached = false;
    g_exception = 0;
    g_fault_addr = 0;
    g_access_addr = 0;
    g_caller_addr = 0;
    g_started.store(false);
    g_return = 0;
    g_watched_pages.clear();
    g_writes = &report.slot_writes;
    g_backtrace.clear();
    g_aborted.store(false);
    g_abort_caller = 0;
    g_abort_frames.clear();
    g_skip_int3 = std::getenv("SRE_SKIP_INT3") != nullptr;
    g_int3_count = 0;

    // TLS: allocate a real slot for the manually mapped title, publish its
    // index where the title's CRT reads it, and prepare the template block.
    g_tls_index = TLS_OUT_OF_INDEXES;
    g_tls_block = nullptr;
    g_worker_thread_id = 0;
    g_tls_thunks = 0;
    if (tls.index_rva != 0 && tls.data_size != 0 && image_base != 0) {
        g_tls_index = TlsAlloc();
        if (g_tls_index != TLS_OUT_OF_INDEXES) {
            // Template + slack for the CRT's per-thread data.
            g_tls_block = std::calloc(1, static_cast<std::size_t>(tls.data_size) + 0x10000);
            if (g_tls_block) {
                std::memcpy(g_tls_block,
                            reinterpret_cast<const void*>(image_base + tls.data_rva),
                            tls.data_size);
            }
            if (tls.redirect_gs && tls.image && tls.sections) {
                // EXE-built code assumes TLS index 0: patch its gs:[0x58]
                // loads and zero _tls_index.
                const TlsRedirectResult rr = redirect_static_tls(
                    tls.image, tls.image_size, *tls.sections, g_tls_index,
                    tls.index_rva);
                g_tls_thunks = rr.thunks;
                std::printf("tls: %s\n", rr.message.c_str());
            } else {
                void* index_at = reinterpret_cast<void*>(image_base + tls.index_rva);
                std::memcpy(index_at, &g_tls_index, sizeof(g_tls_index));
            }
        }
    }

    // Arm the watched pages: clear their write permission so a write faults.
    for (const std::uint64_t addr : watch) {
        const std::uint64_t page = addr & ~0xFFFull;
        bool already = false;
        for (const WatchedPage& wp : g_watched_pages)
            if (wp.page == page) already = true;
        if (already) continue;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(page), &mbi, sizeof(mbi)) == 0)
            continue;
        const DWORD prot = mbi.Protect & 0xFF;
        const bool executable =
            prot == PAGE_EXECUTE || prot == PAGE_EXECUTE_READ ||
            prot == PAGE_EXECUTE_READWRITE || prot == PAGE_EXECUTE_WRITECOPY;
        const DWORD new_prot = executable ? PAGE_EXECUTE_READ : PAGE_READONLY;
        DWORD old = 0;
        if (VirtualProtect(reinterpret_cast<LPVOID>(page), 0x1000, new_prot,
                           &old)) {
            g_watched_pages.push_back(WatchedPage{page, old, false});
        }
    }

    PVOID veh = AddVectoredExceptionHandler(1, veh_handler);

    // A dedicated worker thread with a 16 MiB stack, as a title expects.
    HANDLE thread = CreateThread(nullptr, 16ull * 1024 * 1024, worker,
                                 code, 0, nullptr);
    if (!thread) {
        if (veh) RemoveVectoredExceptionHandler(veh);
        report.faulted = true;
        g_writes = nullptr;
        return report;
    }

    const DWORD wait = WaitForSingleObject(thread, timeout_ms);
    if (wait == WAIT_TIMEOUT) {
        report.timed_out = true;
        TerminateThread(thread, 0);
    }
    CloseHandle(thread);

    if (veh) RemoveVectoredExceptionHandler(veh);

    // Restore the original protection of every watched page.
    for (WatchedPage& wp : g_watched_pages) {
        DWORD tmp = 0;
        VirtualProtect(reinterpret_cast<LPVOID>(wp.page), 0x1000,
                       wp.old_protect, &tmp);
    }

    // Fill in the value each watched slot holds after the run.
    for (SlotWrite& w : report.slot_writes) {
        std::memcpy(&w.new_value,
                    reinterpret_cast<const void*>(w.slot_va & ~7ull), 8);
    }

    report.reached_entry = g_reached;
    report.backtrace = g_backtrace;
    if (g_aborted.load()) {
        // The title called an HLE abort/terminate stub: report it as a
        // fail-fast at the caller, with the chain captured before exit.
        report.faulted = true;
        report.exception_status = 0xC0000409u;
        report.fault_address = g_abort_caller;
        if (g_abort_caller >= g_image_base)
            report.fault_rva = g_abort_caller - g_image_base;
        report.backtrace = g_abort_frames;
    } else if (g_exception != 0) {
        report.faulted = true;
        report.exception_status = g_exception;
        report.fault_address = g_fault_addr;
        if (g_fault_addr >= g_image_base)
            report.fault_rva = g_fault_addr - g_image_base;
        report.access_address = g_access_addr;
        if (g_caller_addr >= g_image_base)
            report.caller_rva = g_caller_addr - g_image_base;
    } else if (!report.timed_out) {
        report.completed = true;
        report.return_value = g_return;
    }

    g_writes = nullptr;

    // Release the title TLS slot and block.
    if (g_tls_index != TLS_OUT_OF_INDEXES) {
        TlsFree(g_tls_index);
        g_tls_index = TLS_OUT_OF_INDEXES;
    }
    std::free(g_tls_block);
    g_tls_block = nullptr;

    return report;
}

#else // !_WIN32

ExecutionReport run_guarded(void* code, std::uint32_t timeout_ms,
                            std::uint64_t image_base,
                            const std::vector<std::uint64_t>& watch,
                            const TlsConfig& tls) {
    (void)code; (void)timeout_ms; (void)image_base; (void)watch; (void)tls;
    ExecutionReport report;
    report.faulted = true;
    return report;
}

#endif

} // namespace sre
