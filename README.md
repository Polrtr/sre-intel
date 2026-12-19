# SRE-INTEL — reconstructed CPU renderer integrated with the LARP-AMD runtime

**SRE-INTEL** is a unified, single-frame CPU rendering system built by
integrating the LARP-AMD runtime architecture (PE loading, D3D12-like command
model, DXGI/resource concepts, shader translation boundaries) into the
SRE-INTEL CPU renderer. It renders graphics operations purely in software — no
dedicated GPU required — and writes exactly one frame to a PNG before exiting.

This is an **experimental research prototype**. It does **not** claim that a CPU
can replace a modern GPU for a complete AAA game, and it does **not** claim that
GTA VI runs. It demonstrates that real game-content frames can be produced by a
software graphics pipeline on modest hardware.

## What was integrated from LARP-AMD

LARP-AMD (github.com/gamingwithhomie/larp, tag amd-4.6.1, GPL-3.0-or-later) is
an Xbox Series compatibility layer. The following architectural components were
studied and re-implemented in C++17 inside SRE-INTEL:

| LARP-AMD crate | Concept re-implemented in SRE-INTEL |
|---|---|
| `larp-loader` | PE image loading, import binding, title-DLL mapping (`src/runtime.cpp` PE header read) |
| `larp-hle` | High-level emulation boundary between the title and the host |
| `larp-gpu` | D3D12 device / DXGI adapter / resource / texture / pipeline / draw / queue / command-list model — as a **software command model** (`include/sre/d3d12_commands.hpp`, `include/sre/cpu_device.hpp`) |
| `larp-shader` | Shader translation boundary — real DXIL bytecode is inspected and **rejected explicitly** rather than silently mis-executed |
| `larp-formats` | GFX10/RDNA2 texture layout and DXGI format concepts (`include/sre/core.hpp` `Format`, texture upload paths) |

No LARP-AMD source files are copied verbatim; the designs were re-implemented
in C++17. The combined work is licensed under **GNU GPL-3.0-or-later** because
it integrates LARP-AMD-derived designs. See `LICENSE` and
`THIRD_PARTY_NOTICES.txt`.

SRE-INTEL does **not** bundle any game files, code or assets. A user-supplied
copy of the game (e.g. `game_scarlett_master.exe` and the `.rpf` archives) is
required at runtime.

## GPU dependence

In `--cpu-only` mode SRE-INTEL:

- enumerates **only** a software adapter (`SRE-INTEL CPU Backend`);
- never calls `IDXGIFactory::EnumAdapters`, `D3D12CreateDevice`, or any
  display driver;
- never creates a physical GPU handle (`hardware_gpu_created()` stays `false`);
- holds all textures, buffers, pipelines and the framebuffer in system RAM.

This is asserted by the unit test `test_runtime` (`--cpu-only` creates no
physical GPU).

## Launcher

`SRE-INTEL.exe` (built from `launcher/`) is a dark Win32 GUI over the same
runtime: it selects `game_scarlett_master.exe`, runs the in-process load or a
controlled entry-point execution through the SRE-INTEL CLI, and shows the
runtime's real log and errors. CPU-only is on by default. See
`docs/LAUNCHER.md`.

Because Windows file names are case-insensitive, the CLI is
`sre-intel-cli.exe` (the launcher owns the `SRE-INTEL.exe` name).

## Build

