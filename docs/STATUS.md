# SRE-INTEL — Technical status (handoff)

## State

- MinGW GCC 16.2.0, C++17. `ctest` 13/13 green (no game dependency).
- **Two executables**: `SRE-INTEL.exe` (Win32 GUI launcher, `launcher/`) and
  `sre-intel-cli.exe` (the CLI). They cannot share the name `sre-intel.exe`
  on Windows (case-insensitive file system): the GUI launcher keeps the
  requested `SRE-INTEL.exe` name and the CLI is `sre-intel-cli.exe`. The
  launcher spawns `sre-intel-cli.exe` for controlled entry execution.
- Latest title run: `iat_scanned=1116 iat_hle=66 iat_host=848
  iat_unresolved=202 iat_stubbed=202`, then an access violation at RVA
  0x5a61172 (call through the encoded table slot at RVA 0x6793ca8).
- Title PE mapped at its preferred base 0x140000000; 598,282 DIR64 entries
  indexed; INT/IAT bound; `.pdata` registered with `RtlAddFunctionTable`, so
  faults unwind into a real call chain.
- Controlled entry execution: guarded worker thread, own stack, VEH,
  watchdog (`--execute-entry`, `--timeout-ms`, `--watch-rva`).

## Resolved barriers

1. `0x6797c40` jump to a hint/name entry: fixed by accepting isolated IAT
   slots inside the IAT region / name window established by multi-entry
   groups. `InitializeSListHead` slots now hold the host address. Do not
   revisit unless a regression appears.

## Phase 20 (this session): virtual drives, TLS array, IAT traps, xgameruntime

### Virtual drives over host folders (`files`)

- `sre::files::mount_at(letter, root)`, `unmount`, `host_path` and
  `narrow_host_path` (declared in `include/sre/larp_hle.hpp`, implemented in
  `src/larp_hle.cpp`). Paths on a mounted drive (`X:\...`, `X:/...`,
  `X:relative`, `\\?\X:\...`) are rewritten to the host folder; other paths
  pass through untouched. Long paths switch to the `\\?\` form with `.`/`..`
  resolved.
- HLE file wrappers registered for kernel32: `CreateFileW/A/2`,
  `GetFileAttributesW/A/ExW`, `FindFirstFileW/A/ExW`, `CreateDirectoryW`,
  `RemoveDirectoryW`, `DeleteFileW/A`, `MoveFileExW`, `SetFileAttributesW`,
  `GetDiskFreeSpaceExW`. Each rewrites the path, then calls the host's own
  function; nothing is faked.
- `Runtime::load_game` mounts `G:` → game directory and `T:` →
  `%TEMP%\sre-intel-title-temp`, and also maps the same letters with
  `DefineDosDeviceW` (per-process, like `subst`) so host DLLs that open files
  themselves (`msxml6`, `xgameruntime`) resolve them too. Only letters the
  host does not use are taken; the mappings are removed at shutdown.
- Regression: `test_virtual_drive_files` (create a file in a mounted folder,
  open it through `Z:\...` with `hle_CreateFileW`, read the content,
  `FindFirstFileW`, unmount, `lookup_hle_export`).

### TLS thunk read the wrong array

- The `gs:[0x58]` thunks yielded `&ThreadLocalStoragePointer[index]`, but
  `TlsGetValue`/`TlsSetValue` use the TEB's inline `TlsSlots` for indices
  < 64. At a fault, `TlsGetValue(9)` returned our block while
  `ThreadLocalStoragePointer[9]` did not, and the title read a wild pointer
  from the wrong array. The thunks now load `gs:[0x30]` (TEB) and add
  `offsetof(TEB, TlsSlots) + index*8` for indices < 64 (expansion array path
  kept for >= 64).
- Regression: `test_tls_thunk_reads_teb_slot` (TlsSetValue sentinel is what
  the patched blob reads back).

### Dynamic HLE lookup never matched

- `lookup_hle_export("", name)` compared each module's DLL names against the
  empty string, so dynamic `GetProcAddress` never reached HLE exports. An
  empty DLL now means name-only resolution.
- Regression: `test_hle_name_lookup` (name-only, dll+name, wrong dll).

### IAT binding: region-wide acceptance and trap stubs

- Groups inside the IAT region/name window established by resolving groups
  are accepted even when none of their own names resolve (previously only
  isolated slots were). This raised `iat_scanned` from 932 to 1116.
- Unresolved slots in accepted groups are bound to a generated stub that
  logs the symbol and returns `E_NOTIMPL` (`sre-host-calls.log`) instead of
  being left as a 32-bit name RVA, which the title executes as code (the
  source of the wild jumps to low addresses and wide-string-looking
  pointers). 202 slots stubbed. This is an honest failure surface, never a
  fake success.
- Regression: `test_iat_binding` (mixed image: resolving group establishes
  the region; the unknown group's slots no longer hold name RVAs).

### xgameruntime HLE

- Added `InitializeApiImpl`, `InitializeApiImplEx`, `InitializeApiImplEx2`
  (all S_OK), `UninitializeApiImpl`, `QueryApiImpl` (logs provider/iid GUIDs,
  returns E_NOTIMPL and a null interface) and `XErrorReport`.
- Before these, the title called the host `xgameruntime.dll`, which parsed
  `MicrosoftGame.config` through msxml6 and raised exception 0xE0000001 with
  argument E_FAIL. The manifest itself loads fine in msxml6 outside the
  process, so the failure was the host runtime's package-identity path.
- `QueryApiImpl` is asked for `XThreadingImpl` (073b7dcb-1fcf-4030-94be-
  e3c9eb623428) and `XNetworkingImpl` (bf2346b2-39af-4658-b5ea-44713c7e83b3).
  Returning a null interface still lets the title jump through it: real
  runtime interface objects are the next big item.

### Diagnostics added

- `ExecutionReport::access_address` (VA the faulting instruction accessed;
  printed as `access_va` for access violations).
- `sre-fault.log`: full GPR state, TEB/TLS slot comparison, module names,
  stack wide-string scan, code bytes around RIP, backtrace with module+RVA.
- Host `xgameruntime` calls resolved through `GetProcAddress` are wrapped in
  logging trampolines (`sre-host-calls.log`).

### 0x8000000000000073: ordinal imports (solved)

The value is `IMAGE_ORDINAL_FLAG64 | ordinal`: the title still contains real
PE import descriptors in .rdata even though the import directory is not
referenced from the optional header. The descriptor owning slot 0x6793ca8
names `WS2_32.dll`. `find_import_descriptors` parses the array, `bind_iat`
binds named and ordinal entries, and `resolve_host` maps `Ordinal#N` with
`GetProcAddress(hmod, MAKEINTRESOURCEA(N))` against the named DLL only (an
ordinal in another DLL is an unrelated function).

