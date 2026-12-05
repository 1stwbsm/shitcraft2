# 0005 — Pinned coordinate hash; sc_world v3 (from world-gen proposals 001/002)

Status: **approved & applied** by Lead, 2026-12-05.

- **Hash pinning** (world-gen 001): the formulas in `sc_core.h` are pinned to engine-core's
  implementation (`src/core/rng.c`), NOT world-gen's shim. Test vector:
  `sc_hash_coords(1,2,3,4) == 0xC440C45BE25B0D13`. World-gen's shim used a different formula
  (`0x35581A259136820F`); world-gen must match core and regenerate its golden hash.
- **sc_world v3** (world-gen 002):
  - `SC_BLOCK_INVALID` (0xFFFF) returned by `sc_block_find` on a miss.
  - `sc_world_off_section_dirty(fn, user)` unsubscribe.
  - `get_block` / `get_light` / `raycast` documented as main-thread-only; workers use snapshots.
  - Snapshot light access was already covered by 0004 (v2). The proposed section-uniform query
    is declined for now: `sc_world_snapshot_copy_box` covers the mesher's need.
