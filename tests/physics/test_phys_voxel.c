/*
 * test_phys_voxel.c — Voxel sweeps and contacts: no tunnelling at 100-300 m/s (fuzz), no
 * snagging on internal edges, exact face/edge/corner normals, start-solid handling.
 *
 * Owner: physics (tests/physics/). Single-threaded.
 */
#include "shim.h"
#include "sc/sc_core.h"
#include "phys_voxel_internal.h"

#include <math.h>

static const phys_voxel_src LIVE = { NULL };

static void build_floor(void)
{
    shim_world_clear();
    shim_world_fill(-40, 0, -40, 40, 0, 40, SHIM_STONE);      /* separate blocks, top at y=1 */
}

/* Wall one block thick at x = 10 (occupies [10,11]) spanning the whole test grid, plus a floor. */
static void build_wall(void)
{
    build_floor();
    shim_world_fill(10, 1, -SHIM_HALF, 10, SHIM_H - 1, SHIM_HALF - 1, SHIM_STONE);   /* no way around */
}

static void test_aabb_face_hit(void)
{
    build_wall();
    sc_aabb b = aabb_make(v3(0, 2, 0), v3(1, 3, 1));
    phys_sweep_hit h = phys_voxel_sweep_aabb(&LIVE, &b, v3(20, 0, 0));
    CHECK(h.hit);
    CHECK_NEAR(h.t, 9.0f / 20.0f, 1e-5f);
    CHECK(h.normal.x == -1.0f && h.normal.y == 0.0f);
    CHECK(h.cell.x == 10);
    CHECK_NEAR(h.point.x, 10.0f, 1e-5f);
    /* water is not solid */
    shim_world_fill(5, 1, -2, 5, 5, 2, SHIM_WATER);
    h = phys_voxel_sweep_aabb(&LIVE, &b, v3(20, 0, 0));
    CHECK(h.hit && h.cell.x == 10);
}

/* Simulate fast boxes for many ticks against the 1-block wall; none may end up past it. */
static void test_aabb_no_tunnel_fuzz(void)
{
    build_wall();
    sc_rng r;
    sc_rng_seed(&r, 99, 5);
    int tunnelled = 0, missed_hits = 0, sweeps = 0;
    for (int trial = 0; trial < 3000; ++trial) {
        float hs = sc_rng_range(&r, 0.05f, 0.6f);
        sc_vec3 c = v3(sc_rng_range(&r, 0.0f, 9.0f - hs), sc_rng_range(&r, 3.0f, 40.0f), sc_rng_range(&r, -20.0f, 20.0f));
        sc_aabb b = aabb_make(v3_sub(c, v3_splat(hs)), v3_add(c, v3_splat(hs)));
        float speed = sc_rng_range(&r, 100.0f, 300.0f);
        sc_vec3 dir = v3_norm(v3(1.0f, sc_rng_range(&r, -0.6f, 0.6f), sc_rng_range(&r, -0.6f, 0.6f)));
        sc_vec3 vel = v3_scale(dir, speed);
        bool hit_ever = false;
        for (int tick = 0; tick < 30; ++tick) {
            sc_vec3 d = v3_scale(vel, SC_TICK_DT);
            phys_sweep_hit h = phys_voxel_sweep_aabb(&LIVE, &b, d);
            ++sweeps;
            float len = v3_len(d);
            float t = h.hit ? phys_maxf(0.0f, h.t - 0.001f / len) : 1.0f;
            sc_vec3 mv = v3_scale(d, t);
            b.min = v3_add(b.min, mv);
            b.max = v3_add(b.max, mv);
            if (h.hit) {
                hit_ever = true;
                vel = v3_sub(vel, v3_scale(h.normal, v3_dot(vel, h.normal)));   /* slide */
            }
            if (b.max.x > 10.0f + 1e-4f && b.min.x < 11.0f) ++tunnelled;   /* inside the wall */
            if (b.min.x >= 11.0f) ++tunnelled;                              /* through it */
        }
        if (!hit_ever && b.max.y > 1.0f) ++missed_hits;
    }
    /* one long sweep per trial too: 300 m/s for a whole second */
    for (int trial = 0; trial < 2000; ++trial) {
        float hs = sc_rng_range(&r, 0.05f, 0.6f);
        sc_vec3 c = v3(sc_rng_range(&r, -30.0f, 9.0f - hs), sc_rng_range(&r, 3.0f, 40.0f), sc_rng_range(&r, -20.0f, 20.0f));
        sc_aabb b = aabb_make(v3_sub(c, v3_splat(hs)), v3_add(c, v3_splat(hs)));
        sc_vec3 d = v3(300.0f, sc_rng_range(&r, -1.0f, 1.0f), sc_rng_range(&r, -1.0f, 1.0f));
        phys_sweep_hit h = phys_voxel_sweep_aabb(&LIVE, &b, d);
        ++sweeps;
        if (!h.hit || h.cell.x != 10 || h.normal.x != -1.0f) ++tunnelled;
        else if (fabsf(b.max.x + d.x * h.t - 10.0f) > 1e-3f) ++tunnelled;
    }
    printf("  %d sweeps, tunnelled=%d, trials-without-hit=%d\n", sweeps, tunnelled, missed_hits);
    CHECK(tunnelled == 0);
    CHECK(missed_hits == 0);
}

