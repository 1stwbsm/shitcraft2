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
    B_SAND, B_BARRIER /* invisible layer */, B_LOG, B_COUNT
};

void shim_registry_init(void);
long shim_live_allocs(void);      /* SC_ALLOC'd blocks not yet freed */

/* Fake snapshot: a callback-backed box so sc_mesh_gather_snapshot can be exercised. */
struct sc_world_snapshot {
    sc_block_id (*get)(const void *user, int32_t x, int32_t y, int32_t z);
    const void *user;
};

#endif
