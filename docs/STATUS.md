# SRE-INTEL — Current technical status

**Snapshot date:** 19 December 2026  
**Project state:** Experimental research prototype — not a playable GTA VI port.

This page is the concise status summary. Older chronological notes and
superseded reports are preserved under `archive/2026-12-19/`. AI-team work
logs are in `development/handoffs/`.

## Verified implementation areas

The repository currently contains code for:

- PE32+ parsing and title-image mapping, section handling, DIR64 relocations,
  import binding by name and ordinal, and companion-DLL loading.
- Xbox-oriented HLE and virtual-drive/file wrappers.
- TLS redirection and controlled title-entry execution with fault/watchdog
  diagnostics.
- D3D12.X software COM interfaces connected to the CPU backend.
- A partial DirectStorage HLE, including queue/file handling and status tests.
- A CPU framebuffer/rasterizer and PNG test-output path.
- A Win32 launcher and a separate CLI executable.

This list describes implemented code paths; it does not mean every Xbox API,
graphics feature, or title subsystem is complete.

## Build and test record

- CMake defines **15 CTest targets** in the current `CMakeLists.txt`.
- The latest full local result recorded in the development handoff is
  **15/15 tests passing** on 19 December 2026.
- This documentation/repository-organization change did not run a build or
  test suite. Re-run CMake and CTest before relying on the current checkout.

Commands:

```cmd
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build -C Release --output-on-failure
```

## Current title-execution investigation

The recorded DirectStorage work progressed beyond factory creation and opened
`G:\\appdata0.rpf` through the mounted game drive. The next investigation is
the packcache/packroot file-device read path for that archive.

The latest owner-reported fault in the current debugging session is at title
RVA `0x51D1ADC`, in a TLS-dependent object-lookup path. Treat this as a
debugging observation, not as a test result or a fixed address that must remain
constant between builds.

The exact current blocker should be re-confirmed from a fresh title run before
new implementation work is based on it.

## Renderer status

The CPU backend supports its own software-rendering test workload, including
framebuffer output. A `--single-frame` PNG is a test render, **not** a frame
captured from GTA VI. The project has not demonstrated a complete real
game-generated graphics command stream or an in-game frame.

## Explicitly incomplete

- Full title startup and gameplay.
- Complete Xbox runtime/API coverage.
- Complete D3D12.X implementation and graphics-state coverage.
- DXIL/shader translation and unsupported GPU operations.
- Full packcache/RPF file-device behavior.
- Verified performance or FPS for real gameplay.

## Reporting rule

Keep the README and this page aligned with measured behavior. A subsystem can
be described as implemented only when the code and regression tests support
that statement. A passing unit test does not prove that the full title works.
