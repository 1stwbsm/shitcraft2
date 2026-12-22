# Status Board

Maintained by the Lead Architect. Updated at every hand-off, review and merge.

**Current milestone:** 1 — Skeleton (in progress)
**Last updated:** 2026-12-05 (repo public: github.com/1stwbsm/shitcraft2, GPL-3.0)

## ▶ RESUMED 2026-12-18 (paused 2026-12-07) — work order

Agents resumed: engine-core, render-graphics, procedural-art, world-gen. Order:
1. **M1 MERGED 2026-12-21** (sc_core.h v2, sc_platform.h v2). Gate on NixOS / GCC 16.2 / SDL 3.4.20: debug, tsan, relwithdebinfo, release, headless — 0 warnings, all tests pass (debug `gpu_offscreen_smoke` first failed on a dev-shell library path; fixed in flake.nix, re-run passes on RTX 4050 and Radeon 740M). `repro_cmd_race` starvation flake fixed (80/80 under load). Open QA bugs M1-001..008 ship as known; M1-007 (High, `/timescale 0` soft-lock) is being fixed on gpu-select.
   **Dev box is now NixOS:** build with `nix develop -c ...` (flake.nix); EGL vendor files are in `/run/opengl-driver/share/glvnd/egl_vendor.d/`.
2. **M1c gpu-select** — delivered @ 398f08d, rebased on main. GPU selection verified on NixOS on both GPUs (default = RTX 4050); `--offscreen/--hidden`; re-review nits 1-7; QA bugs M1-001..008 fixed, no known_bug tests left. Tests pass in all five presets (debug 36, relwithdebinfo 36, release 36, headless 30, tsan 14). Lead decisions: pause-test regex corrected; console commands also run once per frame while paused (sc_core.h comment); cheat cvars from user.ini ignored while cheats are off. **Code review running** → merge. Windows/macOS paths uncompiled.
3. **M2b mesher + M5a physics MERGED 2026-12-21.** Five-preset gate on the combined tree: 0 warnings, all pass (debug 34, headless 33, relwithdebinfo 34, release 34, tsan 12); physics golden hash b02e9b2931ff9a78 unchanged on GCC 16.2. Left: perf-profiler pass on a quiet machine (BE-001 still open); mesher tests still use their own world stand-in, so add a real sc_world integration test when M2a lands (its src/world/CMakeLists.txt replaces the Lead glue and must keep the mesh.cmake include).
4. **M4a render** — fix round WIP @ a13e40d on `m4/render-graphics/rhi-m1v2`: review fixes A1, A3–A8 written but **unbuilt** (build broken: one leftover `debug_pop(x)` → `debug_pop()` at rhi_gl.c:1000). Next: build + offscreen ctest on both GPUs; A2 IBL tolerance/amortise; B1/B3 LUT sky driving sky+IBL, sun 0 below horizon; B2 GTAO + spec occlusion; B4 real white cube + labelled lamp; B5 exposure/ACES; B6 FXAA/dither/grid/depth view/PCF; B7 furnace + grey-card scenes, m4a2 shots; then re-review + re-critique. Renumber its proposal (0009 taken by gpu-select → 0010).
5. **M2a world-gen** — fix round 4 done, rebased on main with the real core @ ec1fb6f: 524,288 parked edits now 1.21–1.32 ms worst update (was 20–28 ms), via private staging of columns in a job; batches ordered per tick; direct edits skip the dirty hold; golden hash ac2d4c73dcd2a9c5 unchanged on GCC 16. **Re-review 4 and five-preset gate running** → merge.
6. **M1b artgen** — round 2 @ 1564ec9: independent visual critique **4.5/10** (was 3.5; author self-rated 6–7.5). Originality risks resolved; AO, leaf alpha, ore-on-stone fixed. **Accepted as placeholders for the first flyable build, not as final art.** Code re-review **APPROVED WITH NITS** (130 PNGs reproduced byte for byte, 0 sanitizer reports). Last small round running: plank stripe + nits, then merge.
   **Art round 3 (deferred until the textures can be judged in-engine):** (a) flat posterised fills: add continuous multi-scale detail inside clasts, stones, gravel and plank bands; (b) real cobble layout variants, 2–3 variants for grass_top/grass_side/bark/planks, per-material rotation rules, ore nodules cut at variant edges (3.5x interior RMSE), macro tint in shader; (c) height as source of truth for dirt (cracks not in albedo), sand (stamped pits), sand_side (herringbone); re-author bark as vertical ridges.
Untracked `aa_before.png`, `aa_after.png`, `contact.png` in repo root are visual-critic crops (safe to delete).

## Milestones

