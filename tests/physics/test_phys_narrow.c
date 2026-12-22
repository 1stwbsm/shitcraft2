/*
 * test_phys_narrow.c — Narrowphase manifolds: analytic cases for every pair type + fuzzed
 * separation property (pushing B out along the normal by the reported depth separates it).
 *
 * Owner: physics (tests/physics/). Single-threaded.
 */
#include "shim.h"
#include "sc/sc_core.h"
#include "phys_narrow_internal.h"

#include <math.h>

#define EPS 1e-4f

static phys_geom sphere(sc_vec3 c, float r) { return phys_geom_make(PHYS_SHAPE_SPHERE, v3(r, 0, 0), c, quat_identity()); }
static phys_geom capsule_ab(sc_vec3 a, sc_vec3 b, float r)
{
    phys_geom g;
    g.type = PHYS_SHAPE_CAPSULE;
    g.face_mask = PHYS_FACES_ALL;
    g.u.capsule.a = a; g.u.capsule.b = b; g.u.capsule.r = r;
    return g;
}
static phys_geom box(sc_vec3 c, sc_vec3 h, sc_quat q) { return phys_geom_make(PHYS_SHAPE_BOX, h, c, q); }

static float max_depth(const phys_manifold *m)
{
    float d = -FLT_MAX;
    for (int i = 0; i < m->count; ++i) d = phys_maxf(d, m->pts[i].depth);
    return d;
}

static void check_normal(const phys_manifold *m, sc_vec3 n)
{
    CHECKF(v3_len(v3_sub(m->normal, n)) < 1e-3f, "normal (%.4f %.4f %.4f) expected (%.4f %.4f %.4f)",
           (double)m->normal.x, (double)m->normal.y, (double)m->normal.z, (double)n.x, (double)n.y, (double)n.z);
}

static void test_sphere_sphere(void)
{
    phys_manifold m;
    phys_geom a = sphere(v3(0, 0, 0), 1.0f), b = sphere(v3(1.5f, 0, 0), 1.0f);
    CHECK(phys_collide(&a, &b, 0.0f, &m) == 1);
    check_normal(&m, v3(1, 0, 0));
    CHECK_NEAR(m.pts[0].depth, 0.5f, EPS);
    CHECK_NEAR(m.pts[0].point.x, 0.75f, EPS);
    b = sphere(v3(2.05f, 0, 0), 1.0f);
    CHECK(phys_collide(&a, &b, 0.0f, &m) == 0);
    CHECK(phys_collide(&a, &b, 0.1f, &m) == 1);            /* speculative */
    CHECK_NEAR(m.pts[0].depth, -0.05f, EPS);
    b = sphere(v3(0, 0, 0), 0.5f);                           /* concentric: fallback normal */
    CHECK(phys_collide(&a, &b, 0.0f, &m) == 1);
    CHECK(fabsf(v3_len(m.normal) - 1.0f) < EPS);
    CHECK_NEAR(m.pts[0].depth, 1.5f, EPS);
}

static void test_sphere_capsule(void)
{
    phys_manifold m;
    phys_geom s = sphere(v3(0.8f, 0.3f, 0), 0.5f);
    phys_geom c = capsule_ab(v3(0, -1, 0), v3(0, 1, 0), 0.5f);
    CHECK(phys_collide(&s, &c, 0.0f, &m) == 1);
    check_normal(&m, v3(-1, 0, 0));
    CHECK_NEAR(m.pts[0].depth, 0.2f, EPS);
    CHECK_NEAR(m.pts[0].point.y, 0.3f, EPS);
    CHECK(phys_collide(&c, &s, 0.0f, &m) == 1);              /* swapped order */
    check_normal(&m, v3(1, 0, 0));
    s = sphere(v3(0, 1.8f, 0), 0.5f);                        /* cap end */
    CHECK(phys_collide(&s, &c, 0.0f, &m) == 1);
    check_normal(&m, v3(0, -1, 0));
    CHECK_NEAR(m.pts[0].depth, 0.2f, EPS);
}

