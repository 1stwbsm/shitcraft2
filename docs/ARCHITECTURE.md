# Shitcraft 2.0 — Architecture

Owner: Lead Architect. Status: **v1 (Milestone 0)**. Changes to this document and to
`include/sc/*.h` go through the contract-change process in §11.

This document is the single source of truth for how the engine is put together. Every
specialist agent reads it before writing code. If code and this document disagree, the
document wins until a contract change says otherwise.

---

## 1. Goals that drive every decision

1. **A voxel world that looks photographed.** Crisp cubes, cinematic light and materials.
2. **Violent simulation at scale.** Thousands of debris cubes, dozens of ragdolls, nukes that
   rewrite 400-block-radius regions — without hitching the frame.
3. **A team of specialists working in parallel.** Modules talk only through the contracts in
   `include/sc/` and the event bus. No module includes another module's private headers.
4. **Deterministic simulation.** World generation is a pure function of `(seed, chunk coord)`.
   Gameplay simulation runs at a fixed 60 Hz so it can be replayed by QA and (later) networked.

## 2. Conventions

| Topic | Rule |
|---|---|
| Language | C17, no C++. `-Wall -Wextra -Wpedantic -Werror` (GCC/Clang), `/W4 /WX` (MSVC). |
| Prefix | Public symbols `sc_`, macros/enums `SC_`. Module-private symbols are `static` or prefixed with the module, e.g. `wgen_`. |
| Units | 1 world unit = 1 block = **1 metre**. Seconds, kilograms, Newtons, Joules. Angles in radians. |
| Axes | Right-handed, **+Y up**, -Z forward for cameras. Block (x,y,z) occupies `[x,x+1)×[y,y+1)×[z,z+1)`. |
| World height | Y ∈ [0, 512). Sea level **Y = 192**. Bedrock floor at Y = 0..4. |
| Integer types | `<stdint.h>` everywhere. `int32_t` for block coords, `int64_t` never needed for X/Z within ±2^30. |
| Booleans | `<stdbool.h>`. |
| Memory | No naked `malloc` outside `src/core/alloc*`. Use `SC_ALLOC`/`SC_FREE` (tagged, leak-tracked) or an arena/pool. |
| Errors | Functions that can fail return `bool` or a `sc_result` enum; never `abort()` in release except via `SC_ASSERT_ALWAYS`. |
| Handles | Cross-module references are **handles** (generation-checked integers), never raw pointers that outlive a call. |
| Threads | Only the main thread touches OpenGL, SDL windows/input, and the ECS structural API. See §5. |
| Headers | Every module `.c`/`.h` starts with a comment: purpose, ownership, thread-safety. |

## 3. Module map

```
             +-------------------- include/sc/  (contracts, Lead-owned) --------------------+
             |                                                                              |
platform ── core ── ecs ── events ─────────────────────────────────────────────────────────┤
   │          │                                                                             │
   │          ├── world (chunks, gen, light, fluid, save) ── world/mesh (voxel-mesher)      │
   │          ├── physics (bodies, broadphase, solver, voxel collide) ── physics/ragdoll    │
   │          ├── anim (rigs, skinning, IK, procedural)                                     │
   │          ├── render (rhi backend, pipeline, sky, water, post, particles, decals)       │
   │          ├── audio                                                                     │
   │          ├── ui                                                                        │
   │          └── game (player, survival, farming, crafting, weapons, explosives, gore,    │
   │                    nuke, creatures, animals, ai)                                       │
   └────────────────────────────────────────────────────────────────────────────────────────┘
```

Dependency rules (enforced by review and by CMake target link lists):

- `core` depends on nothing but `platform` and libc.
- `ecs` and the event bus live in `core`/`ecs`, depend only on `core`.
- `world`, `physics`, `anim`, `render`, `audio`, `ui` depend on `core`, `ecs` and **contract
  headers only** of other modules.
- `game/*` may call any module through its contract header.
- Nothing depends on `game/*` except `src/main.c`.
- Each module is a CMake static library: `sc_core`, `sc_platform`, `sc_ecs`, `sc_world`,
  `sc_physics`, `sc_anim`, `sc_render`, `sc_audio`, `sc_ui`, `sc_game`. The executable
  `shitcraft2` links them all. Tests link only what they need.

## 4. Frame and tick model

The simulation runs at a **fixed 60 Hz** (`SC_TICK_DT = 1/60 s`). Rendering runs uncapped or
vsynced and interpolates between the last two simulation states with `alpha ∈ [0,1)`.
At most **5 ticks per frame** are run (spiral-of-death clamp); excess time is dropped and
logged.

### 4.1 One frame (main thread)

```
frame_begin()                    arena reset, profiler frame mark, hot-reload poll
platform_pump_events()           SDL events -> input state, window events
while (accumulator >= dt):       fixed ticks
    tick(dt)                     see 4.2
render_extract(alpha)            build immutable sc_render_frame snapshot from ECS
render_submit(frame)             GL work; GPU timer queries
ui_frame()                       immediate-mode UI, console overlay, F3 profiler
audio_update(listener)           3D voice params, music state
frame_end()                      swap, job-system frame fence for "frame" jobs
```

