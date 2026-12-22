/*
 * bench_mesher.c — Single-thread meshing benchmark: µs and vertices per 32^3 section on
 *                  terrain-like sections (noise heightfield + caves + water + trees) and on
 *                  synthetic worst cases. Judged against BUDGETS.md: <= 1.0 ms per section on
 *                  one worker, >= 400 sections/s.
 *
 * Owner: voxel-mesher (tests/mesher/).
 * Thread-safety: single-threaded. Uses wall-clock timing (benchmark, not simulation code).
 *
 * Usage: bench_mesher [reps]   (default 15 reps per section; per-section time = median of reps)
 */
#define _POSIX_C_SOURCE 199309L
#include "mesh.h"
#include "shim.h"
#include "testworld.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec * 1e-3;
}

static int cmp_d(const void *a, const void *b) {
    const double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

typedef struct bench_stats {
    double us_mean, us_p50, us_p99, us_max;
    double verts_mean;
    uint32_t verts_max, n;
    double faces_mean;
} bench_stats;

static sc_block_id g_b[SC_MESH_PAD_VOLUME];
static uint8_t g_l[SC_MESH_PAD_VOLUME];

/* Meshes the given padded input `reps` times; returns median µs, fills vertex/face counts. */
static double time_one(sc_mesh_ctx *ctx, const sc_mesh_input *in, int reps, uint32_t *verts, uint32_t *faces) {
    double t[64];
    if (reps > 64) reps = 64;
    sc_mesh_output o;
    for (int r = 0; r < reps; ++r) {
        const double t0 = now_us();
        sc_mesh_section(ctx, in, &o);
        t[r] = now_us() - t0;
    }
    qsort(t, (size_t)reps, sizeof(double), cmp_d);
    uint32_t q = 0;
    for (int s = 0; s < SC_MESH_STREAM_COUNT; ++s) q += o.stream[s].quad_count;
    *verts = q * 4;
    *faces = o.stats.visible_faces;
    return t[reps / 2];
}

static void finish(bench_stats *st, double *us, uint32_t *verts, uint32_t *faces, uint32_t n) {
    memset(st, 0, sizeof(*st));
    st->n = n;
    if (!n) return;
    double sum = 0, vs = 0, fs = 0;
    for (uint32_t i = 0; i < n; ++i) {
        sum += us[i]; vs += verts[i]; fs += faces[i];
        if (verts[i] > st->verts_max) st->verts_max = verts[i];
    }
    st->us_mean = sum / n; st->verts_mean = vs / n; st->faces_mean = fs / n;
    qsort(us, n, sizeof(double), cmp_d);
    st->us_p50 = us[n / 2];
    st->us_p99 = us[(uint32_t)((n - 1) * 0.99)];
    st->us_max = us[n - 1];
}

static void print_row(const char *name, const bench_stats *st) {
    printf("%-34s %5u  %8.1f %8.1f %8.1f %8.1f  %9.0f %8u %9.0f  %8.0f\n", name, st->n, st->us_mean, st->us_p50,
           st->us_p99, st->us_max, st->verts_mean, st->verts_max, st->faces_mean,
           st->us_mean > 0 ? 1e6 / st->us_mean : 0.0);
}

static void bench_world(sc_mesh_ctx *ctx, const tw_world *w, int reps, bool light, const char *label) {
    const uint32_t cap = (uint32_t)((w->sx / 32) * (w->sy / 32) * (w->sz / 32));
    double *us = calloc(cap, sizeof(double)), *us_ne = calloc(cap, sizeof(double));
    uint32_t *vt = calloc(cap, sizeof(uint32_t)), *vt_ne = calloc(cap, sizeof(uint32_t));
    uint32_t *fc = calloc(cap, sizeof(uint32_t)), *fc_ne = calloc(cap, sizeof(uint32_t));
    uint32_t n = 0, nne = 0;
    for (int by = 0; by < w->sy; by += 32)
        for (int bz = 0; bz < w->sz; bz += 32)
            for (int bx = 0; bx < w->sx; bx += 32) {
                tw_extract(w, bx, by, bz, g_b, light ? g_l : NULL);
                sc_mesh_input in = { g_b, light ? g_l : NULL, 0xF0, 0 };
                us[n] = time_one(ctx, &in, reps, &vt[n], &fc[n]);
                if (vt[n]) { us_ne[nne] = us[n]; vt_ne[nne] = vt[n]; fc_ne[nne] = fc[n]; ++nne; }
                ++n;
            }
    bench_stats a, b;
    finish(&a, us, vt, fc, n);
    finish(&b, us_ne, vt_ne, fc_ne, nne);
    char name[96];
    snprintf(name, sizeof(name), "%s all", label);
    print_row(name, &a);
    snprintf(name, sizeof(name), "%s non-empty", label);
    print_row(name, &b);
    free(us); free(us_ne); free(vt); free(vt_ne); free(fc); free(fc_ne);
}

static void bench_synthetic(sc_mesh_ctx *ctx, const char *name, int reps, sc_block_id (*gen)(int, int, int, uint32_t),
                            bool light) {
    for (int y = 0; y < SC_MESH_PAD; ++y)
        for (int z = 0; z < SC_MESH_PAD; ++z)
            for (int x = 0; x < SC_MESH_PAD; ++x) {
                const int i = SC_MESH_PIDX(x, y, z);
                g_b[i] = gen(x - 1, y - 1, z - 1, 0);
                g_l[i] = (uint8_t)(tw_hash3(3u, x, y, z) >> 24);
            }
    sc_mesh_input in = { g_b, light ? g_l : NULL, 0xF0, 0 };
    double us[1];
    uint32_t vt[1], fc[1];
    us[0] = time_one(ctx, &in, reps, &vt[0], &fc[0]);
    bench_stats st;
    finish(&st, us, vt, fc, 1);
    print_row(name, &st);
}

static sc_block_id g_checker(int x, int y, int z, uint32_t s) { (void)s; return ((x + y + z) & 1) ? B_STONE : B_AIR; }
static sc_block_id g_checker_mixed(int x, int y, int z, uint32_t s) {
    (void)s;
    if (!((x + y + z) & 1)) return B_AIR;
    static const sc_block_id k[4] = { B_STONE, B_LEAVES, B_GLASS, B_WATER };
    return k[(uint32_t)(x * 7 + y * 3 + z) & 3u];
}
static sc_block_id g_checker_cutout2(int x, int y, int z, uint32_t s) {
    (void)s; return ((x + y + z) & 1) ? B_LEAVES : B_LEAVES2;
}
static sc_block_id g_checker_glass2(int x, int y, int z, uint32_t s) {
    (void)s; return ((x + y + z) & 1) ? B_GLASS : B_GLASS2;
}
static sc_block_id g_checker_panel(int x, int y, int z, uint32_t s) {
    (void)s; return ((x + y + z) & 1) ? B_PANEL : B_STONE;
}
static sc_block_id g_noise50(int x, int y, int z, uint32_t s) {
    (void)s;
    return (tw_hash3(11u, x, y, z) & 1u) ? B_STONE : B_AIR;
}
static sc_block_id g_solid(int x, int y, int z, uint32_t s) { (void)x; (void)y; (void)z; (void)s; return B_STONE; }
static sc_block_id g_empty(int x, int y, int z, uint32_t s) { (void)x; (void)y; (void)z; (void)s; return B_AIR; }

int main(int argc, char **argv) {
    const int reps = argc > 1 ? atoi(argv[1]) : 15;
    shim_registry_init();
    sc_mesh_tables *t = sc_mesh_tables_create();
    sc_mesh_ctx *ctx = sc_mesh_ctx_create(t);

    const double g0 = now_us();
    tw_world *w = tw_create(256, 192, 256);
    tw_gen_terrain(w, 20261204u, 96, 40, 90);
    tw_compute_light(w, 6);
    printf("terrain world 256x192x256 generated in %.0f ms (sections: %d)\n", (now_us() - g0) / 1000.0,
           (256 / 32) * (192 / 32) * (256 / 32));
    printf("budget: <= 1000 us/section on one worker, >= 400 sections/s\n\n");
    printf("%-34s %5s  %8s %8s %8s %8s  %9s %8s %9s  %8s\n", "case", "n", "us_mean", "us_p50", "us_p99", "us_max",
           "verts_avg", "verts_mx", "faces_avg", "sect/s");
    bench_world(ctx, w, reps, true, "terrain+light");
    bench_world(ctx, w, reps, false, "terrain no-light");
    bench_synthetic(ctx, "worst: checkerboard stone", reps, g_checker, false);
    bench_synthetic(ctx, "worst: checkerboard stone+light", reps, g_checker, true);
    bench_synthetic(ctx, "worst: checkerboard 4 layers+light", reps, g_checker_mixed, true);
    bench_synthetic(ctx, "worst: 2-cutout checker", reps, g_checker_cutout2, false);
    bench_synthetic(ctx, "worst: 2-cutout checker+light", reps, g_checker_cutout2, true);
    bench_synthetic(ctx, "worst: 2-glass checker+light", reps, g_checker_glass2, true);
    bench_synthetic(ctx, "worst: panel/stone checker+light", reps, g_checker_panel, true);
    bench_synthetic(ctx, "random 50% stone+light", reps, g_noise50, true);
    bench_synthetic(ctx, "solid enclosed", reps, g_solid, false);
    bench_synthetic(ctx, "empty", reps, g_empty, false);
    printf("\nctx memory: %zu KiB\n", sc_mesh_ctx_bytes(ctx) / 1024);

    tw_destroy(w);
    sc_mesh_ctx_destroy(ctx);
    sc_mesh_tables_destroy(t);
    return 0;
}
