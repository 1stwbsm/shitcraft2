/*
 * bench_physics.c — Foundation benchmarks vs docs/perf/BUDGETS.md (physics: 0.6 ms main,
 * 4 ms aggregate worker time for islands + 2000 debris).
 *
 *   tree:   10k bodies, per frame move all + update pairs; 10k AABB queries; 10k raycasts.
 *   voxel:  swept AABB / capsule throughput over bumpy terrain; 2000 debris box-vs-voxel
 *           contact generation; KCC steps.
 * Usage: bench_physics [--quick]. Wall-clock timing (bench only, never in simulation).
 * Owner: physics (tests/physics/). Single-threaded.
 */
#include "shim.h"
#include "sc/sc_core.h"
#include "phys_tree_internal.h"
#include "phys_kcc_internal.h"

#include <string.h>

static volatile uint64_t g_sink;

static void terrain(sc_rng *r)
{
    shim_world_clear();
    for (int x = -100; x < 100; ++x)
        for (int z = -100; z < 100; ++z) {
            int h = 60 + (int)(sc_rng_u32(r) % 2u) + ((x / 6 + z / 6) & 1) * 2;
            shim_world_fill(x, 0, z, x, h, z, SHIM_STONE);
        }
}

static bool count_cb(int32_t proxy, uint32_t user, void *ctx) { (void)proxy; (void)user; (*(uint32_t *)ctx)++; return true; }
static float ray_cb(int32_t proxy, uint32_t user, sc_vec3 p0, sc_vec3 p1, float maxf, void *ctx)
{
    (void)proxy; (void)user; (void)p0; (void)p1; (*(uint32_t *)ctx)++;
    return maxf;   /* any-hit style: keep going, no clipping */
}

