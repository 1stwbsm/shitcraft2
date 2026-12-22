/*
 * test_phys_determinism.c — Bitwise determinism of every foundation system. A scripted
 * scenario (tree ops + pairs, narrowphase fuzz, voxel sweeps/contacts, KCC walk) is hashed
 * over its float bit patterns; two in-process runs must match. The hash is printed so separate
 * processes and builds (SSE vs -DPHYS_NO_SIMD, -O0 vs -O2) can be compared too.
 *
 * Owner: physics (tests/physics/). Single-threaded.
 */
#include "shim.h"
#include "sc/sc_core.h"
#include "phys_tree_internal.h"
#include "phys_kcc_internal.h"

#include <string.h>

typedef struct hasher { uint64_t h; } hasher;
static void hbytes(hasher *s, const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; ++i) { s->h ^= b[i]; s->h *= 1099511628211ull; }
}
static void hf(hasher *s, float f) { hbytes(s, &f, sizeof(f)); }
static void hv(hasher *s, sc_vec3 v) { hf(s, v.x); hf(s, v.y); hf(s, v.z); }
static void hi(hasher *s, int32_t i) { hbytes(s, &i, sizeof(i)); }

static void terrain(sc_rng *r)
{
    shim_world_clear();
    for (int x = -60; x < 60; ++x)
        for (int z = -60; z < 60; ++z) {
            int h = 3 + (int)(sc_rng_u32(r) % 3u) + ((x / 8 + z / 8) & 1);
            shim_world_fill(x, 0, z, x, h, z, SHIM_STONE);
        }
}

