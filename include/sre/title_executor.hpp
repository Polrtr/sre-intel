#pragma once

// Controlled x86-64 execution harness.
// Runs real x86-64 code from a loaded PE image inside a guarded worker thread:
// its own stack, a vectored-exception guard that captures the fault address,
// and a watchdog that ends the run on a hang. The code is entered through its
// PE entry RVA as a plain function call -- it is never started as a normal
// Windows executable (no OS entry, no CRT handshake, no loader-run main).
//
// In --cpu-only mode no physical GPU is involved. Import calls are logged
// through HLE stubs.
// Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include "sre/core.hpp"
#include "sre/pe_loader.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace sre {

// One write captured on a watched slot.
struct SlotWrite {
    std::uint64_t slot_va = 0;       // address written
    std::uint64_t old_value = 0;     // value before the write
    std::uint64_t new_value = 0;     // value after the run
    std::uint64_t writer_rip = 0;    // instruction that performed the write
    std::string writer_module;      // "title" or a host module file name
};

// What happened during one controlled execution.
struct ExecutionReport {
    bool reached_entry = false;   // the entry code started running
    bool completed = false;       // returned normally
    bool faulted = false;         // an exception ended the run
    bool timed_out = false;       // watchdog ended the run
    std::uint32_t exception_status = 0;
    std::uint64_t fault_address = 0;  // absolute VA of the faulting instruction
    std::uint64_t fault_rva = 0;      // fault_address - image_base
    std::uint64_t access_address = 0; // VA the faulting instruction accessed (AV)
    std::uint64_t caller_rva = 0;     // return address on the stack - image_base
    std::int64_t return_value = 0;    // RAX on return (if completed)
    std::vector<std::string> hle_calls;  // names of HLE functions called
    std::vector<SlotWrite> slot_writes;  // writes captured on watched slots
    // Return addresses walked from the faulting context with the image's
    // .pdata unwind information (absolute addresses, innermost first).
    std::vector<std::uint64_t> backtrace;

    std::string summary() const;
};

// Thread-local storage for the manually mapped title image. The Windows
// loader never allocated a TLS slot for it, so the title's CRT reads a null
// slot. These RVAs let the harness allocate a real slot, publish its index
// where the title expects it, and give the worker thread a TLS block.
struct TlsConfig {
    std::uint32_t index_rva = 0;   // where the 32-bit TLS index is stored
    std::uint32_t data_rva = 0;    // TLS template (the .tls section)
    std::uint32_t data_size = 0;   // template size in bytes
    // When set, every `mov r64, gs:[0x58]` in the image's .text is redirected
    // to a thunk yielding &tls_array[index], and index_rva is zeroed (the
    // title was built as an EXE assuming TLS index 0).
    bool redirect_gs = false;
    std::uint8_t* image = nullptr;
    std::size_t image_size = 0;
    const std::vector<PeSection>* sections = nullptr;
};

// Executes one code address under the guard. `code` must point at
// executable memory. `timeout_ms` bounds the run (watchdog). `image_base` is
// the base the image was mapped at (for RVA computation in the report).
// `watch` lists absolute addresses whose containing pages are made
// write-protected for the run; every write to them is captured with the
// writer's RIP and module. `tls` optionally initialises the title's TLS.
ExecutionReport run_guarded(void* code, std::uint32_t timeout_ms,
                            std::uint64_t image_base = 0,
                            const std::vector<std::uint64_t>& watch = {},
                            const TlsConfig& tls = {});

// Called by HLE stubs that end the title's process (abort/terminate): records
// the caller and the current call chain so the execution report can show
// where the title gave up, instead of dying with an undiagnosable fail-fast.
void record_title_abort(std::uint64_t caller);

} // namespace sre
