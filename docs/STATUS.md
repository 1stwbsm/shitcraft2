# Status Board

Maintained by the Lead Architect. Updated at every hand-off, review and merge.

**Current milestone:** 1 — Skeleton (in progress)
**Last updated:** 2026-12-05 (repo public: github.com/1stwbsm/shitcraft2, GPL-3.0)

## ⏸ PAUSED 2026-12-07 (user switched to other projects)

All agents told to commit WIP and stop. To resume, in order:
1. **M1 merge** — QA gate **PASS WITH BUGS** (5 presets 0 warnings, TSan 148/148, soaks flat RSS; 8 bugs M1-001..008 filed); re-review **APPROVED w/ nits**.
   Integration WIP on local branch `lead/integrate-m1` @ f6842f7 (worktree `.claude/worktrees/lead-integrate`): M1 rebased on main with authors reset to repo identity; sc_core.h v2 (0003 sites + 0001 prof/cvar APIs) done but **unbuilt**.
   Left: promote 0001 platform APIs (`sc_platform_init_ex`, text sink/capture → sc_platform.h; `sc_core_request_quit/quit_requested` → sc_core.h), build all presets, ctest, ff-merge to main, push. QA decisions pending Lead OK: `gpu_offscreen_selftest_input` DISABLED; `known_bug` WILL_FAIL convention (recommend approve both).
2. **M1c gpu-select** (`m1/engine-core/gpu-select` @ 8047815 WIP): GPU selection + `--offscreen/--hidden` + re-review nits 1–7 **done 2. **M1c gpu-select** (`m1/engine-core/gpu-select`): GPU selection + `--offscreen/--hidden` + M1 re-review nits + QA bugs verified on both GPUs (debug only)**; proposal 0009 written. Left: full debug/tsan/relwithdebinfo, rebase, drop guarded 0003 copies, QA removes WILL_FAIL on `gpu_offscreen_selftest_input` (now passes), Windows code uncompiled; then QA bugs (M1-007 High `/timescale 0` soft-lock required before merge). Rebase on main after step 1.
3. **Merge M2b mesher, M5a physics** (both approved) — shims → real core, add to tests/CMakeLists foreach.
4. **M4a render** — fix round WIP @ a13e40d on `m4/render-graphics/rhi-m1v2`: review fixes A1, A3–A8 written but **unbuilt** (build broken: one leftover `debug_pop(x)` → `debug_pop()` at rhi_gl.c:1000). Next: build + offscreen ctest on both GPUs; A2 IBL tolerance/amortise; B1/B3 LUT sky driving sky+IBL, sun 0 below horizon; B2 GTAO + spec occlusion; B4 real white cube + labelled lamp; B5 exposure/ACES; B6 FXAA/dither/grid/depth view/PCF; B7 furnace + grey-card scenes, m4a2 shots; then re-review + re-critique. Renumber its proposal (0009 taken by gpu-select → 0010).
5. **M2a world-gen** — fix round 3 delivered @ c41913a; re-review 3 **incomplete, no blockers found so far** (phantom-light + top-layer fixes hold by code read; chunked queue safe). Left: run reviewer fuzz `tests/world/review/review_light_fuzz.c` (committed, unwired), time inline parked-edit replay (up to 1M edits/column), document cross-update batch ordering vs slicing in sc_world.h; NIT global dirty hold.
6. **M1b artgen** — round-2 rework of all 12 recipes committed WIP @ db17cb1 (`m1b/procedural-art/artgen`). Working tree has **121 half-regenerated PNGs — do not commit**; regenerate with Release `artgen --contact-sheet`, run Debug sanitizer ctest + fuzz, then re-critique. Perf 8.1/10 s (thin margin).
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
| M1 skeleton (resumed; WIP recovered as db734dd) | engine-core | `m1/engine-core/skeleton` | All review items + 0003/0007/fp-determinism done @ 51c962f (debug 29/29, tsan 12/12, bench_ecs 1.22–1.39×); **Re-review APPROVED (with nits)**: cmd-buffer race verified fixed (TSan 8×0 warnings); SHOULD-FIX cmd-create index pool is schedule-dependent (breaks cross-worker hash once jobs create entities) + nits → land on gpu-select. QA final matrix pending → merge | — | CHANGES REQUIRED: BLOCKING ECS cmd-buffer race (UAF), + OOB free-list, unbounded cmd indices, stale worker queries, arena overflow, shutdown order, 64 KiB chunks, module CMake helper, MSVC align |
| M1b artgen PBR texture tool + 11 materials | procedural-art | `m1b/procedural-art/artgen` | Code fixes + art rework round 2 in progress | — | Visual critique **3.5/10**: tiling landmarks, height not source of truth, baked AO, flat roughness; planks + grass_side too close to an existing game's look; leaves black-alpha bug. Code review: CHANGES REQUIRED — BLOCKING OOB write in `ag_normalize_pct` on non-finite recipe values; float-cast UB family (argf/argi accept inf/nan); MSVC C4996 |
| M2a palette sections, chunk map, streaming, basic terrain, skylight | world-gen | `m2/world-gen/voxel-core` | Fix round 3 done @ c41913a (both blockers fixed; phantom 59→0 mismatches, seed spike 4.28→1.3 ms, slice-independence fuzz 0/2.1M; + top-layer sky-source bug found by fuzz; chunked light queues). **Re-review 3 running** | — | Re-review CHANGES REQUIRED: BLOCKING phantom skylight dependent on slice timing (stale source kept during removal when change pending + revert); BLOCKING change-seeding ignores deadline (r=40 carve 5.24 ms). + batch order key (→ 0008), dirty after unload, dirty held until relight settles, inline parked replay, min light slice |
| M2b greedy mesher, AO, ≤8B vertex, layers | voxel-mesher | `m2/voxel-mesher/greedy` | **Review APPROVED**; nits done @ fa207d6 (727 checks); QA/perf at integration with real core | Merge after M1 (needs sc_core) | CHANGES REQUIRED: BLOCKING worst case is 196 608 quads/stream (doc said 98 304), + buffer shrink, adopt copy_box, registry coverage |
| M5a AABB tree, narrowphase, voxel sweeps, kinematic capsule | physics | `m5/physics/foundations` | **APPROVED; nits R1/R2/R3/R6 landed @ 38e96f4** (6/6 × 5 build variants, hash b02e9b2931ff9a78). Ready; re-verify against real core at integration | Merge after M1 | M5b backlog: debris contact budget, snapshot coverage via mask_bits, unloaded=solid, **R5 start-overlap depth axis → embedded box sinks at ≥~300 m/s**, R4 seam-hit refinement |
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