### DirectStorage console HLE (Phase 21)

- `XCRDAPI.dll!DStorageGetFactory` is served by `src/dstorage_hle.cpp`
  (registered from `register_all_xbox_modules`). The title asks for
  `IDStorageFactoryX` `{62959D11-D45F-4884-A0A3-F7862EA243AE}` and calls
  slot 8 with `0x02000000`.
- Console factory vtable (slots measured from the title unless noted):
  3 CreateQueue, 4 OpenFile, 5 CreateStatusArray, 6 SetCpuAffinity,
  7 SetDebugFlags, 8 SetStagingBufferSize, 9 GetStats, 10 CreateQueue1.
- `SetStagingBufferSize` reserves a **real 32 MiB** staging buffer
  (VirtualAlloc) and rejects size changes while queues are alive.
- `OpenFile` rewrites `G:`/`T:` through the virtual-drive table and returns a
  real `IDStorageFileX` (`{43704F9F-27C6-4A9F-8815-D16527894DF4}`) backed by a
  Win32 handle.
- `CreateStatusArray` returns `IDStorageStatusArrayX`
  (`{CD66D752-2786-44F7-9070-E2A6FDAD3F1B}`) with per-entry IsComplete and
  GetHResult.
- `CreateQueue`/`CreateQueue1` return `IDStorageQueueX1`
  (`{3C02CB0C-C050-4195-99A1-A1CE94BA33C5}`). EnqueueRequest executes
  synchronously (file source through the file handle, memory source by copy);
  EnqueueStatus completes the status entry with the segment HRESULT;
  Submit, CancelRequestsWithTag, Close, GetErrorEvent and EnqueueSetEvent are
  implemented. EnqueueSignal records `E_NOTIMPL` (no ID3D12Fence in the
  software D3D12 yet, the fence is never signaled). RetrieveErrorRecord, Query
  and GetStats are logged as `E_NOTIMPL` and leave the caller's buffer
  untouched (their layouts are not public).