static void test_capsule_capsule(void)
{
    phys_manifold m;
    phys_geom a = capsule_ab(v3(-1, 0, 0), v3(1, 0, 0), 0.5f);
    phys_geom b = capsule_ab(v3(0, 0.9f, -1), v3(0, 0.9f, 1), 0.5f);  /* crossing */
    CHECK(phys_collide(&a, &b, 0.0f, &m) == 1);
    check_normal(&m, v3(0, 1, 0));
    CHECK_NEAR(m.pts[0].depth, 0.1f, EPS);
    CHECK_NEAR(m.pts[0].point.y, 0.45f, EPS);
    b = capsule_ab(v3(0, 0.9f, 0), v3(2, 0.9f, 0), 0.5f);              /* parallel overlap */
    CHECK(phys_collide(&a, &b, 0.0f, &m) == 2);
    check_normal(&m, v3(0, 1, 0));
    CHECK_NEAR(m.pts[0].depth, 0.1f, EPS);
    CHECK_NEAR(m.pts[1].depth, 0.1f, EPS);
    CHECK_NEAR(fminf(m.pts[0].point.x, m.pts[1].point.x), 0.0f, EPS);
    CHECK_NEAR(fmaxf(m.pts[0].point.x, m.pts[1].point.x), 1.0f, EPS);
    b = capsule_ab(v3(0, 1.1f, 0), v3(2, 1.1f, 0), 0.5f);              /* separated */
    CHECK(phys_collide(&a, &b, 0.0f, &m) == 0);
}

static void test_sphere_box(void)
{
    phys_manifold m;
    phys_geom bx = box(v3(0, 0, 0), v3(1, 1, 1), quat_identity());
    phys_geom s = sphere(v3(0, 1.4f, 0), 0.5f);
    CHECK(phys_collide(&bx, &s, 0.0f, &m) == 1);
    check_normal(&m, v3(0, 1, 0));
    CHECK_NEAR(m.pts[0].depth, 0.1f, EPS);
    CHECK_NEAR(m.pts[0].point.y, 0.95f, EPS);   /* midpoint of 1.0 (box) and 0.9 (sphere) */
    CHECK(phys_collide(&s, &bx, 0.0f, &m) == 1);
    check_normal(&m, v3(0, -1, 0));
    s = sphere(v3(1.3f, 1.4f, 0), 0.6f);                     /* edge region */
    CHECK(phys_collide(&bx, &s, 0.0f, &m) == 1);
    check_normal(&m, v3(0.6f, 0.8f, 0));
    CHECK_NEAR(m.pts[0].depth, 0.1f, EPS);
    s = sphere(v3(1.3f, 1.3f, 1.3f), 0.6f);                  /* vertex region */
    CHECK(phys_collide(&bx, &s, 0.0f, &m) == 1);
    check_normal(&m, v3_norm(v3(1, 1, 1)));
    CHECK_NEAR(m.pts[0].depth, 0.6f - sqrtf(0.27f), EPS);
    s = sphere(v3(0, 0.8f, 0.1f), 0.5f);                     /* centre inside */
    CHECK(phys_collide(&bx, &s, 0.0f, &m) == 1);
    check_normal(&m, v3(0, 1, 0));
    CHECK_NEAR(m.pts[0].depth, 0.7f, EPS);
    /* rotated box: 45 deg about z, sphere above the top edge */
    bx = box(v3(0, 0, 0), v3(1, 1, 1), quat_axis_angle(v3(0, 0, 1), 0.25f * PHYS_PI));
    s = sphere(v3(0, sqrtf(2.0f) + 0.4f, 0), 0.5f);
    CHECK(phys_collide(&bx, &s, 0.0f, &m) == 1);
    check_normal(&m, v3(0, 1, 0));
    CHECK_NEAR(m.pts[0].depth, 0.1f, EPS);
}

