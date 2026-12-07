# 0003 — SC_PROFILE_BEGIN: data race on the cached scope id; one scope per block

Author: engine-core · Status: proposed · Affects: `sc_core.h` (macro only)

## Problem
```c
#define SC_PROFILE_BEGIN(name) static uint32_t sc__pid_N = 0; if (!sc__pid_N) sc__pid_N = sc_prof_register(name); ...
```
1. When the same call site first runs on two job workers at once, both read and write the
   non-atomic static: a C11 data race (UB) that TSan reports. The value written is the same, so it
   is benign in practice, but it will show up as noise in TSan runs once domain modules profile
   inside jobs.
2. The macro declares a fixed local `sc__prof_scope`, so two scopes in one block fail to compile
   and nested scopes need separate braces.

## Proposed header diff
```c
#include <stdatomic.h>
#define SC_PROFILE_BEGIN(name)                                                             \
    static _Atomic uint32_t SC_PROF_CONCAT(sc__pid_, __LINE__);                            \
    uint32_t SC_PROF_CONCAT(sc__id_, __LINE__) =                                           \
        atomic_load_explicit(&SC_PROF_CONCAT(sc__pid_, __LINE__), memory_order_relaxed);   \
    if (!SC_PROF_CONCAT(sc__id_, __LINE__)) {                                              \
        SC_PROF_CONCAT(sc__id_, __LINE__) = sc_prof_register(name);                        \
        atomic_store_explicit(&SC_PROF_CONCAT(sc__pid_, __LINE__),                         \
                              SC_PROF_CONCAT(sc__id_, __LINE__), memory_order_relaxed);    \
    }                                                                                      \
    sc_prof_scope sc__prof_scope = sc_prof_begin(SC_PROF_CONCAT(sc__id_, __LINE__))
```
(relaxed is sufficient: `sc_prof_register` is idempotent and internally locked; the id is the only datum.)
Optionally add `SC_PROFILE_SCOPE_BEGIN(var, name)` / `SC_PROFILE_SCOPE_END(var)` for several scopes per block.
MSVC: needs `/experimental:c11atomics` (already set in `cmake/SCCompilerFlags.cmake`).

## Migration
Source-compatible for every existing use.
