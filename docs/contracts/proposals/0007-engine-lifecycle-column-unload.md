# 0007 — sc_engine.h lifecycle header; column-unload notification (sc_world v5)

Status: **approved & applied** by Lead, 2026-12-05. Origin: M2a code review (findings 5, 9) and M1 review opinion on 0001.

- **`include/sc/sc_engine.h`** (new): `sc_core_desc`, `sc_core_desc_defaults`, `sc_core_init`,
  `sc_core_shutdown`, for `src/main.c` and test harnesses only. Module tests need these to start
  the real core (`sc_jobs_init` asserts the main thread was marked by `sc_core_init`). engine-core
  moves the declarations out of `src/core/core_private.h` and includes this header instead.
- **`sc_world_on/off_column_unload`** (v5): the mesher must drop meshes for unloaded columns;
  world-gen also emits section-dirty for neighbouring border sections on unload.