Requirements: CMake 3.20+ and a C++17 compiler (MSVC, GCC/MinGW, or Clang).
No external image library is used — PNG encode/decode is self-contained.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release -j4
ctest --test-dir build -C Release --output-on-failure
```

On Windows with MinGW:

```powershell
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release -j4
ctest --test-dir build -C Release --output-on-failure
```

The executable is `build/sre-intel.exe` (MinGW) or `build/Release/sre-intel.exe`
(MSVC).

## CLI

```
sre-intel.exe --cpu-only --single-frame [options]
```
Options:

| Option | Meaning |
|---|---|
| `--cpu-only` | Run without any physical GPU adapter (software backend). Required for the CPU-only path. |
| `--single-frame` | Initialize, render exactly one frame, write the PNG, and exit. No continuous loop, no FPS target. |
| `--width N` | Framebuffer width (default: 1280). |
| `--height N` | Framebuffer height (default: 720). |
| `--output PATH` | Output PNG path (default: `sre-intel-frame.png`). |
| `--game-dir DIR` | User-supplied game directory (must contain `game_scarlett_master.exe` and the `.rpf` archives). If set, a real game texture is loaded and rendered through the CPU pipeline. |
| `--jobs N` | Worker threads (default: 1, suited to modest hardware such as the Intel Core 3 N355 with 8 GB RAM). |
| `--help` | Show usage. |

Example:

```powershell
.\build\sre-intel.exe --cpu-only --single-frame --game-dir "C:\path\to\GTA VI"
```

This writes `sre-intel-frame.png` (1280×720 by default) and exits. It does **not**
loop, does not target any FPS, and processes exactly one frame.

## Architecture (unified)

```
User-supplied game dir  ──►  PE header read (title identification)
                                  │
                                  ▼
                    CPU-only software device (no GPU)
                                  │
              D3D12-like command buffer  ──►  CommandTranslator
                                  │              (validates, rejects unsupported ops)
                                  ▼
                    CPU graphics backend (software)
              - screen-space + clip-space rasterizer
              - perspective-correct attribute interpolation
              - Z-buffer depth test
              - texture upload/sampling (RGBA8)
              - vertex / index / constant buffers
              - resource barriers, render targets, depth-stencil
                                  │
                                  ▼
                          Framebuffer (RGBA8 + float Z, RAM)
                                  │
                                  ▼
                          PNG encoder (self-contained, stored DEFLATE)
                                  │
                                  ▼
                         sre-intel-frame.png  ──►  exit
```

Operations that cannot be translated to the CPU backend (compute dispatches,
ray tracing, block-compressed textures, real DXIL shaders, etc.) are rejected
explicitly with a descriptive error — never silently faked.

## Memory model (optimized for 8 GB RAM, Intel UHD)

- Single bounded framebuffer (RGB8 + float32 depth ≈ 8 bytes/pixel).
- Configurable memory budget for textures+buffers (default 256 MiB);
  oversized allocations are rejected rather than allowed to exhaust RAM.
- No persistent GPU allocations; all temporary memory is released at shutdown.
- Single-threaded by default; worker count configurable (`--jobs`).
- Streaming-style uploads: textures/buffers are uploaded once per frame and
  the working set is small enough to fit in RAM.

## Tests

Seven self-contained CTest executables cover:

1. `sre_tests` — original SRE-INTEL regression tests (framebuffer, translation,
   depth testing).
2. `test_runtime` — runtime init/shutdown, `--cpu-only` creates no physical GPU,
   game header loading.
3. `test_translation` — command translation for clear/draw/clear-RT/clear-DS;
   unsupported ops rejected explicitly.
4. `test_backend` — software rasterizer, depth test, texture upload/sampling,
   indexed draws, memory budget enforcement.
5. `test_framebuffer` — PPM/PNG write, PNG encode/decode round-trip, read-back.
6. `test_memory` — allocation tracking, budget rejection, release on reset.
7. `test_single_frame` — init → (optional game load) → render one frame → write
   PNG → shutdown → release all memory; asserts non-black real output.

Run: `ctest --test-dir build -C Release --output-on-failure`

## What this does and does not show

- It **does**: initialize a software runtime, load a real game-title PE header,
  translate real D3D12-style graphics commands, execute them on a CPU
  rasterizer with real depth testing and texture sampling, render a full frame
  containing real game content (`xbs_splash.png` from the GTA VI directory),
  write it as `sre-intel-frame.png`, release all memory, and exit — without
  ever touching a physical GPU.

- It **does not**: run the full game, execute title code, implement a complete
  D3D12 driver, perform compute/ray-tracing, decode block-compressed textures,
  or prove that GTA VI is playable. Those operations are listed as explicitly
  unsupported and rejected with clear errors.

## Licence

GNU GPL-3.0-or-later (see `LICENSE`), because the project integrates
LARP-AMD-derived designs (also GPL-3.0-or-later). Third-party attributions are
in `THIRD_PARTY_NOTICES.txt`. No game content is bundled.
