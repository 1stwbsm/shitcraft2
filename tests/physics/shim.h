/*
 * shim.h — Test support for physics unit tests: fake voxel world (fake_world.c), harness and
 *   core start/stop (test_util.c). The sc_core symbols come from the real sc_core when it is
 *   linked, otherwise from core_shim.c.
 *
 * Owner: physics (tests/physics/). Never linked into the game.
 * Thread-safety: single-threaded tests only.
 *
 * World: block ids stored in a dense grid X,Z in [-SHIM_HALF, SHIM_HALF), Y in [0, SHIM_H).
 * Outside the grid everything is air. Registry: 0 air, 1 stone (solid), 2 water (fluid, not
 * solid), 3 glass (solid). Snapshots are real copies taken at acquire time.
 */
#ifndef PHYS_TEST_SHIM_H
#define PHYS_TEST_SHIM_H

#include "sc/sc_types.h"
#include "sc/sc_world.h"
#include <stdio.h>
#include <stdlib.h>

#define SHIM_HALF 128
#define SHIM_H    256

enum { SHIM_AIR = 0, SHIM_STONE = 1, SHIM_WATER = 2, SHIM_GLASS = 3 };

void shim_world_clear(void);
void shim_world_set(int32_t x, int32_t y, int32_t z, sc_block_id id);
void shim_world_fill(int32_t x0, int32_t y0, int32_t z0, int32_t x1, int32_t y1, int32_t z1, sc_block_id id); /* inclusive */
uint64_t shim_world_reads(void);

double shim_now_ms(void);      /* wall clock for benchmarks only */
void   test_core_init(void);   /* call first in main(): starts the real core if linked */
size_t test_core_shutdown(void);/* call last: returns leaked bytes (real core or shim) */

/* ---- tiny test harness ------------------------------------------------------------- */
extern int g_test_failures;
extern int g_test_checks;
#define CHECK(cond) do { ++g_test_checks; if (!(cond)) { ++g_test_failures; \
    fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECKF(cond, ...) do { ++g_test_checks; if (!(cond)) { ++g_test_failures; \
    fprintf(stderr, "  FAIL %s:%d: %s -- ", __FILE__, __LINE__, #cond); \
    fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)
#define CHECK_NEAR(a, b, eps) CHECKF(fabsf((float)(a) - (float)(b)) <= (eps), \
    "%s = %.6f, expected %.6f (eps %.2g)", #a, (double)(a), (double)(b), (double)(eps))
#define RUN(fn) do { int f0 = g_test_failures; fn(); \
    printf("[%s] %s\n", g_test_failures == f0 ? " OK " : "FAIL", #fn); } while (0)
int test_summary(const char *suite);

#endif /* PHYS_TEST_SHIM_H */