- Stale COM pointers are rejected through a live-object registry instead of
  being dereferenced.
- Regression: `tests/test_dstorage_hle.cpp` (the 14th CTest executable).

### Current barrier: packcache subsystem

The title now streams its RPF archives through DirectStorage (thousands of
`OpenFile`/`Close` pairs in `sre-dstorage.log`) and faults at RVA `0x2237320`
with `access=0`: the `packcache:/` subsystem lookup returned a null object and
the title calls `[null+0x3b8]`. The fault log's register-string scan shows the
name (`reg_rdx+0x0_str: packcache:/`). This is title-internal and past the
DirectStorage factory; the queue/status objects have unit coverage but no
runtime call from the title yet.

## macOS port: blocked in this environment

The project is built and tested only on Windows x64 (MinGW). There is no
macOS toolchain, SDK or machine here, so macOS code could not be compiled,
linked or run. Writing it unverified and claiming support would violate the
honesty rules. The port needs: Mach VM for the memory/XMem layer, pthreads and
thread-local storage to replace the TEB/`gs:[0x58]` scheme, POSIX file APIs for
the virtual drives, `dlopen`/`dlsym` for the HLE/host resolution, and
`mach_vm` executable mappings for the manually mapped image; the exception
handling (VEH, `.pdata` unwinding) and the Win32 PE loader path have no direct
macOS equivalent and need a per-platform abstraction. This requires a session
with a real macOS host or a macOS CI runner.


## Historical barrier: heap-corruption fast-fail (superseded by Phases 14-20)

- Exit `-1073740791` = `0xC0000409`.
- gdb: exception `0xc0000409` reported at RIP `0x1455e9bf4`, which is
  `int3` padding (not code) -- the fail-fast report lands there.
- The stack at the report shows `ntdll!RtlFreeHeap` / `RtlSizeHeap` frames
  with large sizes (0x100000, 0x7c0000): **ntdll detected heap corruption
  during a free**. This is NOT a GS cookie check.
- Registers: `rdi = image_base + 0x6791a08` (IAT region), `rcx=7`, `rdx=1`,
  `r8=0x7ffffffffffffffc`.
- Thread 5 (created by the title).

### Allocation tracker results (Phase 7)

`src/alloc_tracker.cpp` wraps the title's `malloc/free`, `calloc/realloc`,
`HeapAlloc/HeapFree`, `VirtualAlloc/VirtualFree` and `XMemAlloc/XMemFree`,
keeps a live-allocation registry, and writes every anomaly to
`sre-alloc-events.log` (flushed immediately).

Result of a real run: **no corrupt free from the wrappers was logged** --
the event log was not created. Combined with the gdb evidence, the corrupt
free happens inside host code (ntdll/ucrt) on a pointer already corrupted,
i.e. a buffer overflow or wild-pointer computation earlier in the title,
not a mismatched allocator pair on a tracked block.
gdb, frame `RtlFreeHeap`: `r8 = 0x7ffffffffffffffc` (-4), a wild pointer.

## Fixes applied this session (with regression tests)

- `XMemAlloc`/`XMemFree` now use the CRT `malloc`/`free` pair instead of
  `_aligned_malloc`, so the allocator family matches when the title frees
  through the host CRT. (test: `test_xmem_and_xgameruntime_hle`)
- `GetModuleFileNameW/A` no longer underflow when `size == 0`.
  (test: `test_getmodulefilename_bounds`)

The fast-fail still reproduces with the same location after both fixes.

### Guard-page allocator results (Phase 8)

`src/memory_guard.cpp` + `include/sre/memory_guard.hpp`: instrumented blocks
are VirtualAlloc'ed with a PAGE_NOACCESS guard page right after the accessible
region; the block sits at the end of its pages (16-byte aligned). On a guard
fault the execution harness logs fault address, writer RIP/RSP, general
registers, writer module/RVA and the owning block (base, requested size,
reserved size, owner) to `sre-memory-guard.log` with an immediate flush. Only
blocks allocated through the guard API are instrumented; the rest of the
process is untouched. `XMemAlloc` uses it for blocks <= 1 MiB (bounded to 4096
guarded blocks).

