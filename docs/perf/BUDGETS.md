# Performance & Memory Budgets

Owner: Lead (targets) / perf-profiler (enforcement). Every specialist stays inside its line.
Over-budget work is a **blocking** review finding unless the Lead grants a written exception
recorded at the bottom of this file.

Reference targets (brief §3):
- **Ultra:** 60 FPS @ 1440p, RTX 3070-class, 32-chunk render distance → 16.6 ms frame.
- **Low:** 60 FPS @ 1080p, Intel Xe / Radeon 680M → 16.6 ms frame.
- **No main-thread hitch > 2 ms** from chunk generation, meshing, saving or nuke carving.

Budgets are measured in the RelWithDebInfo build with the F3 profiler, averaged over a 600-frame
capture of the standard benchmark scenes (`tests/bench/`, owned by perf-profiler):
`bench_flyover` (fly at 30 m/s over mixed biomes), `bench_firefight` (20 soldiers, 30 animals,
gore 3), `bench_nuke_strategic` (detonation at 600 m, capture 60 s), `bench_farm` (200 animals).

## 1. Main-thread CPU (per frame, 60 Hz sim ⇒ one tick per frame typical)

| System | Owner | Avg (ms) | p99 (ms) |
|---|---|---|---|
| Platform/input/event pump | engine-core | 0.10 | 0.3 |
| ECS overhead + event dispatch | engine-core | 0.30 | 0.6 |
| World streaming/commit (main part) | world-gen | 0.50 | **2.0** |
| Mesh upload (GPU buffer writes) | voxel-mesher | 0.40 | 1.5 |
| AI (main part; jobs excluded) | creatures-ai | 0.60 | 1.2 |
| Gameplay (survival/farming/crafting) | gameplay-systems | 0.30 | 0.6 |
| Weapons + ballistics | weapons-combat | 0.30 | 0.8 |
| Physics (main orchestration; islands on jobs) | physics | 0.60 | 1.5 |
| Animation + ragdoll (main part) | ragdoll-animation | 0.40 | 1.0 |
| Gore/particles CPU side | gore-vfx | 0.30 | 0.8 |
| Nuke orchestration (main part) | nuclear-destruction | 0.30 | **2.0** |
| Render extract + command submission | render-graphics | 2.50 | 4.0 |
| UI | ui-ux | 0.40 | 0.8 |
| Audio (game side) | audio | 0.10 | 0.3 |
| **Total main thread** | | **≤ 7.1** | ≤ 12 |

## 2. Worker-thread CPU (aggregate per frame across all workers, 6-core reference)

| Work | Owner | Budget |
|---|---|---|
| Physics islands + debris (2000 bodies) | physics | 4 ms |
| Ragdolls (32 active) | ragdoll-animation | 2 ms |
| Skinning/pose + IK (200 creatures) | ragdoll-animation | 1.5 ms |
| Pathfinding + perception | creatures-ai | 2 ms |
| Meshing throughput | voxel-mesher | ≥ 400 sections/s, ≤ 1.0 ms per 32³ section |
| World gen throughput | world-gen | ≥ 60 columns/s (32×512×32) |
| Nuke carving (Tsar) | nuclear-destruction | crater fully committed within 20 s, never > 2 ms main |

## 3. GPU (ms per frame)

| Pass | Owner | Ultra 1440p / 3070 | Low 1080p / iGPU |
|---|---|---|---|
| Shadows (CSM) | render-graphics | 1.8 | 1.5 (2 cascades, no PCSS) |
| Voxel G-buffer (incl. culling) | voxel-mesher | 2.5 | 4.0 |
| Skinned / fur / feathers | render-graphics | 1.2 | 1.0 (no fur shells) |
| Decals | gore-vfx | 0.3 | 0.3 |
| GTAO + SSR + SSGI | render-graphics | 2.2 | 0.6 (SSAO half-res only) |
| Deferred lighting + sky | render-graphics | 1.3 | 1.5 |
| Volumetric clouds + fog | render-graphics | 1.5 | 0.8 (low-res, no clouds shadow) |
| Water | render-graphics | 0.7 | 0.6 |
| Particles | gore-vfx | 0.6 | 0.6 |
| Nuke volumes (fireball/mushroom) | nuclear-destruction + render | 1.5 (when active) | 1.5 (half-res) |
| TAA + post + tonemap | render-graphics | 1.0 | 1.0 |
| UI | ui-ux | 0.2 | 0.2 |
| **Total** | | **≤ 14.8** | **≤ 13.6** |

## 4. Memory (resident, steady state, 32-chunk view distance)

| Tag | Owner | CPU RAM | VRAM |
|---|---|---|---|
| WORLD (palettes, light, metadata) | world-gen | 1.2 GB | — |
| MESH (CPU staging) / voxel vertex arena | voxel-mesher | 128 MB | 1.0 GB |
| RENDER (targets, textures, shadow maps) | render-graphics | 64 MB | 1.6 GB Ultra / 600 MB Low |
| PHYSICS | physics | 96 MB | — |
| ANIM | ragdoll-animation | 48 MB | 32 MB |
| AI | creatures-ai | 64 MB | — |
| GORE (particles/decals) | gore-vfx | 32 MB | 128 MB |
| NUKE (density fields, job state) | nuclear-destruction | 256 MB peak | 192 MB peak |
| AUDIO | audio | 256 MB | — |
| UI + fonts | ui-ux | 24 MB | 32 MB |
| **Total** | | **≤ 2.2 GB** | **≤ 3.0 GB Ultra** |

## 5. Entity / object caps (LRU-evicted beyond cap)

| Object | Cap (Ultra) | Cap (Low) |
|---|---|---|
| Physics debris cubes | 4000 | 800 |
| Active ragdolls | 48 | 16 |
| Corpses | 128 | 32 |
| Blood/scorch decals | 4096 | 1024 |
| GPU particles | 500 000 | 100 000 |
| Shell casings | 512 | 128 |
| Living creatures simulated | 400 | 150 |

## Exceptions log

| Date | System | Exception | Approved by |
|---|---|---|---|
| 2026-12-05 | voxel-mesher (BE-001) | Synthetic worst-case sections exceed the 1.0 ms/section meshing budget: stone checkerboard ~2.3–4.8 ms; two-cutout / two-glass checkerboard + light (196 608 quads/stream) ~9–14 ms (load-dependent). Worker-thread only, never on main; generated terrain 0.15–0.25 ms mean, p99 < 0.6 ms. Follow-up before M10: per-row SIMD key build, non-temporal emit, split pathological sections across two jobs. | Lead |
