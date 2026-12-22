/*
 * test_phys_tree.c — Dynamic AABB tree: invariants under 100k random ops, queries vs brute force.
 *
 * Owner: physics (tests/physics/). Single-threaded.
 */
#include "shim.h"
#include "sc/sc_core.h"
#include "phys_tree_internal.h"

#include <math.h>
#include <string.h>

#define MAX_LIVE 6000

typedef struct live_set {
    int32_t  proxy[MAX_LIVE];
    sc_aabb  tight[MAX_LIVE];
    uint8_t  moved[MAX_LIVE];
    int32_t  n;
} live_set;

static live_set L;

static sc_aabb rand_box(sc_rng *r, sc_vec3 c)
{
    sc_vec3 h = v3(sc_rng_range(r, 0.05f, 1.0f), sc_rng_range(r, 0.05f, 1.0f), sc_rng_range(r, 0.05f, 1.0f));
    return aabb_make(v3_sub(c, h), v3_add(c, h));
}

static sc_vec3 rand_pos(sc_rng *r)
{
    return v3(sc_rng_range(r, 0.0f, 150.0f), sc_rng_range(r, 0.0f, 60.0f), sc_rng_range(r, 0.0f, 150.0f));
}

static int cmp_i32(const void *a, const void *b)
{
    int32_t x = *(const int32_t *)a, y = *(const int32_t *)b;
    return (x > y) - (x < y);
}

static int cmp_pair(const void *va, const void *vb)
{
    const phys_pair *a = va, *b = vb;
    if (a->a != b->a) return a->a < b->a ? -1 : 1;
    return (a->b > b->b) - (a->b < b->b);
}

typedef struct qctx { int32_t *out; int32_t n, cap; } qctx;
static bool collect_cb(int32_t proxy, uint32_t user, void *vctx)
{
    (void)user;
    qctx *c = vctx;
    if (c->n < c->cap) c->out[c->n++] = proxy;
    return true;
}

typedef struct rctx { float best; int32_t best_proxy; const phys_tree *t; } rctx;
static float slab_frac(sc_aabb b, sc_vec3 p0, sc_vec3 p1, float maxf)
{
    sc_vec3 d = v3_sub(p1, p0);
    float t0 = 0.0f, t1 = maxf;
    for (int k = 0; k < 3; ++k) {
        float o = v3_comp(p0, k), dk = v3_comp(d, k), lo = v3_comp(b.min, k), hi = v3_comp(b.max, k);
        if (fabsf(dk) < 1e-12f) { if (o < lo || o > hi) return -1.0f; continue; }
        float a = (lo - o) / dk, c = (hi - o) / dk;
        if (a > c) { float tmp = a; a = c; c = tmp; }
        if (a > t0) t0 = a;
        if (c < t1) t1 = c;
        if (t0 > t1) return -1.0f;
    }
    return t0;
}
static float ray_cb(int32_t proxy, uint32_t user, sc_vec3 p0, sc_vec3 p1, float maxf, void *vctx)
{
    (void)user;
    rctx *c = vctx;
    float f = slab_frac(phys_tree_fat_aabb(c->t, proxy), p0, p1, maxf);
    if (f < 0.0f) return -1.0f;
    if (f < c->best || (f == c->best && proxy < c->best_proxy)) { c->best = f; c->best_proxy = proxy; }
    return f > 0.0f ? f : 1e-30f;   /* keep searching for ties at 0 */
}

static void check_containment(const phys_tree *t)
{
    int bad = 0;
    for (int32_t i = 0; i < L.n; ++i) {
        sc_aabb fat = phys_tree_fat_aabb(t, L.proxy[i]);
        if (!aabb_contains(&fat, &L.tight[i])) ++bad;
        if (phys_tree_user(t, L.proxy[i]) != (uint32_t)L.proxy[i] * 7u) ++bad;
    }
    CHECKF(bad == 0, "%d leaves whose fat AABB misses the tight AABB or lost user data", bad);
}