Result of a real run: **no guard fault and no alloc-tracker event were
logged**. The wild pointer -4 therefore does not come from an overflow of an
instrumented XMem block or from a tracked-family free; it is computed
elsewhere in the title/host path.

### Heap validation and full free trace (Phase 9)

- Guard pages extended to CRT blocks (`malloc/calloc/realloc` <= 64 KiB,
  bounded): still no guard fault on a real run.
- `HeapValidate` hooked before/after tracked `HeapFree` and after tracked CRT
  frees (sampled every 16th op): no validation failure logged.
- gdb breakpoint on every `RtlFreeHeap` call: 5057 frees traced. The wild
  pointer `0x7FFFFFFFFFFFFFFC` never appears as the freed pointer at function
  entry; the last frees are on heap `0x660000` (e.g. `0x15df7a0`). The corrupt
  heap detected by ntdll is therefore reached through host-internal heap code
  on a heap our wrappers never validate, with metadata already damaged.
- Static scan of `.text` for producers of `-4`: `mov r8,-4` at RVA 0x308a70e
  (1 hit), `and r8,-4` 33 hits, `and r9,-4` 19 hits, `lea rax,[rcx-4]` 2 hits,
  `lea r8,[rax-4]` 3 hits. Not yet correlated with the crash path.

### Phase 14 evidence (page heap + TLS)

- `--pageheap` (PEB NtGlobalFlag patch of a suspended child) proven active: the
  previous heap fast-fail became a precise access violation inside title code.
- First precise fault: `incl 0x470(%rsi)` at RVA 0x1e0a36a, where `rsi` comes
  from `TEB->ThreadLocalStoragePointer[_tls_index]`. The manually mapped title
  had no TLS slot, so the slot was null.
- Implemented real TLS for the mapped image: `TlsAlloc`, publish the index at
  RVA 0x6e08b2c (where the failing instruction reads it), template from `.tls`,
  `TlsSetValue` in the worker thread, cleanup after the run.
- Result: the TLS barrier is passed. Next barrier is an `int3` at RVA
  0x1e1d3a7 (the same 0x80000003 VODKA logged), stepped over only with
  `SRE_SKIP_INT3=1` (logged to `sre-int3.log`, never silent).
- After the logged step-over, execution proceeds further and faults at RVA
  0x1f67809 (`mov %r14d,0x10(%rbx)` in CRT locale initialisation), with the
  backtrace reaching 0x1e1d3bf -> 0x221a500 -> 0x221a7eb -> 0x1d141dc.
- `ctest` 13/13 green.

### Phase 15 evidence (presentation window + next barrier)

- The presentation window is real and verified: `window: created hwnd=...`
  and `window: title=[SRE-INTEL | GTA VI | FPS: 0]`. It is a Win32 window of
  the SRE-INTEL process, centred at 960x540, with a black client area (game
  surface only) and the honest FPS counter beside the title. The title runs
  in a child SRE-INTEL process so a title deadlock cannot freeze the window;
  the console shows the logs.
- TLS initialisation for the mapped title (TlsAlloc, `_tls_index` at RVA
  0x6e08b2c, `TlsSetValue`) passes the earlier barrier.
- The int3 at RVA 0x1e1d3a7 is stepped over only with `SRE_SKIP_INT3=1`
  (logged to `sre-int3.log`).
- Current barrier captured with the full register state: at RVA 0x1f67809
  (`mov %r14d,0x10(%rbx)`) **rbx = 0 and rbp = 0**; rsi = image+0x71c1560,
  r11 = 0xC0000045. This is a null-pointer write in the CRT locale/init path,
  not a heap corruption.
- `ctest` 13/13 green.

### Phase 16 evidence (CRT null-base chain)

Traced with hardware breakpoints (no modifications to the title):

