# WillEngineV3

![Drain hall from the engine's first game: concrete pillars, a hanging cage, an animated fox and character, all lit in real time](docs/images/hero.jpg)

A C++23 / Vulkan game engine I am building solo, to deepen my engine and rendering knowledge and to ship games on. It has a GPU-driven meshlet renderer with hardware ray tracing, ReSTIR DI and real-time GI, a parallel ECS, Jolt physics and an editor with live MCP access. Its first game is a short physics-based rolling-ball demo that exercises most of the engine.

![Development timeline, Jan to Dec 2026: Vulkan and meshlets; deferred raster stack; editor, scenes and prefabs; arenas, TLSF and own containers; visibility buffer and GPU-driven culling; ReSTIR DI with ray tracing and ReLAX; DDGI and radiance cache GI; async compute, FSR2 and MCP tooling; parallel ECS with access-checked waves; ropes and skinning](docs/images/timeline.svg)

<table>
  <tr>
    <td width="50%"><img src="docs/images/restir.jpg" alt="Bistro street corner at night lit by many shadowed string lights and lamps, using ReSTIR DI"><br><sub>Bistro at night: many shadowed lights, ReSTIR DI</sub></td>
    <td width="50%"><img src="docs/images/gi_split.jpg" alt="Same hall with indirect lighting off on the left and on on the right"><br><sub>Indirect lighting off (left) / on (right)</sub></td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/images/culling.jpg" alt="Meshlet occlusion culling frozen at a street camera on the left, and the same culled scene viewed from above on the right"><br><sub>Camera view (left) / Culling seen from above (right)</sub></td>
    <td width="50%"><img src="docs/images/editor.jpg" alt="Editor during simulation with a selected skinned fox and its animator in the inspector"><br><sub>Editor mid-simulation: skinned mesh and animator inspector</sub></td>
  </tr>
</table>

**Performance:** Bistro exterior, 2560×1440 output (FSR 2 from 1080p), RX 7900 XT, profile build: 12.1 ms GPU (82 fps), fully dynamic with ReSTIR DI, ray-traced GI and reflections, and ReLAX. CPU per frame: 0.9 ms render thread, 0.2 ms game thread. Async compute saves 1.3 ms.

## Rendering
- Render graph: about 130 passes in 73 waves per frame, with declared reads/writes, automatic barriers batched per wave and transient resource aliasing. [render-graph](src/render/render-graph), [full graph](docs/renderer/render_graph.svg)
- Visibility buffer; GPU-driven mesh-shader meshlets with two-phase Hi-Z occlusion culling. [geometry_passes.cpp](src/render/passes/geometry_passes.cpp)
- Hardware ray tracing via ray queries; skinned meshes and ropes rebuild their BLAS on frames they deform. [deform_blas_store.cpp](src/render/systems/deform_blas_store.cpp)
- ReSTIR DI with spatiotemporal reuse and ReGIR candidate sampling. [restir_passes.cpp](src/render/passes/restir_passes.cpp)
- Diffuse GI: DDGI plus a hashed world-space radiance cache feeding a screen-space final gather; TLAS, DDGI and cache updates run on async compute. [radiance_cache_passes.cpp](src/render/passes/radiance_cache_passes.cpp)
- Denoising: my own ports of ReLAX and ReBLUR, with NVIDIA NRD integrated as a switchable reference. [relax](shaders/lighting/denoise/relax), [reblur](shaders/lighting/denoise/reblur), [nrd_denoiser.cpp](src/render/passes/nrd_denoiser.cpp)

![The same view rendered in real time on the left and with the engine's path-traced reference on the right](docs/images/gi_reference.jpg)
<sub>Real-time (left) / the engine's built-in path-traced reference (right)</sub>

## Engine
- Jolt physics with constraints and ropes; skinned meshes. [rope_system.cpp](src/engine/systems/rope_system.cpp)
- Editor with an MCP server for live engine access. [src/engine/mcp](src/engine/mcp)
- Frame pacing on a grid from the monitor's vblank. [docs/engine/frame_pacing.md](docs/engine/frame_pacing.md)
- ECS systems declare their component access and run in parallel waves on enkiTS; debug builds assert on undeclared access. [system_graph.h](src/engine/systems/system_graph.h), [access_check.h](src/engine/core/access_check.h)

## Core
- Tagged TLSF pools per domain, per-frame arenas and virtual-memory reservations: every byte attributed, transients reset each frame. [memory_manager.h](src/core/memory/memory_manager.h)
- Own containers (fixed, inline, arena, virtual-memory backed) in place of the std ones. [src/core/containers](src/core/containers)
- Lock-free handle allocator for async load jobs and bindless slots, generation-tagged against ABA. [lock_free_handle_allocator.h](src/core/memory/lock_free_handle_allocator.h)
- Concurrent generational slot pool for assets: stable addresses, add and remove from any thread. [concurrent_slot_pool.h](src/core/containers/concurrent_slot_pool.h)

## Testing
- `run_stress.py quick` runs the layering check, Catch2 unit tests and container stress tests, then boots a headless engine instance. `soak` goes deeper with long asset, skinning and scene churn. [run_stress.py](scripts/stress/run_stress.py)
- Module layering is checked against an allowed table with a baseline that only shrinks (empty today), and each module links alone against only what it may use. [check_layers.py](scripts/stress/check_layers.py)

## Building
**Platform:** Windows. Linux is planned.

**GPU:** NVIDIA Turing or AMD RDNA3 and newer, with mesh shaders, ray queries and descriptor buffers.

**Tools:** Visual Studio 2022, CMake 4.0+, Ninja, Python 3, Vulkan SDK 1.4.363.1.

From an x64 Native Tools Command Prompt for VS 2022, configure and build the development configuration (optimized, with debug info). Building `will-engine` also builds the game DLL and shaders.

```
cmake -S . -B cmake-build-development-visual-studio -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build cmake-build-development-visual-studio --target will-engine
cmake-build-development-visual-studio\will-engine.exe
```
