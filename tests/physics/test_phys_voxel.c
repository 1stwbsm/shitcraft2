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

static void test_snapshot_isolated_from_live(void)
{
    /* The snapshot is a copy: edits after acquire must be invisible through it. */
    build_wall();
    sc_ivec3 lo = { -40, 0, -40 }, hi = { 40, 60, 40 };
    phys_voxel_src snap = { sc_world_snapshot_acquire(lo, hi) };
    shim_world_fill(5, 1, -40, 5, 60, 40, SHIM_STONE);      /* new wall at x=5 in the LIVE world only */
    shim_world_fill(10, 1, -40, 10, 60, 40, SHIM_AIR);      /* and the old wall removed from it */
    sc_aabb b = aabb_make(v3(0, 2, 0), v3(1, 3, 1));
    phys_sweep_hit hl = phys_voxel_sweep_aabb(&LIVE, &b, v3(20, 0, 0));
    phys_sweep_hit hs = phys_voxel_sweep_aabb(&snap, &b, v3(20, 0, 0));
    CHECK(hl.hit && hl.cell.x == 5);
    CHECK(hs.hit && hs.cell.x == 10);                       /* snapshot still sees the old wall */
    phys_sweep_hit cl = phys_voxel_sweep_capsule(&LIVE, v3(0.5f, 2.5f, 0.5f), v3(0.5f, 3.5f, 0.5f), 0.3f, v3(20, 0, 0));
    phys_sweep_hit cs = phys_voxel_sweep_capsule(&snap, v3(0.5f, 2.5f, 0.5f), v3(0.5f, 3.5f, 0.5f), 0.3f, v3(20, 0, 0));
    CHECK(cl.hit && cl.cell.x == 5);
    CHECK(cs.hit && cs.cell.x == 10);
    /* outside the snapshot box everything reads as air (contract) */
    CHECK(!phys_voxel_solid(&snap, 0, 0, 100));
    sc_world_snapshot_release((sc_world_snapshot *)snap.snap);
}

/* ---- review M5a: grazes, NaN / huge inputs, truncation ----------------------------- */

static int box_pen_cells(const sc_aabb *b, float tol)
{
    int cnt = 0;
    for (int z = (int)floorf(b->min.z); z <= (int)floorf(b->max.z); ++z)
        for (int y = (int)floorf(b->min.y); y <= (int)floorf(b->max.y); ++y)
            for (int x = (int)floorf(b->min.x); x <= (int)floorf(b->max.x); ++x) {
                if (y < 0 || sc_world_get_block(x, y, z) != SHIM_STONE) continue;
                float ox = fminf(b->max.x, (float)x + 1) - fmaxf(b->min.x, (float)x);
                float oy = fminf(b->max.y, (float)y + 1) - fmaxf(b->min.y, (float)y);
                float oz = fminf(b->max.z, (float)z + 1) - fmaxf(b->min.z, (float)z);
                if (ox > tol && oy > tol && oz > tol) cnt++;
            }
    return cnt;
}

static void test_aabb_corner_graze(void)
{
    /* Review repro: 0.5 m box, bottom at y=1.5, moving (+1,-1,0); when the bottom reaches the
     * block top its x-overlap is only 5e-5 m (< touch tol). Before the fix the cell was
     * rejected for the whole sweep and the box ended 0.5 m inside the block. */
    shim_world_clear();
    shim_world_set(0, 0, 0, SHIM_STONE);
    float x0 = -1.0f + 5e-5f;
    sc_aabb b = aabb_make(v3(x0, 1.5f, 0.25f), v3(x0 + 0.5f, 2.0f, 0.75f));
    sc_vec3 d = v3(1.0f, -1.0f, 0.0f);
    phys_sweep_hit h = phys_voxel_sweep_aabb(&LIVE, &b, d);
    sc_aabb e = aabb_make(v3_add(b.min, v3_scale(d, h.t)), v3_add(b.max, v3_scale(d, h.t)));
    CHECK(h.hit);
    CHECK(h.normal.y == 1.0f);
    CHECK_NEAR(h.t, 0.5f, 1e-4f);
    CHECK(box_pen_cells(&e, 1e-3f) == 0);
    /* mirrored: grazing on z while falling */
    sc_aabb bz = aabb_make(v3(0.25f, 1.5f, -1.0f + 5e-5f), v3(0.75f, 2.0f, -0.5f + 5e-5f));
    h = phys_voxel_sweep_aabb(&LIVE, &bz, v3(0, -1, 1));
    CHECK(h.hit && h.normal.y == 1.0f);
}

