# QA — how to run the tests (owner: qa-tester)

## Rule: never open a visible window

Test runs must not pop up windows or steal focus on the developer's desktop (user requirement,
M1). Every GL test runs on SDL3's **offscreen** video driver, which creates a real GPU
OpenGL 4.6 core context through EGL with no window:

```
SDL_VIDEO_DRIVER=offscreen ./build/debug/shitcraft2 --frames 240 --screenshot out.ppm --user-dir /tmp/qa-off
```

- Every GPU ctest owned by QA (`tests/qa/CMakeLists.txt`: `gpu_offscreen_smoke`,
  `gpu_offscreen_selftest_input`) sets `SDL_VIDEO_DRIVER=offscreen` in its ctest `ENVIRONMENT`.
  ctest never opens a window.
- `SDL_VIDEO_DRIVER=dummy` has **no GL** (`SDL_CreateWindow failed: OpenGL support is either not
  configured in SDL or not available in current SDL video driver (dummy)`): only use it for
  non-GL checks.
- Non-GL runs use `--headless` (no window, no GL), e.g. the smoke and soak tests.
- Do not run `shitcraft2` without `--headless` or `SDL_VIDEO_DRIVER=offscreen` from scripts or agents.

### Choosing the GPU (laptop with AMD 780M iGPU + NVIDIA RTX 4050)

Offscreen uses EGL; pick the vendor through glvnd (verified on this machine, M1 gate):

| Command prefix (plus `SDL_VIDEO_DRIVER=offscreen`) | GL_RENDERER |
|---|---|
| (none — EGL default) | `NVIDIA GeForce RTX 4050 Laptop GPU/PCIe/SSE2` |
| `__EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json` | `AMD Radeon Graphics (radeonsi, phoenix2, ...)` (prints a harmless `libEGL warning: egl: failed to create dri2 screen`) |
| `__EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/10_nvidia.json` | `NVIDIA GeForce RTX 4050 Laptop GPU/PCIe/SSE2` |

`__NV_PRIME_RENDER_OFFLOAD=1 __GLX_VENDOR_LIBRARY_NAME=nvidia` and `__GLX_VENDOR_LIBRARY_NAME=mesa`
only affect GLX, i.e. visible windows on SDL's default `x11` driver; they do not apply offscreen.

### Leak checking on GPU runs

GPU drivers leak a few KiB that LeakSanitizer reports from modules unloaded before exit
(Mesa EGL, `libnvidia-glcore.so`, `libdbus-1.so`). Those frames cannot be matched by
suppressions, so GPU tests run with `ASAN_OPTIONS=detect_leaks=0`. Engine leaks are still caught:
the tracked heap reports them and `shitcraft2` exits with code 3.

## Presets and labels

```
cmake --preset <p> && cmake --build --preset <p> && ctest --preset <p>
```
`<p>` is one of `debug` (ASan+UBSan+float-cast-overflow), `tsan`, `relwithdebinfo`, `release` or `headless`.
The `tsan` preset runs only label `threads`. `soak` and `bench` are excluded from the presets.
Run them with `ctest --test-dir build/<p> -L soak`.

| Label | Meaning |
|---|---|
| `unit`, `integration`, `smoke` | default gate |
| `threads` | run again under TSan |
| `fuzz` | 100k-iteration fuzzers (`SC_QA_FUZZ_ITERS` overrides) |
| `soak` | 60 s job soak (`SC_QA_SOAK_SECONDS`), 360000-tick headless RSS soak |
| `gpu` | needs a GL-capable EGL device (offscreen, no display needed) |
| `known_bug` | reproduces an OPEN bug in `docs/qa/bugs/`: `WILL_FAIL` (passes while the bug exists, turns red when it is fixed — then remove `WILL_FAIL`), or `DISABLED` when the repro is timing-dependent |

## Reproducing randomized tests

Every QA binary prints `[ SEED ] N`. Re-run with `--seed N` (or `SC_QA_SEED=N`) and
`--only <test_case>` to replay exactly.
The framework is `tests/common/sc_qa.h`, with engine bring-up in `tests/common/sc_qa_engine.h`.
