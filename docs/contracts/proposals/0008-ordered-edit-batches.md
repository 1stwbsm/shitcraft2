# 0008 — Deterministic edit-batch ordering; snapshot-light semantics (sc_world v6)

Status: **approved & applied** by Lead, 2026-12-06. Origin: M2a re-review finding 3/5/9.

- `sc_world_edit_batch_begin_ordered(flags, order_key)`: batches apply in ascending caller-supplied
  key. Thread index / submit tick are not deterministic under work-stealing (LOW jobs span ticks,
  any worker may run a job), so ordering must come from simulation state. Plain `begin()` = key
  UINT64_MAX, unspecified order among overlapping unordered batches.
- Documented: snapshot light may lag edits; dirty delivery is held until a relight settles; final
  light is slice-independent.
- Documented: subscriptions survive world create/destroy.
