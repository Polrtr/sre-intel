# SRE-INTEL

**SRE-INTEL** is an experimental C++17 project for CPU-side rendering, memory measurement, and a small graphics-command translation pipeline. Its goal is to test carefully bounded rendering workloads on modest computers—not to claim that a CPU can replace a modern GPU for a complete AAA game.

## Current stage — 0.2.0

- [x] C++17 core library separated from the demo executable
- [x] RGB framebuffer with checked dimensions
- [x] CPU triangle rasterizer with depth testing (Z-buffer)
- [x] Explicit framebuffer memory accounting
- [x] API-neutral command representation (IR)
- [x] Translation of the supported common subset: clear color and triangle draw
- [x] Software command executor
- [x] Automated tests with CTest
- [x] GitHub Actions build/test workflow
- [ ] Real Direct3D 12 command adapter
- [ ] Real Vulkan command adapter
- [ ] Clipping, indexed meshes, and perspective-correct interpolation
- [ ] Reproducible CPU benchmarks and allocation limits

## Two separate responsibilities

1. **SRE-INTEL:** graphics-command normalization/translation, CPU rendering, depth handling, and measurable memory use.
2. **Launcher and game startup:** kept outside this repository as a separate task handled by OpenCode. SRE-INTEL does not launch a game, locate game executables, modify game files, or bypass platform protections.

## Important translation boundary

The current translation layer accepts already-normalized commands tagged with their source (`Internal`, `Direct3D12Adapter`, or `VulkanAdapter`) and maps the supported operations into SRE's internal render commands. The tags establish the future adapter boundary; **native Direct3D 12/Vulkan capture, driver interception, shader translation, and compatibility with any commercial game are not implemented**.

Unsupported operations are rejected with an explicit message rather than silently pretending to support them. This is intentional: the next adapters must prove each operation with isolated tests.

## Build

Requirements: CMake 3.20+ and a C++17 compiler (MSVC, GCC, or Clang).

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Run the demo:

```bash
./build/sre-intel --width 640 --height 360 --output sre-intel-output.ppm
```

On Windows with a Visual Studio generator, the executable is normally under `build/Release/`.

## Memory model

The framebuffer uses 3 bytes per pixel for RGB color and 4 bytes per pixel for depth: approximately **7 bytes per pixel**, excluding vector/object overhead and the executable. At 640×360 this is about 1.54 MiB. The program reports the exact storage used by these two buffers.

## Project layout

- `include/sre/framebuffer.hpp` — framebuffer, vertex, depth and memory API
- `src/framebuffer.cpp` — CPU rasterizer, depth buffer, PPM output
- `include/sre/translation.hpp` — normalized source commands and internal render IR
- `src/translation.cpp` — command translator and software executor
- `src/main.cpp` — small translated-command rendering demo
- `tests/sre_tests.cpp` — deterministic correctness tests
- `docs/ARCHITECTURE.md` — current pipeline and boundaries

## Development rules

- Implement and test one graphics feature at a time.
- Keep API adapters separate from the software backend.
- Reject unsupported commands explicitly.
- Measure memory and performance instead of inventing FPS claims.
- Keep the launcher separate from the renderer.

## License

No license has been selected yet. Until one is added, all rights are reserved by the copyright holder.
