/*
 * shim.c — Fake sc_core / sc_world implementation for physics unit tests (see shim.h).
 *
 * Owner: physics (tests/physics/). Test-only; uses libc malloc on purpose (this file plays
 *   the role of src/core/alloc*). Single-threaded.
 */
#define _POSIX_C_SOURCE 199309L
#include "shim.h"
#include "sc/sc_core.h"

#include <string.h>
#include <time.h>

int g_test_failures = 0;
int g_test_checks = 0;

int test_summary(const char *suite)
{
    printf("%s: %d checks, %d failures\n", suite, g_test_checks, g_test_failures);
    return g_test_failures ? 1 : 0;
}

/* ---------------------------------- core ------------------------------------------- */

static size_t g_live_allocs = 0;

void *sc_mem_alloc(size_t size, size_t align, sc_mem_tag tag, const char *file, int line)
{
    (void)tag; (void)file; (void)line;
    void *p = align > 16 ? aligned_alloc(align, (size + align - 1) / align * align) : malloc(size);
    if (p) ++g_live_allocs;
    return p;
}

void *sc_mem_realloc(void *p, size_t size, size_t align, sc_mem_tag tag, const char *file, int line)
{
    (void)align; (void)tag; (void)file; (void)line;
    if (!p) return sc_mem_alloc(size, align, tag, file, line);
    return realloc(p, size);
}

void sc_mem_free(void *p)
{
    if (p) { --g_live_allocs; free(p); }
}

size_t shim_live_allocs(void) { return g_live_allocs; }

void sc_assert_fail(const char *expr, const char *file, int line, const char *msg)
{
    fprintf(stderr, "ASSERT %s at %s:%d %s\n", expr, file, line, msg ? msg : "");
    abort();
}

void sc_log(sc_log_level lvl, const char *channel, const char *fmt, ...)
{
    (void)lvl; (void)channel; (void)fmt;
}

uint32_t sc_prof_register(const char *name) { (void)name; return 1; }
sc_prof_scope sc_prof_begin(uint32_t id) { sc_prof_scope s = { id, 0 }; return s; }
void sc_prof_end(sc_prof_scope s) { (void)s; }

void sc_rng_seed(sc_rng *r, uint64_t seed, uint64_t stream)
{
    r->state = 0u;
    r->inc = (stream << 1u) | 1u;
    (void)sc_rng_u32(r);
    r->state += seed;
    (void)sc_rng_u32(r);
}

uint32_t sc_rng_u32(sc_rng *r)   /* PCG32 (O'Neill 2014) */
{
    uint64_t old = r->state;
    r->state = old * 6364136223846793005ull + r->inc;
    uint32_t xs = (uint32_t)(((old >> 18u) ^ old) >> 27u);
    uint32_t rot = (uint32_t)(old >> 59u);
    return (xs >> rot) | (xs << ((-rot) & 31u));
}

float sc_rng_f01(sc_rng *r) { return (float)(sc_rng_u32(r) >> 8) * (1.0f / 16777216.0f); }
float sc_rng_range(sc_rng *r, float lo, float hi) { return lo + (hi - lo) * sc_rng_f01(r); }

double shim_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
}

/* ---------------------------------- world ------------------------------------------ */

static uint8_t g_grid[2 * SHIM_HALF][SHIM_H][2 * SHIM_HALF];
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

struct sc_world_snapshot { int unused; };
static struct sc_world_snapshot g_snap;

sc_world_snapshot *sc_world_snapshot_acquire(sc_ivec3 min, sc_ivec3 max)
{
    (void)min; (void)max;
    return &g_snap;
}

void sc_world_snapshot_release(sc_world_snapshot *s) { (void)s; }

sc_block_id sc_world_snapshot_get(const sc_world_snapshot *s, int32_t x, int32_t y, int32_t z)
{
    (void)s;
    return sc_world_get_block(x, y, z);
}