### 4.2 One tick — phases in fixed order

| # | Phase (`sc_tick_phase`) | Main systems |
|---|---|---|
| 0 | `SC_PHASE_INPUT` | Input → player intent component |
| 1 | `SC_PHASE_PRE_SIM` | Console commands, spawn queue, world streaming requests |
| 2 | `SC_PHASE_AI` | Perception, behavior trees/utility AI, pathfinding requests (jobs) |
| 3 | `SC_PHASE_GAMEPLAY` | Survival stats, farming, crafting, player actions, weapons fire, ballistics |
| 4 | `SC_PHASE_PHYSICS` | Character controllers, rigid bodies, debris, ragdolls (islands as jobs) |
| 5 | `SC_PHASE_ANIM` | Animation graphs, procedural animation, IK, ragdoll blend |
| 6 | `SC_PHASE_EVENTS` | Event bus dispatch: damage → gore/audio/AI/UI, etc. |
| 7 | `SC_PHASE_WORLD_COMMIT` | Apply queued block edits, lighting/fluid/stress updates, remesh requests |
| 8 | `SC_PHASE_POST_SIM` | Cleanup, deferred entity destruction, LRU budgets (corpses, decals) |

Systems register into a phase with a priority (`sc_ecs_register_system`). Within a phase
systems run in priority order on the main thread; a system may fan out to jobs internally and
must **join them before returning** unless the work is explicitly "async" (world gen, meshing,
saving, nuke carving), which communicates back via completion queues drained in
`SC_PHASE_PRE_SIM` or `SC_PHASE_WORLD_COMMIT`.

## 5. Threading model

- **Main thread:** SDL, OpenGL, ECS structural changes (create/destroy/add/remove component),
  event dispatch, block-edit commit.
- **Worker threads:** `N = cores - 1` (min 2) running the job system (`sc_jobs.h`).
  Work-stealing deques, jobs are small function+data records, counters for dependencies.
  Job priorities: `HIGH` (physics islands, frame-critical), `NORMAL` (meshing, pathfinding),
  `LOW` (world gen, nuke carving, save, asset load).
- **IO thread:** one dedicated thread for blocking file IO (region saves, asset reads),
  fed by a queue. Never blocks the main thread.
- **Audio thread:** owned by miniaudio. Talks to the game only through a lock-free command
  ring (`src/audio/`), never touches the ECS.

Data rules:
- ECS component arrays may be **read** by jobs during a phase, and **written** by jobs only for
  disjoint entity ranges handed out by the owning system. No structural changes off-main.
- `sc_event_emit()` is thread-safe (per-thread buffers merged at dispatch).
- World block reads from jobs go through `sc_world_snapshot` or the chunk's read-only palette
  copy; block writes from jobs go through `sc_world_edit_batch` which is committed on main.
- Any new lock must be documented in the module header comment with its ordering.

## 6. Memory

| Allocator | Lifetime | Use |
|---|---|---|
| Frame arena (per thread) | One frame | Temp arrays, render extract, UI vertices. Reset at `frame_begin`. |
| Tick arena | One tick | Per-tick scratch for systems. |
| Level arena | World session | Registries, static tables loaded with a world. |
| Pools (`sc_pool`) | Explicit | Entities, chunks/sections, particles, physics bodies, decals, sounds. |
| Heap (`SC_ALLOC`) | Explicit | Everything else; tagged with `sc_mem_tag`, leak report on shutdown (debug). |

Memory budgets per tag are in `docs/perf/BUDGETS.md`; the F3 overlay shows live usage per tag.

## 7. Entity-Component-System

- **Entity** = `sc_entity` (64-bit: 32-bit index + 32-bit generation). `SC_ENTITY_NULL` is 0.
- **Storage:** archetype tables with SoA columns, 16 KiB chunks. Component types registered at
  startup with size/alignment; ids are dense `uint16_t`.
- **Queries** iterate matching archetype chunks and hand out column pointers (no per-entity
  pointer chasing). `sc_ecs_query_each_chunk()` is the hot-loop primitive.
- **Command buffers** (`sc_ecs_cmd`) let jobs request structural changes, played back on main
  at the end of the phase.
- Components are POD; no owned heap pointers inside components (use handles).
- Core component set (declared in `sc_ecs.h`): Transform, PrevTransform (for interpolation),
  Velocity, RenderMesh, RigInstance, Health, Faction, CreatureInfo, PhysicsBody,
  AudioEmitter, Lifetime. Domain modules register their own private components.

## 8. Event bus

- Events are POD records ≤ 192 bytes: `sc_event_header` + typed payload, declared in
  `sc_events.h`. Types are `sc_event_type` enums, grouped by domain with reserved ranges.
- Emitted from any thread; buffered; **dispatched in `SC_PHASE_EVENTS`** in emit order per
  thread, threads merged by tick sequence number (deterministic order: main thread first,
  then worker buffers by worker index then emit order).