/* pairs reported since last update == brute force over fat AABBs with >= 1 moved proxy */
static void check_pairs(phys_tree *t)
{
    static phys_pair brute[400000];
    int32_t nb = 0;
    sc_aabb *fat = SC_NEW_ARRAY(sc_aabb, L.n, SC_MEM_TEMP);
    for (int32_t i = 0; i < L.n; ++i) fat[i] = phys_tree_fat_aabb(t, L.proxy[i]);
    for (int32_t i = 0; i < L.n; ++i) {
        for (int32_t j = i + 1; j < L.n; ++j) {
            if (!L.moved[i] && !L.moved[j]) continue;
            if (!aabb_overlap(&fat[i], &fat[j])) continue;
            phys_pair p = { L.proxy[i] < L.proxy[j] ? L.proxy[i] : L.proxy[j],
                            L.proxy[i] < L.proxy[j] ? L.proxy[j] : L.proxy[i] };
            if (nb < 400000) brute[nb++] = p;
        }
    }
    SC_FREE(fat);
    qsort(brute, (size_t)nb, sizeof(phys_pair), cmp_pair);
    int32_t np = phys_tree_update_pairs(t);
    bool same = np == nb;
    for (int32_t i = 0; same && i < np; ++i) same = t->pairs[i].a == brute[i].a && t->pairs[i].b == brute[i].b;
    CHECKF(same, "pairs: tree %d vs brute %d", np, nb);
    memset(L.moved, 0, sizeof(L.moved));
}

static void check_queries(const phys_tree *t, sc_rng *r)
{
    static int32_t got[MAX_LIVE], want[MAX_LIVE];
    int mism = 0;
    for (int q = 0; q < 50; ++q) {
        sc_vec3 c = rand_pos(r);
        sc_vec3 h = v3(sc_rng_range(r, 0.5f, 12.0f), sc_rng_range(r, 0.5f, 12.0f), sc_rng_range(r, 0.5f, 12.0f));
        sc_aabb box = aabb_make(v3_sub(c, h), v3_add(c, h));
        qctx ctx = { got, 0, MAX_LIVE };
        phys_tree_query_aabb(t, &box, collect_cb, &ctx);
        int32_t nw = 0;
        for (int32_t i = 0; i < L.n; ++i) {
            sc_aabb fat = phys_tree_fat_aabb(t, L.proxy[i]);
            if (aabb_overlap(&fat, &box)) want[nw++] = L.proxy[i];
        }
        qsort(got, (size_t)ctx.n, sizeof(int32_t), cmp_i32);
        qsort(want, (size_t)nw, sizeof(int32_t), cmp_i32);
        if (ctx.n != nw || memcmp(got, want, sizeof(int32_t) * (size_t)nw) != 0) ++mism;
    }
    CHECKF(mism == 0, "%d AABB queries differ from brute force", mism);

    int rmism = 0;
    for (int q = 0; q < 50; ++q) {
        sc_vec3 p0 = rand_pos(r), p1 = rand_pos(r);
        rctx c = { 2.0f, -1, t };
        phys_tree_raycast(t, p0, p1, 1.0f, ray_cb, &c);
        float bf = 2.0f;
        int32_t bp = -1;
        for (int32_t i = 0; i < L.n; ++i) {
            float f = slab_frac(phys_tree_fat_aabb(t, L.proxy[i]), p0, p1, 1.0f);
            if (f >= 0.0f && (f < bf || (f == bf && L.proxy[i] < bp))) { bf = f; bp = L.proxy[i]; }
        }
        if (bp != c.best_proxy || bf != c.best) ++rmism;
    }
    CHECKF(rmism == 0, "%d raycasts differ from brute force", rmism);
}