/* N debris-sized boxes at constant density (10k over 200x30x200 m), all moving ~5 m/s. */
static uint64_t bench_tree(int N, int frames, sc_rng *r)
{
    const float E = 100.0f * sqrtf((float)N / 10000.0f);
    /* ------------------------------------------------------------- tree */
    phys_tree t;
    phys_tree_init(&t, 2 * N + 16, PHYS_TREE_MARGIN);
    sc_aabb *boxes = SC_NEW_ARRAY(sc_aabb, N, SC_MEM_TEMP);
    sc_vec3 *vel = SC_NEW_ARRAY(sc_vec3, N, SC_MEM_TEMP);
    int32_t *ids = SC_NEW_ARRAY(int32_t, N, SC_MEM_TEMP);
    double t0 = shim_now_ms();
    for (int i = 0; i < N; ++i) {
        sc_vec3 c = v3(sc_rng_range(r, -E, E), sc_rng_range(r, 60, 90), sc_rng_range(r, -E, E));
        float hs = sc_rng_range(r, 0.125f, 0.5f);       /* debris cubes 0.25 .. 1 */
        boxes[i] = aabb_make(v3_sub(c, v3_splat(hs)), v3_add(c, v3_splat(hs)));
        vel[i] = v3(sc_rng_range(r, -3, 3), sc_rng_range(r, -3, 3), sc_rng_range(r, -3, 3));
        ids[i] = phys_tree_insert(&t, &boxes[i], (uint32_t)i);
    }
    double t_insert = shim_now_ms() - t0;
    float ratio_build = phys_tree_area_ratio(&t);
    phys_tree_update_pairs(&t);

    double t_move = 0, t_pairs = 0;
    int64_t reinserts = 0, pairs = 0;
    for (int f = 0; f < frames; ++f) {
        double a = shim_now_ms();
        for (int i = 0; i < N; ++i) {
            sc_vec3 d = v3_scale(vel[i], SC_TICK_DT);
            boxes[i].min = v3_add(boxes[i].min, d);
            boxes[i].max = v3_add(boxes[i].max, d);
            reinserts += phys_tree_move(&t, ids[i], &boxes[i], d);
        }
        double b = shim_now_ms();
        pairs += phys_tree_update_pairs(&t);
        double c = shim_now_ms();
        t_move += b - a;
        t_pairs += c - b;
    }
    uint32_t hits = 0;
    double a = shim_now_ms();
    for (int i = 0; i < N; ++i) {
        sc_vec3 c = v3(sc_rng_range(r, -E, E), sc_rng_range(r, 60, 90), sc_rng_range(r, -E, E));
        sc_aabb q = aabb_make(v3_sub(c, v3_splat(2.0f)), v3_add(c, v3_splat(2.0f)));
        phys_tree_query_aabb(&t, &q, count_cb, &hits);
    }
    double t_query = shim_now_ms() - a;
    uint32_t rhits = 0;
    a = shim_now_ms();
    for (int i = 0; i < N; ++i) {
        sc_vec3 p0 = v3(sc_rng_range(r, -E, E), sc_rng_range(r, 60, 90), sc_rng_range(r, -E, E));
        sc_vec3 p1 = v3_add(p0, v3(sc_rng_range(r, -20, 20), sc_rng_range(r, -20, 20), sc_rng_range(r, -20, 20)));
        phys_tree_raycast(&t, p0, p1, 1.0f, ray_cb, &rhits);
    }
    double t_ray = shim_now_ms() - a;
    printf("tree (%d bodies): build %.2f ms | per frame: move %.3f ms (%.0f reinserts) + pairs %.3f ms (%.0f new pairs) = %.3f ms | height %d\n",
           N, t_insert, t_move / frames, (double)reinserts / frames, t_pairs / frames, (double)pairs / frames,
           (t_move + t_pairs) / frames, phys_tree_height(&t));
    printf("tree quality: SAH area ratio after build %.1f, after %d frames %.1f, max |balance| %d\n",
           (double)ratio_build, frames, (double)phys_tree_area_ratio(&t), phys_tree_max_balance(&t));
    printf("tree queries: %d AABB(4m) in %.2f ms (%.0f/ms, %u hits) | %d raycasts(<=35m) in %.2f ms (%.0f/ms)\n",
           N, t_query, N / t_query, hits, N, t_ray, N / t_ray);
    phys_tree_destroy(&t);
    SC_FREE(boxes); SC_FREE(vel); SC_FREE(ids);
    return (uint64_t)hits + rhits;
}

