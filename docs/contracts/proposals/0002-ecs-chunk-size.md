# 0002 — ECS chunk size: 16 KiB misses the 1.5x-of-SoA iteration bar; propose 64 KiB

Author: engine-core · Status: proposed (needs Lead decision) · Affects: ARCHITECTURE §7 (doc only;
no header change), `docs/perf/BUDGETS.md` exception log if 16 KiB is kept

## Problem
ARCHITECTURE §7 fixes archetype chunks at **16 KiB**. The engine-core quality bar requires ECS iteration
**within 1.5x of a hand-written SoA loop**. Measured (RelWithDebInfo, gcc 14 -O2, Ryzen 7 7445HS, 1M
entities with Transform(32 B)+Velocity(24 B), `pos += vel*dt`, best of 15, `tests/ecs/bench_ecs.c`):

| Chunk | ECS serial query vs hand SoA |
|---|---|
| 16 KiB (current) | **1.68x to 1.76x** (3.3 to 3.6 ms vs 1.9 to 2.2 ms) |
| 32 KiB | about 1.3x |
| 64 KiB | **1.20x to 1.22x** |

Already applied at 16 KiB (they gave about 2.0x down to 1.7x): chunks carved from 2 MiB huge-page-eligible
slabs, column starts staggered by 192 B to break 4 KiB aliasing between columns, and a software
prefetch of the next chunk's column heads. The rest of the gap is structural. Each 16 KiB chunk
splits every column into 6 to 8 KiB runs, so the hardware stream prefetchers restart about 4000 times
per pass. A standalone C experiment with no ECS code shows the same ratio for the bare layout.

## Proposal
Set the chunk size to **64 KiB** (one constant: `ECS_CHUNK_BYTES` in `src/ecs/ecs.c`; build-time
override `-DSC_ECS_CHUNK_KB=N` is already supported). Cost: an archetype with few entities still
owns one 64 KiB chunk. With about 200 archetypes expected that is roughly 12 MiB worst case, inside
the ECS line of the memory budget. Parallel iteration is unaffected (it is per-chunk jobs either way).

## Alternative
Keep 16 KiB and record a BUDGETS.md exception ("ECS serial iteration ≤ 1.8x hand SoA").

Until a decision is made the default stays at 16 KiB per the architecture, and `bench_ecs` (label
`bench`, run with `ctest --preset bench`) fails its 1.5x check on purpose.