static uint64_t tree_hash(const phys_tree *t)
{
    uint64_t h = 1469598103934665603ull;
    for (int32_t i = 0; i < t->node_capacity; ++i) {
        const phys_tree_node *n = &t->nodes[i];
        uint32_t w[11];
        memcpy(w, n->box.min, 12);
        memcpy(w + 3, n->box.max, 12);
        w[6] = (uint32_t)n->parent; w[7] = (uint32_t)n->child1; w[8] = (uint32_t)n->child2;
        w[9] = (uint32_t)n->height; w[10] = n->user;
        for (int k = 0; k < 11; ++k) { h ^= w[k]; h *= 1099511628211ull; }
    }
    return h;
}

/* 100k random insert/move/remove ops with full validation. Returns the final tree hash. */
static uint64_t random_ops(uint64_t seed, bool checks)
{
    phys_tree t;
    phys_tree_init(&t, 256, PHYS_TREE_MARGIN);
    sc_rng r;
    sc_rng_seed(&r, seed, 1);
    memset(&L, 0, sizeof(L));
    int worst_balance = 0, worst_height_excess = 0, vfail = 0;
    const char *why = "ok";
    uint64_t pair_hash = 0;
    for (int op = 0; op < 100000; ++op) {
        float u = sc_rng_f01(&r);
        bool want_insert = L.n < 300 || (u < 0.25f && L.n < MAX_LIVE - 1);
        bool want_remove = !want_insert && (u < 0.40f || L.n >= MAX_LIVE - 1);
        if (want_insert) {
            sc_aabb b = rand_box(&r, rand_pos(&r));
            int32_t id = phys_tree_insert(&t, &b, 0);
            t.nodes[id].user = (uint32_t)id * 7u;
            L.proxy[L.n] = id; L.tight[L.n] = b; L.moved[L.n] = 1; L.n++;
        } else if (want_remove) {
            int32_t i = (int32_t)(sc_rng_u32(&r) % (uint32_t)L.n);
            phys_tree_remove(&t, L.proxy[i]);
            L.n--;
            L.proxy[i] = L.proxy[L.n]; L.tight[i] = L.tight[L.n]; L.moved[i] = L.moved[L.n];
        } else {
            int32_t i = (int32_t)(sc_rng_u32(&r) % (uint32_t)L.n);
            sc_vec3 d;
            if (sc_rng_f01(&r) < 0.02f) {           /* teleport */
                sc_vec3 c = rand_pos(&r);
                sc_vec3 oc = v3_scale(v3_add(L.tight[i].min, L.tight[i].max), 0.5f);
                d = v3_sub(c, oc);
            } else {
                d = v3(sc_rng_range(&r, -0.3f, 0.3f), sc_rng_range(&r, -0.3f, 0.3f), sc_rng_range(&r, -0.3f, 0.3f));
            }
            L.tight[i].min = v3_add(L.tight[i].min, d);
            L.tight[i].max = v3_add(L.tight[i].max, d);
            if (phys_tree_move(&t, L.proxy[i], &L.tight[i], d)) L.moved[i] = 1;
        }
        if (checks && (op % 1000 == 999)) {
            int32_t v = phys_tree_validate(&t, &why);
            if (v != 0) { if (!vfail) fprintf(stderr, "  validate failed at op %d: %s\n", op, why); ++vfail; }
            int b = phys_tree_max_balance(&t);
            if (b > worst_balance) worst_balance = b;
            float bound = 1.4405f * log2f((float)t.leaf_count + 2.0f) - 0.3277f;
            int excess = phys_tree_height(&t) - (int)ceilf(bound);
            if (excess > worst_height_excess) worst_height_excess = excess;
            check_containment(&t);
        }
        if (checks && (op % 5000 == 4999)) {
            check_pairs(&t);
            check_queries(&t, &r);
        }
        if (!checks && (op % 1000 == 999)) {
            int32_t np = phys_tree_update_pairs(&t);
            for (int32_t k = 0; k < np; ++k) pair_hash = pair_hash * 31u + (uint64_t)t.pairs[k].a * 7919u + (uint64_t)t.pairs[k].b;
        }
    }
    if (checks) {
        CHECKF(vfail == 0, "validate failed %d times (%s)", vfail, why);
        CHECKF(worst_balance <= 1, "max |balance| = %d", worst_balance);
        CHECKF(worst_height_excess <= 0, "height exceeds AVL bound by %d", worst_height_excess);
        printf("  live=%d nodes=%d height=%d max_balance=%d area_ratio=%.2f grow_events=%u\n",
               L.n, t.node_count, phys_tree_height(&t), worst_balance, (double)phys_tree_area_ratio(&t), t.grow_events);
    }
    uint64_t h = tree_hash(&t) ^ pair_hash;
    /* remove everything: tree must be empty and consistent */
    while (L.n > 0) { phys_tree_remove(&t, L.proxy[--L.n]); }
    if (checks) {
        CHECK(t.root == PHYS_TREE_NULL);
        CHECK(t.node_count == 0);
        CHECK(phys_tree_validate(&t, NULL) == 0);
    }
    phys_tree_destroy(&t);
    return h;
}

