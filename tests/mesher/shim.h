/*
 * shim.h — Test-only stand-ins for sc_core / sc_world symbols used by the mesher, plus a small
 *          block registry shared by the mesher tests and benchmark.
 *
 * Owner: voxel-mesher (tests/mesher/). Not linked into the game.
 * Thread-safety: registry is built by shim_registry_init() before any thread starts and is
 *   read-only afterwards. Allocation counters are atomic. Profiler functions are no-ops.
 */
#ifndef MESHER_TEST_SHIM_H
#define MESHER_TEST_SHIM_H

#include "sc/sc_core.h"
#include "sc/sc_world.h"

/* Test block ids. */
enum {
    B_AIR = 0, B_STONE, B_DIRT, B_GRASS, B_LEAVES, B_GLASS, B_WATER, B_WATER_LOW, B_LAVA,
    B_SAND, B_BARRIER /* invisible layer */, B_LOG,
    B_PANEL      /* opaque layer WITHOUT SC_BF_OPAQUE: emits faces, culls/occludes nothing */,
    B_LEAVES2    /* second cutout texture */,
    B_GLASS2     /* second translucent cull group (tinted glass) */,
    B_COUNT
};

void shim_registry_init(void);
long shim_live_allocs(void);      /* SC_ALLOC'd blocks not yet freed */
/* OOM injection: sc_mem_realloc fails (returns NULL) for requests larger than `bytes`;
 * 0 disables. Set only while no other thread is allocating. */
void shim_fail_realloc_above(size_t bytes);

/* Fake snapshot: a callback-backed box so sc_mesh_gather_snapshot can be exercised.
 * The shim implements sc_world_snapshot_get / _get_light / _copy_box on top of it. */
struct sc_world_snapshot {
    sc_block_id (*get)(const void *user, int32_t x, int32_t y, int32_t z);
    uint8_t     (*get_light)(const void *user, int32_t x, int32_t y, int32_t z);
    const void *user;
};

#endif
