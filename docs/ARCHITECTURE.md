# SRE-INTEL architecture (0.2.0)

## Current command path

```text
Future API-specific adapter
        |
        | normalizes supported operations
        v
ApiCommand (source tag + typed payload)
        |
        v
CommandTranslator
        |
        | emits a supported internal command
        v
RenderCommand (SRE internal representation)
        |
        v
SoftwareCommandExecutor
        |
        v
Framebuffer (RGB + Z-buffer)
        |
        v
PPM image
```

## What the translation layer does today

The translator accepts two normalized operations: `ClearColor` and `DrawTriangle`. It validates command origin and vertex finiteness, converts each supported payload to the internal `RenderCommand` variant, and returns a clear error for unsupported operations.

`Direct3D12Adapter` and `VulkanAdapter` are source labels only. No native API objects, command buffers, shaders, device drivers, or game processes are read or intercepted. A future adapter must translate real API state into the normalized SRE structures and be tested independently before it is considered supported.

## Software backend

The backend rasterizes screen-space triangles at pixel centers. It interpolates depth across the triangle and keeps the fragment with the smaller depth value. Clearing a frame resets color and depth. Memory accounting reports the RGB and float depth vector storage.

## Deliberately separate component

A launcher/process-start component is not part of this repository. OpenCode can develop it separately. The renderer exposes a C++ library and a standalone demo; it does not own application discovery, game startup, patching, injection, DRM, or anti-cheat behavior.

## Next technical milestones

1. Define and test clip-space conventions before adding transforms.
2. Add homogeneous clipping and perspective-correct interpolation.
3. Add indexed meshes and a bounded model loader.
4. Add benchmark scenes with fixed resolution, command count, and repeatable timing.
5. Prototype one documented API adapter at a time, beginning with a tiny standalone test program—not a commercial game integration.