static void test_aabb_no_snag(void)
{
    build_floor();
    sc_aabb b = aabb_make(v3(-10.3f, 1.0f, 0.2f), v3(-9.7f, 2.8f, 0.8f));   /* exactly on the floor */
    phys_sweep_hit h = phys_voxel_sweep_aabb(&LIVE, &b, v3(20, 0, 0));
    CHECK(!h.hit);
    h = phys_voxel_sweep_aabb(&LIVE, &b, v3(20, 0, 7));
    CHECK(!h.hit);
    /* sinking slightly while sliding: must report the floor (+y), never a side face */
    sc_rng r;
    sc_rng_seed(&r, 5, 5);
    int bad = 0;
    for (int i = 0; i < 2000; ++i) {
        float y = 1.0f + sc_rng_range(&r, -0.0015f, 0.01f);
        float x = sc_rng_range(&r, -20.0f, 20.0f), z = sc_rng_range(&r, -20.0f, 20.0f);
        sc_aabb bb = aabb_make(v3(x, y, z), v3(x + 0.6f, y + 1.8f, z + 0.6f));
        sc_vec3 d = v3(sc_rng_range(&r, -3, 3), -sc_rng_range(&r, 0.0f, 0.05f), sc_rng_range(&r, -3, 3));
        h = phys_voxel_sweep_aabb(&LIVE, &bb, d);
        if (h.hit && h.normal.y != 1.0f) ++bad;
    }
    CHECKF(bad == 0, "%d side-face snags on a flat floor", bad);
}

