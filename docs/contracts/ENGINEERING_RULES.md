# Engineering Rules (every agent reads this before every task)

1. **Read first:** `docs/ARCHITECTURE.md`, this file, `docs/perf/BUDGETS.md`, and the contract
   headers in `include/sc/` relevant to your task. Your task brief overrides nothing here.
2. **Ownership:** edit only files in the directories your agent definition owns. Need a change
   elsewhere (including `include/sc/`)? Write a proposal in `docs/contracts/proposals/` and
   tell the Lead in your report. Work against the current contract in the meantime.
3. **C17 only.** `-Wall -Wextra -Wpedantic -Werror`. Debug builds run ASan + UBSan; your code
   must be clean under both. No VLAs. No `malloc` outside core (use `SC_ALLOC`/arenas/pools).
4. **Module header comment** on every file: purpose, ownership, thread-safety.
5. **Threading:** follow ARCHITECTURE §5. GL only on main. ECS structural changes only on main or
   via command buffers. Document every lock and its ordering.
6. **Determinism:** simulation code uses the fixed tick and seeded RNG (`sc_rng` in core); never
   `rand()` or wall-clock time in simulation.
7. **Performance:** know your line in `BUDGETS.md`. Add `SC_PROFILE_BEGIN/END` scopes around every
   significant system. Report measured numbers.
8. **Research, then iterate.** Study the established technique (papers, GDC talks, reference
   implementations' *descriptions* — never copy code with incompatible licenses), implement it
   properly, then iterate numerically/visually until it meets the quality bar. A first draft is
   not done.
9. **Tests:** every module ships unit tests under `tests/<module>/` (qa-tester owns the harness and
   integration/soak tests; you may add unit tests for your module in `tests/<module>/`).
10. **Originality:** no names, textures, models, sounds, UI or mechanics from existing games.
11. **Git:** work on your branch/worktree; small commits `<module>: <summary>`; never push, never
    merge to `main` (the Lead merges). Never commit generated binaries larger than 1 MB except
    vendored third-party sources.
12. **Report** (always, at the end): what changed (files), how it was verified (exact commands and
    output, test results, profiler numbers, screenshot paths), known limitations, proposed
    contract changes, suggested follow-ups. "Done" without evidence is rejected.
13. **Never open a visible window** (the dev box is the user's desktop; windows steal focus). Every
    GL/windowed run by an agent, test or ctest uses `SDL_VIDEO_DRIVER=offscreen` (real GPU GL
    context via EGL, no window) — or, once available, the engine's `--offscreen` / `SC_OFFSCREEN=1`
    (hidden fallback: `--hidden` / `SC_HIDDEN_WINDOW=1`). Screenshots come from FBO/backbuffer
    readback. A visible window is opened only when the user asks for one.
14. **GPU:** the dev box has an AMD iGPU (default) and an NVIDIA RTX 4050. Report which
    `GL_RENDERER` every GPU result came from; test on both where it matters.