int main(int argc, char **argv)
{
    bool quick = argc > 1 && strcmp(argv[1], "--quick") == 0;
    test_core_init();
    phys_voxel_refresh_registry();
    sc_rng r;
    sc_rng_seed(&r, 1, 1);
    const int frames = quick ? 20 : 300;

    uint64_t hits = bench_tree(10000, frames, &r) + bench_tree(2000, frames, &r);
    uint32_t rhits = 0;
    double a;

    /* ------------------------------------------------------------- voxel */
    terrain(&r);
    phys_voxel_src src = { NULL };
    const int S = quick ? 5000 : 100000;
    int sweep_hits = 0;
    phys_voxel_reset_stats();
    a = shim_now_ms();
    for (int i = 0; i < S; ++i) {
        sc_vec3 c = v3(sc_rng_range(&r, -80, 80), sc_rng_range(&r, 63.5f, 66), sc_rng_range(&r, -80, 80));
        sc_vec3 d = v3_scale(v3(sc_rng_range(&r, -1, 1), sc_rng_range(&r, -1, 0.2f), sc_rng_range(&r, -1, 1)), 10.0f * SC_TICK_DT * 6.0f);
        sc_aabb b = aabb_make(v3_sub(c, v3_splat(0.25f)), v3_add(c, v3_splat(0.25f)));
        sweep_hits += phys_voxel_sweep_aabb(&src, &b, d).hit;
    }
    double t_sa = shim_now_ms() - a;
    phys_voxel_stats st_a = phys_voxel_get_stats();
    phys_voxel_reset_stats();
    a = shim_now_ms();
    for (int i = 0; i < S; ++i) {
        sc_vec3 c = v3(sc_rng_range(&r, -80, 80), sc_rng_range(&r, 64.5f, 66), sc_rng_range(&r, -80, 80));
        sc_vec3 d = v3_scale(v3(sc_rng_range(&r, -1, 1), sc_rng_range(&r, -1, 0.2f), sc_rng_range(&r, -1, 1)), 1.0f);
        sweep_hits += phys_voxel_sweep_capsule(&src, c, v3_add(c, v3(0, 1.2f, 0)), 0.3f, d).hit;
    }
    double t_sc = shim_now_ms() - a;
    phys_voxel_stats st_c = phys_voxel_get_stats();
    printf("voxel sweeps: AABB(0.5m, <=1m) %.0f/ms (%.2f cells/sweep) | capsule(r0.3 h1.8, <=1.7m) %.0f/ms (%.2f cells, %.2f CA iters/sweep) | hits %d\n",
           S / t_sa, (double)st_a.cells_tested / S, S / t_sc, (double)st_c.cells_tested / S, (double)st_c.ca_iterations / S, sweep_hits);

    /* 2000 debris boxes resting/rotating on terrain: contact generation per frame */
    const int D = 2000;
    phys_geom *deb = SC_NEW_ARRAY(phys_geom, D, SC_MEM_TEMP);
    for (int i = 0; i < D; ++i) {
        float hs = sc_rng_range(&r, 0.125f, 0.5f);
        int x = (int)sc_rng_range(&r, -80, 80), z = (int)sc_rng_range(&r, -80, 80);
        int top = 61;
        while (phys_voxel_solid(&src, x, top + 1, z)) ++top;
        deb[i] = phys_geom_make(PHYS_SHAPE_BOX, v3_splat(hs), v3((float)x + sc_rng_range(&r, 0, 1), (float)top + 1.0f + hs * 0.9f, (float)z + sc_rng_range(&r, 0, 1)),
                                quat_axis_angle(v3(sc_rng_range(&r, -1, 1), 1, sc_rng_range(&r, -1, 1)), sc_rng_range(&r, 0, 3)));
    }
    phys_voxel_contact vc[64];
    int64_t man = 0;
    int dframes = quick ? 5 : 60;
    a = shim_now_ms();
    for (int f = 0; f < dframes; ++f)
        for (int i = 0; i < D; ++i) man += phys_voxel_collide(&src, &deb[i], 0.02f, vc, 64, NULL);
    double t_deb = (shim_now_ms() - a) / dframes;
    printf("debris contacts: %d boxes vs voxels %.3f ms/frame (%.2f manifolds/box)\n", D, t_deb, (double)man / ((double)dframes * D));
    SC_FREE(deb);

    /* KCC */
    phys_kcc_config cfg;
    phys_kcc_default_config(&cfg);
    const int K = 32;
    phys_kcc ks[32];
    for (int i = 0; i < K; ++i) phys_kcc_init(&ks[i], &cfg, v3(sc_rng_range(&r, -60, 60), 70.0f, sc_rng_range(&r, -60, 60)));
    int kframes = quick ? 30 : 600;
    a = shim_now_ms();
    for (int f = 0; f < kframes; ++f)
        for (int i = 0; i < K; ++i) {
            float ang = 0.02f * (float)f + (float)i;
            phys_kcc_step(&ks[i], &src, v3(cosf(ang) * 5.5f, 0, sinf(ang) * 5.5f), (f + i) % 120 == 0, SC_TICK_DT);
        }
    double t_k = shim_now_ms() - a;
    printf("kcc: %.1f us/step (%d characters x %d ticks), %d characters = %.3f ms/tick\n",
           1000.0 * t_k / (kframes * K), K, kframes, K, t_k / kframes);
    g_sink = hits + rhits + (uint64_t)man;
    size_t leaked = test_core_shutdown();
    if (leaked) { fprintf(stderr, "bench leaked %zu bytes\n", leaked); return 1; }
    return 0;
}