```
0x1f67809  mov %r14d,0x10(%rbx)   rbx=(rdx+0x1f)&~0x1f, rdx=base -> rbx=0
  <- 0x1d141dc   caller 0x1d14170(this, base, arg)  base = its rdx argument
  <- 0x221a7eb   caller 0x221a7d0(base, arg)        base = its rcx argument
  <- 0x221a500   caller 0x221a4f0()                 rcx inherited (0), rdx=0x49400000
  <- [rsp] = 0   the static initializer was entered with no return address
```
`0x221a4f0` is a CRT static initializer invoked by the CRT's initterm mechanism.
It calls `0x221a7d0` without setting `rcx`; the value is inherited from the
caller and is 0 in our environment, so the base address handed to the buffer
allocator is NULL. The initializer's return address on the stack is 0, which
means it was entered through the CRT's initializer table rather than a normal
call with a registered context.

Next implementation step: identify how the title's initializer table is
invoked (`.CRT$XCU` walk) and which register/global a real Xbox loader leaves
in `rcx` at that point (MSVC CRT startup sets `__ImageBase` / module context);
reproduce that environment value before the initializer runs.

### Phase 17 evidence (true call chain, register-level)

Hardware breakpoints one level at a time (title unmodified):

```
0x1e1d3b5  xor %ecx,%ecx          <- the title itself sets rcx = 0
0x1e1d3b7  mov %r15,%rdx          <- r15 = 0x49400000 (a host buffer)
0x1e1d3ba  call 0x221a4f0
  0x221a4f0(rcx=0, rdx=0x49400000)
    -> 0x221a7d0(base=rcx=0, arg=0x49400000)
      -> 0x1d14170(this=0x1471c1560, base=0, arg=0x49400000)
        -> 0x1f67770(this, base=0, size=0x49400000)
           rbx = (base+0x1f)&~0x1f = 0 ; writes header at [rbx+0x10] -> AV
```

`0x1f67770` treats its `rdx` argument as a buffer base (it aligns it and
writes a header at `aligned+0x10`) and `r8` as a size. The base is 0 because
the title passes 0, so the register contract of this CRT buffer initializer
is not being satisfied by the current environment (a real Xbox loader/CRT
context supplies a non-null base elsewhere). The return address on the stack
for `0x221a4f0` is `0x1e1d3bf`, confirming the chain.

### Phase 18 evidence (VirtualProtect masking)

- `r11 = 0xC0000045` decoded from ntstatus.h: STATUS_INVALID_PAGE_PROTECTION.
- Implemented HLE `VirtualProtect` (`tracked_VirtualProtect`): console-only
  protection bits (0x800..0x40000) are masked to the host's 0x1FF before the
  call, matching LARP-AMD's HOST_PROTECTION. Regression test proves the host
  rejects the console bits while the wrapper succeeds.
- The barrier at RVA 0x1f67809 is unchanged (base=0 from the title's own
  `xor ecx,ecx`), so the page-protection issue was a separate defect.
- `ctest` 13/13 green.

### Phase 19 evidence (companion DLL preloading)

- Implemented `Runtime::load_companion_dlls`: scans the main image's `.rdata`
  name table for `*.dll`, keeps only DLLs present in the game folder and not
  host-provided, parses each DLL's imports, orders them with
  `topological_dll_order` (dependencies first, cycles keep every name), and
  maps them before the entry point through SRE-INTEL's own loader.
- Fixed the name scanner (it matched `dll.` instead of the `.dll` suffix):
  a real run now finds **69** DLL references.
- Real run: `XboxBvhBuilder.dll` mapped at `0x180000000`;
  `amd_fidelityfx_loader_xbox.dll` and `Bink2Scarlett.dll` were relocated
  (preferred base taken) with DIR64 delta relocations applied before IAT
  binding, each at its own alternate base.
- The `int3` barrier at RVA 0x1e1d3a7 is unchanged after preloading, in both
  manual and `--loader-mode`, so the companion DLL presence alone does not
  move it.
- New regression tests `test_topological_dll_order` (dependencies first,
  cycle keeps every name) and `test_apply_dir64_relocations_delta` (DIR64
  value adjusted by the load delta). `ctest` 13/13 green.

## Next exact steps

### Correlation results (Phase 10)

- Hardware breakpoints armed at candidate `-4` producers (RVA 0x308a70e,
  0x775fed, 0x3e22e97) after the image was mapped: **none of them executed**
  on the failing path. These candidates are not the source of the wild
  pointer on this path (negative evidence; they are not modified).
