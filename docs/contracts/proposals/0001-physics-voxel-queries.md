# Proposal 0001 — physics: shape sweeps, debug draw, batched voxel solidity

Author: physics (M5a). Status: proposed. Number is provisional (the Lead may renumber).

## Motivation
1. Gameplay/AI need capsule and box sweeps against terrain + bodies (mantle checks, AI stepping,
   placement validation). Today `sc_physics.h` has only raycast, sphere sweep and sphere overlap.
   M5a already implements exact voxel capsule/AABB sweeps internally.
2. "Debug draw of contacts/AABBs" is in the physics quality bar, but there is no contract to emit
   debug lines without depending on render.
3. Box-vs-voxel contact generation reads ~68 blocks per debris box through
   `sc_world_snapshot_get` (one call each). A batched solidity query for a box region lets physics
   build one occupancy bitmap per island per tick instead (and lets world-gen do it with direct
   palette access).

## Header diff

```c
/* sc_physics.h  (SC_PHYSICS_API_VERSION 1 -> 2) */
sc_phys_hit sc_physics_sweep_capsule(sc_vec3 a, sc_vec3 b, float radius, sc_vec3 delta, uint32_t mask);
sc_phys_hit sc_physics_sweep_box(sc_vec3 center, sc_vec3 half_extents, sc_quat rot, sc_vec3 delta, uint32_t mask);

/* Debug draw: physics calls fn for every line when enabled (cvar phys_debug_draw). Main thread,
 * after sc_physics_step. Colours RGBA8. */
typedef void (*sc_phys_debug_line_fn)(sc_vec3 a, sc_vec3 b, uint32_t rgba, void *user);
void sc_physics_set_debug_draw(sc_phys_debug_line_fn fn, void *user, uint32_t flags);
enum { SC_PHYS_DRAW_AABBS = 1, SC_PHYS_DRAW_CONTACTS = 2, SC_PHYS_DRAW_TREE = 4, SC_PHYS_DRAW_SWEEPS = 8 };
```

```c
/* sc_world.h  (SC_WORLD_API_VERSION 1 -> 2) */
/* Fill out_bits with one bit per block in [min, max] (inclusive), x fastest then y then z,
 * bit set when (sc_block_get(id)->flags & flag_mask) != 0. Returns false if the region is not
 * covered by the snapshot. Any thread holding the snapshot. */
bool sc_world_snapshot_mask_bits(const sc_world_snapshot *s, sc_ivec3 min, sc_ivec3 max,
                                 uint32_t flag_mask, uint64_t *out_bits, size_t out_words);
```

## Affected modules
- physics: implements the sweeps/debug draw; uses the mask query in `phys_voxel.c` (`cache_fill`).
- world-gen: implements `sc_world_snapshot_mask_bits` (palette-aware fast path).
- render / ui: optional consumer of the debug-line callback.

## Migration
Purely additive. Physics keeps its per-block fallback until world implements the mask query.