static uint64_t scenario(void)
{
    hasher s = { 1469598103934665603ull };
    sc_rng r;
    sc_rng_seed(&r, 2026, 12);
    terrain(&r);

    /* tree */
    phys_tree t;
    phys_tree_init(&t, 1024, PHYS_TREE_MARGIN);
    static int32_t ids[1500];
    static sc_aabb boxes[1500];
    for (int i = 0; i < 1500; ++i) {
        sc_vec3 c = v3(sc_rng_range(&r, -50, 50), sc_rng_range(&r, 5, 30), sc_rng_range(&r, -50, 50));
        boxes[i] = aabb_make(v3_sub(c, v3_splat(0.3f)), v3_add(c, v3_splat(0.3f)));
        ids[i] = phys_tree_insert(&t, &boxes[i], (uint32_t)i);
    }
    for (int f = 0; f < 30; ++f) {
        for (int i = 0; i < 1500; ++i) {
            sc_vec3 d = v3(sc_rng_range(&r, -0.2f, 0.2f), sc_rng_range(&r, -0.2f, 0.1f), sc_rng_range(&r, -0.2f, 0.2f));
            boxes[i].min = v3_add(boxes[i].min, d);
            boxes[i].max = v3_add(boxes[i].max, d);
            phys_tree_move(&t, ids[i], &boxes[i], d);
        }
        int32_t np = phys_tree_update_pairs(&t);
        hi(&s, np);
        for (int32_t k = 0; k < np; ++k) { hi(&s, t.pairs[k].a); hi(&s, t.pairs[k].b); }
    }
    hi(&s, phys_tree_height(&t));
    phys_tree_destroy(&t);

    /* narrowphase */
    for (int i = 0; i < 3000; ++i) {
        uint8_t ta = (uint8_t)(sc_rng_u32(&r) % 3u), tb = (uint8_t)(sc_rng_u32(&r) % 3u);
        sc_quat qa = quat_norm(quat(sc_rng_range(&r, -1, 1), sc_rng_range(&r, -1, 1), sc_rng_range(&r, -1, 1), sc_rng_range(&r, -1, 1)));
        sc_quat qb = quat_norm(quat(sc_rng_range(&r, -1, 1), sc_rng_range(&r, -1, 1), sc_rng_range(&r, -1, 1), sc_rng_range(&r, -1, 1)));
        phys_geom a = phys_geom_make(ta, v3(0.5f, 0.4f, 0.3f), v3_zero(), qa);
        phys_geom b = phys_geom_make(tb, v3(0.4f, 0.5f, 0.6f), v3(sc_rng_range(&r, -1, 1), sc_rng_range(&r, -1, 1), sc_rng_range(&r, -1, 1)), qb);
        phys_manifold m;
        int32_t n = phys_collide(&a, &b, 0.05f, &m);
        hi(&s, n);
        if (n) hv(&s, m.normal);
        for (int32_t k = 0; k < n; ++k) { hv(&s, m.pts[k].point); hf(&s, m.pts[k].depth); hi(&s, (int32_t)m.pts[k].id); }
    }

    /* voxel sweeps + contacts */
    phys_voxel_src src = { NULL };
    for (int i = 0; i < 2000; ++i) {
        sc_vec3 c = v3(sc_rng_range(&r, -40, 40), sc_rng_range(&r, 8, 20), sc_rng_range(&r, -40, 40));
        sc_vec3 d = v3(sc_rng_range(&r, -20, 20), sc_rng_range(&r, -30, 2), sc_rng_range(&r, -20, 20));
        sc_aabb b = aabb_make(v3_sub(c, v3_splat(0.25f)), v3_add(c, v3_splat(0.25f)));
        phys_sweep_hit h1 = phys_voxel_sweep_aabb(&src, &b, d);
        phys_sweep_hit h2 = phys_voxel_sweep_capsule(&src, c, v3_add(c, v3(0.3f, 0.6f, 0.1f)), 0.3f, d);
        hi(&s, h1.hit); hf(&s, h1.t); hv(&s, h1.normal);
        hi(&s, h2.hit); hf(&s, h2.t); hv(&s, h2.normal); hv(&s, h2.point);
        if (h1.hit) {
            phys_geom g = phys_geom_make(PHYS_SHAPE_BOX, v3_splat(0.25f), v3_add(c, v3_scale(d, h1.t)), quat_axis_angle(v3(1, 1, 0), (float)i));
            phys_voxel_contact vc[32];
            int32_t n = phys_voxel_collide(&src, &g, 0.02f, vc, 32, NULL);
            hi(&s, n);
            for (int32_t k = 0; k < n; ++k) { hv(&s, vc[k].m.normal); hi(&s, vc[k].m.count); hf(&s, vc[k].m.pts[0].depth); }
        }
    }

    /* KCC walking a wandering path over the bumpy terrain */
    phys_kcc_config cfg;
    phys_kcc_default_config(&cfg);
    phys_kcc k;
    phys_kcc_init(&k, &cfg, v3(0.5f, 12.0f, 0.5f));
    for (int i = 0; i < 1200; ++i) {
        float ang = 0.01f * (float)i;
        sc_vec3 wish = v3(cosf(ang) * 5.0f, 0.0f, sinf(ang * 1.3f) * 5.0f);
        phys_kcc_step(&k, &src, wish, (i % 97) == 0, SC_TICK_DT);
        hv(&s, k.pos); hv(&s, k.vel); hi(&s, k.state);
    }
    return s.h;
}

int main(void)
{
    test_core_init();
    phys_voxel_refresh_registry();
    uint64_t a = scenario(), b = scenario();
    printf("determinism hash run1=%016llx run2=%016llx simd=%d\n", (unsigned long long)a, (unsigned long long)b, PHYS_SIMD_SSE);
    CHECK(a == b);
    /* Golden hash: identical across -O0/-O2, SSE/PHYS_NO_SIMD, -march=native and sanitizers
     * on x86-64 gcc 14 / glibc (the scenario uses libm cosf/sinf, so a different libm may
     * legitimately differ: re-baseline per platform, never per build flag). A change here
     * means simulation results changed: update deliberately and say why in the commit. */
    const uint64_t golden = 0xb02e9b2931ff9a78ull;
    CHECKF(a == golden, "hash %016llx != golden %016llx", (unsigned long long)a, (unsigned long long)golden);
    CHECKF(sc_mem_tag_bytes(SC_MEM_PHYSICS) == 0, "%zu physics bytes live", sc_mem_tag_bytes(SC_MEM_PHYSICS));
    size_t leaked = test_core_shutdown();
    CHECKF(leaked == 0, "%zu bytes leaked", leaked);
    return test_summary("test_phys_determinism");
}