static void test_capsule_box(void)
{
    phys_manifold m;
    phys_geom bx = box(v3(0, 0, 0), v3(2, 0.5f, 2), quat_identity());
    phys_geom c = capsule_ab(v3(-1, 0.9f, 0), v3(1, 0.9f, 0), 0.5f);   /* lying on top */
    CHECK(phys_collide(&bx, &c, 0.0f, &m) == 2);
    check_normal(&m, v3(0, 1, 0));
    CHECK_NEAR(m.pts[0].depth, 0.1f, EPS);
    CHECK_NEAR(m.pts[1].depth, 0.1f, EPS);
    CHECK_NEAR(fabsf(m.pts[0].point.x - m.pts[1].point.x), 2.0f, EPS);
    CHECK(phys_collide(&c, &bx, 0.0f, &m) == 2);                         /* swapped */
    check_normal(&m, v3(0, -1, 0));
    c = capsule_ab(v3(0, 0.9f, 0), v3(0, 2.0f, 0), 0.5f);              /* standing */
    CHECK(phys_collide(&bx, &c, 0.0f, &m) == 1);
    check_normal(&m, v3(0, 1, 0));
    CHECK_NEAR(m.pts[0].depth, 0.1f, EPS);
    c = capsule_ab(v3(-1, 0.9f, 0), v3(1, 1.3f, 0), 0.5f);             /* tilted: 1 point */
    CHECK(phys_collide(&bx, &c, 0.0f, &m) >= 1);
    check_normal(&m, v3(0, 1, 0));
    CHECK_NEAR(max_depth(&m), 0.1f, EPS);
    c = capsule_ab(v3(-3, 0.3f, 0), v3(3, 0.3f, 0), 0.1f);              /* deep: through box */
    CHECK(phys_collide(&bx, &c, 0.0f, &m) == 2);
    check_normal(&m, v3(0, 1, 0));
    CHECK_NEAR(m.pts[0].depth, 0.3f, EPS);
    CHECK_NEAR(fabsf(m.pts[0].point.x - m.pts[1].point.x), 4.0f, EPS);
    c = capsule_ab(v3(2.3f, 0.8f, 0), v3(2.3f, 2.0f, 0), 0.5f);         /* edge region */
    CHECK(phys_collide(&bx, &c, 0.0f, &m) == 1);
    check_normal(&m, v3_norm(v3(0.3f, 0.3f, 0)));
    CHECK_NEAR(m.pts[0].depth, 0.5f - sqrtf(0.18f), EPS);
    c = capsule_ab(v3(-1, 1.1f, 0), v3(1, 1.1f, 0), 0.5f);              /* separated */
    CHECK(phys_collide(&bx, &c, 0.0f, &m) == 0);
}

static void test_box_box(void)
{
    phys_manifold m;
    phys_geom a = box(v3(0, 0, 0), v3(2, 0.5f, 2), quat_identity());
    phys_geom b = box(v3(0, 0.9f, 0), v3(0.5f, 0.5f, 0.5f), quat_identity());   /* resting */
    CHECK(phys_collide(&a, &b, 0.0f, &m) == 4);
    check_normal(&m, v3(0, 1, 0));
    for (int i = 0; i < m.count; ++i) {
        CHECK_NEAR(m.pts[i].depth, 0.1f, EPS);
        CHECK_NEAR(m.pts[i].point.y, 0.45f, EPS);
        CHECK_NEAR(fabsf(m.pts[i].point.x), 0.5f, EPS);
        CHECK_NEAR(fabsf(m.pts[i].point.z), 0.5f, EPS);
    }
    CHECK(phys_collide(&b, &a, 0.0f, &m) == 4);               /* swapped: normal flips */
    check_normal(&m, v3(0, -1, 0));

    b = box(v3(0, 0.9f, 0), v3(0.5f, 0.5f, 0.5f), quat_axis_angle(v3(0, 1, 0), 0.25f * PHYS_PI));
    CHECK(phys_collide(&a, &b, 0.0f, &m) == 4);               /* yawed 45: still face-face */
    check_normal(&m, v3(0, 1, 0));
    CHECK_NEAR(max_depth(&m), 0.1f, EPS);

    /* box larger than the support: clipping yields the support's 4 corners */
    a = box(v3(0, 0, 0), v3(0.5f, 0.5f, 0.5f), quat_identity());
    b = box(v3(0.2f, 0.95f, 0.1f), v3(2.0f, 0.5f, 2.0f), quat_identity());
    CHECK(phys_collide(&a, &b, 0.0f, &m) == 4);
    check_normal(&m, v3(0, 1, 0));
    CHECK_NEAR(max_depth(&m), 0.05f, EPS);

    /* edge-edge: A rolled 45 about z (edge along z on top), B rolled 45 about x (edge along x below) */
    float s2 = sqrtf(2.0f) * 0.5f;
    a = box(v3(0, 0, 0), v3(0.5f, 0.5f, 0.5f), quat_axis_angle(v3(0, 0, 1), 0.25f * PHYS_PI));
    b = box(v3(0, 2.0f * s2 - 0.1f, 0), v3(0.5f, 0.5f, 0.5f), quat_axis_angle(v3(1, 0, 0), 0.25f * PHYS_PI));
    CHECK(phys_collide(&a, &b, 0.0f, &m) == 1);
    check_normal(&m, v3(0, 1, 0));
    CHECK_NEAR(m.pts[0].depth, 0.1f, EPS);
    CHECK_NEAR(m.pts[0].point.y, s2 - 0.05f, EPS);
    CHECK_NEAR(m.pts[0].point.x, 0.0f, EPS);
    CHECK_NEAR(m.pts[0].point.z, 0.0f, EPS);

    /* separated along an edge axis only (face axes overlap) -> no contact */
    b = box(v3(0, 2.0f * s2 + 0.05f, 0), v3(0.5f, 0.5f, 0.5f), quat_axis_angle(v3(1, 0, 0), 0.25f * PHYS_PI));
    CHECK(phys_collide(&a, &b, 0.0f, &m) == 0);
    CHECK(phys_collide(&a, &b, 0.1f, &m) == 1);               /* speculative */
    CHECK_NEAR(m.pts[0].depth, -0.05f, EPS);

    /* feature ids are stable under a tiny motion (warm starting) */
    a = box(v3(0, 0, 0), v3(2, 0.5f, 2), quat_identity());
    b = box(v3(0, 0.9f, 0), v3(0.5f, 0.5f, 0.5f), quat_axis_angle(v3(0, 1, 0), 0.1f));
    phys_manifold m2;
    phys_collide(&a, &b, 0.0f, &m);
    b.u.box.c = v3(0.001f, 0.899f, 0.0005f);
    phys_collide(&a, &b, 0.0f, &m2);
    int matched = 0;
    for (int i = 0; i < m.count; ++i)
        for (int j = 0; j < m2.count; ++j) matched += m.pts[i].id == m2.pts[j].id;
    CHECK(m.count == 4 && m2.count == 4 && matched == 4);
}