static uint32_t g_lcg = 12345;
static float lcg(float lo, float hi)
{
    g_lcg = g_lcg * 1664525u + 1013904223u;
    return lo + (hi - lo) * (float)(g_lcg >> 8) / 16777216.0f;
}

static void graze_terrain(void)
{
    shim_world_clear();
    for (int x = -20; x < 20; ++x)
        for (int z = -20; z < 20; ++z) shim_world_fill(x, 0, z, x, 2 + ((x * 7 + z * 13) & 3), z, SHIM_STONE);
    for (int i = 0; i < 40; ++i) shim_world_set((int)lcg(-15, 15), 7 + (int)lcg(0, 4), (int)lcg(-15, 15), SHIM_STONE);
}

/* Terrain fuzz biased to edge/corner grazes (review: 385k sweeps, 4 tunnels before the fix). */
static void test_graze_fuzz(void)
{
    g_lcg = 12345;
    graze_terrain();
    int tunnels = 0, n = 0, sphere_bad = 0;
    for (int i = 0; i < 400000; ++i) {
        sc_vec3 c = v3(lcg(-12, 12), lcg(7, 14), lcg(-12, 12));
        float hs = lcg(0.1f, 0.6f);
        sc_aabb b = aabb_make(v3_sub(c, v3_splat(hs)), v3_add(c, v3_splat(hs)));
        if (box_pen_cells(&b, 0.0f)) continue;
        if (i & 1) {      /* snap the leading x face to within 0..8e-5 m of a block boundary */
            float fx = roundf(b.max.x) - b.max.x;
            b.min.x += fx - 2e-5f * lcg(0, 4);
            b.max.x = b.min.x + 2 * hs;
            if (box_pen_cells(&b, 0.0f)) continue;
        }
        sc_vec3 d = v3(lcg(-3, 3), lcg(-6, 1), lcg(-3, 3));
        if (i & 2) d.z = 0;
        phys_sweep_hit h = phys_voxel_sweep_aabb(&LIVE, &b, d);
        sc_aabb e = aabb_make(v3_add(b.min, v3_scale(d, h.t)), v3_add(b.max, v3_scale(d, h.t)));
        ++n;
        if (box_pen_cells(&e, 2e-3f)) {
            if (tunnels < 3)
                printf("    aabb tunnel: min=(%.6f,%.6f,%.6f) hs=%.4f d=(%.4f,%.4f,%.4f) t=%.4f\n", (double)b.min.x,
                       (double)b.min.y, (double)b.min.z, (double)hs, (double)d.x, (double)d.y, (double)d.z, (double)h.t);
            ++tunnels;
        }
        float r = hs;
        phys_sweep_hit hc = phys_voxel_sweep_sphere(&LIVE, c, r, d);
        sc_vec3 ec = v3_madd(c, d, hc.t);
        bool inside = false;
        for (int z = (int)floorf(ec.z - r); z <= (int)floorf(ec.z + r) && !inside; ++z)
            for (int y = (int)floorf(ec.y - r); y <= (int)floorf(ec.y + r) && !inside; ++y)
                for (int x = (int)floorf(ec.x - r); x <= (int)floorf(ec.x + r) && !inside; ++x) {
                    if (y < 0 || sc_world_get_block(x, y, z) != SHIM_STONE) continue;
                    float qx = fminf(fmaxf(ec.x, (float)x), (float)x + 1), qy = fminf(fmaxf(ec.y, (float)y), (float)y + 1);
                    float qz = fminf(fmaxf(ec.z, (float)z), (float)z + 1);
                    float dd = sqrtf((ec.x - qx) * (ec.x - qx) + (ec.y - qy) * (ec.y - qy) + (ec.z - qz) * (ec.z - qz));
                    if (dd < r - 3e-3f) inside = true;
                }
        sphere_bad += inside;
    }
    printf("  graze fuzz: %d AABB sweeps, %d ended >2 mm inside a block; sphere sweeps >3 mm inside: %d\n", n, tunnels, sphere_bad);
    CHECK(n > 300000);
    CHECK(tunnels == 0);
    CHECK(sphere_bad == 0);
}

