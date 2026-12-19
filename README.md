# SRE-INTEL

**Experimental Xbox Series title-compatibility and CPU software-rendering research.**

SRE-INTEL is a C++17 research prototype that combines a PE loader, Xbox-oriented
high-level emulation (HLE), D3D12.X-compatible software interfaces, a partial
DirectStorage HLE, and a CPU rasterization backend.

> [!WARNING]
> **Experimental — GTA VI is not playable through this project.** The title can
> be mapped and its entry point can be investigated under controlled execution,
> but execution is still blocked in title/runtime initialization. No real
> in-game frame has been demonstrated. Frames produced by `--single-frame`
> are renderer test output, not GTA VI gameplay.

## Project status

Snapshot: **19 December 2026**.

- The repository contains a PE loader, import binding (including ordinal
  imports), TLS support, virtual-drive/file HLE, title-execution diagnostics,
  D3D12.X software COM interfaces, and a DirectStorage HLE.
- A recorded title run passed the DirectStorage factory/file-open path and
  opened `G:\\appdata0.rpf` through the mounted game drive.
- The latest owner-reported debugging blocker is in the packcache/packroot
  object/read path (title RVA `0x51D1ADC`). This is a work-in-progress
  investigation, not a compatibility milestone.
- CMake currently defines **15 CTest targets**. The latest full test result
  recorded in the development handoff is **15/15** on 19 December 2026.
  This repository cleanup does not rerun the test suite.
- The software renderer can execute its own test workload and write a PNG.
  It is not yet consuming a complete real GTA VI graphics command stream.

See [the current technical status](docs/STATUS.md) and
[the project structure](docs/PROJECT_STRUCTURE.md).

## What is in the repository

| Path | Purpose |
|---|---|
| `src/` | C++ implementation |
| `include/sre/` | Public/internal project headers |
| `tests/` | Standalone CTest regression programs |
| `launcher/` | Native Win32 GUI launcher |
| `docs/` | Current technical documentation |
| `development/handoffs/` | Chronological AI-team handoff notes |
| `archive/` | Dated snapshots and superseded investigation documents |

The canonical implementation is in `src/`, `include/`, `tests/`, and
`launcher/`. Archived copies are not build inputs.

## Requirements

The maintained and recorded build environment is:

- Windows x64
- CMake 3.20 or newer
- C++17 compiler
- MinGW-w64 / GCC (the recorded environment uses GCC 16.2.0)

The GUI launcher is Win32-specific. Linux and macOS builds are not currently
claimed or verified.

## Build and test (Windows CMD)

Run these commands from the repository root:

```cmd
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build -C Release --output-on-failure
```

The build produces:

- `build\\sre-intel-cli.exe` — command-line runtime
- `build\\SRE-INTEL.exe` — Win32 GUI launcher

To inspect available CLI options:

```cmd
build\\sre-intel-cli.exe --help
```

## Running the renderer test workload

```cmd
build\\sre-intel-cli.exe --cpu-only --single-frame --output sre-intel-frame.png
```

This runs the CPU backend's single-frame test workload and writes a PNG. It
does **not** execute GTA VI or produce an in-game frame.

## Controlled title investigation

Use a legally obtained, user-supplied game directory. The repository does not
contain the game executable, game archives, proprietary assets, or extracted
game files.

```cmd
build\\sre-intel-cli.exe --cpu-only --execute-entry --timeout-ms 6000 --game-dir "D:\\Path\\To\\Game"
```

This is a diagnostic execution path, not a game launcher or a promise that the
title will complete startup. The watchdog and fault diagnostics exist so
failures remain visible instead of being reported as success.

## Architecture at a glance

```text
User-supplied title files
        |
        v
PE parsing / mapping / relocations / import binding
        |
        v
Xbox HLE + virtual filesystems + runtime support
        |
        v
Controlled title execution
        |
        +---- D3D12.X software COM interfaces
        |
        +---- DirectStorage HLE
        |
        v
CPU software device / rasterizer
        |
        v
Framebuffer in system RAM -> PNG test output
```

The graphics backend explicitly rejects operations it does not implement.
Unsupported compute, ray tracing, shader bytecode, formats, or other features
must not be treated as successfully emulated.

## Honest limitations

- No claim of full GTA VI execution, gameplay, or playability.
- No verified real in-game frame or complete title-generated render stream.
- D3D12.X and DirectStorage coverage is partial, not a complete console runtime.
- DXIL/shader translation and unsupported GPU operations remain incomplete.
- Performance is workload-dependent; no FPS target or performance guarantee is
  implied by a successful test.
- The launcher reports actual runtime state and errors; it does not simulate a
  successful game launch.

## Licensing and third-party notices

The repository includes its declared license in [LICENSE](LICENSE) and
attribution details in [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt).
No proprietary game files are intended to be stored in this repository.
