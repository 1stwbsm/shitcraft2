# Proposal (draft, for the Lead): bulk padded copy + light access on `sc_world_snapshot`

Author: voxel-mesher. Placed here because this task restricted edits to `docs/mesher/`; the Lead
should move it to `docs/contracts/proposals/NNNN-snapshot-padded-copy.md` if accepted.

## Motivation
1. The mesher needs per-vertex smooth light, but `sc_world_snapshot` exposes only block ids.
   `sc_world_get_light` is main-thread only.
2. Gathering a 34³ padded block array through `sc_world_snapshot_get` costs 39 304 calls per
   section. A bulk copy that decodes palettes per section run is far cheaper.

## Header diff (`include/sc/sc_world.h`, bump `SC_WORLD_API_VERSION` to 2)
```c
uint8_t sc_world_snapshot_get_light(const sc_world_snapshot *s, int32_t x, int32_t y, int32_t z);
/* Copies the box [min, min+size) into dense arrays (x fastest, then z, then y). Either output
 * may be NULL. Cells outside the snapshot read as air / light 0xF0 above ground. Any thread. */
void    sc_world_snapshot_copy_box(const sc_world_snapshot *s, sc_ivec3 min, sc_ivec3 size,
                                   sc_block_id *out_ids, uint8_t *out_light);
```

## Affected modules
world-gen (implements both), voxel-mesher (uses them: `sc_mesh_gather_snapshot` becomes a thin
wrapper around `copy_box(min = sec*32-1, size = 34³)`), physics/AI (optional users).

## Migration
None. These are additions. Until then the mesher meshes with `light = NULL` and a constant
default light.
