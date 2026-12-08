# SRE-INTEL

Experimental CPU-based 3D rendering and graphics optimization engine.

SRE-INTEL is an educational systems-programming project exploring how selected graphics tasks can be performed efficiently on the CPU, how memory use can be controlled, and how rendering workloads can be measured on modest hardware.

## Current status

**Stage 0 — project foundation**

- [x] C++17 project structure
- [x] CMake build configuration
- [x] CPU framebuffer
- [x] PPM image output
- [x] Basic software triangle rasterization
- [ ] Depth buffer
- [ ] Vertex/index buffers and mesh loading
- [ ] Clipping and perspective-correct interpolation
- [ ] Profiling and memory benchmarks
- [ ] Optional graphics API interoperability experiments

This is an experimental renderer, not a finished game engine or a drop-in replacement for a GPU. CPU rendering is expected to be slower for many graphics workloads. Performance and compatibility claims will only be made after reproducible tests.

## Build

Requirements:
- CMake 3.20 or newer
- A C++17 compiler (MSVC, GCC, or Clang)

```bash
cmake -S . -B build
cmake --build build --config Release
```

Run the executable from the build output directory. It writes `sre-intel-output.ppm` to the current working directory.

## Project layout

- `include/sre/framebuffer.hpp` — framebuffer and color types
- `src/framebuffer.cpp` — pixel storage, triangle rasterization, PPM export
- `src/main.cpp` — small rendering demonstration

## Development principles

1. Build small, testable rendering features before attempting complex workloads.
2. Keep memory allocations explicit and measurable.
3. Prefer deterministic tests and benchmark results over unsupported FPS claims.
4. Keep optional GPU/API integration separate from the CPU renderer.
5. Document limitations and hardware requirements honestly.

## License

No license has been selected yet. Until one is added, all rights are reserved by the copyright holder.
