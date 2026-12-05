# Status Board

Maintained by the Lead Architect. Updated at every hand-off, review and merge.

**Current milestone:** 1 — Skeleton (in progress)
**Last updated:** 2026-12-05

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
| M1 skeleton (resumed; WIP recovered as db734dd) | engine-core | `m1/engine-core/skeleton` | Delivered (CMake debug 11/11, TSan 7/7, GL 4.6 window); in review + QA | — | code-reviewer + qa-tester running |
| M1b artgen PBR texture tool + 10 materials | procedural-art | `m1b/procedural-art/artgen` | In progress | — | — |
| M2a palette sections, chunk map, streaming, basic terrain, skylight | world-gen | `m2/world-gen/voxel-core` | Delivered (4172 checks; 1 vs 8 worker hash equal; 3.3–4.3k columns/s); implementing contract v3 + hash pin before review | — | — |
| M2b greedy mesher, AO, ≤8B vertex, layers | voxel-mesher | `m2/voxel-mesher/greedy` | Delivered (583 checks, exact vs naive; terrain 0.15–0.22 ms/section); in review | — | code-reviewer running |
| M5a AABB tree, narrowphase, voxel sweeps, kinematic capsule | physics | `m5/physics/foundations` | In progress | — | — |
| M4a RHI (GL 4.6 DSA), shader hot-reload, deferred PBR skeleton, auto-exposure, AgX | render-graphics | `m4/render-graphics/rhi` (based on M1 branch) | In progress | Rebase after M1 merge | — |

## Blockers

| Id | Description | Owner | Raised |
|---|---|---|---|
| ~~B-001~~ ✅ resolved 2026-12-04 (user installed toolchain) | Dev machine lacked `cmake`, `ninja`, `pkg-config`, `libsdl3-dev` (only SDL2 runtime present). Needs `sudo apt-get install -y cmake ninja-build pkg-config libsdl3-dev` (Debian 13). | User | 2026-12-03 |

## Budget exceptions

| Id | System | Exception | Reason | Follow-up |
|---|---|---|---|---|
| BE-001 | voxel-mesher | Synthetic worst-case sections (checkerboard / 50 % noise) mesh in 1.6–3.3 ms vs 1.0 ms budget | Worker-thread only (no main-thread hitch); generated terrain 0.15–0.22 ms | Per-row SIMD key build / isolated-face fast path, before M10 (explosion debris fields) |

## Agent roster & splits

17 agents defined in `.claude/agents/` (see ARCHITECTURE §3 for ownership). No splits yet.

## Contract changes

| # | Header | Change | Version | Date |
|---|---|---|---|---|
| — | all | Initial contracts v1 | 1 | 2026-12-03 |
| 0002 | sc_ecs (impl) | ECS chunk size 16 KiB → 64 KiB — **approved** (1.20× vs 1.5× budget at ≤~12 MB extra; beats a standing budget exception) | — | 2026-12-05 |
| 0004 | sc_world v2 | `sc_world_snapshot_get_light`, `sc_world_snapshot_copy_box` — **approved & applied** (additive); world-gen implements, mesher consumes | 2 | 2026-12-05 |
| 0005 | sc_core / sc_world v3 | Pin `sc_hash_coords` to core impl (vector 0xC440C45BE25B0D13; world-gen shim differed); `SC_BLOCK_INVALID`; dirty unsubscribe; get_block main-thread-only — **approved & applied** | 3 | 2026-12-05 |
| 0001, 0003 | sc_core / sc_platform | Lifecycle/headless APIs; atomic profile-scope ids — pending review opinion | — | 2026-12-05 |

## Review records

| Change | Reviewer verdict | QA | Perf | Visual critique | Merged |
|---|---|---|---|---|---|
| M0 docs & contracts | Lead self-check (headers compile clean) | n/a | n/a | n/a | `main` |