static void test_capsule_normals(void)
{
    shim_world_clear();
    shim_world_set(0, 10, 0, SHIM_STONE);      /* single block [0,1]x[10,11]x[0,1] */
    /* face */
    phys_sweep_hit h = phys_voxel_sweep_sphere(&LIVE, v3(0.5f, 13.0f, 0.5f), 0.5f, v3(0, -3, 0));
    CHECK(h.hit);
    CHECK_NEAR(h.t, 1.5f / 3.0f, 1e-4f);
    CHECK(fabsf(h.normal.y - 1.0f) < 1e-5f);
    /* edge: approach the (x=1, y=11) edge diagonally */
    h = phys_voxel_sweep_sphere(&LIVE, v3(2.0f, 12.0f, 0.5f), 0.5f, v3(-3, -3, 0));
    float c = 1.0f + 0.5f / sqrtf(2.0f);
    CHECK(h.hit);
    CHECK_NEAR(h.t, (2.0f - c) / 3.0f, 1e-4f);
    CHECK_NEAR(h.normal.x, 0.70710678f, 1e-3f);
    CHECK_NEAR(h.normal.y, 0.70710678f, 1e-3f);
    CHECK_NEAR(h.point.x, 1.0f, 1e-3f);
    CHECK_NEAR(h.point.y, 11.0f, 1e-3f);
    /* corner */
    h = phys_voxel_sweep_sphere(&LIVE, v3(2.0f, 12.0f, 2.0f), 0.5f, v3(-3, -3, -3));
    CHECK(h.hit);
    CHECK_NEAR(h.normal.x, 0.57735f, 1e-3f);
    CHECK_NEAR(h.normal.y, 0.57735f, 1e-3f);
    CHECK_NEAR(h.normal.z, 0.57735f, 1e-3f);
    /* vertical capsule falling onto the block edge, offset so the bottom sphere hits the edge */
    h = phys_voxel_sweep_capsule(&LIVE, v3(1.3f, 12.0f, 0.5f), v3(1.3f, 13.0f, 0.5f), 0.5f, v3(0, -3, 0));
    CHECK(h.hit);
    CHECK_NEAR(h.normal.x, 0.6f, 1e-3f);
    CHECK_NEAR(h.normal.y, 0.8f, 1e-3f);
    /* tilted capsule lands flat-ish on the face */
    h = phys_voxel_sweep_capsule(&LIVE, v3(0.2f, 12.0f, 0.5f), v3(0.8f, 12.5f, 0.5f), 0.25f, v3(0, -3, 0));
    CHECK(h.hit);
    CHECK_NEAR(h.t, 0.75f / 3.0f, 1e-4f);
    CHECK(fabsf(h.normal.y - 1.0f) < 1e-5f);
    /* miss */
    h = phys_voxel_sweep_sphere(&LIVE, v3(2.0f, 13.0f, 0.5f), 0.5f, v3(0, -5, 0));
    CHECK(!h.hit);
}

static void test_capsule_no_snag(void)
{
    build_floor();
    sc_rng r;
    sc_rng_seed(&r, 11, 2);
    int bad = 0, hits = 0, free_moves = 0;
    for (int i = 0; i < 3000; ++i) {
        float x = sc_rng_range(&r, -20.0f, 20.0f), z = sc_rng_range(&r, -20.0f, 20.0f);
        float rad = sc_rng_range(&r, 0.2f, 0.5f);
        float gap = sc_rng_range(&r, -0.0015f, 0.01f);           /* slightly sunk .. hovering */
        sc_vec3 a = v3(x, 1.0f + rad + gap, z), b = v3(x, 1.0f + rad + gap + 1.0f, z);
        sc_vec3 d = v3(sc_rng_range(&r, -3, 3), -sc_rng_range(&r, 0.0f, 0.05f), sc_rng_range(&r, -3, 3));
        if (i % 3 == 0) d.y = 0.0f;
        phys_sweep_hit h = phys_voxel_sweep_capsule(&LIVE, a, b, rad, d);
        if (h.hit) { ++hits; if (h.normal.y < 0.99999f) ++bad; }
        else if (d.y == 0.0f) ++free_moves;
        if (h.hit && d.y == 0.0f)
            printf("    horizontal hit: gap=%.6f t=%.6f n=(%.4f %.4f %.4f) cell=(%d %d %d) a=(%.4f %.4f %.4f) r=%.4f d=(%.3f %.3f)\n",
                   (double)gap, (double)h.t, (double)h.normal.x, (double)h.normal.y, (double)h.normal.z, h.cell.x, h.cell.y, h.cell.z,
                   (double)a.x, (double)a.y, (double)a.z, (double)rad, (double)d.x, (double)d.z);
    }
    printf("  floor sweeps: %d hits (all must be +y), %d free horizontal moves\n", hits, free_moves);
    CHECKF(bad == 0, "%d internal-edge snags", bad);
    CHECK(free_moves == 1000);
}

