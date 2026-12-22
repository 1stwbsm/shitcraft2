/*
 * fake_world.c — Fake sc_world / sc_block implementation for physics unit tests (see shim.h).
 *   Only the world contract symbols physics uses, so it can be linked next to the real sc_core.
 *
 * Owner: physics (tests/physics/). Test-only, never linked into the game.
 * Thread-safety: single-threaded tests. Snapshots are real copies of the requested box (like
 *   the real world's copy-on-write view), so tests can verify that physics reads the snapshot and
 *   not the live grid.
 */
#include "shim.h"
#include "sc/sc_core.h"

#include <string.h>

static uint8_t  g_grid[2 * SHIM_HALF][SHIM_H][2 * SHIM_HALF];
static uint64_t g_reads = 0;

static const sc_block_def g_defs[] = {
    { "sc:air",   0,                           SC_MAT_NONE,  SC_LAYER_INVISIBLE,   0, 0, 0, 0,    0, 0, 0,  0, 0, 0, 0, 0, 0 },
    { "sc:stone", SC_BF_SOLID | SC_BF_OPAQUE,  SC_MAT_STONE, SC_LAYER_OPAQUE,      1, 1, 1, 2500, 0, 0, 15, 0, 0, 0, 0, 0, 0 },
    { "sc:water", SC_BF_FLUID,                 SC_MAT_FLUID, SC_LAYER_FLUID,       0, 0, 0, 1000, 0, 0, 2,  0, 0, 0, 0, 0, 0 },
    { "sc:glass", SC_BF_SOLID,                 SC_MAT_GLASS, SC_LAYER_TRANSLUCENT, 1, 1, 1, 2500, 0, 0, 0,  0, 0, 0, 0, 0, 0 },
};

const sc_block_def *sc_block_get(sc_block_id id)
{
    return id < SC_ARRAY_COUNT(g_defs) ? &g_defs[id] : &g_defs[0];
}

uint32_t sc_block_count(void) { return (uint32_t)SC_ARRAY_COUNT(g_defs); }

void shim_world_clear(void) { memset(g_grid, 0, sizeof(g_grid)); }

static bool in_grid(int32_t x, int32_t y, int32_t z)
{
    return x >= -SHIM_HALF && x < SHIM_HALF && z >= -SHIM_HALF && z < SHIM_HALF && y >= 0 && y < SHIM_H;
}

void shim_world_set(int32_t x, int32_t y, int32_t z, sc_block_id id)
{
    if (in_grid(x, y, z)) g_grid[x + SHIM_HALF][y][z + SHIM_HALF] = (uint8_t)id;
}

void shim_world_fill(int32_t x0, int32_t y0, int32_t z0, int32_t x1, int32_t y1, int32_t z1, sc_block_id id)
{
    for (int32_t x = x0; x <= x1; ++x)
        for (int32_t y = y0; y <= y1; ++y)
            for (int32_t z = z0; z <= z1; ++z) shim_world_set(x, y, z, id);
}

uint64_t shim_world_reads(void) { return g_reads; }

sc_block_id sc_world_get_block(int32_t x, int32_t y, int32_t z)
{
    ++g_reads;
    return in_grid(x, y, z) ? (sc_block_id)g_grid[x + SHIM_HALF][y][z + SHIM_HALF] : SC_BLOCK_AIR;
}

/* ---------------------------------- snapshots -------------------------------------- */
struct sc_world_snapshot {
    sc_ivec3 min, max;
    uint8_t *ids;          /* x fastest, then z, then y (same order as sc_world_snapshot_copy_box) */
};

sc_world_snapshot *sc_world_snapshot_acquire(sc_ivec3 min, sc_ivec3 max)
{
    sc_world_snapshot *s = SC_NEW(sc_world_snapshot, SC_MEM_TEMP);
    s->min = min;
    s->max = max;
    size_t nx = (size_t)(max.x - min.x + 1), ny = (size_t)(max.y - min.y + 1), nz = (size_t)(max.z - min.z + 1);
    s->ids = (uint8_t *)SC_ALLOC(nx * ny * nz, SC_MEM_TEMP);
    size_t i = 0;
    for (int32_t y = min.y; y <= max.y; ++y)
        for (int32_t z = min.z; z <= max.z; ++z)
            for (int32_t x = min.x; x <= max.x; ++x)
                s->ids[i++] = in_grid(x, y, z) ? g_grid[x + SHIM_HALF][y][z + SHIM_HALF] : 0;
    return s;
}

void sc_world_snapshot_release(sc_world_snapshot *s)
{
    if (!s) return;
    SC_FREE(s->ids);
    SC_FREE(s);
}

sc_block_id sc_world_snapshot_get(const sc_world_snapshot *s, int32_t x, int32_t y, int32_t z)
{
    ++g_reads;
    if (x < s->min.x || y < s->min.y || z < s->min.z || x > s->max.x || y > s->max.y || z > s->max.z)
        return SC_BLOCK_AIR;                         /* contract: outside the snapshot reads as air */
    size_t nx = (size_t)(s->max.x - s->min.x + 1), nz = (size_t)(s->max.z - s->min.z + 1);
    size_t i = ((size_t)(y - s->min.y) * nz + (size_t)(z - s->min.z)) * nx + (size_t)(x - s->min.x);
    return s->ids[i];
}
