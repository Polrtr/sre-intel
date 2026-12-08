# LARP-AMD integration notes

## Upstream component

This repository pins the public fork [iceboerg00/larp-amd](https://github.com/iceboerg00/larp-amd) as a Git submodule at commit `6b5c936a56d376f6b3d24225be9cd855eae73b5a`. The upstream README describes it as an Xbox Series-to-Windows compatibility layer and provides a release launcher workflow. It is not a generic DirectX 12-to-Vulkan translator.

The upstream project is licensed GPL-3.0-or-later. Keep its LICENSE, copyright notices, source history, and modifications clearly marked. If distributing a combined/modified covered work, follow GPL-3.0 obligations and publish corresponding source under compatible terms. SRE-INTEL's own license must be selected separately; do not claim the whole combined tree is proprietary or MIT.

## Responsibilities

| Component | Responsibility |
|---|---|
| LARP-AMD | Console compatibility runtime, D3D12 host execution, shader/pipeline work, game startup path, upstream launcher release |
| SRE-INTEL | Experimental CPU rasterizer, normalized render IR, geometry/clipping utilities, bounded OBJ test loader, memory/performance experiments |
| Integration | Reproducible source pin, build orchestration, hardware preflight and diagnostics contract |

SRE-INTEL currently does **not** implement a D3D12 device, D3D12 command-list interception, Vulkan device, shader compiler, or live LARP render backend. Its CPU renderer cannot be inserted into LARP by changing a setting. Do not advertise this as an operational merged graphics backend.

## Why the components stay separate

LARP-AMD's D3D12 path depends on real Windows GPU driver capabilities. SRE-INTEL is a small CPU rasterization experiment. A clean process boundary lets us test the renderer independently and avoids destabilizing LARP's runtime. The first useful bridge is a read-only hardware/profile advisor and diagnostic report. Any future render bridge must be an explicit, versioned IPC/API protocol and must be proven with synthetic workloads before it is considered for a game runtime.

## Initialize and build

```bash
git submodule update --init --recursive
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
cmake --build build --target larp-amd-runtime --config Release
```

The LARP build target compiles the Rust runtime only. Release launcher assets/package steps remain governed by upstream instructions.

## Hardware constraint for low-memory PCs

The upstream LARP-AMD README currently documents a page-file/system-memory issue around an approximately 11 GB requirement and GPU feature requirements including mesh shaders. Integrated Intel graphics may be supported only when the exact device and driver expose the required features. An 8 GB machine is therefore a likely poor fit; SRE-INTEL cannot manufacture missing GPU features or physical memory. The preflight tool should report incompatibility rather than forcing unsupported settings.