- Subscribers register `(type, callback, user, priority)`. Callbacks run on main thread and
  may emit further events; those are dispatched in the same phase in a second pass (max 4
  passes, then deferred to next tick with a warning).
- **Immediate** events (`sc_event_emit_now`) are reserved for UI/console and must not be used
  by simulation code.

Canonical flows:
- Gunshot: `weapons` emits `SC_EVT_WEAPON_FIRED` (audio: shot sound; AI: hearing) → ballistics
  hits → `SC_EVT_DAMAGE` (gore: blood/wound; audio: impact/vocal; AI: pain/flee; UI: hit marker,
  kill feed) → if lethal `SC_EVT_DEATH` (ragdoll: activate; creatures: drop state; gameplay: loot).
- Block hit: `SC_EVT_BLOCK_DAMAGED` → gore-vfx decals, audio; `SC_EVT_BLOCK_BROKEN` → physics
  debris, world remesh.
- Explosion: `SC_EVT_EXPLOSION` → physics impulse, world carving, damage fan-out, audio, gore.
- Nuke: `SC_EVT_NUKE_DETONATE` → every phase in brief §8.3, each owned by its module.

## 9. World

- **Section** = 32³ blocks, palette-compressed (bits per index ∈ {0,1,2,4,8,16}).
- **Column** = 16 sections (512 blocks tall) + heightmaps + biome map (4×4×4 cells).
- Block ids are `uint16_t` (`sc_block_id`) into the block registry (`sc_world.h`), which
  holds gameplay & simulation properties: hardness, ballistic material class, flammability,
  scorched-to / vitrified-to transforms, light emission, opacity, render layer, sounds, drops.
  Block **state** (orientation, growth stage, damage, wetness) is packed into the 16-bit id
  space via per-block state counts, not a separate array.
- Block damage accumulation (bullets chipping) lives in a sparse hash per section.
- Light: skylight + block light, 4 bits each, flood-filled on jobs.
- Generation is a pipeline of passes per column (`noise → terrain → caves → surface → ores →
  structures → decoration → light`), each a job, each pure given seed and neighbours'
  prior-pass outputs (structures read a 3×3 neighbourhood).
- Streaming: player-centred, priority by distance & view direction; gen/mesh/save are
  async jobs and **never** stall main > 2 ms.
- Saving: 32×32-column region files, zstd or LZ4 compressed, written by the IO thread from
  immutable snapshots.

## 10. Rendering

- `src/render/backend/` exposes a thin RHI (`sc_rhi_*` in `sc_render.h`): buffers, textures,
  samplers, pipelines, render passes, indirect draws, timer queries. GL 4.6 backend first
  (DSA, persistent-mapped buffers, MDI). macOS GL 4.1 fallback disables MDI/compute features
  as documented in `docs/contracts/MACOS_FALLBACK.md` (created by render-graphics).
- Game code never calls GL. It fills an `sc_render_frame` during `render_extract`: camera,
  lights, voxel draw lists, skinned meshes, particles, decals, volumetric emitters (fireball,
  mushroom cloud), post-FX parameters, and per-frame globals (time of day, weather, flash).
- Pipeline (v1): G-buffer (visibility-buffer later if profiling warrants) → CSM → GTAO →
  deferred lighting → sky/atmosphere → forward transparent (water, glass, particles) → TAA →
  bloom → auto-exposure → tonemap (AgX default) → UI.
- All features toggleable via cvars `r_*`, grouped into presets Potato/Low/Medium/High/Ultra.

## 11. Contract-change process

1. Specialist writes a proposal in `docs/contracts/proposals/NNNN-short-name.md`:
   motivation, the exact header diff, affected modules, migration.
2. Lead reviews, edits the header, bumps the header's `SC_*_API_VERSION`, records it in
   `docs/STATUS.md` under *Contract changes*, and notifies affected agents in their next brief.
3. Until approved, the specialist works against the current contract (stub or adapter).

## 12. Quality gate (per brief §0.5)

`specialist → code-reviewer (loop) → qa-tester → perf-profiler → Lead integration + screenshots
→ visual/feel critique (fresh agent, screenshots only) for player-facing features`. Results are
recorded in `docs/STATUS.md`. No merge to `main` without every applicable stage green.

## 13. Branching

- `main` is always green (builds warning-free, tests pass, game launches).
- Each task: branch `m<N>/<agent>/<topic>` in its own worktree. Lead merges with `--no-ff`.
- Commit messages: `<module>: <imperative summary>`.

## 14. Build

- CMake ≥ 3.20, presets `debug` (ASan+UBSan), `relwithdebinfo`, `release`.
- Third-party code vendored in `third_party/<lib>/` with its LICENSE; compiled with warnings
  relaxed for that target only.
- One-command build: `cmake --preset debug && cmake --build --preset debug`.
- Tests: `ctest --preset debug` (unit + integration); soak tests opt-in label `soak`.

## 15. Originality

All names, textures, models, sounds, music and UI are original. Reviewers reject anything
that resembles an existing game's IP (block textures, mob designs, item names, HUD layouts,
signature mechanics). See `docs/DESIGN.md` §Originality.