static void test_capsule_no_tunnel_fuzz(void)
{
    build_wall();
    sc_rng r;
    sc_rng_seed(&r, 77, 1);
    int fails = 0;
    for (int i = 0; i < 3000; ++i) {
        float rad = sc_rng_range(&r, 0.05f, 0.5f);
        sc_vec3 c = v3(sc_rng_range(&r, -20.0f, 9.0f - rad), sc_rng_range(&r, 4.0f, 40.0f), sc_rng_range(&r, -20.0f, 20.0f));
        sc_vec3 axis = v3_scale(v3_norm(v3(sc_rng_range(&r, -1, 1), sc_rng_range(&r, -1, 1), sc_rng_range(&r, -1, 1))), sc_rng_range(&r, 0.0f, 0.8f));
        sc_vec3 a = v3_sub(c, axis), b = v3_add(c, axis);
        if (fmaxf(a.x, b.x) + rad >= 10.0f) continue;
        float speed = sc_rng_range(&r, 100.0f, 300.0f);
        sc_vec3 d = v3_scale(v3_norm(v3(1.0f, sc_rng_range(&r, -0.3f, 0.3f), sc_rng_range(&r, -0.3f, 0.3f))), speed);
        phys_sweep_hit h = phys_voxel_sweep_capsule(&LIVE, a, b, rad, d);   /* 1 s of travel */
        float front = fmaxf(a.x, b.x) + rad + d.x * h.t;
        bool floor_first = h.hit && h.cell.y == 0 && h.normal.y > 0.99f && front <= 10.0f + 1e-3f;
        if (!floor_first && (!h.hit || h.cell.x != 10 || front > 10.0f + 1e-3f || front < 10.0f - 0.01f)) {
            if (fails++ < 5)
                printf("    fail: hit=%d cell=(%d,%d,%d) t=%.5f n=(%.3f %.3f %.3f) front=%.4f a=(%.2f %.2f %.2f) b=(%.2f %.2f %.2f) r=%.3f ss=%d\n",
                       h.hit, h.cell.x, h.cell.y, h.cell.z, (double)h.t, (double)h.normal.x, (double)h.normal.y, (double)h.normal.z,
                       (double)front, (double)a.x, (double)a.y, (double)a.z, (double)b.x, (double)b.y, (double)b.z, (double)rad, h.start_solid);
        }
    }
    CHECKF(fails == 0, "%d capsule sweeps tunnelled or stopped wrongly", fails);
}

static void test_start_solid(void)
{
    build_floor();
    sc_aabb b = aabb_make(v3(0.2f, 0.5f, 0.2f), v3(0.8f, 2.0f, 0.8f));     /* half inside the floor */
    phys_sweep_hit h = phys_voxel_sweep_aabb(&LIVE, &b, v3(0, 1, 0));
    CHECK(!h.hit && h.start_solid);                                        /* free to move out */
    h = phys_voxel_sweep_capsule(&LIVE, v3(0.5f, 1.0f, 0.5f), v3(0.5f, 2.0f, 0.5f), 0.3f, v3(0, 1, 0));
    CHECK(!h.hit && h.start_solid);
    /* shallow overlap (< PEN_TOL) still blocks deeper motion */
    sc_aabb s = aabb_make(v3(0.2f, 0.9995f, 0.2f), v3(0.8f, 2.0f, 0.8f));
    h = phys_voxel_sweep_aabb(&LIVE, &s, v3(0, -1, 0));
    CHECK(h.hit && h.t == 0.0f && h.normal.y == 1.0f);
}

static void test_snapshot_matches_live(void)
{
    build_wall();
    sc_ivec3 lo = { -40, 0, -40 }, hi = { 40, 60, 40 };
    phys_voxel_src snap = { sc_world_snapshot_acquire(lo, hi) };
    sc_aabb b = aabb_make(v3(0, 2, 0), v3(1, 3, 1));
    phys_sweep_hit h1 = phys_voxel_sweep_aabb(&LIVE, &b, v3(20, -1, 3));
    phys_sweep_hit h2 = phys_voxel_sweep_aabb(&snap, &b, v3(20, -1, 3));
    CHECK(h1.hit == h2.hit && h1.t == h2.t && h1.cell.x == h2.cell.x);
    sc_world_snapshot_release((sc_world_snapshot *)snap.snap);
}

