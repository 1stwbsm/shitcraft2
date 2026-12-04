# Status Board

Maintained by the Lead Architect. Updated at every hand-off, review and merge.

**Current milestone:** 1 — Skeleton (in progress)
**Last updated:** 2026-12-04

## Milestones

| # | Milestone | Lead agent(s) | Status | Gate (review / QA / perf / visual) |
|---|---|---|---|---|
| 0 | Architecture, contracts, agents, budgets, status | Lead | ✅ Done | self-check: all `include/sc/*.h` compile standalone with `-std=c17 -Wall -Wextra -Wpedantic -Werror` |
| 1 | Skeleton: CMake, window, GL, input, timestep, log, console, allocators, jobs, ECS, events | engine-core | 🟡 Delegated | — / — / n/a / n/a |
| 1b | artgen tooling bootstrap (parallel with 1) | procedural-art | 🟡 Delegated | |
| 2 | Voxel core | world-gen, voxel-mesher | 🟡 Data core + CPU mesher delegated (pre-M1, against contracts) | |
| 3 | World gen | world-gen | ⏸ | |
| 4 | Renderer v1 | render-graphics | ⏸ | |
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
| M1 skeleton (resumed; WIP recovered as db734dd) | engine-core | `m1/engine-core/skeleton` | In progress | — | — |
| M1b artgen PBR texture tool + 10 materials | procedural-art | `m1b/procedural-art/artgen` | In progress | — | — |
| M2a palette sections, chunk map, streaming, basic terrain, skylight | world-gen | `m2/world-gen/voxel-core` | In progress | — | — |
| M2b greedy mesher, AO, ≤8B vertex, layers | voxel-mesher | `m2/voxel-mesher/greedy` | In progress | — | — |
| M5a AABB tree, narrowphase, voxel sweeps, kinematic capsule | physics | `m5/physics/foundations` | In progress | — | — |
| Renderer v1 / QA harness | render-graphics / qa-tester | — | Queued: start when M1 merges (need GL context / `tests/` harness) | M1 | — |

## Blockers

| Id | Description | Owner | Raised |
|---|---|---|---|
| ~~B-001~~ ✅ resolved 2026-12-04 (user installed toolchain) | Dev machine lacked `cmake`, `ninja`, `pkg-config`, `libsdl3-dev` (only SDL2 runtime present). Needs `sudo apt-get install -y cmake ninja-build pkg-config libsdl3-dev` (Debian 13). | User | 2026-12-03 |

## Agent roster & splits

17 agents defined in `.claude/agents/` (see ARCHITECTURE §3 for ownership). No splits yet.

## Contract changes

| # | Header | Change | Version | Date |
|---|---|---|---|---|
| — | all | Initial contracts v1 | 1 | 2026-12-03 |

## Review records

| Change | Reviewer verdict | QA | Perf | Visual critique | Merged |
|---|---|---|---|---|---|
| M0 docs & contracts | Lead self-check (headers compile clean) | n/a | n/a | n/a | `main` |