static float seg_world_dist(sc_vec3 a, sc_vec3 b, float r)
{
    float best = 1e9f;
    sc_vec3 mn = v3_sub(v3_min(a, b), v3_splat(r + 0.01f)), mx = v3_add(v3_max(a, b), v3_splat(r + 0.01f));
    for (int z = (int)floorf(mn.z); z <= (int)floorf(mx.z); ++z)
        for (int y = (int)floorf(mn.y); y <= (int)floorf(mx.y); ++y)
            for (int x = (int)floorf(mn.x); x <= (int)floorf(mx.x); ++x) {
                if (y < 0 || sc_world_get_block(x, y, z) != SHIM_STONE) continue;
                sc_vec3 c = v3((float)x + 0.5f, (float)y + 0.5f, (float)z + 0.5f);
                float d = sqrtf(phys_seg_aabb_closest(v3_sub(a, c), v3_sub(b, c), v3_splat(0.5f), NULL, NULL, NULL));
                if (d < best) best = d;
            }
    return best;
}

/* Review capfuzz: random capsules (half of them axis-snapped to block boundaries) never end
 * inside a block and never stop early. */
static void test_capsule_graze_fuzz(void)
{
    g_lcg = 777;
    graze_terrain();
    int n = 0, bad = 0, early = 0;
    for (int i = 0; i < 150000; ++i) {
        sc_vec3 a = v3(lcg(-12, 12), lcg(7, 14), lcg(-12, 12));
        sc_vec3 b = v3_add(a, v3(lcg(-1, 1), lcg(-1, 1), lcg(-1, 1)));
        if (i & 1) { a.x = roundf(a.x) + lcg(-1e-4f, 1e-4f); b.x = a.x; }
        float r = lcg(0.05f, 0.5f);
        if (seg_world_dist(a, b, r) <= r) continue;
        sc_vec3 d = v3(lcg(-4, 4), lcg(-8, 1), lcg(-4, 4));
        if (i & 2) d.x = 0;
        phys_sweep_hit h = phys_voxel_sweep_capsule(&LIVE, a, b, r, d);
        ++n;
        float de = seg_world_dist(v3_madd(a, d, h.t), v3_madd(b, d, h.t), r);
        if (de < r - 2e-3f) ++bad;
        if (h.hit && de > r + 1e-3f) ++early;
    }
    printf("  capsule graze fuzz: %d sweeps, %d ended >2 mm inside, %d stopped >1 mm early\n", n, bad, early);
    CHECK(bad == 0);
    CHECK(early == 0);
}

static void test_invalid_inputs(void)
{
    build_floor();
    const float nan = NAN, inf = INFINITY;
    sc_aabb ok = aabb_make(v3(0, 3, 0), v3(0.5f, 3.5f, 0.5f));
    sc_aabb bad[4] = { aabb_make(v3(nan, 3, 0), v3(0.5f, 3.5f, 0.5f)), aabb_make(v3(0, 3, 0), v3(inf, 3.5f, 0.5f)),
                       aabb_make(v3(3e9f, 3, 0), v3(3e9f + 0.5f, 3.5f, 0.5f)), aabb_make(v3(1, 3, 0), v3(0, 3.5f, 0.5f)) };
    for (int i = 0; i < 4; ++i) {
        phys_sweep_hit h = phys_voxel_sweep_aabb(&LIVE, &bad[i], v3(0, -5, 0));
        CHECK(!h.hit && h.invalid);
    }
    phys_sweep_hit h = phys_voxel_sweep_aabb(&LIVE, &ok, v3(0, 0, nan));
    CHECK(!h.hit && h.invalid);
    h = phys_voxel_sweep_aabb(&LIVE, &ok, v3(0, -5, 0));
    CHECK(h.hit && !h.invalid);
    h = phys_voxel_sweep_capsule(&LIVE, v3(nan, 3, 0), v3(0, 4, 0), 0.3f, v3(0, -5, 0));
    CHECK(!h.hit && h.invalid);
    h = phys_voxel_sweep_capsule(&LIVE, v3(0, 3, 0), v3(0, 4, 0), nan, v3(0, -5, 0));
    CHECK(!h.hit && h.invalid);
    h = phys_voxel_sweep_sphere(&LIVE, v3(-3e9f, 3, 0), 0.3f, v3(0, -5, 0));
    CHECK(!h.hit && h.invalid);
    h = phys_voxel_sweep_sphere(&LIVE, v3(0, 3, 0), 0.3f, v3(inf, -5, 0));
    CHECK(!h.hit && h.invalid);
    phys_voxel_contact vc[8];
    phys_geom g = phys_geom_make(PHYS_SHAPE_SPHERE, v3(0.5f, 0, 0), v3(nan, 1.2f, 0), quat_identity());
    CHECK(phys_voxel_collide(&LIVE, &g, 0.0f, vc, 8, NULL) == 0);
    g = phys_geom_make(PHYS_SHAPE_SPHERE, v3(0.5f, 0, 0), v3(2e9f, 1.2f, 0), quat_identity());
    CHECK(phys_voxel_collide(&LIVE, &g, 0.0f, vc, 8, NULL) == 0);

    /* R6: finite but extreme queries are refused by the work cap instead of hanging. */
    double t0 = shim_now_ms();
    sc_aabb huge = aabb_make(v3(-2000, 2, -2000), v3(2000, 3000, 2000));
    h = phys_voxel_sweep_aabb(&LIVE, &huge, v3(90000, -90000, 90000));
    CHECK(!h.hit && h.invalid);
    h = phys_voxel_sweep_capsule(&LIVE, v3(0, 600, 0), v3(0, 4000, 0), 1000.0f, v3(50000, 0, 50000));
    CHECK(!h.hit && h.invalid);
    g = phys_geom_make(PHYS_SHAPE_BOX, v3(150, 150, 150), v3(0, 151, 0), quat_identity());
    CHECK(phys_voxel_collide(&LIVE, &g, 0.0f, vc, 8, NULL) == 0);
    double dt_ms = shim_now_ms() - t0;
    CHECKF(dt_ms < 50.0, "capped queries took %.1f ms", dt_ms);
    /* large but reasonable queries still run */
    sc_aabb big = aabb_make(v3(-20, 3, -20), v3(20, 10, 20));
    h = phys_voxel_sweep_aabb(&LIVE, &big, v3(0, -5, 0));
    CHECK(h.hit && !h.invalid && h.normal.y == 1.0f);
    h = phys_voxel_sweep_capsule(&LIVE, v3(0.5f, 3, 0.5f), v3(0.5f, 4, 0.5f), 0.3f, v3(30, 0, 30));
    CHECK(!h.invalid);                                    /* 30 m diagonal character move */
}

