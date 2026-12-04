# Shitcraft 2.0 — agent orientation

C17 voxel sandbox built by a team of specialist subagents (`.claude/agents/`), orchestrated by
the Lead Architect. Before any work read, in order:

1. `docs/contracts/ENGINEERING_RULES.md` — rules for every agent
2. `docs/ARCHITECTURE.md` — module map, tick phases, threading, memory, events
3. `docs/perf/BUDGETS.md` — your frame/memory budget
4. `docs/STATUS.md` — who owns what, current milestone, blockers
5. `include/sc/*.h` — cross-module contracts (Lead-owned; change via `docs/contracts/proposals/`)

Build (once Milestone 1 lands): `cmake --preset debug && cmake --build --preset debug && ctest --preset debug`.
Never merge to `main` yourself; the Lead integrates after review/QA/perf gates.