static float max_depth(const phys_manifold *m)
{
    float d = -FLT_MAX;
    for (int i = 0; i < m->count; ++i) d = phys_maxf(d, m->pts[i].depth);
    return d;
}

static void test_contacts_across_seams(void)
{
    build_floor();
    phys_voxel_contact vc[64];
    /* box resting across the corner shared by 4 blocks, sunk 1 cm */
    phys_geom g = phys_geom_make(PHYS_SHAPE_BOX, v3(0.5f, 0.5f, 0.5f), v3(0.0f, 1.49f, 0.0f), quat_identity());
    int32_t n = phys_voxel_collide(&LIVE, &g, 0.0f, vc, 64);
    int bad = 0, pts = 0;
    for (int32_t i = 0; i < n; ++i) {
        if (vc[i].m.normal.y < 0.9999f) ++bad;
        pts += vc[i].m.count;
        if (fabsf(max_depth(&vc[i].m) - 0.01f) > 1e-4f) ++bad;
    }
    CHECK(n == 4);
    CHECK(bad == 0);
    printf("  box over 4-block corner: %d manifolds, %d points, all normals +y\n", n, pts);

    /* tilted box (rotated about y) and sphere/capsule on seams: every normal is +y */
    sc_rng r;
    sc_rng_seed(&r, 3, 3);
    bad = 0;
    int total = 0;
    for (int i = 0; i < 2000; ++i) {
        float x = sc_rng_range(&r, -10, 10), z = sc_rng_range(&r, -10, 10);
        int type = i % 3;
        phys_geom q;
        if (type == 0) q = phys_geom_make(PHYS_SHAPE_SPHERE, v3(0.3f, 0, 0), v3(x, 1.29f, z), quat_identity());
        else if (type == 1) q = phys_geom_make(PHYS_SHAPE_CAPSULE, v3(0.3f, 0.5f, 0), v3(x, 1.29f, z), quat_axis_angle(v3(0, 0, 1), 0.5f * PHYS_PI));
        else q = phys_geom_make(PHYS_SHAPE_BOX, v3(0.4f, 0.25f, 0.3f), v3(x, 1.24f, z), quat_axis_angle(v3(0, 1, 0), sc_rng_range(&r, 0, 3)));
        n = phys_voxel_collide(&LIVE, &q, 0.0f, vc, 64);
        for (int32_t k = 0; k < n; ++k) { ++total; if (vc[k].m.normal.y < 0.9999f) ++bad; }
    }
    printf("  %d seam manifolds checked\n", total);
    CHECKF(bad == 0, "%d ghost normals at seams", bad);

    /* exposed edge (top of a 1-block step) does give an edge normal */
    shim_world_set(5, 1, 0, SHIM_STONE);
    {
        phys_geom s = phys_geom_make(PHYS_SHAPE_SPHERE, v3(0.5f, 0, 0), v3(6.3f, 2.3f, 0.5f), quat_identity());
        n = phys_voxel_collide(&LIVE, &s, 0.0f, vc, 64);
        CHECK(n == 1 && vc[0].m.normal.x > 0.5f && vc[0].m.normal.y > 0.5f);
    }
}

int main(void)
{
    phys_voxel_refresh_registry();
    RUN(test_aabb_face_hit);
    RUN(test_aabb_no_tunnel_fuzz);
    RUN(test_aabb_no_snag);
    RUN(test_capsule_normals);
    RUN(test_capsule_no_snag);
    RUN(test_capsule_no_tunnel_fuzz);
    RUN(test_start_solid);
    RUN(test_snapshot_matches_live);
    RUN(test_contacts_across_seams);
    return test_summary("test_phys_voxel");
}