static void test_random_ops_100k(void)
{
    random_ops(0xC0FFEEull, true);
}

static void test_determinism(void)
{
    uint64_t a = random_ops(1234, false), b = random_ops(1234, false), c = random_ops(1235, false);
    CHECK(a == b);
    CHECK(a != c);
    printf("  tree hash seed1234 = %016llx\n", (unsigned long long)a);
}

static void test_steady_state_no_alloc(void)
{
    phys_tree t;
    phys_tree_init(&t, 2 * 2048, PHYS_TREE_MARGIN);
    sc_rng r;
    sc_rng_seed(&r, 7, 3);
    static int32_t ids[2000];
    static sc_aabb boxes[2000];
    for (int i = 0; i < 2000; ++i) { boxes[i] = rand_box(&r, rand_pos(&r)); ids[i] = phys_tree_insert(&t, &boxes[i], (uint32_t)i); }
    phys_tree_update_pairs(&t);
    for (int f = 0; f < 3; ++f) {      /* warm the move/pair buffers */
        for (int i = 0; i < 2000; ++i) {
            sc_vec3 d = v3(sc_rng_range(&r, -0.2f, 0.2f), 0.0f, sc_rng_range(&r, -0.2f, 0.2f));
            boxes[i].min = v3_add(boxes[i].min, d); boxes[i].max = v3_add(boxes[i].max, d);
            phys_tree_move(&t, ids[i], &boxes[i], d);
        }
        phys_tree_update_pairs(&t);
    }
    size_t allocs = sc_mem_tag_bytes(SC_MEM_PHYSICS);
    uint32_t grows = t.grow_events;
    int32_t move_cap = t.move_capacity, pair_cap = t.pair_capacity;
    for (int f = 0; f < 60; ++f) {
        for (int i = 0; i < 2000; ++i) {
            sc_vec3 d = v3(sc_rng_range(&r, -0.05f, 0.05f), 0.0f, sc_rng_range(&r, -0.05f, 0.05f));
            boxes[i].min = v3_add(boxes[i].min, d); boxes[i].max = v3_add(boxes[i].max, d);
            phys_tree_move(&t, ids[i], &boxes[i], d);
        }
        phys_tree_update_pairs(&t);
    }
    CHECK(sc_mem_tag_bytes(SC_MEM_PHYSICS) == allocs);
    CHECK(t.grow_events == grows);
    CHECKF(t.move_capacity == move_cap && t.pair_capacity <= pair_cap * 2,
           "buffers grew in steady state: move %d->%d pair %d->%d", move_cap, t.move_capacity, pair_cap, t.pair_capacity);
    phys_tree_destroy(&t);
}

/* Review M5a: one NaN box used to poison every ancestor and hide all leaves from queries.
 * Debug (SC_DEBUG) asserts on such input, so the rejection path is tested in release only. */