| # | Milestone | Lead agent(s) | Status | Gate (review / QA / perf / visual) |
|---|---|---|---|---|
| 0 | Architecture, contracts, agents, budgets, status | Lead | ✅ Done | self-check: all `include/sc/*.h` compile standalone with `-std=c17 -Wall -Wextra -Wpedantic -Werror` |
| 1 | Skeleton: CMake, window, GL, input, timestep, log, console, allocators, jobs, ECS, events | engine-core | 🟡 Delegated | — / — / n/a / n/a |
| 1b | artgen tooling bootstrap (parallel with 1) | procedural-art | 🟡 Delegated | |
| 2 | Voxel core | world-gen, voxel-mesher | 🟡 Data core + CPU mesher delegated (pre-M1, against contracts) | |
| 3 | World gen | world-gen | ⏸ | |
| 4 | Renderer v1 | render-graphics | 🟡 RHI + deferred skeleton delegated | |
| 5 | Player & physics | physics | 🟡 Foundations delegated (pre-M1, against contracts) | |
| 6 | Rigs & ragdolls | ragdoll-animation | ⏸ | |
| 7 | Animals | creatures-ai, procedural-art, gameplay-systems | ⏸ | |
| 8 | Guns | weapons-combat, audio | ⏸ | |
| 9 | Gore | gore-vfx, ragdoll-animation | ⏸ | |
| 10 | Explosives | weapons-combat, physics, world-gen | ⏸ | |
| 11 | Nukes | nuclear-destruction + support | ⏸ | |
| 12 | Renderer v2 | render-graphics | ⏸ | |
| 13 | Hostiles & NPCs | creatures-ai | ⏸ | |
| 14 | Survival, farming, crafting, UI, audio polish | gameplay-systems, ui-ux, audio | ⏸ | |
| 15 | Optimization & release | perf-profiler + owners | ⏸ | |

## Active tasks

Parallel policy: modules depending only on `core` + contract headers start before M1 merges,
in their own worktrees, testing against a test-only `core_shim.c`; the Lead swaps the shims for
real `sc_core` and wires module CMakeLists into the root at integration.

| Task | Owner | Branch | Status | Blockers | Last review |
|---|---|---|---|---|---|
| M1 skeleton | engine-core | main | **MERGED 2026-12-21** | — | Approved with nits; nits + QA bugs M1-001..008 → gpu-select |
| M1b artgen PBR texture tool + 11 materials | procedural-art | `m1b/procedural-art/artgen` | Code fixes + art rework round 2 in progress | — | Visual critique **3.5/10**: tiling landmarks, height not source of truth, baked AO, flat roughness; planks + grass_side too close to an existing game's look; leaves black-alpha bug. Code review: CHANGES REQUIRED — BLOCKING OOB write in `ag_normalize_pct` on non-finite recipe values; float-cast UB family (argf/argi accept inf/nan); MSVC C4996 |
| M2a palette sections, chunk map, streaming, basic terrain, skylight | world-gen | `m2/world-gen/voxel-core` | Fix round 3 done @ c41913a (both blockers fixed; phantom 59→0 mismatches, seed spike 4.28→1.3 ms, slice-independence fuzz 0/2.1M; + top-layer sky-source bug found by fuzz; chunked light queues). **Re-review 3 running** | — | Re-review CHANGES REQUIRED: BLOCKING phantom skylight dependent on slice timing (stale source kept during removal when change pending + revert); BLOCKING change-seeding ignores deadline (r=40 carve 5.24 ms). + batch order key (→ 0008), dirty after unload, dirty held until relight settles, inline parked replay, min light slice |
| M2c GPU voxel renderer: vertex arena, mesh scheduling, MDI, GPU frustum culling, shadow pass | voxel-mesher | `m2/voxel-mesher/gpu-render` | Started 2026-12-21 (critical path to first flyable build) | Lands after M4a and M2a | — |
| M5b rigid bodies, solver, islands/sleeping, debris contacts, CCD | physics | `m5/physics/dynamics` | Started 2026-12-21 | — | — |
| M2b greedy mesher, AO, ≤8B vertex, layers | voxel-mesher | `m2/voxel-mesher/greedy` | **MERGED 2026-12-21** | — | CHANGES REQUIRED: BLOCKING worst case is 196 608 quads/stream (doc said 98 304), + buffer shrink, adopt copy_box, registry coverage |
| M5a AABB tree, narrowphase, voxel sweeps, kinematic capsule | physics | `m5/physics/foundations` | **MERGED 2026-12-21** | — | M5b backlog: debris contact budget, snapshot coverage via mask_bits, unloaded=solid, **R5 start-overlap depth axis → embedded box sinks at ≥~300 m/s**, R4 seam-hit refinement |
| M1c GPU selection: `r_gpu` cvar / `--gpu` (auto→dedicated, dedicated, integrated, index/PCI id), `/gpu list`, pre-context env/exports (PRIME offload, NvOptimus/AmdPowerXpress), GL_RENDERER verification + warning | engine-core | `m1/engine-core/gpu-select` (from M1 tip) | In progress (user request: never default to the iGPU); also adds `--offscreen`/`--hidden` (no focus-stealing windows) + M1 re-review nits | Merge right after M1 | — |
| M4a RHI (GL 4.6 DSA), shader hot-reload, deferred PBR + IBL, 1 shadow cascade, auto-exposure, AgX/ACES | render-graphics | `m4/render-graphics/rhi-m1v2` (on M1 @ 51c962f; drop old `rhi` branch) | Delivered (render tests 2/2, 0 GL errors; 1080p Low iGPU ~2.1–3.3 ms/frame) | Merge after M1 | Visual critique **4/10**: IBL ≠ drawn sky (shadows 3.2 B/R vs sky 2.1; ground hemisphere ~black), direct sun below horizon at twilight, grey-green sunset / orange twilight zenith, white cube lit with no light (emissive/bug), daylight key 2/3–1 EV low, ACES crushes toe. Code review **CHANGES REQUIRED** (BLOCKING: render_gpu_smoke opens a window / fails offscreen; IBL rebuilt every frame 0.55 ms; depth feedback loop; strtok; fence timeout; partial-init leak). Combined fix round sent |