- `HeapCreate` traced: two heaps are created before the run
  (flags=0, initial 0x1000 and 0). Heap `0x660000` is one of the process heaps
  seen by ntdll; instrumenting it specifically still needs its creator.
- gdb could not insert software breakpoints at some candidate RVAs; hardware
  breakpoints worked.

### D3D12 progress (same phase)

- `D3D12XboxCreateDevice` (HLE) now creates the real software COM
  `ID3D12Device` from `d3d12x_com` and returns it in `SoftwareD3D12Device::com_device`.
  This connects the title's device-creation import to the software device
  whose vtable forwards to the CPU backend. Covered by a new test in
  `test_d3d12x_com`.

## Remaining work

1. Identify the creator of heap `0x660000` (break on `RtlCreateHeap`/`HeapCreate`
   return, or `GetProcessHeaps` at the crash) and instrument that heap.
2. Continue correlating `-4` producers by breaking at their callers.
3. Advance the title past the heap corruption to D3D12 init; then capture its
   command lists (COM layer is ready) and translate DXIL shaders (still
   rejected explicitly).

### Phase 13 evidence (VODKA/LARP log cross-check)

- The attached VODKA log is the Frame Generation proxy log (Streamline/DLSS);
  it does not contain the D3D12 SDK/Enhanced-Barriers/RPF errors, so those
  were not treated as proven from the file.
- Implemented from the architectural evidence:
  - `ID3D12Device::CheckFeatureSupport`: Enhanced Barriers reported supported
    by the software backend (`D3D12_FEATURE_D3D12_OPTIONS12`), addressing the
    host `0x887A0004` limitation; other features return E_NOTIMPL.
  - `GetModuleHandleA/W` now returns each image's OWN base
    (`runtime::image_base_named`), not always the main image.
  - `LoadLibraryA/W` maps the title's companion DLLs from the game directory
    through SRE-INTEL's PE loader (`Runtime::map_title_dll`), keeping them
    alive until shutdown; the host loader is the fallback.
- Tests: `test_d3d12x_com` (feature support) and `test_title_executor`
  (per-image module base). 13/13 green.
- Still pending: the D3D12 SDK version parameter (`0x887E0003`) semantics and
  the RPF question (no evidence in the supplied files).

### Phase 12 evidence

- Conditional breakpoint on `RtlSizeHeap` with `$r8 > 0x7fff000000000000`
  fired: at that point `r8 = 0x7FFFFFFFFFFFFFFC`. The heap metadata size field
  is already corrupted when ntdll processes it, so the wild value comes from
  damaged metadata of a CRT-internal heap, not from an instruction of the
  title executed on our path.
- `GetModuleHandleA/W` and `GetModuleFileNameA/W` now fall back to the host
  for system modules (LARP-AMD pass-through) instead of returning NULL.
  Covered by `test_getmodulefilename_bounds`.
- `ctest` 13/13 green.

### Phase 11 evidence

- CRT wrappers `_wcslwr_s` / `_wcslwr_s_l` added with real argument validation
  (null buffer, zero size, missing NUL terminator -> EINVAL + log; valid input
  forwarded to the host CRT). Tests added in `test_title_executor`.
- A real run reached no invalid `_wcslwr_s` call: the ucrtbase frame in the
  earlier backtrace was a nearest-symbol misattribution.
- `0xFFFFFFFFFFFFFFFC` exists statically only at RVA 0x617e280 (small-value
  struct) and 0x61e0008 (negative-sentinel table); neither matches the
  observed `0x7FFFFFFFFFFFFFFC`, so the wild value is computed at runtime.
- Two executables exist: `SRE-INTEL.exe` (GUI launcher) and
  `sre-intel-cli.exe` (CLI); `ctest` is 13/13 green.

## Commands

```
cmake --build build -j4
ctest --test-dir build -C Release --output-on-failure
build\sre-intel-cli.exe --cpu-only --execute-entry --timeout-ms 3000 --game-dir "<game dir>"
gdb --batch -x C:\tmp\gdb_cmds.txt --args build\sre-intel-cli.exe --cpu-only --execute-entry --timeout-ms 3000 --game-dir "<game dir>"
```

## Honest limits

No real game frame exists. `sre-intel-frame.png` is the CPU rasterizer test
pattern, explicitly labelled not game output. GTA VI is not declared
compatible.