static void test_rejects_non_finite(void)
{
    phys_tree t;
    phys_tree_init(&t, 64, PHYS_TREE_MARGIN);
    int32_t ids[32];
    for (int i = 0; i < 32; ++i) {
        sc_aabb b = aabb_make(v3((float)i, 0, 0), v3((float)i + 0.5f, 0.5f, 0.5f));
        ids[i] = phys_tree_insert(&t, &b, (uint32_t)i);
    }
    sc_aabb q = aabb_make(v3(-100, -100, -100), v3(100, 100, 100));
    int32_t buf[64];
    qctx c = { buf, 0, 64 };
    const float nan = NAN;
    const char *why = "";

    /* R1: the NULL proxy of a rejected insert is safe to move/remove/inspect (was nodes[-1]). */
    sc_aabb okb = aabb_make(v3(3, 0, 0), v3(3.5f, 0.5f, 0.5f));
    CHECK(!phys_tree_move(&t, PHYS_TREE_NULL, &okb, v3(1, 0, 0)));
    phys_tree_remove(&t, PHYS_TREE_NULL);
    CHECK(phys_tree_user(&t, PHYS_TREE_NULL) == 0u);
    sc_aabb z = phys_tree_fat_aabb(&t, PHYS_TREE_NULL);
    CHECK(z.min.x == 0.0f && z.max.x == 0.0f);

    /* R2: a bad displacement must not freeze a valid proxy: it is treated as zero. */
    sc_aabb far = aabb_make(v3(50, 0, 0), v3(50.5f, 0.5f, 0.5f));
    CHECK(phys_tree_move(&t, ids[3], &far, v3(0, nan, 0)));
    sc_aabb fat = phys_tree_fat_aabb(&t, ids[3]);
    CHECK(fat.min.x <= 50.0f && fat.max.x >= 50.5f && fat.max.x < 51.0f);
    CHECK(phys_tree_move(&t, ids[4], &okb, v3(1e9f, 0, 0)));      /* over-limit: also zero */
    CHECK(phys_tree_move(&t, ids[3], &far, v3_zero()) == false);  /* still contained: no-op */
    CHECKF(phys_tree_validate(&t, &why) == 0, "%s", why);

#if defined(SC_DEBUG)
    printf("  (SC_DEBUG: non-finite boxes assert; release rejection path not exercised)\n");
#else
    sc_aabb bad[4] = { aabb_make(v3(nan, 0, 0), v3(nan, 0.5f, 0.5f)), aabb_make(v3(0, 0, 0), v3(INFINITY, 1, 1)),
                       aabb_make(v3(-3e9f, 0, 0), v3(-3e9f + 1.0f, 1, 1)), aabb_make(v3(2, 0, 0), v3(1, 1, 1)) };
    for (int i = 0; i < 4; ++i) {
        int32_t p = phys_tree_insert(&t, &bad[i], 99);
        CHECK(p == PHYS_TREE_NULL);
        CHECK(!phys_tree_move(&t, p, &okb, v3_zero()));          /* the R1 sequence */
    }
    CHECK(!phys_tree_move(&t, ids[5], &bad[0], v3_zero()));
#endif
    phys_tree_query_aabb(&t, &q, collect_cb, &c);
    CHECKF(c.n == 32, "query sees %d of 32 leaves after bad inputs", c.n);
    CHECKF(phys_tree_validate(&t, &why) == 0, "%s", why);
    phys_tree_destroy(&t);
}

int main(void)
{
    test_core_init();
    RUN(test_rejects_non_finite);
    RUN(test_random_ops_100k);
    RUN(test_determinism);
    RUN(test_steady_state_no_alloc);
    CHECKF(sc_mem_tag_bytes(SC_MEM_PHYSICS) == 0, "%zu physics bytes live", sc_mem_tag_bytes(SC_MEM_PHYSICS));
    size_t leaked = test_core_shutdown();
    CHECKF(leaked == 0, "%zu bytes leaked", leaked);
    return test_summary("test_phys_tree");
}