## Blockers

| Id | Description | Owner | Raised |
|---|---|---|---|
| ~~B-001~~ ✅ resolved 2026-12-04 (user installed toolchain) | Dev machine lacked `cmake`, `ninja`, `pkg-config`, `libsdl3-dev` (only SDL2 runtime present). Needs `sudo apt-get install -y cmake ninja-build pkg-config libsdl3-dev` (Debian 13). | User | 2026-12-03 |

## Budget exceptions

| Id | System | Exception | Reason | Follow-up |
|---|---|---|---|---|
| BE-001 | voxel-mesher | Synthetic worst-case sections mesh in 1.6–3.3 ms (stone checkerboard) up to ~9–14 ms (two-cutout checkerboard + light, 196 608 quads; load-dependent) vs 1.0 ms budget | Worker-thread only (no main-thread hitch); generated terrain 0.15–0.22 ms | Per-row SIMD key build / non-temporal emit / split pathological sections, before M10 (explosion debris fields). Logged in BUDGETS.md |

## Agent roster & splits

17 agents defined in `.claude/agents/` (see ARCHITECTURE §3 for ownership). No splits yet.

## Contract changes

| # | Header | Change | Version | Date |
|---|---|---|---|---|
| — | all | Initial contracts v1 | 1 | 2026-12-03 |
| 0002 | sc_ecs (impl) | ECS chunk size 16 KiB → 64 KiB — **approved** (1.20× vs 1.5× budget at ≤~12 MB extra; beats a standing budget exception) | — | 2026-12-05 |
| 0004 | sc_world v2 | `sc_world_snapshot_get_light`, `sc_world_snapshot_copy_box` — **approved & applied** (additive); world-gen implements, mesher consumes | 2 | 2026-12-05 |
| 0005 | sc_core / sc_world v3 | Pin `sc_hash_coords` to core impl (vector 0xC440C45BE25B0D13; world-gen shim differed); `SC_BLOCK_INVALID`; dirty unsubscribe; get_block main-thread-only — **approved & applied** | 3 | 2026-12-05 |
| 0006 | sc_physics v2 / sc_world v4 | Capsule/box sweeps, debug-draw callback; `snapshot_mask_bits` (bit order changed to x,z,y) — **approved & applied** | 4 | 2026-12-05 |
| 0007 | sc_engine.h (new) / sc_world v5 | Public lifecycle header for main.c + tests (`sc_core_init/shutdown/desc`); column-unload callback — **approved & applied** | 5 | 2026-12-05 |
| 0008 | sc_world v6 | `sc_world_edit_batch_begin_ordered(flags, order_key)` (deterministic overlap order from sim state); snapshot-light + subscription-lifetime semantics documented — **approved & applied** | 6 | 2026-12-06 |
| 0001 | sc_core / sc_platform | Approved in part: promote prof stats/overlay, cvar iteration, text capture, quit request, platform_init_ex; core init/shutdown stay private. Header edit at M1 merge | — | 2026-12-05 |
| 0003 | sc_core | Approved with changes: static site struct + out-of-line `sc_prof_begin_site`; add SCOPE_BEGIN/END(var). Header edit at M1 merge | — | 2026-12-05 |

## Review records

| Change | Reviewer verdict | QA | Perf | Visual critique | Merged |
|---|---|---|---|---|---|
| M0 docs & contracts | Lead self-check (headers compile clean) | n/a | n/a | n/a | `main` |