static void test_face_mask(void)
{
    /* Cell A with its +x face inactive (solid neighbour). Box B overlaps A's +x side by 0.005
     * but A's top by 0.01: without the mask SAT picks x (ghost); with it, +y. */
    phys_manifold m;
    phys_box cell = { v3(0.5f, 0.5f, 0.5f), m3_identity(), v3(0.5f, 0.5f, 0.5f) };
    phys_box b = { v3(1.495f, 1.49f, 0.5f), m3_identity(), v3(0.5f, 0.5f, 0.5f) };
    CHECK(phys_collide_box_box(&cell, PHYS_FACES_ALL, &b, 0.0f, &m) > 0);
    check_normal(&m, v3(1, 0, 0));
    uint8_t mask = (uint8_t)(PHYS_FACES_ALL & ~(1u << 1));
    CHECK(phys_collide_box_box(&cell, mask, &b, 0.0f, &m) > 0);
    check_normal(&m, v3(0, 1, 0));
    CHECK_NEAR(max_depth(&m), 0.01f, EPS);
    /* sphere touching the inactive edge region -> dropped (neighbour cell owns it) */
    phys_sphere s = { v3(1.1f, 1.2f, 0.5f), 0.3f };
    CHECK(phys_collide_box_sphere(&cell, PHYS_FACES_ALL, &s, 0.0f, &m) == 1);
    CHECK(phys_collide_box_sphere(&cell, mask, &s, 0.0f, &m) == 0);
    /* capsule lying across the seam: edge normal dropped */
    phys_capsule c = { v3(1.1f, 1.25f, 0.0f), v3(1.1f, 1.25f, 1.0f), 0.3f };
    CHECK(phys_collide_box_capsule(&cell, PHYS_FACES_ALL, &c, 0.0f, &m) >= 1);
    CHECK(phys_collide_box_capsule(&cell, mask, &c, 0.0f, &m) == 0);
}

static sc_quat rand_quat(sc_rng *r)
{
    return quat_norm(quat(sc_rng_range(r, -1, 1), sc_rng_range(r, -1, 1), sc_rng_range(r, -1, 1), sc_rng_range(r, -1, 1)));
}

static phys_geom rand_geom(sc_rng *r, int type, sc_vec3 c)
{
    sc_vec3 size = v3(sc_rng_range(r, 0.1f, 1.0f), sc_rng_range(r, 0.1f, 1.0f), sc_rng_range(r, 0.1f, 1.0f));
    return phys_geom_make((uint8_t)type, size, c, rand_quat(r));
}

static void translate(phys_geom *g, sc_vec3 d)
{
    switch (g->type) {
    case PHYS_SHAPE_SPHERE: g->u.sphere.c = v3_add(g->u.sphere.c, d); break;
    case PHYS_SHAPE_CAPSULE: g->u.capsule.a = v3_add(g->u.capsule.a, d); g->u.capsule.b = v3_add(g->u.capsule.b, d); break;
    default: g->u.box.c = v3_add(g->u.box.c, d); break;
    }
}

