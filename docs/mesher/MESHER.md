# CPU voxel mesher (M2b)

Owner: voxel-mesher. Code: `src/world/mesh/mesh.{h,c}`, `mesh.cmake`. Tests/bench:
`tests/mesher/`. Vertex format: `VERTEX_FORMAT.md`.

## API in one screen

```c
sc_mesh_tables *t = sc_mesh_tables_create();         // main, after the block registry is final
sc_mesh_tables_set_face_texture(t, grass, SC_FACE_POS_Y, layer_grass_top);  // optional
sc_mesh_ctx *ctx = sc_mesh_ctx_create(t);              // one per worker thread
// job (SC_JOB_NORMAL):
sc_block_id blocks[SC_MESH_PAD_VOLUME];  uint8_t light[SC_MESH_PAD_VOLUME];
sc_mesh_gather_snapshot(snap, section_coord, blocks, light);  // one sc_world_snapshot_copy_box
sc_mesh_input in = { blocks, light /*or NULL*/, 0xF0, 0 };
sc_mesh_output out;
sc_mesh_section(ctx, &in, &out);   // out.stream[OPAQUE|CUTOUT|TRANSLUCENT|FLUID]
// copy out.stream[s].verts (quad_count*4 vertices, quad_count <= SC_MESH_MAX_QUADS) into the
// upload staging buffer before the next sc_mesh_section on this ctx.
sc_mesh_ctx_trim(ctx);             // optional: release oversized buffers right away
```

Link `sc_world_mesh` (the INTERFACE target from `mesh.cmake`) to get `mesh.h` on the include path.

## Memory

- The per-worker ctx holds about 80 KiB of scratch plus 4 output streams of
  `SC_MESH_INITIAL_QUADS` (4096) quads each, 128 KiB per stream: 591 KiB in total (`t_shrink`).
- Streams grow by doubling, clamped at `SC_MESH_MAX_QUADS` = 196 608 quads (6 MiB per stream).
- Shrink policy: at the end of each `sc_mesh_section`, a stream whose capacity exceeds 4×4096 and
  that the call filled to less than 1/4 counts as under-used. After
  `SC_MESH_SHRINK_AFTER_CALLS` (8) consecutive under-used calls it is realloc'd down to the
  smallest 4096·2^k that holds its quads; the live output is preserved. A well-used call resets
  the count, so alternating big and small sections don't thrash. A pathological section holds
  memory for at most 8 more calls on that worker; `sc_mesh_ctx_trim` releases it immediately.
- Out of memory: `sc_mesh_section` returns false with every stream empty (`face_first[6] == 0`),
  leaks nothing and leaves the ctx usable (`t_oom`, via the shim's injection hook). Steady state is about 0.6 MiB per worker
  (more only while a terrain section needs more than 4096 quads in a stream), so 11 workers use
  about 6.5 MiB of the 128 MiB SC_MEM_MESH budget. The worst transient is 4 × 6 MiB per worker.

Input: 34³ padded ids (the section plus a 1-block border), with `SC_MESH_PIDX(x,y,z)` = x fastest,
then z, then y, on padded coordinates. Light is optional: hi nibble sky, lo nibble block, the
same layout as the blocks.

## Rules

| Layer (stream) | Emits a face toward neighbour N unless… | AO | Greedy |
|---|---|---|---|
| OPAQUE | N is an occluder | yes | yes |
| CUTOUT (leaves) | N is an occluder; or `SC_MESH_CULL_CUTOUT_SAME` and N has the same id | yes | yes (key includes texture, so different alpha textures never merge) |
| TRANSLUCENT (glass) | N is an occluder; or N is translucent with the same cull group | no (3) | yes |
| FLUID (water/lava) | N is an occluder; or N is fluid with the same cull group | no (3) | yes |

- **Occluder** = `layer == SC_LAYER_OPAQUE && (flags & SC_BF_OPAQUE)`, a full opaque cube. Only
  occluders cull neighbours and cast AO. An opaque-layer block without `SC_BF_OPAQUE` still emits
  faces but culls nothing. Against stone in a checkerboard that gives 101 376 opaque quads.
- Visibility for every layer is computed from per-row bitmasks (`E & ~O(front)`). Only faces
  whose front cell has the same layer get a per-face id or cull-group check.
- **Cull group** = `texture_set`. Water at every level state shares one group, so faces between
  water blocks of different levels are culled, while water against lava or glass keeps both faces.
- `SC_LAYER_INVISIBLE`, air and ids ≥ `sc_block_count()` produce nothing and cull nothing.
- **AO** (0fps): `ao = side1&&side2 ? 0 : 3-(side1+side2+corner)`, from the three cells in front
  of the face around each vertex.
- **Smooth light**: the rounded mean of {front, side1, side2, corner}, skipping occluders (and the
  corner if both sides are occluders), computed separately for sky and block. Slices with 96 or
  more faces compute it once per vertex on a 33×33 grid. That's exact: when both sides are
  occluders the value is just the front cell, and otherwise it's the grid value.
- **Merging** requires identical 64-bit keys: texture | 4×AO | 4×sky | 4×block. This is exact:
  adjacent visible faces share their common edge's corner values, so equal keys mean the
  attributes are constant along the merge axis. The tests check this by interpolating every
  emitted triangle at every unit corner against a naive mesher.
- Quads come out grouped by face (`face_first[7]` per stream) so the renderer can skip
  back-facing groups per section.

## Performance (single worker, `bench_mesher 15`, -O2 -g, pinned to one core, median of 5 runs)

Budget (BUDGETS.md): ≤ 1.0 ms per section and ≥ 400 sections/s; exception BE-001 covers the
synthetic worst cases.

Timing on this laptop is noisy (battery + `powersave` EPP, other agents compiling). The same
binary varied about 2× between sessions. Compare columns within one run, not across runs.

| case | 2026-12-04 (AC, idle) µs mean | 2026-12-05 (battery, load 4–9) µs mean |
|---|---|---|
| terrain + light, non-empty sections | 147 (p99 310) | 445 (p99 937) |
| terrain no light, non-empty sections | 107 | 305 |
| checkerboard stone (98 304 quads) | 1 560 | 4 785 |
| 2-cutout checkerboard + light (196 608 quads) | — | 13 731 (was 18 594 before the mask/grid change) |
| 2-glass checkerboard + light (196 608 quads) | — | 12 566 (was 16 843) |
| empty / enclosed | 3 / 16 | 9 / 62 |

Realistic sections fit the budget with margin when the machine is idle. All the synthetic
worst cases go over 1.0 ms (BE-001).

## Limitations / follow-ups

- Worst-case sections are over 1.0 ms. The dominant remaining costs are per-face key building
  (AO bit extraction and texture lookup) and vertex emission: 196 608 quads write 6 MiB. Ideas:
  build keys per row with SIMD, emit with non-temporal stores, or split pathological sections
  into two jobs. An isolated-face fast path doesn't help the 196 608-quad case: every face there
  has visible neighbours, and only the alternating texture stops merging.
- Fluids render as full cubes: no level-lowered top surface and no flow direction yet (reserved
  vertex bits exist).
- Translucent quads are not sorted; sort per section at draw time (or per frame for the section
  containing the camera).
- Cutout has no wind attribute bit yet; the shader can key sway off the texture layer for now.
- Non-cube shapes (slabs, stairs, plants as crossed quads) are not supported.
