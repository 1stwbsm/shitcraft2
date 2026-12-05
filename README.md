# Shitcraft 2.0

An original, irreverent voxel sandbox written in **C17**: mine, build and farm in a huge
procedurally generated world, with realistic firearms, physics ragdolls, gore and world-altering
nuclear weapons. Near-photoreal rendering on OpenGL 4.6, with every engine system written from
scratch.

> Early development. See [`docs/STATUS.md`](docs/STATUS.md) for the current milestone and
> [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) for the engine design.

## Building

Requires CMake ≥ 3.20, Ninja, a C17 compiler and SDL3 (OpenGL 4.6; 4.1 on macOS).

```sh
cmake --preset debug && cmake --build --preset debug && ctest --preset debug
```

## How it's built

The project is developed by a team of specialist AI agents (definitions in `.claude/agents/`)
coordinated by a lead architect. Every change passes code review, QA and performance gates
before it reaches `main`. Cross-module contracts live in `include/sc/`.

## License

Shitcraft 2.0 is free software under the [GNU General Public License v3.0](LICENSE).
Vendored third-party libraries in `third_party/` keep their own (GPL-compatible) licenses.
All game assets are original.