static void test_collide_truncation(void)
{
    build_floor();
    phys_voxel_contact vc[64];
    bool trunc = true;
    phys_geom g = phys_geom_make(PHYS_SHAPE_BOX, v3(2.0f, 0.5f, 2.0f), v3(0.5f, 1.45f, 0.5f), quat_identity());
    int32_t all = phys_voxel_collide(&LIVE, &g, 0.0f, vc, 64, &trunc);
    CHECKF(all == 25 && !trunc, "all=%d trunc=%d", all, trunc);      /* 4x4 m box over 5x5 blocks */
    int32_t few = phys_voxel_collide(&LIVE, &g, 0.0f, vc, 8, &trunc);
    CHECK(few == 8 && trunc);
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
    int32_t n = phys_voxel_collide(&LIVE, &g, 0.0f, vc, 64, NULL);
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
        n = phys_voxel_collide(&LIVE, &q, 0.0f, vc, 64, NULL);
        for (int32_t k = 0; k < n; ++k) { ++total; if (vc[k].m.normal.y < 0.9999f) ++bad; }
    }
    printf("  %d seam manifolds checked\n", total);
    CHECKF(bad == 0, "%d ghost normals at seams", bad);

    /* exposed edge (top of a 1-block step) does give an edge normal */
    shim_world_set(5, 1, 0, SHIM_STONE);
    {
        phys_geom s = phys_geom_make(PHYS_SHAPE_SPHERE, v3(0.5f, 0, 0), v3(6.3f, 2.3f, 0.5f), quat_identity());
        n = phys_voxel_collide(&LIVE, &s, 0.0f, vc, 64, NULL);
        CHECK(n == 1 && vc[0].m.normal.x > 0.5f && vc[0].m.normal.y > 0.5f);
    }
}

int main(void)
{
    test_core_init();
    phys_voxel_refresh_registry();
    RUN(test_aabb_face_hit);
    RUN(test_aabb_no_tunnel_fuzz);
    RUN(test_aabb_no_snag);
    RUN(test_capsule_normals);
    RUN(test_capsule_no_snag);
    RUN(test_capsule_no_tunnel_fuzz);
    RUN(test_start_solid);
    RUN(test_snapshot_isolated_from_live);
    RUN(test_aabb_corner_graze);
    RUN(test_graze_fuzz);
    RUN(test_capsule_graze_fuzz);
    RUN(test_invalid_inputs);
    RUN(test_collide_truncation);
    RUN(test_contacts_across_seams);
    CHECKF(sc_mem_tag_bytes(SC_MEM_PHYSICS) == 0, "%zu physics bytes live", sc_mem_tag_bytes(SC_MEM_PHYSICS));
    size_t leaked = test_core_shutdown();
    CHECKF(leaked == 0, "%zu bytes leaked", leaked);
    return test_summary("test_phys_voxel");
}
