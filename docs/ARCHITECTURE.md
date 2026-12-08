# SRE-INTEL architecture (0.3.0)

## Component layout

```text
LARP-AMD (pinned upstream submodule)
  Windows Xbox-Series compatibility runtime
  D3D12 host execution and shader/pipeline handling
  upstream release launcher workflow
              |
              | separate process/build boundary
              v
SRE-INTEL
  C++17 core library
  normalized render-command IR
  CPU framebuffer + Z-buffer
  matrix transforms + homogeneous clipping
  bounded OBJ geometry loader
  tests and future performance advisor
```

LARP-AMD remains the game compatibility runtime. SRE-INTEL is a separate experimental renderer and diagnostics component. There is no live connection from SRE's CPU framebuffer into LARP's D3D12 command stream.

## SRE command path

```text
Normalized ApiCommand
       |
       v
CommandTranslator
       |
       v
RenderCommand
       |
       v
SoftwareCommandExecutor
       |
       v
Framebuffer (RGB + Z-buffer)
```

The current translator accepts `ClearColor` and `DrawTriangle`. `Direct3D12Adapter` and `VulkanAdapter` are origin labels only. They do not capture native API objects, command buffers, shaders, device drivers, or game processes. Native adapters remain future work.

## 3D geometry utilities

- `Mat4` uses row-major storage and column-vector transforms.
- `clip_triangle` clips homogeneous clip-space coordinates against the six Direct3D/Vulkan clip planes (`-w <= x,y <= w`, `0 <= z <= w`) and triangulates the resulting polygon.
- `load_obj` reads a deliberately limited OBJ subset (positions and faces), triangulates polygon faces, and enforces configurable file, vertex and triangle limits.
- OBJ UVs, normals, materials, groups and texture loading are not implemented.

## LARP-AMD boundary

LARP-AMD is pinned as a Git submodule under `third_party/larp-amd`. The root CMake project offers an explicit `larp-amd-runtime` target that invokes Cargo. It is not part of the default build because Rust, Windows SDK, DXC and the C++ build tools are separate prerequisites.

The upstream launcher/release packaging remains upstream-owned. SRE does not patch game files, bypass DRM/anti-cheat, inject code into a game, or claim to supply missing GPU capabilities.

## First integration milestone

Build a read-only hardware/profile advisor that reports:
- OS and architecture;
- CPU model and physical RAM;
- Direct3D feature levels and mesh-shader support from documented Windows APIs;
- adapter vendor/device/driver;
- available memory and page-file status;
- LARP-AMD's documented compatibility constraints.

The advisor must recommend only settings that LARP itself exposes and must report unsupported hardware honestly. A later profile handoff should use documented LARP config keys and preserve the user's existing configuration.

## Performance discipline

Benchmark SRE's own deterministic scenes separately from LARP. Record resolution, triangle count, frame time, peak resident memory, compiler, CPU and build type. Never infer that a faster SRE microbenchmark makes an unrelated D3D12 game run faster.
