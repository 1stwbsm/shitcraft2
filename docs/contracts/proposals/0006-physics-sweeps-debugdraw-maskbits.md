# 0006 — Physics sweeps + debug draw (sc_physics v2); snapshot solidity bitmask (sc_world v4)

Status: **approved & applied** by Lead, 2026-12-05. Origin: physics proposal `0001-physics-voxel-queries.md` (M5a).

- `sc_physics_sweep_capsule`, `sc_physics_sweep_box`: public swept queries (character controller, AI, weapons).
- `sc_physics_set_debug_draw` + `SC_PHYS_DRAW_*` flags: line callback; renderer/debug overlay supplies it.
- `sc_world_snapshot_mask_bits`: batched solidity bitmap to replace ~68 single-block reads per
  debris box. **Changed from the proposal:** bit order is x fastest, then z, then y — matching
  `sc_world_snapshot_copy_box` so the world module has one layout convention. world-gen implements.
