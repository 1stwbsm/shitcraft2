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
sc_mesh_gather_snapshot(snap, section_coord, blocks);  // or world-gen's bulk copy (proposal)
sc_mesh_input in = { blocks, light /*or NULL*/, 0xF0, 0 };
sc_mesh_output out;
sc_mesh_section(ctx, &in, &out);   // out.stream[OPAQUE|CUTOUT|TRANSLUCENT|FLUID]
// copy out.stream[s].verts (quad_count*4 vertices) into the upload staging buffer before
// the next sc_mesh_section on this ctx.
```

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
  faces but culls nothing.
- **Cull group** = `texture_set`. Water at every level state shares one group, so faces between
  water blocks of different levels are culled, while water against lava or glass keeps both faces.
- `SC_LAYER_INVISIBLE`, air and ids ≥ `sc_block_count()` produce nothing and cull nothing.
- **AO** (0fps): `ao = side1&&side2 ? 0 : 3-(side1+side2+corner)`, from the three cells in front
  of the face around each vertex.
- **Smooth light**: the rounded mean of {front, side1, side2, corner}, skipping occluders (and the
  corner if both sides are occluders), computed separately for sky and block.
- **Merging** requires identical 64-bit keys: texture | 4×AO | 4×sky | 4×block. This is exact:
  adjacent visible faces share their common edge's corner values, so equal keys mean the
  attributes are constant along the merge axis. The tests check this by interpolating every
  emitted triangle at every unit corner against a naive mesher.
- Quads come out grouped by face (`face_first[7]` per stream) so the renderer can skip
  back-facing groups per section.

## Performance (single worker, `bench_mesher`, RelWithDebInfo -O2)

Budget (BUDGETS.md): ≤ 1.0 ms per section and ≥ 400 sections/s.

| case | µs mean | µs p99 | verts/section avg (max) |
|---|---|---|---|
| terrain + light, non-empty sections (laptop on battery, powersave) | 218 | 453 | 7 762 (26 660) |
| terrain + light, non-empty sections (laptop on AC) | 147 | 310 | same |
| checkerboard 32³ (synthetic worst case), on AC | 1 560 | — | 393 216 |

The full tables are in the M2b report. Realistic sections are 2–5× inside the budget. The
synthetic worst cases (every block isolated, 98 304 quads, 3 MiB of vertices) are over 1.0 ms;
see Limitations.

## Limitations / follow-ups

- Worst-case sections (checkerboard, 50 % random noise) take 1.6–3.3 ms. Ideas: build keys
  SIMD-style per row, skip key building for isolated faces, write vertices with non-temporal
  stores. Such sections don't occur in generated terrain, but player-built or nuke-debris fields
  could produce them.
- Fluids render as full cubes: no level-lowered top surface and no flow direction yet (reserved
  vertex bits exist).
- Translucent quads are not sorted; sort per section at draw time (or per frame for the section
  containing the camera).
- Cutout has no wind attribute bit yet; the shader can key sway off the texture layer for now.
- Non-cube shapes (slabs, stairs, plants as crossed quads) are not supported.
- No light in `sc_world_snapshot`; see `PROPOSAL-snapshot-padded-copy.md`.