/* Property fuzz: for random overlapping pairs of every type, (1) the normal is unit, (2) the
 * swapped pair yields the negated normal and the same depth, (3) translating B by
 * normal * (depth + 2 mm) separates the pair (the reported depth is not an underestimate)
 * and translating by normal * (depth - 2 cm) leaves them overlapping (not an overestimate,
 * checked for convex smooth pairs where the min translation is exact). */
static void test_fuzz_separation(void)
{
    sc_rng r;
    sc_rng_seed(&r, 42, 9);
    int fails_unit = 0, fails_sym = 0, fails_sep = 0, fails_over = 0, contacts = 0;
    for (int it = 0; it < 30000; ++it) {
        int ta = (int)(sc_rng_u32(&r) % 3u), tb = (int)(sc_rng_u32(&r) % 3u);
        phys_geom a = rand_geom(&r, ta, v3(0, 0, 0));
        phys_geom b = rand_geom(&r, tb, v3(sc_rng_range(&r, -1.5f, 1.5f), sc_rng_range(&r, -1.5f, 1.5f), sc_rng_range(&r, -1.5f, 1.5f)));
        phys_manifold m, ms;
        if (phys_collide(&a, &b, 0.0f, &m) == 0) continue;
        ++contacts;
        if (fabsf(v3_len(m.normal) - 1.0f) > 1e-4f) ++fails_unit;
        float d = max_depth(&m);
        if (ta == PHYS_SHAPE_BOX && tb == PHYS_SHAPE_BOX) {
            /* box-box picks the reference face with an A-bias, so swapping may legitimately
             * choose another axis; require that the swapped result is also a valid push-out. */
            phys_geom a2 = a;
            phys_manifold m3;
            if (phys_collide(&b, &a, 0.0f, &ms) == 0) { ++fails_sym; }
            else {
                translate(&a2, v3_scale(ms.normal, max_depth(&ms) + 0.002f));
                if (phys_collide(&b, &a2, 0.0f, &m3) > 0 && max_depth(&m3) > 1e-4f) {
                    if (fails_sym++ < 5) printf("    sym fail box-box residual %.4f\n", (double)max_depth(&m3));
                }
            }
        } else if (phys_collide(&b, &a, 0.0f, &ms) == 0 || v3_len(v3_add(ms.normal, m.normal)) > 1e-3f ||
                   fabsf(max_depth(&ms) - d) > 1e-3f) {
            if (fails_sym++ < 5) printf("    sym fail types %d-%d depth %.4f vs %.4f\n", ta, tb, (double)d, (double)max_depth(&ms));
        }
        phys_geom b2 = b;
        translate(&b2, v3_scale(m.normal, d + 0.002f));
        phys_manifold m2;
        if (phys_collide(&a, &b2, 0.0f, &m2) > 0 && max_depth(&m2) > 1e-4f) {
            if (fails_sep++ < 5) printf("    sep fail types %d-%d depth %.4f residual %.4f\n", ta, tb, (double)d, (double)max_depth(&m2));
        }
        if (ta != PHYS_SHAPE_BOX && tb != PHYS_SHAPE_BOX && d > 0.03f) {
            phys_geom b3 = b;
            translate(&b3, v3_scale(m.normal, d - 0.02f));
            if (phys_collide(&a, &b3, 0.0f, &m2) == 0) ++fails_over;
        }
    }
    printf("  %d contact pairs fuzzed\n", contacts);
    CHECKF(fails_unit == 0, "%d non-unit normals", fails_unit);
    CHECKF(fails_sym == 0, "%d asymmetric results", fails_sym);
    CHECKF(fails_sep == 0, "%d pairs still overlapping after push-out", fails_sep);
    CHECKF(fails_over == 0, "%d overestimated depths", fails_over);
}

int main(void)
{
    test_core_init();
    RUN(test_sphere_sphere);
    RUN(test_sphere_capsule);
    RUN(test_capsule_capsule);
    RUN(test_sphere_box);
    RUN(test_capsule_box);
    RUN(test_box_box);
    RUN(test_face_mask);
    RUN(test_fuzz_separation);
    CHECKF(sc_mem_tag_bytes(SC_MEM_PHYSICS) == 0, "%zu physics bytes live", sc_mem_tag_bytes(SC_MEM_PHYSICS));
    size_t leaked = test_core_shutdown();
    CHECKF(leaked == 0, "%zu bytes leaked", leaked);
    return test_summary("test_phys_narrow");
}
